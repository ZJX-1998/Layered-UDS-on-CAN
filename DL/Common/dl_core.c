/*
*********************************************************************************************************
*                                        Common Data Link
* Description : Manage physical channels, transmit confirmations, reception and worker lifecycle independently of the device type.
* Notes       : Does not link TP or parse ISO-TP PCI. All callbacks execute outside the locks.
*********************************************************************************************************
*/
#include "dl_backend.h"
#include <stdlib.h>
#include <string.h>

// Maximum idle polling interval for the receive worker, in milliseconds.
#define DL_IDLE_POLL_MS 50u
// Maximum allowed data-link confirmation timeout in milliseconds.
#define DL_MAX_CONFIRM_TIMEOUT_MS 60000u
const uint8_t dlc_length[16] = {0,1,2,3,4,5,6,7,8,12,16,20,24,32,48,64}; // Lookup table mapping all supported CAN DLC codes to payload byte counts.

// Accepted CAN frame and token awaiting one confirmation.
struct dl_pending_t {
	struct tp_can_frame_t frame; // Portable CAN frame data and addressing flags.
	// token: Unique TP submission token retained until its confirmation.
	// expires_us: Absolute pending-frame confirmation deadline in microseconds.
	uint64_t token, expires_us;
	// valid: Nonzero when a pending record holds an accepted submission.
	// reported: Nonzero for driver-reported success rather than verified hardware completion.
	uint8_t valid, reported;
};
// Private per-physical-channel state, worker and synchronization resources.
struct DL_Handle_t {
	dl_lock_t lock; // Exclusive synchronization object for shared state.
	dl_event_t event; // Latched wake event used by the native receive worker.
	dl_thread_t thread; // Native receive and confirmation worker handle.
	int thread_started; // Nonzero when a native worker must be joined before cleanup.
	uint64_t channel_id; // Stable backend-defined physical channel identifier.
	void* backend; // Opaque context returned by the selected device backend.
	struct DL_ChannelConfig config; // CAN channel initialization configuration.
	struct DL_Callbacks callbacks; // Upper-layer callback table and associated TP manager.
	struct DL_Statistics stats; // DL statistics snapshot used by the test or status query.
	struct dl_pending_t pending; // Single outstanding transmit submission for the physical channel.
	// stop_deadline_us: Absolute deadline for draining a pending submission during stop.
	// last_clock_us: Most recent valid monotonic clock sample.
	uint64_t stop_deadline_us, last_clock_us;
};
// Binding from an opaque TP link to a registered physical device handle.
// link: Opaque TP logical channel handle used for routing.
// handle: Registered DL channel handle associated with a TP route.
struct dl_route_t { can_iso_tp_link_t* link; DL_Handle_t* handle; };
static dl_lock_t registry_lock = DL_LOCK_STATIC; // Global lock serializing registered handles and sorted link routes.
static DL_Handle_t* channels[DL_MAX_CHANNELS]; // Registered physical DL handle.
static struct dl_route_t routes[DL_MAX_LINKS]; // Sorted TP link-to-physical-channel bindings.
static uint32_t route_count; // Number of active bindings in the sorted route table.
//Compare the integer keys of opaque pointers without dereferencing TP objects.
/*
*********************************************************************************************************
*                                        route_find
* Description : Find the lower bound of a TP link key in the sorted physical-channel routing table.
* Parameters  : link : [I] Opaque TP logical channel pointer.
* Return      : Insertion or matching index in the route table.
* Notes       : Compares opaque pointer values only; caller holds registry_lock.
*********************************************************************************************************
*/
static uint32_t route_find(can_iso_tp_link_t* link)
{
	// lo: Lower bound of the current binary-search range.
	// hi: Upper bound of the current binary-search range.
	uint32_t lo = 0, hi = route_count;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2; // Midpoint of the current binary-search range.
		if ((uintptr_t)routes[mid].link < (uintptr_t)link) lo = mid + 1;
		else hi = mid;
	}
	return lo;
}

#if defined(_MSC_VER) && defined(_M_IX86) && defined(DL_BUILD_DLL)
// Declare or verify public export name [I] and Win32 stack argument size bytes [I].
#define DL_EXPORT(name, bytes) __pragma(comment(linker, "/EXPORT:" #name "=_" #name "@" #bytes))
#include "dl_exports.inc"
#undef DL_EXPORT
#endif

//-----------------------------Internal helpers-----------------------------
/*
*********************************************************************************************************
*                                        count_up
* Description : Increment a diagnostic counter with saturation.
* Parameters  : v : [I/O] Counter to increment with saturation.
* Return      : None.
* Notes       : None.
*********************************************************************************************************
*/
static void count_up(uint64_t* v) { if (*v != UINT64_MAX) ++*v; }
/*
*********************************************************************************************************
*                                        after_ms
* Description : Convert a relative millisecond budget into an absolute microsecond deadline.
* Parameters  : now : [I] Current monotonic time in microseconds.
*               ms : [I] Relative duration in milliseconds.
* Return      : Saturating sum of now and the duration.
* Notes       : None.
*********************************************************************************************************
*/
static uint64_t after_ms(uint64_t now, uint32_t ms)
{
	uint64_t delta = (uint64_t)ms * 1000u; // Requested millisecond duration converted to microseconds.
	return UINT64_MAX - now < delta ? UINT64_MAX : now + delta;
}
/*
*********************************************************************************************************
*                                        frame_valid
* Description : Validate a CAN data frame against the supported identifiers, flags and DLC range.
* Parameters  : f : [I] CAN frame associated with the operation.
* Return      : Nonzero if valid; zero otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static int frame_valid(const struct tp_can_frame_t* f)
{
	return f && f->id.is_extended <= 1 && f->id.is_fd <= 1 &&
		!f->id.is_remote && !f->id.reserved && f->dlc > 0 && f->dlc <= 15 &&
		(f->id.is_fd || f->dlc <= 8) &&
		f->id.id <= (f->id.is_extended ? 0x1fffffffu : 0x7ffu);
}
/*
*********************************************************************************************************
*                                        frame_equal
* Description : Compare the CAN address, frame format, DLC and payload of two valid frames.
* Parameters  : a : [I] First CAN frame for comparison.
*               b : [I] Second CAN frame or mock bus context.
* Return      : Nonzero if equal; zero otherwise.
* Notes       : None.
*********************************************************************************************************
*/
static int frame_equal(const struct tp_can_frame_t* a, const struct tp_can_frame_t* b)
{
	return a->id.id == b->id.id && a->id.is_extended == b->id.is_extended &&
		a->id.is_fd == b->id.is_fd && a->dlc == b->dlc &&
		!memcmp(a->data, b->data, dlc_length[a->dlc]);
}
/*
*********************************************************************************************************
*                                        channel_index
* Description : Look up a registered DL handle without dereferencing an unknown pointer.
* Parameters  : h : [I] Registered physical DL handle.
* Return      : Registry index, or -1 if absent.
* Notes       : None.
*********************************************************************************************************
*/
static int channel_index(DL_Handle_t* h)
{
	uint32_t i; // Current loop or array index.
	if (!h) return -1;
	for (i = 0; i < DL_MAX_CHANNELS; ++i) if (channels[i] == h) return (int)i;
	return -1;
}
//Lock order: registry_lock -> channel lock; release registry_lock after acquiring the channel lock.
/*
*********************************************************************************************************
*                                        lock_handle
* Description : Validate a registered handle and acquire its channel lock.
* Parameters  : h : [I/O] Candidate registered DL handle; its channel lock is acquired on success.
* Return      : 1 with the channel lock held; 0 if invalid.
* Notes       : Acquire registry_lock before the channel lock; release the registry lock before
*               returning.
*********************************************************************************************************
*/
static int lock_handle(DL_Handle_t* h)
{
	dl_lock(&registry_lock);
	if (channel_index(h) < 0) { dl_unlock(&registry_lock); return 0; }
	dl_lock(&h->lock); dl_unlock(&registry_lock);
	return 1;
}
/*
*********************************************************************************************************
*                                        driver_error
* Description : Record a native driver error in the channel statistics.
* Parameters  : h : [I/O] Registered physical DL handle.
*               status : [I] Native driver status or error code.
* Return      : None.
* Notes       : Caller holds the channel lock.
*********************************************************************************************************
*/
static void driver_error(DL_Handle_t* h, uint32_t status)
{
	h->stats.last_driver_status = status;
	count_up(&h->stats.driver_errors);
}
/*
*********************************************************************************************************
*                                        mark_fault
* Description : Move a running channel into the fault state or expedite an ongoing stop, then wake the
*               worker.
* Parameters  : h : [I/O] Registered physical DL handle.
* Return      : None.
* Notes       : Caller holds the channel lock.
*********************************************************************************************************
*/
static void mark_fault(DL_Handle_t* h)
{
	if (h->stats.state == DL_CHANNEL_RUNNING)
		h->stats.state = DL_CHANNEL_FAULT;
	//Preserve STOPPING, but immediately finish unconfirmed requests.
	else if (h->stats.state == DL_CHANNEL_STOPPING)
		h->stop_deadline_us = 0;
	dl_event_signal(h->event);
}
//Check the clock under the same channel lock; a clock fault prevents further submission or waiting.
/*
*********************************************************************************************************
*                                        sample_clock
* Description : Read and validate the monotonic clock against the last channel sample.
* Parameters  : h : [I/O] Registered physical DL handle.
*               now : [O] Destination for validated microsecond clock sample.
* Return      : 1 if valid; 0 on a clock fault.
* Notes       : Caller holds the channel lock.
*********************************************************************************************************
*/
static int sample_clock(DL_Handle_t* h, uint64_t* now)
{
	*now = dl_clock_us();
	if (!*now || *now < h->last_clock_us) {
		count_up(&h->stats.clock_faults); mark_fault(h); return 0;
	}
	h->last_clock_us = *now;
	return 1;
}
//Detach pending records under the lock; invoke callbacks outside it. An error confirmation does not prove that the frame never reached the bus.
/*
*********************************************************************************************************
*                                        take_pending
* Description : Detach the pending submission, clear its slot and update confirmation statistics.
* Parameters  : h : [I/O] Registered physical DL handle.
*               error : [I] Completion status: zero for success, nonzero for failure.
* Return      : Copy of the detached pending record.
* Notes       : Caller holds the channel lock; report the confirmation outside it.
*********************************************************************************************************
*/
static struct dl_pending_t take_pending(DL_Handle_t* h, int8_t error)
{
	struct dl_pending_t p = h->pending; // Copy of the pending submission to detach.
	memset(&h->pending, 0, sizeof(h->pending));
	h->stats.pending = 0;
	if (p.valid) {
		if (error) count_up(&h->stats.tx_unconfirmed);
		else if (p.reported) count_up(&h->stats.tx_driver_reported);
		else count_up(&h->stats.tx_confirmed);
	}
	return p;
}
/*
*********************************************************************************************************
*                                        report_confirm
* Description : Deliver one detached submission confirmation to the registered TP callback.
* Parameters  : h : [I/O] Registered physical DL handle.
*               p : [I] Detached transmit submission record.
*               error : [I] Completion status: zero for success, nonzero for failure.
* Return      : None.
* Notes       : Runs the callback outside the channel lock; callback failure faults the channel.
*********************************************************************************************************
*/
static void report_confirm(DL_Handle_t* h, const struct dl_pending_t* p, int8_t error)
{
	tp_status_t rc; // TP API or callback admission status.
	if (!p->valid) return;
	rc = h->callbacks.L_Data_confirm(h->callbacks.manager, &p->frame, error, p->token);
	if (rc != TP_STATUS_OK) {
		dl_lock(&h->lock);
		h->stats.last_callback_status = (uint32_t)rc;
		count_up(&h->stats.callback_errors); mark_fault(h);
		dl_unlock(&h->lock);
	}
}
/*
*********************************************************************************************************
*                                        report_rx
* Description : Deliver a received CAN frame to the TP manager and record the admission result.
* Parameters  : h : [I/O] Registered physical DL handle.
*               f : [I] CAN frame associated with the operation.
* Return      : None.
* Notes       : Runs the callback outside the channel lock.
*********************************************************************************************************
*/
static void report_rx(DL_Handle_t* h, const struct tp_can_frame_t* f)
{
	tp_status_t rc = h->callbacks.L_Data_indication(h->callbacks.manager, f); // TP API or callback admission status.
	dl_lock(&h->lock);
	if (rc == TP_STATUS_UNRELATED_FRAME) count_up(&h->stats.rx_unrelated);
	else if (rc != TP_STATUS_OK && rc != TP_STATUS_STOPPED) {
		h->stats.last_callback_status = (uint32_t)rc;
		count_up(&h->stats.callback_errors); mark_fault(h);
	}
	dl_unlock(&h->lock);
}
/*
*********************************************************************************************************
*                                        CAN receive and transmit-confirmation thread
* Description : Drain frames after a wake event; handle TX completion separately without duplicate upper-layer indications.
*         Check stop and deadlines between frames so the worker can exit even on a continuously busy bus.
*********************************************************************************************************
*/
/*
*********************************************************************************************************
*                                        rx_worker
* Description : Drain CAN receive and transmit-completion events, check deadlines and manage worker
*               shutdown.
* Parameters  : context : [I/O] DL handle whose receive and confirmation worker is running.
* Return      : Platform-specific thread termination value.
* Notes       : No callback is invoked with the channel lock held.
*********************************************************************************************************
*/
static DL_THREAD_RETURN rx_worker(void* context)
{
	DL_Handle_t* h = context; // Registered physical DL handle.
	for (;;) {
		struct dl_pending_t done = {0}; // Detached submission record to confirm outside the channel lock.
		struct dl_rx_event_t event = {0}; // Translated driver event processed by the worker.
		// now: Current monotonic clock sample in microseconds.
		// next: Next worker polling or confirmation deadline in microseconds.
		uint64_t now, next;
		uint32_t wait_ms; // Rounded worker wait duration in milliseconds.
		int8_t error = 0; // Native error indicator, completion error or timing deviation.
		// deliver_rx: Flag indicating that the current receive frame should be delivered.
		// leave: Flag indicating that the worker should exit.
		int deliver_rx = 0, leave = 0;
		dl_lock(&h->lock);
		if (h->pending.valid && h->pending.reported) {
			//Count driver-reported success separately from verified hardware confirmation; it requires explicit opt-in.
			done = take_pending(h, 0);
			dl_unlock(&h->lock); report_confirm(h, &done, 0); continue;
		}
		if (!sample_clock(h, &now)) { done = take_pending(h, -1); error = -1; leave = 1; }
		else if (h->stats.state == DL_CHANNEL_FAULT ||
			(h->stats.state == DL_CHANNEL_STOPPING && (!h->pending.valid || now >= h->stop_deadline_us))) {
			done = take_pending(h, -1); error = -1; leave = 1;
		} else if (h->pending.valid && now >= h->pending.expires_us) {
			done = take_pending(h, -1); error = -1; mark_fault(h); leave = 1;
		}
		if (leave) {
			dl_unlock(&h->lock); report_confirm(h, &done, error); break;
		}
		dl_backend.read(h->backend, &event);
		switch (event.kind) {
		case DL_RX_TX_DONE:
			if (h->pending.valid && frame_valid(&event.frame) &&
				frame_equal(&h->pending.frame, &event.frame)) done = take_pending(h, 0);
			else { count_up(&h->stats.tx_unmatched); mark_fault(h); }
			break;
		case DL_RX_FRAME:
			if (event.frame.id.is_remote || event.frame.dlc == 0) count_up(&h->stats.rx_ignored);
			else if (!frame_valid(&event.frame) ||
				(h->config.can_mode == DL_CLASSIC_CAN && event.frame.id.is_fd))
				count_up(&h->stats.rx_invalid);
			else if (h->stats.state == DL_CHANNEL_RUNNING) {
				count_up(&h->stats.rx_frames); deliver_rx = 1;
			}
			break;
		case DL_RX_IGNORED: count_up(&h->stats.rx_ignored); break;
		case DL_RX_WARNING: driver_error(h, event.status); break;
		case DL_RX_OVERRUN:
			count_up(&h->stats.rx_overruns);
			driver_error(h, event.status); mark_fault(h); break;
		case DL_RX_FATAL: driver_error(h, event.status); mark_fault(h); break;
		default: break;
		}
		if (event.kind != DL_RX_EMPTY && event.kind != DL_RX_WARNING) {
			dl_unlock(&h->lock); report_confirm(h, &done, 0);
			if (deliver_rx) report_rx(h, &event.frame);
			continue;
		}
		next = after_ms(now, DL_IDLE_POLL_MS);
		if (h->pending.valid && h->pending.expires_us < next) next = h->pending.expires_us;
		if (h->stats.state == DL_CHANNEL_STOPPING && h->stop_deadline_us < next) next = h->stop_deadline_us;
		if (!sample_clock(h, &now)) { dl_unlock(&h->lock); continue; }
		wait_ms = next > now ? (uint32_t)((next - now + 999u) / 1000u) : 0;
		dl_unlock(&h->lock);
		if (wait_ms && dl_backend.wait(h->backend, h->event, wait_ms)) {
			dl_lock(&h->lock); mark_fault(h); dl_unlock(&h->lock);
		}
	}
	return DL_THREAD_DONE;
}

//-----------------------------Public device management interface-----------------------------
/*
*********************************************************************************************************
*                                        DL_GetAbiInfo
* Description : Report binary interface versions, structure sizes and compiled capacities.
* Parameters  : info : [O] Destination for ABI or device information.
*               size : [I] Available output or parameter buffer size in bytes.
* Return      : DL_OK on success; DL_INVALID_PARAM for an invalid output buffer.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_GetAbiInfo(struct DL_AbiInfo* info, size_t size)
{
	if (!info || size < sizeof(*info)) return DL_INVALID_PARAM;
	*info = (struct DL_AbiInfo){DL_ABI_VERSION, sizeof(void*), TP_ABI_VERSION, sizeof(struct tp_can_frame_t),
		sizeof(struct DL_ChannelInfo), sizeof(struct DL_ChannelConfig), sizeof(struct DL_Callbacks),
		sizeof(struct DL_Statistics), DL_MAX_CHANNELS, DL_MAX_LINKS,
		sizeof(struct DL_Capabilities), sizeof(struct DL_DeviceSelector), sizeof(struct DL_ChannelStatus)};
	return DL_OK;
}
/*
*********************************************************************************************************
*                                        DL_InitDefaults
* Description : Initialize the default Classic CAN channel configuration.
* Parameters  : config : [O] Destination for the default channel configuration.
* Return      : DL_OK on success; DL_INVALID_PARAM for a null destination.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_InitDefaults(struct DL_ChannelConfig* config)
{
	if (!config) return DL_INVALID_PARAM;
	memset(config, 0, sizeof(*config));
	config->can_mode = DL_CLASSIC_CAN;
	config->arbitration_bitrate = 500000; config->data_bitrate = 2000000;
	config->arbitration_sample_point_permille = 875; config->data_sample_point_permille = 800;
	config->tx_confirm_timeout_ms = 1000;
	return DL_OK;
}
/*
*********************************************************************************************************
*                                        DL_GetCapabilities
* Description : Copy the selected backend's capability flags and name.
* Parameters  : caps : [O] Destination for backend capabilities.
* Return      : DL_OK on success; DL_INVALID_PARAM for a null destination.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_GetCapabilities(struct DL_Capabilities* caps)
{
	if (!caps) return DL_INVALID_PARAM;
	*caps = dl_backend.caps; return DL_OK;
}
/*
*********************************************************************************************************
*                                        DL_EnumerateChannels
* Description : Enumerate available physical channels using the selected device backend.
* Parameters  : selector : [I] Optional manual vendor device selection.
*               out : [O] Channel records, or NULL to query the count without copying.
*               capacity : [I] Number of channel records that the output array can hold.
*               count : [O] Required or returned channel count.
*               driver_status : [O] Native driver status code.
* Return      : DL_OK on success, DL_BUFFER_TOO_SMALL if required capacity exceeds the buffer, or
*               another DL error.
* Notes       : Pass NULL and zero capacity to query the required count; native status is returned
*               separately.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_EnumerateChannels(const struct DL_DeviceSelector* selector,
	struct DL_ChannelInfo* out, uint32_t capacity, uint32_t* count, uint32_t* driver_status)
{
	dl_status_t result; // DL operation status.
	if (!count || !driver_status || (!out && capacity)) return DL_INVALID_PARAM;
	*count = 0; *driver_status = 0;
	dl_lock(&registry_lock);
	result = dl_backend.enumerate(selector, out, capacity, count, driver_status);
	dl_unlock(&registry_lock); return result;
}
/*
*********************************************************************************************************
*                                        DL_OpenChannel
* Description : Validate the physical channel identifier, allocate a handle and open the backend
*               context.
* Parameters  : id : [I] Backend-defined physical channel identifier.
*               handle : [O] Destination for the created DL handle, or NULL on complete failure.
*               driver_status : [O] Native driver status code.
* Return      : DL_OK on success; otherwise a DL error describing the failure.
* Notes       : A failed open can return a handle if the backend retains resources requiring cleanup.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_OpenChannel(uint64_t id, DL_Handle_t** handle, uint32_t* driver_status)
{
	DL_Handle_t* h; // Registered physical DL handle.
	// i: Current loop or array index.
	// slot: Selected registry or insertion index.
	uint32_t i, slot = DL_MAX_CHANNELS;
	dl_status_t result; // DL operation status.
	if (!handle || !driver_status) return DL_INVALID_PARAM;
	*handle = NULL; *driver_status = 0;
	if (!id || !dl_clock_us()) return DL_INVALID_PARAM;
	dl_lock(&registry_lock);
	for (i = 0; i < DL_MAX_CHANNELS; ++i) {
		if (channels[i] && channels[i]->channel_id == id) { result = DL_BUSY; goto end; }
		if (!channels[i] && slot == DL_MAX_CHANNELS) slot = i;
	}
	if (slot == DL_MAX_CHANNELS) { result = DL_RESOURCE_ERROR; goto end; }
	h = calloc(1, sizeof(*h));
	if (!h) { result = DL_RESOURCE_ERROR; goto end; }
	if (dl_lock_init(&h->lock)) { result = DL_RESOURCE_ERROR; goto free_handle; }
	if (dl_event_create(&h->event)) { result = DL_RESOURCE_ERROR; goto free_lock; }
	result = dl_backend.open(id, &h->backend, driver_status);
	if (result != DL_OK && !h->backend) goto free_event;
	h->channel_id = id; h->last_clock_us = dl_clock_us();
	h->stats.state = result == DL_OK ? DL_CHANNEL_OPEN : DL_CHANNEL_STOPPED;
	channels[slot] = h; *handle = h; goto end;
free_event:
	dl_event_destroy(h->event);
free_lock:
	dl_lock_destroy(&h->lock);
free_handle:
	free(h);
end:
	dl_unlock(&registry_lock); return result;
}
/*
*********************************************************************************************************
*                                        DL_InitChannel
* Description : Validate and apply CAN format, bit timing, confirmation mode and notification
*               configuration.
* Parameters  : h : [I/O] Registered physical DL handle.
*               c : [I] Channel configuration or native channel state.
*               status : [O] Native driver status or error code.
* Return      : DL_OK on success; otherwise a DL error describing the failure.
* Notes       : Only an open channel may be initialized.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_InitChannel(DL_Handle_t* h, const struct DL_ChannelConfig* c, uint32_t* status)
{
	dl_status_t result; // DL operation status.
	uint32_t required; // Required backend capability bitmask.
	if (!status) return DL_INVALID_PARAM;
	*status = 0;
	if (!c || c->brs > 1 || c->listen_only > 1 || c->reserved ||
		c->tx_confirm_mode > DL_TX_CONFIRM_DRIVER_REPORTED ||
		c->tx_confirm_timeout_ms > DL_MAX_CONFIRM_TIMEOUT_MS ||
		!c->arbitration_bitrate || c->arbitration_bitrate > 1000000 ||
		c->arbitration_sample_point_permille < 500 || c->arbitration_sample_point_permille >= 1000)
		return DL_INVALID_PARAM;
	if (c->can_mode == DL_CLASSIC_CAN) {
		if (c->brs) return DL_INVALID_PARAM;
		required = DL_CAP_CLASSIC_CAN;
	} else if (c->can_mode == DL_ISO_CAN_FD || c->can_mode == DL_NON_ISO_CAN_FD) {
		if (c->data_bitrate < c->arbitration_bitrate ||
			c->data_sample_point_permille < 500 || c->data_sample_point_permille >= 1000)
			return DL_INVALID_PARAM;
		required = c->can_mode == DL_ISO_CAN_FD ? DL_CAP_ISO_CAN_FD : DL_CAP_NON_ISO_CAN_FD;
	} else return DL_INVALID_PARAM;
	if (c->listen_only) required |= DL_CAP_LISTEN_ONLY;
	else required |= c->tx_confirm_mode == DL_TX_CONFIRM_VERIFIED ? DL_CAP_TX_CONFIRM : DL_CAP_DRIVER_REPORTED_TX;
	if ((dl_backend.caps.flags & required) != required) return DL_NOT_SUPPORTED;
	if (!lock_handle(h)) return DL_INVALID_PARAM;
	if (h->stats.state != DL_CHANNEL_OPEN) { dl_unlock(&h->lock); return DL_BUSY; }
	h->config = *c;
	if (!h->config.tx_confirm_timeout_ms) h->config.tx_confirm_timeout_ms = 1000;
	result = dl_backend.init(h->backend, &h->config, h->event, status);
	h->stats.state = result == DL_OK ? DL_CHANNEL_INITIALIZED : DL_CHANNEL_STOPPED;
	if (result != DL_OK) h->stats.last_driver_status = *status;
	dl_unlock(&h->lock); return result;
}
/*
*********************************************************************************************************
*                                        DL_SetCallbacks
* Description : Register the TP manager and its data indication and confirmation callbacks.
* Parameters  : h : [I/O] Registered physical DL handle.
*               callbacks : [I] TP manager and upper-layer callback registration.
* Return      : DL_OK on success; DL_INVALID_PARAM or DL_BUSY otherwise.
* Notes       : Register callbacks before starting the channel.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_SetCallbacks(DL_Handle_t* h, const struct DL_Callbacks* callbacks)
{
	if (!callbacks || !callbacks->manager || !callbacks->L_Data_confirm || !callbacks->L_Data_indication)
		return DL_INVALID_PARAM;
	if (!lock_handle(h)) return DL_INVALID_PARAM;
	if (h->stats.state != DL_CHANNEL_OPEN && h->stats.state != DL_CHANNEL_INITIALIZED) { dl_unlock(&h->lock); return DL_BUSY; }
	h->callbacks = *callbacks;
	dl_unlock(&h->lock); return DL_OK;
}
/*
*********************************************************************************************************
*                                        DL_BindLink
* Description : Associate an opaque TP logical link with the selected physical DL handle.
* Parameters  : h : [I/O] Registered physical DL handle.
*               link : [I] Opaque TP logical channel pointer.
* Return      : DL_OK on success; otherwise a DL error describing the failure.
* Notes       : One link may bind to only one physical handle; a handle may serve multiple links.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_BindLink(DL_Handle_t* h, can_iso_tp_link_t* link)
{
	uint32_t slot; // Selected registry or insertion index.
	dl_status_t result = DL_INVALID_PARAM; // DL operation status.
	if (!link) return result;
	dl_lock(&registry_lock);
	if (channel_index(h) < 0) goto end;
	dl_lock(&h->lock);
	if (h->stats.state != DL_CHANNEL_OPEN && h->stats.state != DL_CHANNEL_INITIALIZED) { result = DL_BUSY; goto unlock; }
	slot = route_find(link);
	if (slot < route_count && routes[slot].link == link) {
		result = routes[slot].handle == h ? DL_OK : DL_BUSY; goto unlock;
	}
	if (route_count == DL_MAX_LINKS) { result = DL_RESOURCE_ERROR; goto unlock; }
	memmove(&routes[slot + 1], &routes[slot], (route_count - slot) * sizeof(routes[0]));
	routes[slot] = (struct dl_route_t){link,h}; route_count++; result = DL_OK;
unlock:
	dl_unlock(&h->lock);
end:
	dl_unlock(&registry_lock); return result;
}
/*
*********************************************************************************************************
*                                        DL_StartChannel
* Description : Start the backend and launch the receive/confirmation worker.
* Parameters  : h : [I/O] Registered physical DL handle.
* Return      : DL_OK on success; otherwise a DL error describing the failure.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_StartChannel(DL_Handle_t* h)
{
	uint32_t status = 0; // Native driver status, queried channel status or current error code.
	dl_status_t result; // DL operation status.
	if (!lock_handle(h)) return DL_INVALID_PARAM;
	if (h->stats.state != DL_CHANNEL_INITIALIZED || !h->callbacks.manager) {
		dl_unlock(&h->lock); return DL_NOT_READY;
	}
	result = dl_backend.start(h->backend, &status);
	if (result != DL_OK) {
		h->stats.state = DL_CHANNEL_STOPPED;
		driver_error(h, status); dl_unlock(&h->lock); return result;
	}
	h->stats.state = DL_CHANNEL_RUNNING;
	if (dl_thread_start(&h->thread, rx_worker, h)) {
		h->stats.state = DL_CHANNEL_STOPPED;
		if (dl_backend.stop(h->backend, &status) != DL_OK) driver_error(h, status);
		dl_unlock(&h->lock); return DL_RESOURCE_ERROR;
	}
	h->thread_started = 1; dl_event_signal(h->event);
	dl_unlock(&h->lock); return DL_OK;
}
/*
*********************************************************************************************************
*                                        DL_StopChannel
* Description : Request worker termination, optionally drain a pending submission, and stop the backend.
* Parameters  : h : [I/O] Registered physical DL handle.
*               drain_ms : [I] Maximum drain interval in milliseconds.
* Return      : DL_OK on success; otherwise a DL error describing the failure.
* Notes       : Do not call from the receive/confirmation worker itself.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_StopChannel(DL_Handle_t* h, uint32_t drain_ms)
{
	dl_thread_t thread; // Native receive and confirmation worker handle.
	uint32_t status = 0; // Native driver status, queried channel status or current error code.
	dl_status_t result; // DL operation status.
	if (!lock_handle(h)) return DL_INVALID_PARAM;
	if (h->thread_started && dl_thread_is_self(h->thread)) { dl_unlock(&h->lock); return DL_BUSY; }
	if (h->stats.state == DL_CHANNEL_STOPPING) { dl_unlock(&h->lock); return DL_BUSY; }
	if (h->thread_started) {
		if (h->stats.state != DL_CHANNEL_FAULT) {
			h->stats.state = DL_CHANNEL_STOPPING; h->stop_deadline_us = after_ms(dl_clock_us(), drain_ms);
		}
		thread = h->thread; dl_event_signal(h->event); dl_unlock(&h->lock);
		if (dl_thread_join(thread)) return DL_RESOURCE_ERROR;
		dl_lock(&h->lock); h->thread_started = 0;
	}
	result = dl_backend.stop(h->backend, &status);
	if (result != DL_OK) driver_error(h, status);
	h->stats.state = DL_CHANNEL_STOPPED;
	dl_unlock(&h->lock); return result;
}
/*
*********************************************************************************************************
*                                        DL_CloseChannel
* Description : Close the native channel, remove associated routes and free the handle and
*               synchronization objects.
* Parameters  : h : [I/O] Registered physical DL handle.
* Return      : DL_OK on success; otherwise a DL error describing the failure.
* Notes       : Stop the worker first. A failed close retains the handle for retry.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_CloseChannel(DL_Handle_t* h)
{
	// i: Current loop or array index.
	// keep: Number of retained routes during compaction.
	uint32_t i, keep = 0;
	int slot; // Selected registry or insertion index.
	uint32_t status = 0; // Native driver status, queried channel status or current error code.
	dl_status_t result; // DL operation status.
	dl_lock(&registry_lock);
	if ((slot = channel_index(h)) < 0) { dl_unlock(&registry_lock); return DL_INVALID_PARAM; }
	dl_lock(&h->lock);
	if (h->thread_started || (h->stats.state != DL_CHANNEL_OPEN && h->stats.state != DL_CHANNEL_INITIALIZED && h->stats.state != DL_CHANNEL_STOPPED)) {
		dl_unlock(&h->lock); dl_unlock(&registry_lock); return DL_BUSY;
	}
	//Uninitialize only this channel; the driver ceases accessing the event after successful cleanup.
	result = dl_backend.close(h->backend, &status);
	if (result != DL_OK) {
		driver_error(h, status); dl_unlock(&h->lock); dl_unlock(&registry_lock); return result;
	}
	for (i = 0; i < route_count; ++i)
		if (routes[i].handle != h) routes[keep++] = routes[i];
	route_count = keep;
	channels[slot] = NULL;
	dl_unlock(&h->lock);
	dl_event_destroy(h->event); dl_lock_destroy(&h->lock); free(h);
	dl_unlock(&registry_lock);
	return DL_OK;
}
/*
*********************************************************************************************************
*                                        DL_Shutdown
* Description : Unload the selected backend after all registered channels have been closed.
* Parameters  : None.
* Return      : DL_OK on success; DL_BUSY if channels remain open, or a backend-specific error.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_Shutdown(void)
{
	uint32_t i; // Current loop or array index.
	dl_lock(&registry_lock);
	for (i = 0; i < DL_MAX_CHANNELS; ++i)
		if (channels[i]) { dl_unlock(&registry_lock); return DL_BUSY; }
	{ dl_status_t result /* DL operation status. */ = dl_backend.shutdown(); dl_unlock(&registry_lock); return result; }
}

//-----------------------------TP transmission request and shared clock-----------------------------
/*
*********************************************************************************************************
*                                        DL_L_Data_request
* Description : Route a TP send request to its physical channel, enforce the submission deadline and
*               register an accepted frame.
* Parameters  : link : [I] Opaque TP logical channel pointer.
*               frame : [I] CAN frame associated with the operation.
*               token : [I] Unique TP token identifying the submitted frame.
*               deadline_us : [I] Absolute submission deadline in microseconds.
* Return      : TP_DL_OK, TP_DL_BUSY, TP_DL_EXPIRED or TP_DL_ERROR.
* Notes       : Only TP_DL_OK creates a confirmation obligation. Deadline is a submission deadline, not
*               a confirmation timeout.
*********************************************************************************************************
*/
tp_dl_result_t DL_CALL DL_L_Data_request(can_iso_tp_link_t* link, const struct tp_can_frame_t* frame,
	uint64_t token, uint64_t deadline_us)
{
	DL_Handle_t* h = NULL; // Physical DL handle resolved from the opaque TP link route.
	uint32_t i; // Current loop or array index.
	uint32_t status = 0; // Native driver status, queried channel status or current error code.
	dl_tx_result_t tx; // Transmit submission result or transmit event indicator.
	tp_dl_result_t result = TP_DL_ERROR; // Operation result or test process exit status.
	uint64_t now; // Current monotonic clock sample in microseconds.
	if (!link || !token || !frame_valid(frame)) return TP_DL_ERROR;
	dl_lock(&registry_lock);
	i = route_find(link);
	if (i < route_count && routes[i].link == link) h = routes[i].handle;
	if (!h) { dl_unlock(&registry_lock); return TP_DL_ERROR; }
	dl_lock(&h->lock); dl_unlock(&registry_lock);
	if (h->stats.state != DL_CHANNEL_RUNNING || h->config.listen_only ||
		(frame->id.is_fd && h->config.can_mode == DL_CLASSIC_CAN)) goto rejected;
	if (!sample_clock(h, &now)) goto rejected;
	if (now > deadline_us) { count_up(&h->stats.tx_expired); result = TP_DL_EXPIRED; goto end; }
	if (h->pending.valid) { count_up(&h->stats.tx_busy); result = TP_DL_BUSY; goto end; }
	//The channel lock prevents synchronous transmit completion from being processed before the pending record is registered.
	//Sample the clock again before submission; deadline_us is not the confirmation timeout.
	if (!sample_clock(h, &now)) goto rejected;
	if (now > deadline_us) { count_up(&h->stats.tx_expired); result = TP_DL_EXPIRED; goto end; }
	tx = dl_backend.write(h->backend, frame, deadline_us, &status);
	if (tx == DL_TX_EXPIRED) { count_up(&h->stats.tx_expired); result = TP_DL_EXPIRED; goto end; }
	if (tx == DL_TX_PENDING || tx == DL_TX_REPORTED) {
		h->pending.frame = *frame; h->pending.token = token;
		h->pending.expires_us = after_ms(h->last_clock_us, h->config.tx_confirm_timeout_ms);
		h->pending.valid = 1; h->pending.reported = tx == DL_TX_REPORTED;
		h->stats.pending = 1;
		count_up(&h->stats.tx_accepted); dl_event_signal(h->event);
		result = TP_DL_OK; goto end;
	}
	h->stats.last_driver_status = status;
	if (tx == DL_TX_BUSY) { count_up(&h->stats.tx_busy); result = TP_DL_BUSY; goto end; }
	driver_error(h, status); mark_fault(h);
rejected:
	count_up(&h->stats.tx_rejected);
end:
	dl_unlock(&h->lock); return result;
}
/*
*********************************************************************************************************
*                                        DL_GetTimeUs
* Description : Expose the shared monotonic microsecond clock for upper-layer timing.
* Parameters  : context : [I] Unused context; retained for TP clock callback compatibility.
* Return      : Current microsecond timestamp, or zero on clock failure.
* Notes       : None.
*********************************************************************************************************
*/
uint64_t DL_CALL DL_GetTimeUs(void* context) { (void)context; return dl_clock_us(); }

//-----------------------------Status and diagnostics-----------------------------
/*
*********************************************************************************************************
*                                        DL_GetStatistics
* Description : Copy a coherent channel statistics snapshot under the channel lock.
* Parameters  : h : [I] Registered physical DL handle.
*               stats : [O] Destination for channel statistics.
* Return      : DL_OK on success; DL_INVALID_PARAM for an invalid handle or destination.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_GetStatistics(DL_Handle_t* h, struct DL_Statistics* stats)
{
	if (!stats || !lock_handle(h)) return DL_INVALID_PARAM;
	*stats = h->stats;
	dl_unlock(&h->lock); return DL_OK;
}
/*
*********************************************************************************************************
*                                        DL_GetChannelStatus
* Description : Query software lifecycle state and available native bus status.
* Parameters  : h : [I] Registered physical DL handle.
*               status : [O] Channel status record to populate.
* Return      : DL_OK on success, including unavailable native status; otherwise a DL error.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_GetChannelStatus(DL_Handle_t* h, struct DL_ChannelStatus* status)
{
	dl_status_t result; // DL operation status.
	if (!status || !lock_handle(h)) return DL_INVALID_PARAM;
	memset(status, 0, sizeof(*status));
	status->state = h->stats.state; status->pending = h->stats.pending;
	result = dl_backend.status(h->backend, status);
	//Software state remains queryable before initialization or when native chip state is unavailable.
	if (result == DL_NOT_READY) result = DL_OK;
	dl_unlock(&h->lock); return result;
}
/*
*********************************************************************************************************
*                                        DL_GetErrorText
* Description : Convert a native backend status to a printable error string.
* Parameters  : driver_status : [I] Native driver status code.
*               text : [O] Destination text buffer.
*               capacity : [I] Text buffer capacity in bytes.
* Return      : DL_OK on success; otherwise a DL error describing the failure.
* Notes       : None.
*********************************************************************************************************
*/
dl_status_t DL_CALL DL_GetErrorText(uint32_t driver_status, char* text, size_t capacity)
{
	dl_status_t result; // DL operation status.
	if (!text || !capacity) return DL_INVALID_PARAM;
	text[0] = 0;
	dl_lock(&registry_lock);
	result = dl_backend.error_text(driver_status, text, capacity);
	dl_unlock(&registry_lock); return result;
}
