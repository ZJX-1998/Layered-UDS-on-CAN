/*
*********************************************************************************************************
*                                        Event owner, channel routing and scheduler
* Description : Serializes protocol events, deadlines, cancellation and fair multi-channel DL scheduling.
*               The manager lock protects admission; callbacks execute outside the lock.
*********************************************************************************************************
*/
#include "can_iso_tp_internal.h"
#include <string.h>

//--------------Channel event routing and transmission scheduling----------------
//Evaluate each independent lane against the supplied event timestamp.
/*
*********************************************************************************************************
*                                        channel_process_timers
* Description: Process the timers of all enabled lanes on a channel.
* Parameters : link : [I/O] Logical channel handle.
*              now_us : [I] Current monotonic time in microseconds.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void channel_process_timers(can_iso_tp_link_t* link, uint64_t now_us)
{
	if (channel_has_physical(&link->config))
	{
		if (link->physical->tx_context.state != TP_TX_IDLE)
			tp_tx_process_timer(link, now_us);
		if (link->physical->rx_context.state != TP_RX_IDLE)
			tp_rx_process_timer(link, now_us);
	}
	if (channel_has_functional(&link->config))
		tp_functional_tx_process_timer(link, now_us);
}

/*
*********************************************************************************************************
*                                        manager_schedule_tx
* Description: Schedule pending FC, functional and physical data submissions across channels.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : None.
* Notes      : Event owner only; applies urgency and burst fairness.
*********************************************************************************************************
*/
static void manager_schedule_tx(can_iso_tp_manager_t* manager);

/*
*********************************************************************************************************
*                                        channel_abort_all
* Description: Cancel all active or reserved transfer lanes of a channel.
* Parameters : link : [I/O] Logical channel handle.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void channel_abort_all(can_iso_tp_link_t* link)
{
	if (link->physical && link->physical->tx_context.state != TP_TX_IDLE)
		tp_tx_complete(link, N_CANCELLED);
	if (link->functional_tx_context.state != TP_FUNCTIONAL_TX_IDLE)
		tp_functional_tx_complete(link, N_CANCELLED);
	if (link->physical && link->physical->rx_context.state != TP_RX_IDLE)
		tp_rx_complete(link, N_CANCELLED);
}

//Match the original frame, token and request timestamp before dispatching a confirmation.
/*
*********************************************************************************************************
*                                        channel_process_confirm
* Description: Dispatch a confirmed frame to the appropriate channel state machine.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              error : [I] Lower-layer completion status or transport result.
*              token : [I] Unique token for the submitted CAN frame.
*              time_us : [I] Reference event time in microseconds.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void channel_process_confirm(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg,
	int8_t error, uint64_t token, uint64_t time_us)
{
	if (channel_has_functional(&link->config) && can_id_equal(msg->id, link->config.address.functional_tx_id))
	{
		struct tp_functional_tx_context_t* tx = &link->functional_tx_context; // Independent functional transmit lane state.
		if (tx->state == TP_FUNCTIONAL_TX_WAIT_CONFIRM &&
			time_us >= tx->request_time_us && token == tx->tx_token &&
			tp_can_frame_equal(msg, &tx->pending_frame))
		{
			tp_functional_tx_on_confirm(link, error, time_us);
			return;
		}
	}
	else if (link->physical && frame_pci_type(msg) == TP_PCI_FC)
	{
		struct tp_rx_context_t* rx = &link->physical->rx_context; // Physical receive lane state.
		if (rx->state == TP_RX_FC_WAIT_CONFIRM &&
			time_us >= rx->request_time_us && token == rx->tx_token &&
			tp_can_frame_equal(msg, &rx->pending_frame))
		{
			tp_rx_on_fc_confirm(link, error, time_us);
			return;
		}
	}
	else if (link->physical)
	{
		struct tp_tx_context_t* tx = &link->physical->tx_context; // Physical transmit lane state.
		if (tp_tx_is_confirm_pending(tx->state) &&
			time_us >= tx->request_time_us && token == tx->tx_token &&
			tp_can_frame_equal(msg, &tx->pending_frame))
		{
			tp_tx_on_data_confirm(link, error, time_us);
			return;
		}
	}
	increment_counter(&link->manager->diagnostics.unmatched_confirmations);
}

//Dispatch one FIFO event to its target protocol state machine, then offer ready frames.
/*
*********************************************************************************************************
*                                        channel_process_event
* Description: Apply an admitted event to the appropriate logical channel or manager operation.
* Parameters : link : [I/O] Logical channel handle.
*              event : [I] Transport event to inspect or admit.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void channel_process_event(can_iso_tp_link_t* link, const struct tp_event_t* event)
{
	const struct tp_can_frame_t* msg; // CAN frame being encoded, copied, submitted or inspected.
	uint64_t time_us = event->timestamp_us; // Event reference timestamp in microseconds.

	switch (event->type)
	{
	case TP_EVENT_REQUEST:
		if (event->data.request.addressing_type == TP_FUNCTIONAL)
			tp_functional_tx_start_request(link, event->data.request.payload, event->data.request.size);
		else
			tp_tx_start_request(link, event->data.request.payload, event->data.request.size);
		break;
	case TP_EVENT_INDICATION:
		msg = &event->data.frame.msg;
		if (frame_pci_type(msg) == TP_PCI_FC)
			tp_tx_on_flow_control(link, msg, time_us, 1);
		else
			tp_rx_on_frame(link, msg, time_us);
		break;
	case TP_EVENT_ABORT_TX:
		if (event->data.request.addressing_type == TP_FUNCTIONAL)
		{
			if (link->functional_tx_context.state != TP_FUNCTIONAL_TX_IDLE)
				tp_functional_tx_complete(link, N_CANCELLED);
		}
		else if (link->physical && link->physical->tx_context.state != TP_TX_IDLE)
			tp_tx_complete(link, N_CANCELLED);
		break;
	case TP_EVENT_ABORT_RX:
		if (link->physical && link->physical->rx_context.state != TP_RX_IDLE)
			tp_rx_complete(link, N_CANCELLED);
		break;
	case TP_EVENT_CONFIRM:
		channel_process_confirm(link, &event->data.frame.msg, event->data.frame.error,
			event->data.frame.token, time_us);
		break;
	default:
		break;
	}
	//All submissions go through the common priority scheduler.
	//A request or confirmation may have changed the set of ready lanes.
	manager_schedule_tx(link->manager);
}

// Bounded round-robin scheduling scan state.
struct tp_schedule_scan_t {
	uint16_t slot; // Current position in a compact channel or tracking array.
	uint16_t remaining; // Number of bytes or scan entries remaining.
};

//Resume round-robin from the stored per-class channel ID without scanning the unused ID space.
/*
*********************************************************************************************************
*                                        manager_start_scan
* Description: Initialize a round-robin scan for a scheduling priority class.
* Parameters : manager : [I] Manager instance for the CAN bus.
*              schedule_class : [I] Scheduling priority class.
*              scan : [O] Destination for the initial round-robin scan state.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void manager_start_scan(can_iso_tp_manager_t* manager, tp_schedule_class_t schedule_class,
	struct tp_schedule_scan_t* scan)
{
	uint16_t low /* Lower bound of the binary search. */ = 0, high /* Upper bound of the binary search. */ = manager->channel_count;
	while (low < high)
	{
		uint16_t mid = (uint16_t)(low + (high - low) / 2u); // Midpoint of the current binary search range.
		if (manager->registered_ids[mid] < manager->next_channel_id[schedule_class])
			low = mid + 1u;
		else
			high = mid;
	}
	scan->slot = low == manager->channel_count ? 0 : low;
	scan->remaining = manager->channel_count;
}

/*
*********************************************************************************************************
*                                        rx_fc_is_urgent
* Description: Check if a pending FC submission is within the urgency window.
* Parameters : link : [I] Logical channel handle.
*              urgent_us : [I] Absolute FC urgency threshold in microseconds.
* Return     : 1 if urgent; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static int rx_fc_is_urgent(const can_iso_tp_link_t* link, uint64_t urgent_us)
{
	const struct tp_rx_context_t* rx; // Physical receive lane state.
	uint64_t deadline_us; // Absolute deadline in the monotonic microsecond clock domain.
	if (!link->physical)
		return 0;
	rx = &link->physical->rx_context;
	if (rx->state != TP_RX_WAIT_BUFFER_READY && rx->state != TP_RX_FC_WAIT_REQUEST)
		return 0;
	deadline_us = rx->timer.deadline_us;
	if (rx->state == TP_RX_FC_WAIT_REQUEST && rx->preparation_pending)
		deadline_us = min_deadline_us(deadline_us, rx->preparation_timer.deadline_us);
	return deadline_us <= urgent_us;
}

//Return immediately after ONE accepted request, so burst limits are checked per frame.
//Each scan is bounded even when DL remains BUSY or a callback queues more work.
//Offer ready frames in one priority class; DL acceptance updates the fairness cursors.
/*
*********************************************************************************************************
*                                        manager_schedule_one
* Description: Scan eligible channels in one scheduling class until a request is accepted or the scan
*              is exhausted.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              schedule_class : [I] Scheduling priority class.
*              scan : [I/O] Round-robin scan cursor and remaining candidates.
*              urgent_only : [I] Nonzero to consider only urgent FC frames.
*              urgent_us : [I] Absolute FC urgency threshold in microseconds.
* Return     : 1 if one request was accepted; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static int manager_schedule_one(can_iso_tp_manager_t* manager, tp_schedule_class_t schedule_class,
	struct tp_schedule_scan_t* scan, int urgent_only, uint64_t urgent_us)
{
	while (scan->remaining)
	{
		can_iso_tp_link_t* link = manager->channels[manager->registered_ids[scan->slot]]; // Logical channel handle.
		scan->remaining--;
		if (++scan->slot == manager->channel_count)
			scan->slot = 0;
		switch (schedule_class)
		{
		case TP_SCHEDULE_FC:
			if (link->physical && (!urgent_only || rx_fc_is_urgent(link, urgent_us)))
			{
				tp_rx_process_fc_readiness(link);
				if (link->physical->rx_context.state == TP_RX_FC_WAIT_REQUEST)
				{
					tp_rx_try_request_fc(link);
					if (link->physical->rx_context.state == TP_RX_FC_WAIT_CONFIRM)
						return 1;
				}
			}
			break;
		case TP_SCHEDULE_FUNCTIONAL:
			if (channel_has_functional(&link->config) &&
				link->functional_tx_context.state == TP_FUNCTIONAL_TX_WAIT_REQUEST)
			{
				tp_functional_tx_try_request_sf(link);
				if (link->functional_tx_context.state == TP_FUNCTIONAL_TX_WAIT_CONFIRM)
					return 1;
			}
			break;
		case TP_SCHEDULE_PHYSICAL:
			if (link->physical)
			{
				tp_tx_state_t state = link->physical->tx_context.state; // Physical transmit state under inspection.
				if (state == TP_TX_SF_WAIT_REQUEST || state == TP_TX_FF_WAIT_REQUEST ||
					state == TP_TX_CF_WAIT_REQUEST)
					tp_tx_try_request_frame(link);
				else
					tp_tx_prepare_and_request_cf(link);
				if (!tp_tx_is_confirm_pending(state) && tp_tx_is_confirm_pending(link->physical->tx_context.state))
					return 1;
			}
			break;
		default:
			break;
		}
	}
	return 0;
}

//Prefer urgent FC, then functional and physical lanes subject to the burst/fairness rules.
/*
*********************************************************************************************************
*                                        manager_schedule_tx
* Description: Schedule pending FC, functional and physical data submissions across channels.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : None.
* Notes      : Event owner only; applies urgency and burst fairness.
*********************************************************************************************************
*/
static void manager_schedule_tx(can_iso_tp_manager_t* manager)
{
	struct tp_schedule_scan_t scan /* Round-robin scan cursor and remaining candidate count. */[TP_SCHEDULE_COUNT], urgent /* Flag or scheduling scan for FC work within the urgency window. */;
	uint16_t i /* Iteration index for the current loop. */, limit /* Configured priority or capacity limit for the current operation. */ = manager->config.scheduler.priority_burst_limit;
	if (!manager->channel_count)
		return;
	for (i = 0; i < TP_SCHEDULE_COUNT; i++)
		manager_start_scan(manager, (tp_schedule_class_t)i, &scan[i]);
	manager_start_scan(manager, TP_SCHEDULE_FC, &urgent);
	for (;;)
	{
		int promote_physical = manager->high_priority_burst_count >= limit; // Flag permitting physical traffic ahead of higher priority work.
		int promote_functional = manager->fc_burst_count >= limit; // Flag permitting functional traffic ahead of ordinary FC work.
		//Urgent FC may bypass the burst quota. The urgent scan is also bounded.
		if ((promote_physical || promote_functional) && urgent.remaining)
		{
			uint64_t urgent_us /* Absolute end of the current FC urgency window. */ = add_us(tp_get_time_us(manager->channels[manager->registered_ids[0]]),
				manager->config.scheduler.retry_interval_us);
			if (manager_schedule_one(manager, TP_SCHEDULE_FC, &urgent, 1, urgent_us))
				continue;
		}
		//Re-evaluate quota after EVERY acceptance, including multi-mailbox drivers.
		if (promote_physical && manager_schedule_one(manager, TP_SCHEDULE_PHYSICAL, &scan[TP_SCHEDULE_PHYSICAL], 0, 0))
			continue;
		if (promote_functional && manager_schedule_one(manager, TP_SCHEDULE_FUNCTIONAL, &scan[TP_SCHEDULE_FUNCTIONAL], 0, 0))
			continue;
		if (manager_schedule_one(manager, TP_SCHEDULE_FC, &scan[TP_SCHEDULE_FC], 0, 0))
			continue;
		if (manager_schedule_one(manager, TP_SCHEDULE_FUNCTIONAL, &scan[TP_SCHEDULE_FUNCTIONAL], 0, 0))
			continue;
		if (manager_schedule_one(manager, TP_SCHEDULE_PHYSICAL, &scan[TP_SCHEDULE_PHYSICAL], 0, 0))
			continue;
		break;
	}
}

//A request still waiting for acceptance deserves a last attempt at its exact deadline.
//Once attempted at equality, wake at expiry instead of spinning on that same timestamp.
/*
*********************************************************************************************************
*                                        submit_wakeup_us
* Description: Calculate the next retry wake time bounded by the submission deadline.
* Parameters : now_us : [I] Current monotonic time in microseconds.
*              retry_us : [I] Retry interval in microseconds.
*              deadline_us : [I] Absolute deadline in microseconds.
* Return     : Absolute wake time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t submit_wakeup_us(uint64_t now_us, uint64_t retry_us, uint64_t deadline_us)
{
	return min_deadline_us(retry_us, deadline_us > now_us ? deadline_us : add_us(deadline_us, 1));
}

//Compute the earliest timer, STmin, retry or readiness deadline over registered channels.
/*
*********************************************************************************************************
*                                        manager_next_deadline
* Description: Find the earliest timer, readiness or submission deadline across the manager.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              now_us : [I] Current monotonic time in microseconds.
* Return     : Absolute deadline, or UINT64_MAX when no work is scheduled.
* Notes      : None.
*********************************************************************************************************
*/
static uint64_t manager_next_deadline(can_iso_tp_manager_t* manager, uint64_t now_us)
{
	uint16_t i; // Iteration index for the current loop.
	uint64_t next = UINT64_MAX; // Candidate next scheduling deadline.
	uint64_t retry = add_us(now_us, manager->config.scheduler.retry_interval_us); // Retry wake time for pending local work.
	for (i = 0; i < manager->channel_count; i++)
	{
		can_iso_tp_link_t* link = manager->channels[manager->registered_ids[i]]; // Logical channel handle.
		struct tp_tx_context_t* tx; // Physical transmit lane state.
		struct tp_rx_context_t* rx; // Physical receive lane state.
		struct tp_functional_tx_context_t* fn; // Independent functional transmit lane state.
		if (!link)
			continue;
		fn = &link->functional_tx_context;
		if (fn->state != TP_FUNCTIONAL_TX_IDLE)
		{
			next = min_deadline_us(next, add_us(fn->timer.deadline_us, 1));
			if (fn->state == TP_FUNCTIONAL_TX_WAIT_REQUEST)
				next = min_deadline_us(next, submit_wakeup_us(now_us, retry, fn->timer.deadline_us));
		}
		if (!link->physical)
			continue;
		tx = &link->physical->tx_context;
		rx = &link->physical->rx_context;
		if (tx->state != TP_TX_IDLE)
		{
			next = min_deadline_us(next, add_us(tx->timer.deadline_us, 1));
			if (tx->preparation_pending)
				next = min_deadline_us(next, add_us(tx->preparation_timer.deadline_us, 1));
			if (tx->state == TP_TX_SF_WAIT_REQUEST || tx->state == TP_TX_FF_WAIT_REQUEST || tx->state == TP_TX_CF_WAIT_REQUEST)
			{
				uint64_t deadline_us = tx->timer.deadline_us; // Absolute deadline in the monotonic microsecond clock domain.
				if (tx->preparation_pending)
					deadline_us = min_deadline_us(deadline_us, tx->preparation_timer.deadline_us);
				next = min_deadline_us(next, submit_wakeup_us(now_us, retry, deadline_us));
			}
			else if (tx->state == TP_TX_CF_WAIT_STMIN)
			{
				uint64_t due = tx->has_cf_confirm ? add_us(tx->last_cf_confirm_us, tx->peer_stmin_us) : now_us; // Absolute time at which the current action is due.
				next = min_deadline_us(next, submit_wakeup_us(now_us, due > now_us ? due : retry, tx->timer.deadline_us));
			}
		}
		if (rx->state != TP_RX_IDLE)
		{
			next = min_deadline_us(next, add_us(rx->timer.deadline_us, 1));
			if (rx->preparation_pending)
				next = min_deadline_us(next, add_us(rx->preparation_timer.deadline_us, 1));
			if (rx->state == TP_RX_FC_WAIT_REQUEST || rx->state == TP_RX_WAIT_BUFFER_READY)
			{
				uint64_t deadline_us = rx->timer.deadline_us; // Absolute deadline in the monotonic microsecond clock domain.
				if (rx->preparation_pending && rx->state == TP_RX_FC_WAIT_REQUEST)
					deadline_us = min_deadline_us(deadline_us, rx->preparation_timer.deadline_us);
				next = min_deadline_us(next, submit_wakeup_us(now_us, retry, deadline_us));
			}
			if (rx->state == TP_RX_WAIT_BUFFER_READY && rx->wait_frames_confirmed < link->config.flow_control.n_wft_max)
			{
				uint64_t interval = tp_rx_get_wait_interval_us(link); // Scheduler retry or timing interval.
				uint64_t due = add_us(rx->timer.start_us, interval); // Absolute time at which the current action is due.
				next = min_deadline_us(next, due > now_us ? due : retry);
			}
		}
	}
	return next;
}

//--------------Manager event queue and ownership----------------
//Discard queued events during fail-closed recovery or stop while keeping the lock.
/*
*********************************************************************************************************
*                                        manager_discard_events_locked
* Description: Discard pending events and reset queue bookkeeping.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : None.
* Notes      : Manager lock required.
*********************************************************************************************************
*/
static void manager_discard_events_locked(can_iso_tp_manager_t* manager)
{
	if (UINT32_MAX - manager->diagnostics.discarded_events < manager->event_count)
		manager->diagnostics.discarded_events = UINT32_MAX;
	else
		manager->diagnostics.discarded_events += manager->event_count;
	manager->event_head = 0;
	manager->event_count = 0;
	manager->poll_pending = 0;
	manager->poll_catchup_pending = 0;
}

//Deliver pending N-SDU final results outside the lock for all registered lanes.
/*
*********************************************************************************************************
*                                        manager_complete_channels
* Description: Complete the outstanding transfers of all registered channels with the supplied result.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              result : [I] Final N-SDU transport result.
*              fault : [I] Manager fault classification.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void manager_complete_channels(can_iso_tp_manager_t* manager, tp_result_t result, tp_manager_fault_t fault)
{
	uint16_t i; // Iteration index for the current loop.
	for (i = 0; i < manager->channel_count; i++)
	{
		can_iso_tp_link_t* link = manager->channels[manager->registered_ids[i]]; // Logical channel handle.
		if (!link)
			continue;
		if (fault != TP_MANAGER_FAULT_NONE)
		{
			tp_print_debug_msg(link, TP_MODULE_PRINT "Event queue overflow or invalid monotonic clock\n");
			tp_report_error_detail(link, fault == TP_MANAGER_FAULT_CLOCK ? TP_DETAIL_CLOCK : TP_DETAIL_EVENT_OVERFLOW);
		}
		//Also release requests accepted into the queue but not started yet.
		tp_tx_complete(link, result);
		tp_functional_tx_complete(link, result);
		if (link->physical && link->physical->rx_context.state != TP_RX_IDLE)
			tp_rx_complete(link, result);
	}
}

//Only the event owner publishes, with the lock held. Bounded updates during continuous traffic.
//Publish diagnostics and per-link timing samples as one coherent owner checkpoint.
/*
*********************************************************************************************************
*                                        manager_publish_snapshot_locked
* Description: Publish coherent timing and diagnostic snapshots for readers.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : None.
* Notes      : Manager lock required.
*********************************************************************************************************
*/
static void manager_publish_snapshot_locked(can_iso_tp_manager_t* manager)
{
	uint16_t i; // Iteration index for the current loop.
	manager->diagnostics.snapshot_time_us = manager->last_clock_us;
	manager->diagnostics_snapshot = manager->diagnostics;
	for (i = 0; i < manager->channel_count; i++)
	{
		can_iso_tp_link_t* link = manager->channels[manager->registered_ids[i]]; // Logical channel handle.
		link->timing_stats.snapshot_time_us = manager->last_clock_us;
		link->timing_snapshot = link->timing_stats;
	}
	manager->snapshot_events = 0;
}

//Stop consumes no new N-SDUs. DRAIN time is a host budget, not an ISO timer.
//Finish immediate stop or host-side drain; outstanding DL obligations may survive STOPPED.
/*
*********************************************************************************************************
*                                        manager_finish_stop_locked
* Description: Update shutdown state based on mode, time and outstanding confirmations.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : None.
* Notes      : Manager lock required.
*********************************************************************************************************
*/
static void manager_finish_stop_locked(can_iso_tp_manager_t* manager)
{
	uint64_t now_us = manager->last_clock_us; // Current monotonic or simulated clock sample in microseconds.
	if (manager->stop_mode == TP_STOP_DRAIN && (manager->pending_dl_count || manager->stop_deadline_missed))
	{
		now_us = tp_get_time_us_locked(manager);
		if (!manager->stop_deadline_missed && now_us < manager->stop_deadline_us && manager->event_fault == TP_MANAGER_FAULT_NONE)
		{
			manager->state = TP_MANAGER_STOP_DRAINING;
			manager->next_deadline_us = manager->stop_deadline_us;
		}
		else
		{
			increment_counter(&manager->diagnostics.stop_timeouts);
			manager->state = TP_MANAGER_STOPPED;
			manager->next_deadline_us = UINT64_MAX;
		}
	}
	else
	{
		manager->state = TP_MANAGER_STOPPED;
		manager->next_deadline_us = UINT64_MAX;
	}
	manager->event_fault = TP_MANAGER_FAULT_NONE;
	manager_publish_snapshot_locked(manager);
	manager->event_owner_active = 0;
}

//The single owner executes callbacks and transitions. Producers may enqueue concurrently.
/*
*********************************************************************************************************
*                                        tp_manager_process_events
* Description: Run queued transport events, timer transitions, scheduling and shutdown as event owner.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL void tp_manager_process_events(can_iso_tp_manager_t* manager)
{
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	struct tp_event_t event; // Transport event prepared for admission or owner dispatch.
	uint16_t i; // Iteration index for the current loop.
	for (;;)
	{
		lock_state = tp_lock_enter(&manager->lock);
		if (++manager->snapshot_events >= 32u)
			manager_publish_snapshot_locked(manager);
		if (manager->state == TP_MANAGER_STOP_DRAINING)
		{
			manager_finish_stop_locked(manager);
			tp_lock_exit(&manager->lock, lock_state);
			return;
		}
		if (manager->state == TP_MANAGER_STOP_REQUESTED)
		{
			//Stop does not require a free FIFO slot. Refuse all new events during callbacks.
			manager_discard_events_locked(manager);
			tp_lock_exit(&manager->lock, lock_state);
			manager_complete_channels(manager, N_CANCELLED, TP_MANAGER_FAULT_NONE);
			lock_state = tp_lock_enter(&manager->lock);
			manager_finish_stop_locked(manager);
			tp_lock_exit(&manager->lock, lock_state);
			return;
		}
		if (manager->event_fault != TP_MANAGER_FAULT_NONE)
		{
			//A lost event makes all connections on this bus unreliable.
			//Keep the fault set while notifying users: no new requests during cleanup.
			tp_manager_fault_t fault = manager->event_fault; // Manager fault snapshot or fault classification.
			manager_discard_events_locked(manager);
			tp_lock_exit(&manager->lock, lock_state);
			manager_complete_channels(manager, N_ERROR, fault);
			lock_state = tp_lock_enter(&manager->lock);
			manager->event_fault = TP_MANAGER_FAULT_NONE;
			tp_lock_exit(&manager->lock, lock_state);
			continue;
		}
		if (!manager->event_count)
		{
			if (manager->poll_catchup_pending)
			{
				//Process a fresh poll only after all earlier events. Do not edit a queued timestamp.
				manager->poll_catchup_pending = 0;
				memset(&event, 0, sizeof(event));
				event.type = TP_EVENT_POLL;
				event.arrival_time_us = tp_get_time_us_locked(manager);
				event.timestamp_us = event.arrival_time_us;
				if (manager->event_fault != TP_MANAGER_FAULT_NONE)
				{
					tp_lock_exit(&manager->lock, lock_state);
					continue;
				}
			}
			else
			{
				//Scan owner-only channel state outside the producer critical section.
				uint64_t now_us = manager->last_clock_us; // Current monotonic or simulated clock sample in microseconds.
				uint64_t next_deadline_us; // Earliest published scheduled wake time.
				tp_lock_exit(&manager->lock, lock_state);
				next_deadline_us = manager_next_deadline(manager, now_us);
				lock_state = tp_lock_enter(&manager->lock);
				if (manager->event_count || manager->poll_catchup_pending ||
					manager->event_fault != TP_MANAGER_FAULT_NONE || manager->state != TP_MANAGER_RUNNING)
				{
					tp_lock_exit(&manager->lock, lock_state);
					continue;
				}
				//Publish the next deadline and release ownership atomically.
				manager->next_deadline_us = next_deadline_us;
				manager_publish_snapshot_locked(manager);
				manager->event_owner_active = 0;
				tp_lock_exit(&manager->lock, lock_state);
				return;
			}
		}
		else
		{
			event = manager->event_queue[manager->event_head];
			manager->event_head = (manager->event_head + 1u) % ISO_TP_MAX_EVENTS;
			manager->event_count--;
			if (event.type == TP_EVENT_POLL)
				manager->poll_pending = 0;
		}
		tp_lock_exit(&manager->lock, lock_state);
		//Check all channel deadlines against the arrival time before accepting the event.
		for (i = 0; i < manager->channel_count; i++)
		{
			if (manager->channels[manager->registered_ids[i]])
				channel_process_timers(manager->channels[manager->registered_ids[i]],
					manager->channels[manager->registered_ids[i]] == event.link && event.has_timestamp ?
					event.timestamp_us : event.arrival_time_us);
		}
		if (event.type == TP_EVENT_POLL)
			manager_schedule_tx(manager);
		else if (event.type == TP_EVENT_ABORT_ALL)
		{
			for (i = 0; i < manager->channel_count; i++)
				if (manager->channels[manager->registered_ids[i]])
					channel_abort_all(manager->channels[manager->registered_ids[i]]);
		}
		else
			channel_process_event(event.link, &event);
	}
}

//Admission is the producer-side boundary: validate timestamps, reserve lanes and append FIFO events.
/*
*********************************************************************************************************
*                                        tp_manager_enqueue_event
* Description: Validate and admit an event, then arrange owner execution or a worker wake.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              event : [I/O] Transport event to inspect or admit.
* Return     : A TP admission status.
* Notes      : The event is copied into the queue.
*********************************************************************************************************
*/
TP_INTERNAL tp_status_t tp_manager_enqueue_event(can_iso_tp_manager_t* manager, struct tp_event_t* event)
{
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	struct tp_tx_reservation_t* request = 0; // Transmit payload reservation for the selected lane.
	uint8_t run /* Flag indicating whether this caller should execute pending events. */ = 0, wake /* Optional worker wake callback or pending wake decision. */ = 0;
	tp_status_t result = TP_STATUS_QUEUE_FULL; // API admission or operation status.
	if (event->type == TP_EVENT_REQUEST)
		request = &event->link->tx_reservation[event->data.request.addressing_type];
	lock_state = tp_lock_enter(&manager->lock);
	//Confirmations may arrive after cancellation or after a FIFO/clock fault.
	if (manager->state != TP_MANAGER_RUNNING && event->type != TP_EVENT_CONFIRM &&
		!(event->type == TP_EVENT_POLL && manager->state == TP_MANAGER_STOP_DRAINING))
	{
		if (event->type == TP_EVENT_INDICATION)
			increment_counter(&manager->diagnostics.dl_events_rejected);
		tp_lock_exit(&manager->lock, lock_state);
		return TP_STATUS_STOPPED;
	}
	if (event->type != TP_EVENT_CONFIRM && manager->state == TP_MANAGER_RUNNING &&
		(manager->event_fault != TP_MANAGER_FAULT_NONE || (request && request->reserved)))
	{
		result = manager->event_fault != TP_MANAGER_FAULT_NONE ? TP_STATUS_FAULT : TP_STATUS_BUSY;
		if (event->type == TP_EVENT_INDICATION)
			increment_counter(&manager->diagnostics.dl_events_rejected);
		tp_lock_exit(&manager->lock, lock_state);
		return result;
	}
	//A draining poll is handled by the same owner without occupying a FIFO slot.
	if (manager->state == TP_MANAGER_STOP_DRAINING && event->type == TP_EVENT_POLL)
	{
		result = TP_STATUS_OK;
		goto dispatch;
	}
	event->arrival_time_us = tp_get_time_us_locked(manager);
	if (!event->has_timestamp)
		event->timestamp_us = event->arrival_time_us;
	if (event->timestamp_us > event->arrival_time_us ||
		(event->type == TP_EVENT_INDICATION && event->link->has_rx_timestamp &&
			event->timestamp_us < event->link->last_rx_timestamp_us))
	{
		increment_counter(&manager->diagnostics.invalid_timestamps);
		if (manager->event_fault == TP_MANAGER_FAULT_NONE)
		{
			increment_counter(&manager->diagnostics.dl_events_rejected);
			tp_lock_exit(&manager->lock, lock_state);
			return TP_STATUS_INVALID_TIMESTAMP;
		}
	}
	if (event->type == TP_EVENT_CONFIRM)
	{
		int matched = event->timestamp_us <= event->arrival_time_us && tp_pending_dl_confirm_locked(manager, event); // Flag indicating a matching event or token was found.
		if (manager->state != TP_MANAGER_RUNNING)
		{
			if (!matched)
				increment_counter(&manager->diagnostics.dl_events_rejected);
			result = matched ? TP_STATUS_OK : TP_STATUS_STOPPED;
			if (manager->state == TP_MANAGER_STOPPED)
			{
				//Clock faults remain observable but must not prevent stopped lifecycle cleanup.
				manager->event_fault = TP_MANAGER_FAULT_NONE;
				tp_lock_exit(&manager->lock, lock_state);
				return result;
			}
			goto dispatch;
		}
	}
	if (manager->event_fault != TP_MANAGER_FAULT_NONE)
		result = TP_STATUS_FAULT;
	else if (event->type == TP_EVENT_POLL && manager->poll_pending)
	{
		//Keep the old poll in FIFO order, and remember a fresh poll is required.
		manager->poll_catchup_pending = 1;
		result = TP_STATUS_OK;
	}
	else if (manager->event_count == ISO_TP_MAX_EVENTS)
	{
		//RX and confirmation events must never be silently dropped.
		if (event->type == TP_EVENT_INDICATION || event->type == TP_EVENT_CONFIRM)
			{
			manager->event_fault = TP_MANAGER_FAULT_EVENT_OVERFLOW;
			increment_counter(&manager->diagnostics.event_overflows);
		}
	}
	else
	{
		uint16_t tail = ((uint32_t)manager->event_head + manager->event_count) % ISO_TP_MAX_EVENTS; // Circular event queue insertion index.
		manager->event_queue[tail] = *event;
		manager->event_count++;
		if (manager->event_count > manager->diagnostics.event_queue_peak)
			manager->diagnostics.event_queue_peak = manager->event_count;
		if (event->type == TP_EVENT_INDICATION)
		{
			event->link->has_rx_timestamp = 1;
			event->link->last_rx_timestamp_us = event->timestamp_us;
		}
		if (event->type == TP_EVENT_POLL)
			manager->poll_pending = 1;
		if (request)
		{
			request->reserved = 1;
			request->payload = event->data.request.payload;
			request->length = event->data.request.size;
		}
		result = TP_STATUS_OK;
	}
	if (result != TP_STATUS_OK && (event->type == TP_EVENT_INDICATION || event->type == TP_EVENT_CONFIRM))
		increment_counter(&manager->diagnostics.dl_events_rejected);
dispatch:
	if (!manager->event_owner_active)
	{
		if (manager->config.scheduler.dispatch_mode == TP_DISPATCH_INLINE)
		{
			manager->event_owner_active = 1;
			run = 1;
		}
		else if (result == TP_STATUS_OK || manager->event_fault != TP_MANAGER_FAULT_NONE)
			wake = 1;
	}
	tp_lock_exit(&manager->lock, lock_state);
	if (run)
		tp_manager_process_events(manager);
	else if (wake && manager->config.wake_worker)
		manager->config.wake_worker(manager->config.user_context);
	return result;
}
