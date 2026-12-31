/*
*********************************************************************************************************
*                                        Public service and configuration
* Description : Validates caller input, registers channels and routes public N-/L-Data services.
*               Owns manager lifecycle. Protocol execution is delegated to the event owner.
*********************************************************************************************************
*/
#include "can_iso_tp_internal.h"
#include <string.h>

//MSVC Win32: additionally expose undecorated aliases for GetProcAddress/PInvoke.
//The decorated __stdcall symbols remain available through the generated .lib.
#if defined(_MSC_VER) && defined(_M_IX86) && defined(ISO_TP_BUILD_DLL)
// Declare or verify exported function name [I] and its Win32 stack-byte count bytes [I].
#define TP_EXPORT(name, bytes) __pragma(comment(linker, "/EXPORT:" #name "=_" #name "@" #bytes))
#include "tp_exports.inc"
#undef TP_EXPORT
#endif

//---------------------Configuration and registration------------------------
/*
*********************************************************************************************************
*                                        can_iso_tp_init_defaults
* Description: Initialize the channel configuration with default transport settings.
* Parameters : init : [O] Channel configuration to initialize with the defaults.
* Return     : None.
* Notes      : Set addresses, callbacks and receive storage before registration.
*********************************************************************************************************
*/
void TP_CALL can_iso_tp_init_defaults(struct can_iso_tp_init_t* init)
{
	if (!init)
		return;
	memset(init, 0, sizeof(*init));
	init->timing.n_as_ms = 1000;
	init->timing.n_ar_ms = 1000;
	init->timing.n_bs_ms = 1000;
	init->timing.n_br_ms = 100;
	init->timing.n_cs_ms = 200;
	init->timing.n_cr_ms = 1000;
	init->flow_control.tx_dlc = TP_CLASSIC_CAN_DLC_MAX;
	init->padding.rx_padding_mode = TP_RX_PADDING_ACCEPT_BOTH;
	init->padding.rx_padding_content = TP_RX_PADDING_CONTENT_IGNORE;
	init->padding.tx_padding_mode = TP_TX_PADDING_PAD_TO_8;
	init->address.channel_mode = TP_CHANNEL_PHYSICAL_ONLY;
}

//Validate the enum values and the selected physical/functional lane configuration.
/*
*********************************************************************************************************
*                                        channel_modes_valid
* Description: Check whether the channel mode enables a supported set of lanes.
* Parameters : init : [I] Initialization settings.
* Return     : 1 if supported; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static int channel_modes_valid(const struct can_iso_tp_init_t* init)
{
	return (channel_has_physical(init) || channel_has_functional(init)) &&
		(init->padding.tx_padding_mode == TP_TX_PADDING_PAD_TO_8 || init->padding.tx_padding_mode == TP_TX_PADDING_OPTIMIZE_LENGTH) &&
		(init->padding.rx_padding_mode == TP_RX_PADDING_ACCEPT_BOTH || init->padding.rx_padding_mode == TP_RX_PADDING_REQUIRE_PADDED ||
		init->padding.rx_padding_mode == TP_RX_PADDING_REQUIRE_OPTIMIZED) &&
		(init->padding.rx_padding_content == TP_RX_PADDING_CONTENT_IGNORE || init->padding.rx_padding_content == TP_RX_PADDING_CONTENT_CHECK) &&
		(init->padding.rx_fc_mode == TP_RX_FC_STANDARD || init->padding.rx_fc_mode == TP_RX_FC_ALLOW_FD_PADDING);
}

/*
*********************************************************************************************************
*                                        can_iso_tp_check_timing_budget
* Description: Check local timing settings against the supplied peer timing profile.
* Parameters : init : [I] Initialization settings.
*              peer_N_Bs_ms : [I] Peer N_Bs in milliseconds; zero means unknown.
*              peer_N_Cr_ms : [I] Peer N_Cr in milliseconds; zero means unknown.
*              warnings : [O] Destination for the timing warning bitmask.
* Return     : TP_STATUS_OK on a valid check; TP_STATUS_INVALID_PARAM for invalid arguments.
* Notes      : A zero peer timeout is unknown; warnings are advisory.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_check_timing_budget(const struct can_iso_tp_init_t* init,
	uint32_t peer_N_Bs_ms, uint32_t peer_N_Cr_ms, uint32_t* warnings)
{
	uint32_t result = TP_TIMING_WARNING_NONE; // Current API, DL or final N-SDU result.
	if (!init || !warnings || !channel_modes_valid(init))
		return TP_STATUS_INVALID_PARAM;
	if (channel_has_physical(init))
	{
		if (!init->timing.n_as_ms || !init->timing.n_ar_ms || !init->timing.n_br_ms || !init->timing.n_cs_ms)
			return TP_STATUS_INVALID_PARAM;
		//Compare integer milliseconds without rounding the 90 percent threshold.
		if (peer_N_Cr_ms && 10u * ((uint64_t)init->timing.n_cs_ms + init->timing.n_as_ms) >= 9u * (uint64_t)peer_N_Cr_ms)
			result |= TP_TIMING_WARNING_CS_AS;
		if (peer_N_Bs_ms && 10u * ((uint64_t)init->timing.n_br_ms + init->timing.n_ar_ms) >= 9u * (uint64_t)peer_N_Bs_ms)
			result |= TP_TIMING_WARNING_BR_AR;
		if (init->timing.n_cs_ms < TP_STMIN_MS_MAX)
			result |= TP_TIMING_WARNING_CS_STMIN;
	}
	*warnings = result;
	return TP_STATUS_OK;
}

//Validate addresses, CAN format, timing, buffer and required callback contracts before registration.
/*
*********************************************************************************************************
*                                        channel_validate_config
* Description: Validate addresses, callbacks, timing, padding and receive storage for a channel.
* Parameters : init : [I] Initialization settings.
* Return     : 1 if valid; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static int channel_validate_config(const struct can_iso_tp_init_t* init)
{
	if (!init || !init->callbacks.N_USData_confirm ||
		!init->timing.n_as_ms || init->flow_control.tx_dlc < TP_CLASSIC_CAN_DLC_MAX || init->flow_control.tx_dlc > TP_FD_CAN_DLC_MAX ||
		!channel_modes_valid(init))
		return 0;
	if (channel_has_functional(init) && !tp_can_id_valid(init->address.functional_tx_id))
		return 0;
	if (!channel_has_physical(init))
		return init->address.functional_tx_id.is_fd || init->flow_control.tx_dlc == TP_CLASSIC_CAN_DLC_MAX;
	return init->callbacks.N_USData_indication && init->rx_buffer && init->rx_buffer_capacity &&
		init->timing.n_ar_ms && init->timing.n_bs_ms && init->timing.n_br_ms && init->timing.n_cs_ms && init->timing.n_cr_ms &&
		tp_stmin_valid(init->flow_control.stmin_code) && tp_can_id_valid(init->address.physical_tx_id) && tp_can_id_valid(init->address.physical_rx_id) &&
		!can_id_equal(init->address.physical_tx_id, init->address.physical_rx_id) &&
		(init->address.physical_tx_id.is_fd || init->flow_control.tx_dlc == TP_CLASSIC_CAN_DLC_MAX) &&
		(!channel_has_functional(init) || (!can_id_equal(init->address.functional_tx_id, init->address.physical_tx_id) &&
		!can_id_equal(init->address.functional_tx_id, init->address.physical_rx_id))) &&
		(!init->flow_control.fc_wait_interval_ms || init->flow_control.fc_wait_interval_ms < init->timing.n_br_ms);
}

//Encode CAN ID and frame format into a sortable routing key; RX/TX direction is tracked separately.
/*
*********************************************************************************************************
*                                        route_key
* Description: Encode CAN identifier and format attributes into a sortable route key.
* Parameters : id : [I] CAN identifier and frame-format bits.
* Return     : Encoded route key.
* Notes      : None.
*********************************************************************************************************
*/
static uint32_t route_key(struct tp_can_id_t id)
{
	return id.id | ((uint32_t)id.is_extended << 29) | ((uint32_t)id.is_fd << 30);
}

//Lower-bound binary search in the compact sorted address index.
/*
*********************************************************************************************************
*                                        manager_find_route
* Description: Find the lower bound for an encoded CAN address in the sorted routing table.
* Parameters : manager : [I] Manager instance for the CAN bus.
*              key : [I] Encoded CAN routing key.
* Return     : First index whose key is not less than the requested key, or route_count.
* Notes      : None.
*********************************************************************************************************
*/
static uint32_t manager_find_route(const can_iso_tp_manager_t* manager, uint32_t key)
{
	uint32_t low /* Lower bound of the binary search. */ = 0, high /* Upper bound of the binary search. */ = manager->route_count;
	while (low < high)
	{
		uint32_t mid = low + (high - low) / 2u; // Midpoint of the current binary search range.
		if (manager->routes[mid].key < key)
			low = mid + 1u;
		else
			high = mid;
	}
	return low;
}

//Registration is a lifecycle operation: insert one route while the manager is idle.
/*
*********************************************************************************************************
*                                        manager_add_route
* Description: Insert an address into the sorted manager routing table.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              id : [I] CAN identifier and frame-format bits.
*              channel_id : [I] Logical channel identifier.
*              is_rx : [I] Nonzero to select a receive route.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void manager_add_route(can_iso_tp_manager_t* manager, struct tp_can_id_t id,
	uint16_t channel_id, uint8_t is_rx)
{
	uint32_t key = route_key(id); // Packed CAN address used for sorted route lookup.
	uint32_t pos = manager_find_route(manager, key); // Insertion or lookup position in the sorted index.
	if (pos < manager->route_count)
		memmove(&manager->routes[pos + 1u], &manager->routes[pos],
			(manager->route_count - pos) * sizeof(manager->routes[0]));
	manager->routes[pos].key = key;
	manager->routes[pos].channel_id = channel_id;
	manager->routes[pos].is_rx = is_rx;
	manager->route_count++;
}

//Return the configured link for this CAN address and direction; unrelated frames never enter the FIFO.
/*
*********************************************************************************************************
*                                        manager_route_frame
* Description: Resolve the logical channel registered for a CAN frame address.
* Parameters : manager : [I] Manager instance for the CAN bus.
*              id : [I] CAN identifier and frame-format bits.
*              is_rx : [I] Nonzero to select a receive route.
* Return     : Matching link, or NULL if no route matches.
* Notes      : None.
*********************************************************************************************************
*/
static can_iso_tp_link_t* manager_route_frame(const can_iso_tp_manager_t* manager, struct tp_can_id_t id, uint8_t is_rx)
{
	uint32_t key = route_key(id); // Packed CAN address used for sorted route lookup.
	uint32_t pos = manager_find_route(manager, key); // Insertion or lookup position in the sorted index.
	if (pos < manager->route_count && manager->routes[pos].key == key &&
		manager->routes[pos].is_rx == is_rx)
		return manager->channels[manager->routes[pos].channel_id];
	return NULL;
}

//Initialize caller-owned channel storage and publish the sorted route and channel indexes.
/*
*********************************************************************************************************
*                                        channel_init
* Description: Initialize caller-owned channel storage and publish the associated route and channel
*              indexes.
* Parameters : link : [I/O] Logical channel handle.
*              manager : [I/O] Manager instance for the CAN bus.
*              channel_id : [I] Logical channel identifier.
*              physical : [I/O] Native physical context; optional for functional-only channels.
*              init : [I] Initialization settings.
* Return     : TP_STATUS_OK on success; TP_STATUS_BUSY if channel capacity is exhausted.
* Notes      : None.
*********************************************************************************************************
*/
static tp_status_t channel_init(can_iso_tp_link_t* link, can_iso_tp_manager_t* manager,
	uint16_t channel_id, struct can_iso_tp_physical_t* physical, const struct can_iso_tp_init_t* init)
{
	struct can_iso_tp_init_t config = *init; // Channel initialization settings.
	uint16_t pos = manager->channel_count; // Insertion or lookup position in the sorted index.
	if (pos >= ISO_TP_MAX_CHANNELS)
		return TP_STATUS_BUSY;
	memset(link, 0, sizeof(*link));
	if (physical)
	{
		memset(physical, 0, sizeof(*physical));
		physical->owner = link;
	}
	link->physical = physical;
	link->config = config;
	link->manager = manager;
	link->channel_id = channel_id;
	link->timing_stats.snapshot_time_us = manager->last_clock_us;
	link->timing_snapshot = link->timing_stats;
	link->init_magic = TP_LINK_INIT_MAGIC;
	manager->channels[channel_id] = link;
	if (physical)
	{
		manager_add_route(manager, config.address.physical_tx_id, channel_id, 0);
		manager_add_route(manager, config.address.physical_rx_id, channel_id, 1);
	}
	if (channel_has_functional(&config))
		manager_add_route(manager, config.address.functional_tx_id, channel_id, 0);
	while (pos && manager->registered_ids[pos - 1u] > channel_id)
	{
		manager->registered_ids[pos] = manager->registered_ids[pos - 1u];
		pos--;
	}
	manager->registered_ids[pos] = channel_id;
	manager->channel_count++;
	if (channel_id >= manager->channel_id_limit)
		manager->channel_id_limit = channel_id + 1u;
	return TP_STATUS_OK;
}

//Initialize a single CAN bus manager. No thread, heap or OS timer is created here.
/*
*********************************************************************************************************
*                                        can_iso_tp_manager_create
* Description: Initialize a native manager, its lock and scheduling state.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              init : [I] Initialization settings.
* Return     : TP_STATUS_OK on success; otherwise a TP status describing the failure.
* Notes      : Use zero-initialized storage and configure before starting producers.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_create(can_iso_tp_manager_t* manager, const struct can_iso_tp_manager_init_t* init)
{
	struct can_iso_tp_manager_init_t config; // Manager initialization settings.
	if (!manager || !init || !init->get_time_us || !init->L_Data_request ||
		(init->scheduler.dispatch_mode != TP_DISPATCH_INLINE && init->scheduler.dispatch_mode != TP_DISPATCH_PROCESS_ONLY))
		return TP_STATUS_INVALID_PARAM;
	if (TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_BUSY;
	config = *init;
	memset(manager, 0, sizeof(*manager));
	if (tp_lock_init(&manager->lock))
		return TP_STATUS_RESOURCE_ERROR;
	manager->config = config;
	if (!manager->config.scheduler.retry_interval_us)
		manager->config.scheduler.retry_interval_us = TP_US_PER_MS;
	if (!manager->config.scheduler.priority_burst_limit)
		manager->config.scheduler.priority_burst_limit = TP_DEFAULT_PRIORITY_BURST;
	manager->last_clock_us = config.get_time_us(config.user_context);
	manager->diagnostics_snapshot.snapshot_time_us = manager->last_clock_us;
	manager->next_deadline_us = UINT64_MAX;
	manager->init_magic = TP_MANAGER_INIT_MAGIC;
	return TP_STATUS_OK;
}

/*
*********************************************************************************************************
*                                        channel_uses_id
* Description: Check whether a channel configuration uses a CAN address on an enabled lane.
* Parameters : init : [I] Initialization settings.
*              id : [I] CAN identifier and frame-format bits.
* Return     : 1 if used; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static int channel_uses_id(const struct can_iso_tp_init_t* init, struct tp_can_id_t id)
{
	return (channel_has_physical(init) && (can_id_equal(init->address.physical_tx_id, id) || can_id_equal(init->address.physical_rx_id, id))) ||
		(channel_has_functional(init) && can_id_equal(init->address.functional_tx_id, id));
}

//Detect caller-owned storage aliasing before changing either object.
/*
*********************************************************************************************************
*                                        storage_overlaps
* Description: Check whether two caller-owned storage ranges overlap.
* Parameters : a : [I] First operand or storage range.
*              a_size : [I] Size of the first storage range in bytes.
*              b : [I] Second operand or storage range.
*              b_size : [I] Size of the second storage range in bytes.
* Return     : 1 if they overlap; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static int storage_overlaps(const void* a, size_t a_size, const void* b, size_t b_size)
{
	uintptr_t x /* Numeric address of the first storage range. */ = (uintptr_t)a, y /* Numeric address of the second storage range. */ = (uintptr_t)b;
	return a && b && (x <= y ? y - x < a_size : x - y < b_size);
}

//Disallow ambiguous routes when registering another channel on the same CAN bus.
/*
*********************************************************************************************************
*                                        channel_has_config_conflict
* Description: Check a channel's candidate addresses and storage against existing registrations.
* Parameters : a : [I] First operand or storage range.
*              b : [I] Second operand or storage range.
* Return     : 1 if a conflict is found; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static int channel_has_config_conflict(const struct can_iso_tp_init_t* a, const struct can_iso_tp_init_t* b)
{
	uintptr_t x /* Numeric address of the first storage range. */, y /* Numeric address of the second storage range. */;
	//Normal addressing: do not register ambiguous routes on the same CAN adapter.
	if ((channel_has_physical(b) && (channel_uses_id(a, b->address.physical_tx_id) || channel_uses_id(a, b->address.physical_rx_id))) ||
		(channel_has_functional(b) && channel_uses_id(a, b->address.functional_tx_id)))
		return 1;
	if (!channel_has_physical(a) || !channel_has_physical(b))
		return 0;
	//Each receive channel needs its own non-overlapping receive storage.
	x = (uintptr_t)a->rx_buffer;
	y = (uintptr_t)b->rx_buffer;
	return x <= y ? y - x < a->rx_buffer_capacity : x - y < b->rx_buffer_capacity;
}

//Register one persistent link; the physical context is optional only for functional-only channels.
/*
*********************************************************************************************************
*                                        can_iso_tp_manager_add_channel
* Description: Validate and register a native logical channel and its CAN routes.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              channel_id : [I] Logical channel identifier.
*              link : [I/O] Logical channel handle.
*              physical : [I/O] Native physical context; optional for functional-only channels.
*              init : [I] Initialization settings.
* Return     : TP_STATUS_OK on success; otherwise a TP status describing the failure.
* Notes      : Register channels before starting DL callbacks or the worker.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_add_channel(can_iso_tp_manager_t* manager, uint16_t channel_id,
	can_iso_tp_link_t* link, struct can_iso_tp_physical_t* physical, const struct can_iso_tp_init_t* init)
{
	uint16_t i; // Iteration index for the current loop.
	if (!TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_NOT_INITIALIZED;
	if (channel_id >= ISO_TP_MAX_CHANNELS || !link || !channel_validate_config(init) ||
		((physical != NULL) != channel_has_physical(init)))
		return TP_STATUS_INVALID_PARAM;
	if (storage_overlaps(manager, sizeof(*manager), link, sizeof(*link)) ||
		storage_overlaps(manager, sizeof(*manager), physical, sizeof(*physical)) ||
		storage_overlaps(link, sizeof(*link), physical, sizeof(*physical)) ||
		(physical && (storage_overlaps(init->rx_buffer, init->rx_buffer_capacity, manager, sizeof(*manager)) ||
			storage_overlaps(init->rx_buffer, init->rx_buffer_capacity, link, sizeof(*link)) ||
			storage_overlaps(init->rx_buffer, init->rx_buffer_capacity, physical, sizeof(*physical)))))
		return TP_STATUS_ADDRESS_CONFLICT;
	if (manager->channels[channel_id] || TP_LINK_IS_INITIALIZED(link) || (physical && physical->owner))
		return TP_STATUS_ADDRESS_CONFLICT;
	if (manager->event_owner_active || manager->event_count || manager->event_fault != TP_MANAGER_FAULT_NONE)
		return TP_STATUS_BUSY;
	if (manager->state != TP_MANAGER_RUNNING)
		return TP_STATUS_STOPPED;
	//Registration is a lifecycle operation: the caller must stop all event producers.
	for (i = 0; i < manager->channel_count; i++)
	{
		can_iso_tp_link_t* other = manager->channels[manager->registered_ids[i]]; // Other registered link checked for conflicts.
		if (!other)
			continue;
		if (storage_overlaps(other, sizeof(*other), link, sizeof(*link)) ||
			storage_overlaps(other, sizeof(*other), physical, sizeof(*physical)) ||
			storage_overlaps(other->physical, sizeof(*physical), link, sizeof(*link)) ||
			storage_overlaps(other->physical, sizeof(*physical), physical, sizeof(*physical)) ||
			(other->physical && (storage_overlaps(other->config.rx_buffer, other->config.rx_buffer_capacity, link, sizeof(*link)) ||
				storage_overlaps(other->config.rx_buffer, other->config.rx_buffer_capacity, physical, sizeof(*physical)))) ||
			(physical && (storage_overlaps(init->rx_buffer, init->rx_buffer_capacity, other, sizeof(*other)) ||
				storage_overlaps(init->rx_buffer, init->rx_buffer_capacity, other->physical, sizeof(*physical)))) ||
			channel_has_config_conflict(&other->config, init))
			return TP_STATUS_ADDRESS_CONFLICT;
		if (other->tx_reservation[0].reserved || other->tx_reservation[1].reserved ||
			(other->physical && other->physical->rx_context.state != TP_RX_IDLE))
			return TP_STATUS_BUSY;
	}
	return channel_init(link, manager, channel_id, physical, init);
}

//---------------------Public service and lifecycle interface------------------------
/*
*********************************************************************************************************
*                                        can_iso_tp_get_channel_id
* Description: Obtain the identifier of a registered link.
* Parameters : link : [I] Logical channel handle.
* Return     : The channel identifier, or UINT16_MAX for an invalid link.
* Notes      : None.
*********************************************************************************************************
*/
uint16_t TP_CALL can_iso_tp_get_channel_id(can_iso_tp_link_t* link)
{
	return TP_LINK_IS_INITIALIZED(link) ? link->channel_id : UINT16_MAX;
}

//Dispatch one processing pass; the owner serializes all state machines and queued events.
/*
*********************************************************************************************************
*                                        can_iso_tp_manager_process
* Description: Admit a poll event and run pending work when ownership is available.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : TP_STATUS_OK on accepted processing; otherwise a TP status describing the failure or
*              busy state.
* Notes      : In process-only dispatch, this is the worker entry point.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_process(can_iso_tp_manager_t* manager)
{
	struct tp_event_t event = {0}; // Transport event prepared for admission or owner dispatch.
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	if (!TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_NOT_INITIALIZED;
	if (manager->config.scheduler.dispatch_mode == TP_DISPATCH_INLINE)
	{
		event.type = TP_EVENT_POLL;
		return tp_manager_enqueue_event(manager, &event);
	}
	//Only the designated PC worker calls this path. Poll even when the FIFO is full.
	lock_state = tp_lock_enter(&manager->lock);
	if (manager->state == TP_MANAGER_STOPPED)
	{
		tp_lock_exit(&manager->lock, lock_state);
		return TP_STATUS_STOPPED;
	}
	if (manager->event_owner_active)
	{
		tp_lock_exit(&manager->lock, lock_state);
		return TP_STATUS_BUSY;
	}
	manager->poll_catchup_pending = 1;
	manager->event_owner_active = 1;
	tp_lock_exit(&manager->lock, lock_state);
	tp_manager_process_events(manager);
	return TP_STATUS_OK;
}

//Validate the CAN frame and copy the complete event; no borrowed DL frame survives the call.
/*
*********************************************************************************************************
*                                        link_data_indication
* Description: Validate a link-specific RX frame and construct its indication event.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              has_timestamp : [I] Nonzero when an explicit event timestamp is supplied.
*              timestamp_us : [I] Actual DL event time in the manager clock epoch.
* Return     : A TP admission status.
* Notes      : None.
*********************************************************************************************************
*/
static tp_status_t link_data_indication(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg,
	uint8_t has_timestamp, uint64_t timestamp_us)
{
	struct tp_event_t event = {0}; // Transport event prepared for admission or owner dispatch.
	if (!TP_LINK_IS_INITIALIZED(link))
		return TP_STATUS_NOT_INITIALIZED;
	if (!tp_can_frame_valid(msg))
		return TP_STATUS_INVALID_PARAM;
	if (!link->physical || !can_id_equal(msg->id, link->config.address.physical_rx_id))
		return TP_STATUS_UNRELATED_FRAME;
	event.type = TP_EVENT_INDICATION;
	event.link = link;
	event.data.frame.msg = *msg;
	event.has_timestamp = has_timestamp;
	event.timestamp_us = timestamp_us;
	return tp_manager_enqueue_event(link->manager, &event);
}

/*
*********************************************************************************************************
*                                        can_iso_tp_L_Data_indication
* Description: Submit a received CAN frame directly to a registered link.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : The input frame is copied during admission.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_L_Data_indication(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg)
{
	return link_data_indication(link, msg, 0, 0);
}

/*
*********************************************************************************************************
*                                        can_iso_tp_L_Data_indication_at
* Description: Submit a received frame to a link with its actual reception timestamp.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              timestamp_us : [I] Actual DL event time in the manager clock epoch.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : Use the manager clock epoch and preserve per-link RX timestamp ordering.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_L_Data_indication_at(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint64_t timestamp_us)
{
	return link_data_indication(link, msg, 1, timestamp_us);
}

/*
*********************************************************************************************************
*                                        manager_data_indication
* Description: Validate and route an RX frame before admitting its indication event.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              msg : [I] CAN frame associated with the operation.
*              has_timestamp : [I] Nonzero when an explicit event timestamp is supplied.
*              timestamp_us : [I] Actual DL event time in the manager clock epoch.
* Return     : A TP admission status.
* Notes      : None.
*********************************************************************************************************
*/
static tp_status_t manager_data_indication(can_iso_tp_manager_t* manager, const struct tp_can_frame_t* msg,
	uint8_t has_timestamp, uint64_t timestamp_us)
{
	can_iso_tp_link_t* link; // Logical channel handle.
	if (!TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_NOT_INITIALIZED;
	if (!tp_can_frame_valid(msg))
		return TP_STATUS_INVALID_PARAM;
	link = manager_route_frame(manager, msg->id, 1);
	return link ? link_data_indication(link, msg, has_timestamp, timestamp_us) : TP_STATUS_UNRELATED_FRAME;
}

/*
*********************************************************************************************************
*                                        can_iso_tp_manager_L_Data_indication
* Description: Route a received CAN frame to its logical channel using the arrival clock.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              msg : [I] CAN frame associated with the operation.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : The input frame is copied into the event queue.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_L_Data_indication(can_iso_tp_manager_t* manager, const struct tp_can_frame_t* msg)
{
	return manager_data_indication(manager, msg, 0, 0);
}

/*
*********************************************************************************************************
*                                        can_iso_tp_manager_L_Data_indication_at
* Description: Route a received CAN frame with an explicit reception timestamp.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              msg : [I] CAN frame associated with the operation.
*              timestamp_us : [I] Actual DL event time in the manager clock epoch.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : Use the manager clock epoch and nondecreasing RX timestamps per link.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_L_Data_indication_at(can_iso_tp_manager_t* manager,
	const struct tp_can_frame_t* msg, uint64_t timestamp_us)
{
	return manager_data_indication(manager, msg, 1, timestamp_us);
}

/*
*********************************************************************************************************
*                                        channel_owns_tx_id
* Description: Check whether the identifier belongs to a channel's transmit lanes.
* Parameters : link : [I/O] Logical channel handle.
*              id : [I] CAN identifier and frame-format bits.
* Return     : 1 if it belongs; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static int channel_owns_tx_id(can_iso_tp_link_t* link, struct tp_can_id_t id)
{
	return (link->physical && can_id_equal(id, link->config.address.physical_tx_id)) ||
		(channel_has_functional(&link->config) && can_id_equal(id, link->config.address.functional_tx_id));
}

//Validate a confirmation event before admission; matching tokens may remain valid after cancellation.
/*
*********************************************************************************************************
*                                        link_data_confirm
* Description: Validate and enqueue a link-specific DL confirmation event.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              error : [I] Lower-layer completion status or transport result.
*              token : [I] Unique token for the submitted CAN frame.
*              has_timestamp : [I] Nonzero when an explicit event timestamp is supplied.
*              timestamp_us : [I] Actual DL event time in the manager clock epoch.
* Return     : A TP admission status.
* Notes      : None.
*********************************************************************************************************
*/
static tp_status_t link_data_confirm(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg,
	int8_t error, uint64_t token, uint8_t has_timestamp, uint64_t timestamp_us)
{
	struct tp_event_t event = {0}; // Transport event prepared for admission or owner dispatch.
	if (!TP_LINK_IS_INITIALIZED(link))
		return TP_STATUS_NOT_INITIALIZED;
	if (!token || !tp_can_frame_valid(msg))
		return TP_STATUS_INVALID_PARAM;
	if (!channel_owns_tx_id(link, msg->id))
		return TP_STATUS_UNRELATED_FRAME;
	event.type = TP_EVENT_CONFIRM;
	event.link = link;
	event.data.frame.msg = *msg;
	event.data.frame.error = error;
	event.data.frame.token = token;
	event.has_timestamp = has_timestamp;
	event.timestamp_us = timestamp_us;
	return tp_manager_enqueue_event(link->manager, &event);
}

/*
*********************************************************************************************************
*                                        can_iso_tp_L_Data_confirm
* Description: Submit a driver confirmation directly to a registered link.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              error : [I] Lower-layer completion status or transport result.
*              token : [I] Unique token for the submitted CAN frame.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : The frame and token must match the accepted request.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_L_Data_confirm(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, int8_t error, uint64_t token)
{
	return link_data_confirm(link, msg, error, token, 0, 0);
}

/*
*********************************************************************************************************
*                                        can_iso_tp_L_Data_confirm_at
* Description: Submit a link-specific driver confirmation with an explicit completion timestamp.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              error : [I] Lower-layer completion status or transport result.
*              token : [I] Unique token for the submitted CAN frame.
*              timestamp_us : [I] Actual DL event time in the manager clock epoch.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : Use actual completion time in the manager clock epoch.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_L_Data_confirm_at(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg,
	int8_t error, uint64_t token, uint64_t timestamp_us)
{
	return link_data_confirm(link, msg, error, token, 1, timestamp_us);
}

/*
*********************************************************************************************************
*                                        manager_data_confirm
* Description: Resolve the matching channel and enqueue a manager-level DL confirmation.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              msg : [I] CAN frame associated with the operation.
*              error : [I] Lower-layer completion status or transport result.
*              token : [I] Unique token for the submitted CAN frame.
*              has_timestamp : [I] Nonzero when an explicit event timestamp is supplied.
*              timestamp_us : [I] Actual DL event time in the manager clock epoch.
* Return     : A TP admission status.
* Notes      : None.
*********************************************************************************************************
*/
static tp_status_t manager_data_confirm(can_iso_tp_manager_t* manager, const struct tp_can_frame_t* msg,
	int8_t error, uint64_t token, uint8_t has_timestamp, uint64_t timestamp_us)
{
	can_iso_tp_link_t* link; // Logical channel handle.
	if (!TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_NOT_INITIALIZED;
	if (!token || !tp_can_frame_valid(msg))
		return TP_STATUS_INVALID_PARAM;
	link = manager_route_frame(manager, msg->id, 0);
	return link ? link_data_confirm(link, msg, error, token, has_timestamp, timestamp_us) : TP_STATUS_UNRELATED_FRAME;
}

/*
*********************************************************************************************************
*                                        can_iso_tp_manager_L_Data_confirm
* Description: Submit a driver confirmation using the manager arrival clock.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              msg : [I] CAN frame associated with the operation.
*              error : [I] Lower-layer completion status or transport result.
*              token : [I] Unique token for the submitted CAN frame.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : Confirm each accepted DL request exactly once with its original frame and token.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_L_Data_confirm(can_iso_tp_manager_t* manager, const struct tp_can_frame_t* msg,
	int8_t error, uint64_t token)
{
	return manager_data_confirm(manager, msg, error, token, 0, 0);
}

/*
*********************************************************************************************************
*                                        can_iso_tp_manager_L_Data_confirm_at
* Description: Submit a driver confirmation with its actual completion timestamp.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              msg : [I] CAN frame associated with the operation.
*              error : [I] Lower-layer completion status or transport result.
*              token : [I] Unique token for the submitted CAN frame.
*              timestamp_us : [I] Actual DL event time in the manager clock epoch.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : Use the manager clock epoch; late confirms may retire detached tokens.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_L_Data_confirm_at(can_iso_tp_manager_t* manager,
	const struct tp_can_frame_t* msg, int8_t error, uint64_t token, uint64_t timestamp_us)
{
	return manager_data_confirm(manager, msg, error, token, 1, timestamp_us);
}

//Queue an N-SDU by borrowing the caller payload until its final upper-layer confirmation.
/*
*********************************************************************************************************
*                                        can_iso_tp_N_USData_request
* Description: Reserve the selected TX lane and enqueue an N-SDU send request.
* Parameters : link : [I/O] Logical channel handle.
*              addressing_type : [I] Physical or functional addressing lane.
*              payload : [I] Borrowed N-SDU payload; keep unchanged until final confirmation.
*              size : [I] Payload or storage size in bytes.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : Admission is not transmission completion.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_N_USData_request(can_iso_tp_link_t* link, tp_addressing_type_t addressing_type,
	const uint8_t payload[], uint32_t size)
{
	struct tp_event_t event = {0}; // Transport event prepared for admission or owner dispatch.
	if (!TP_LINK_IS_INITIALIZED(link))
		return TP_STATUS_NOT_INITIALIZED;
	if (!payload || !size || addressing_type > TP_FUNCTIONAL ||
		(addressing_type == TP_PHYSICAL && !link->physical))
		return TP_STATUS_INVALID_PARAM;
	if (addressing_type == TP_FUNCTIONAL && (!channel_has_functional(&link->config) ||
		size > tp_tx_single_frame_max_len(link, TP_FUNCTIONAL)))
		return TP_STATUS_INVALID_PARAM;
	event.type = TP_EVENT_REQUEST;
	event.link = link;
	event.data.request.addressing_type = addressing_type;
	event.data.request.payload = payload;
	event.data.request.size = size;
	return tp_manager_enqueue_event(link->manager, &event);
}

/*
*********************************************************************************************************
*                                        can_iso_tp_manager_N_USData_request
* Description: Submit an N-SDU send request by manager and channel identifier.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              channel_id : [I] Logical channel identifier.
*              addressing_type : [I] Physical or functional addressing lane.
*              payload : [I] Borrowed N-SDU payload; keep unchanged until final confirmation.
*              size : [I] Payload or storage size in bytes.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : Keep the borrowed payload unchanged until N_USData_confirm.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_N_USData_request(can_iso_tp_manager_t* manager, uint16_t channel_id,
	tp_addressing_type_t addressing_type, const uint8_t payload[], uint32_t size)
{
	if (!TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_NOT_INITIALIZED;
	if (channel_id >= manager->channel_id_limit || !manager->channels[channel_id])
		return TP_STATUS_CHANNEL_NOT_FOUND;
	return can_iso_tp_N_USData_request(manager->channels[channel_id], addressing_type, payload, size);
}

/*
*********************************************************************************************************
*                                        can_iso_tp_abort_tx
* Description: Enqueue cancellation of the selected transmit lane.
* Parameters : link : [I/O] Logical channel handle.
*              addressing_type : [I] Physical or functional addressing lane.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : Already submitted CAN frames cannot be retracted.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_abort_tx(can_iso_tp_link_t* link, tp_addressing_type_t addressing_type)
{
	struct tp_event_t event = {0}; // Transport event prepared for admission or owner dispatch.
	if (!TP_LINK_IS_INITIALIZED(link))
		return TP_STATUS_NOT_INITIALIZED;
	if (addressing_type > TP_FUNCTIONAL || (addressing_type == TP_PHYSICAL && !link->physical) ||
		(addressing_type == TP_FUNCTIONAL && !channel_has_functional(&link->config)))
		return TP_STATUS_INVALID_PARAM;
	event.type = TP_EVENT_ABORT_TX;
	event.link = link;
	event.data.request.addressing_type = addressing_type;
	return tp_manager_enqueue_event(link->manager, &event);
}

/*
*********************************************************************************************************
*                                        can_iso_tp_abort_rx
* Description: Enqueue cancellation of the physical receive lane.
* Parameters : link : [I/O] Logical channel handle.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : Cancellation is handled by the event owner.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_abort_rx(can_iso_tp_link_t* link)
{
	struct tp_event_t event = {0}; // Transport event prepared for admission or owner dispatch.
	if (!TP_LINK_IS_INITIALIZED(link))
		return TP_STATUS_NOT_INITIALIZED;
	if (!link->physical)
		return TP_STATUS_INVALID_PARAM;
	event.type = TP_EVENT_ABORT_RX;
	event.link = link;
	return tp_manager_enqueue_event(link->manager, &event);
}

/*
*********************************************************************************************************
*                                        can_iso_tp_manager_abort_all
* Description: Enqueue cancellation of active transfers on all registered channels.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : Outstanding driver confirmations remain tracked.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_abort_all(can_iso_tp_manager_t* manager)
{
	struct tp_event_t event = {0}; // Transport event prepared for admission or owner dispatch.
	if (!TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_NOT_INITIALIZED;
	event.type = TP_EVENT_ABORT_ALL;
	return tp_manager_enqueue_event(manager, &event);
}

//Return a wake-up hint, not a guarantee that the OS will service the deadline.
/*
*********************************************************************************************************
*                                        can_iso_tp_manager_get_next_deadline_us
* Description: Read the manager scheduling deadline.
* Parameters : manager : [I] Manager instance for the CAN bus.
*              deadline_us : [O] Destination for the next absolute scheduling deadline, in
*                 microseconds.
* Return     : TP_STATUS_OK on success; otherwise a TP status describing the failure.
* Notes      : Zero means immediate work; UINT64_MAX means no scheduled work.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_get_next_deadline_us(can_iso_tp_manager_t* manager, uint64_t* deadline_us)
{
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	if (!TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_NOT_INITIALIZED;
	if (!deadline_us)
		return TP_STATUS_INVALID_PARAM;
	lock_state = tp_lock_enter(&manager->lock);
	if (manager->event_owner_active)
	{
		tp_lock_exit(&manager->lock, lock_state);
		return TP_STATUS_BUSY;
	}
	*deadline_us = (manager->event_count || manager->poll_catchup_pending ||
		manager->state == TP_MANAGER_STOP_REQUESTED || manager->event_fault != TP_MANAGER_FAULT_NONE) ?
		0 : manager->next_deadline_us;
	tp_lock_exit(&manager->lock, lock_state);
	return TP_STATUS_OK;
}

//When the owner runs, read its last complete published snapshot, not partially updated counters.
/*
*********************************************************************************************************
*                                        can_iso_tp_get_timing_stats
* Description: Copy the published per-link transport timing statistics.
* Parameters : link : [I] Logical channel handle.
*              stats : [O] Destination for the requested coherent timing or diagnostic snapshot.
* Return     : TP_STATUS_OK on success; otherwise a TP status describing the failure.
* Notes      : Returns a coherent snapshot rather than necessarily live counters.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_get_timing_stats(can_iso_tp_link_t* link, struct can_iso_tp_timing_stats_t* stats)
{
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	can_iso_tp_manager_t* manager; // Manager handle for the active CAN bus.
	if (!TP_LINK_IS_INITIALIZED(link))
		return TP_STATUS_NOT_INITIALIZED;
	if (!stats)
		return TP_STATUS_INVALID_PARAM;
	manager = link->manager;
	lock_state = tp_lock_enter(&manager->lock);
	*stats = manager->event_owner_active ? link->timing_snapshot : link->timing_stats;
	if (!manager->event_owner_active)
		stats->snapshot_time_us = manager->last_clock_us;
	tp_lock_exit(&manager->lock, lock_state);
	return TP_STATUS_OK;
}

/*
*********************************************************************************************************
*                                        can_iso_tp_manager_get_diagnostics
* Description: Copy the manager's published diagnostic counters.
* Parameters : manager : [I] Manager instance for the CAN bus.
*              stats : [O] Destination for the requested coherent timing or diagnostic snapshot.
* Return     : TP_STATUS_OK on success; otherwise a TP status describing the failure.
* Notes      : The snapshot may be older than live owner state.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_get_diagnostics(can_iso_tp_manager_t* manager, struct tp_diagnostics_t* stats)
{
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	if (!TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_NOT_INITIALIZED;
	if (!stats)
		return TP_STATUS_INVALID_PARAM;
	lock_state = tp_lock_enter(&manager->lock);
	*stats = manager->event_owner_active ? manager->diagnostics_snapshot : manager->diagnostics;
	if (!manager->event_owner_active)
		stats->snapshot_time_us = manager->last_clock_us;
	tp_lock_exit(&manager->lock, lock_state);
	return TP_STATUS_OK;
}

/*
*********************************************************************************************************
*                                        storage_valid
* Description: Check the size and alignment of caller-provided opaque storage.
* Parameters : storage : [I] Caller-provided storage address.
*              size : [I] Available storage size in bytes.
*              required : [I] Required byte count.
*              alignment : [I] Required alignment in bytes.
* Return     : 1 if valid; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static int storage_valid(const void* storage, size_t size, size_t required, size_t alignment)
{
	return storage && size >= required && (uintptr_t)storage % alignment == 0;
}

/*
*********************************************************************************************************
*                                        can_iso_tp_manager_create_in_storage
* Description: Initialize a manager in caller-provided opaque storage.
* Parameters : storage : [I/O] Caller-provided storage address.
*              storage_size : [I] Available storage size in bytes.
*              init : [I] Initialization settings.
*              manager : [O] Destination for the initialized opaque manager handle.
* Return     : TP_STATUS_OK on success; otherwise a TP status describing the failure.
* Notes      : Storage must remain valid until successful destruction.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_create_in_storage(void* storage, size_t storage_size,
	const struct can_iso_tp_manager_init_t* init, can_iso_tp_manager_t** manager)
{
	tp_status_t status; // API admission or operation status.
	if (!manager || !storage_valid(storage, storage_size, sizeof(can_iso_tp_manager_t), _Alignof(can_iso_tp_manager_t)) ||
		storage_overlaps(storage, sizeof(can_iso_tp_manager_t), manager, sizeof(*manager)))
		return TP_STATUS_INVALID_PARAM;
	status = can_iso_tp_manager_create((can_iso_tp_manager_t*)storage, init);
	if (status == TP_STATUS_OK)
		*manager = (can_iso_tp_manager_t*)storage;
	return status;
}

/*
*********************************************************************************************************
*                                        can_iso_tp_manager_add_channel_in_storage
* Description: Register a logical channel using caller-provided opaque link and physical storage.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              channel_id : [I] Logical channel identifier.
*              link_storage : [I/O] Caller-provided opaque link storage.
*              link_size : [I] Available link storage size in bytes.
*              physical_storage : [I/O] Caller-provided opaque physical context storage.
*              physical_size : [I] Available physical storage size in bytes.
*              init : [I] Initialization settings.
*              link : [O] Destination for the initialized opaque link handle.
* Return     : TP_STATUS_OK on success; otherwise a TP status describing the failure.
* Notes      : Physical storage is required only for physical lanes.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_add_channel_in_storage(can_iso_tp_manager_t* manager, uint16_t channel_id,
	void* link_storage, size_t link_size, void* physical_storage, size_t physical_size,
	const struct can_iso_tp_init_t* init, can_iso_tp_link_t** link)
{
	tp_status_t status; // API admission or operation status.
	if (!link || !storage_valid(link_storage, link_size, sizeof(can_iso_tp_link_t), _Alignof(can_iso_tp_link_t)) ||
		(physical_storage && !storage_valid(physical_storage, physical_size, sizeof(struct can_iso_tp_physical_t),
			_Alignof(struct can_iso_tp_physical_t))) ||
		(!physical_storage && physical_size) ||
		storage_overlaps(link_storage, sizeof(can_iso_tp_link_t), physical_storage, sizeof(struct can_iso_tp_physical_t)) ||
		storage_overlaps(manager, sizeof(can_iso_tp_manager_t), link_storage, sizeof(can_iso_tp_link_t)) ||
		storage_overlaps(manager, sizeof(can_iso_tp_manager_t), physical_storage, sizeof(struct can_iso_tp_physical_t)) ||
		storage_overlaps(link_storage, sizeof(can_iso_tp_link_t), link, sizeof(*link)) ||
		storage_overlaps(physical_storage, sizeof(struct can_iso_tp_physical_t), link, sizeof(*link)) ||
		storage_overlaps(manager, sizeof(can_iso_tp_manager_t), link, sizeof(*link)))
		return TP_STATUS_INVALID_PARAM;
	status = can_iso_tp_manager_add_channel(manager, channel_id, (can_iso_tp_link_t*)link_storage,
		(struct can_iso_tp_physical_t*)physical_storage, init);
	if (status == TP_STATUS_OK)
		*link = (can_iso_tp_link_t*)link_storage;
	return status;
}

//Stop is a lifecycle transition independent of FIFO capacity. Only the owner cancels protocol contexts.
/*
*********************************************************************************************************
*                                        can_iso_tp_manager_request_stop
* Description: Request controlled shutdown and prevent admission of new transfers.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              mode : [I] Selected manager stop mode.
*              timeout_ms : [I] Time budget in milliseconds.
* Return     : TP_STATUS_OK for an accepted stop; otherwise a TP status describing the failure.
* Notes      : Drain mode requires a nonzero timeout; both modes cancel active N-SDUs.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_request_stop(can_iso_tp_manager_t* manager,
	tp_stop_mode_t mode, uint32_t timeout_ms)
{
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	uint8_t run /* Flag indicating whether this caller should execute pending events. */ = 0, wake /* Optional worker wake callback or pending wake decision. */ = 0;
	if (!TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_NOT_INITIALIZED;
	if ((mode != TP_STOP_IMMEDIATE && mode != TP_STOP_DRAIN) || (mode == TP_STOP_DRAIN && !timeout_ms))
		return TP_STATUS_INVALID_PARAM;
	lock_state = tp_lock_enter(&manager->lock);
	if (manager->state == TP_MANAGER_RUNNING)
	{
		manager->stop_mode = mode;
		manager->stop_deadline_us = mode == TP_STOP_DRAIN ?
			add_us(tp_get_time_us_locked(manager), (uint64_t)timeout_ms * TP_US_PER_MS) : 0;
		manager->state = TP_MANAGER_STOP_REQUESTED;
		increment_counter(&manager->diagnostics.stop_requests);
	}
	else if (manager->state != TP_MANAGER_STOPPED && mode == TP_STOP_IMMEDIATE)
		manager->stop_mode = TP_STOP_IMMEDIATE; //Escalate; never extend an existing drain.
	if (manager->state != TP_MANAGER_STOPPED && !manager->event_owner_active)
	{
		if (manager->config.scheduler.dispatch_mode == TP_DISPATCH_INLINE)
		{
			manager->event_owner_active = 1;
			run = 1;
		}
		else
			wake = 1;
	}
	tp_lock_exit(&manager->lock, lock_state);
	if (run)
		tp_manager_process_events(manager);
	else if (wake && manager->config.wake_worker)
		manager->config.wake_worker(manager->config.user_context);
	return TP_STATUS_OK;
}

//Explicit host attestation: DL and callback producers are stopped; abandoned tokens can be retired.
/*
*********************************************************************************************************
*                                        can_iso_tp_manager_dl_quiesced
* Description: Retire remaining tracked submissions after the driver is proven quiescent.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : TP_STATUS_OK on success; otherwise a TP status describing the failure.
* Notes      : Call only after STOPPED and after all DL callbacks have ceased.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_dl_quiesced(can_iso_tp_manager_t* manager)
{
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	if (!TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_NOT_INITIALIZED;
	//Caller guarantees that no driver submission or subsequent callback can occur.
	lock_state = tp_lock_enter(&manager->lock);
	if (manager->state != TP_MANAGER_STOPPED || manager->event_owner_active)
	{
		tp_lock_exit(&manager->lock, lock_state);
		return TP_STATUS_BUSY;
	}
	manager->diagnostics.dl_abandoned_confirmations =
		UINT32_MAX - manager->diagnostics.dl_abandoned_confirmations < manager->pending_dl_count ?
		UINT32_MAX : manager->diagnostics.dl_abandoned_confirmations + manager->pending_dl_count;
	memset(manager->pending_dl, 0, sizeof(manager->pending_dl));
	manager->pending_dl_count = 0;
	manager->diagnostics.dl_pending_confirmations = 0;
	tp_lock_exit(&manager->lock, lock_state);
	return TP_STATUS_OK;
}

/*
*********************************************************************************************************
*                                        can_iso_tp_manager_get_state
* Description: Read the manager lifecycle state under its lock.
* Parameters : manager : [I] Manager instance for the CAN bus.
*              state : [O] Destination for the manager lifecycle state.
* Return     : TP_STATUS_OK on success; otherwise a TP status describing the failure.
* Notes      : None.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_get_state(can_iso_tp_manager_t* manager, tp_manager_state_t* state)
{
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	if (!TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_NOT_INITIALIZED;
	if (!state)
		return TP_STATUS_INVALID_PARAM;
	lock_state = tp_lock_enter(&manager->lock);
	*state = manager->state;
	tp_lock_exit(&manager->lock, lock_state);
	return TP_STATUS_OK;
}

//Destroy only after STOPPED and all DL confirmation obligations are resolved, with no concurrent callers.
/*
*********************************************************************************************************
*                                        can_iso_tp_manager_destroy
* Description: Release the stopped manager and invalidate its registered links.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : TP_STATUS_OK on success; otherwise a TP status describing the failure.
* Notes      : Requires no pending confirmations or concurrent access.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_manager_destroy(can_iso_tp_manager_t* manager)
{
	uint16_t i; // Iteration index for the current loop.
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	if (!TP_MANAGER_IS_INITIALIZED(manager))
		return TP_STATUS_NOT_INITIALIZED;
	//Lifecycle only: no concurrent calls, all DL events drained.
	lock_state = tp_lock_enter(&manager->lock);
	if (manager->event_owner_active || manager->event_count || manager->event_fault != TP_MANAGER_FAULT_NONE ||
		manager->state != TP_MANAGER_STOPPED || manager->pending_dl_count)
	{
		tp_lock_exit(&manager->lock, lock_state);
		return TP_STATUS_BUSY;
	}
	for (i = 0; i < manager->channel_count; i++)
	{
		can_iso_tp_link_t* link = manager->channels[manager->registered_ids[i]]; // Logical channel handle.
		if (link && (link->tx_reservation[0].reserved || link->tx_reservation[1].reserved ||
			(link->physical && link->physical->rx_context.state != TP_RX_IDLE)))
		{
			tp_lock_exit(&manager->lock, lock_state);
			return TP_STATUS_BUSY;
		}
	}
	tp_lock_exit(&manager->lock, lock_state);
	for (i = 0; i < manager->channel_count; i++)
		if (manager->channels[manager->registered_ids[i]])
		{
			if (manager->channels[manager->registered_ids[i]]->physical)
				manager->channels[manager->registered_ids[i]]->physical->owner = 0;
			memset(manager->channels[manager->registered_ids[i]], 0, sizeof(*manager->channels[manager->registered_ids[i]]));
		}
	tp_lock_destroy(&manager->lock);
	memset(manager, 0, sizeof(*manager));
	return TP_STATUS_OK;
}

/*
*********************************************************************************************************
*                                        can_iso_tp_get_user_context
* Description: Obtain the opaque upper-layer context stored in the link.
* Parameters : link : [I] Logical channel handle.
* Return     : The configured context, or NULL for an invalid link.
* Notes      : None.
*********************************************************************************************************
*/
void* TP_CALL can_iso_tp_get_user_context(can_iso_tp_link_t* link)
{
	return TP_LINK_IS_INITIALIZED(link) ? link->config.user_context : 0;
}

/*
*********************************************************************************************************
*                                        can_iso_tp_manager_get_user_context
* Description: Obtain the opaque context supplied at manager initialization.
* Parameters : manager : [I] Manager instance for the CAN bus.
* Return     : The configured context, or NULL for an invalid manager.
* Notes      : None.
*********************************************************************************************************
*/
void* TP_CALL can_iso_tp_manager_get_user_context(can_iso_tp_manager_t* manager)
{
	return TP_MANAGER_IS_INITIALIZED(manager) ? manager->config.user_context : 0;
}
