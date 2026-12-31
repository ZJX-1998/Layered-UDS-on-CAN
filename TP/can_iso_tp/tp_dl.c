/*
*********************************************************************************************************
*                                        Data-link submission and confirmation tracking
* Description : Registers each physical CAN request before calling DL; tracks tokens until
*               confirmation or explicit quiescence, independently of the N-SDU lifetime.
*********************************************************************************************************
*/
#include "can_iso_tp_internal.h"
#include <string.h>

//Direct token lookup. The caller must hold the manager lock.
/*
*********************************************************************************************************
*                                        pending_dl_find_locked
* Description: Look up a driver submission by its outstanding token.
* Parameters : manager : [I] Manager instance for the CAN bus.
*              token : [I] Unique token for the submitted CAN frame.
* Return     : Matching registry entry, or NULL if none.
* Notes      : Manager lock required.
*********************************************************************************************************
*/
static struct tp_pending_dl_t* pending_dl_find_locked(can_iso_tp_manager_t* manager, uint64_t token)
{
	struct tp_pending_dl_t* pending = &manager->pending_dl[token % ISO_TP_MAX_PENDING_DL]; // Tracked lower-layer confirmation obligation.
	return token && pending->token == token ? pending : NULL;
}

/*
*********************************************************************************************************
*                                        pending_dl_release_locked
* Description: Release a tracked submission and update registry accounting.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              pending : [I/O] Tracked DL request entry.
* Return     : None.
* Notes      : Manager lock required.
*********************************************************************************************************
*/
static void pending_dl_release_locked(can_iso_tp_manager_t* manager, struct tp_pending_dl_t* pending)
{
	pending->token = 0;
	manager->pending_dl_count--;
	manager->diagnostics.dl_pending_confirmations = manager->pending_dl_count;
}

//Reserve a free slot BEFORE calling the driver; synchronous confirmation is legal.
/*
*********************************************************************************************************
*                                        pending_dl_reserve_locked
* Description: Reserve a free registry entry and allocate a unique driver token.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              time_us : [I] Reference event time in microseconds.
* Return     : Nonzero allocated token, or zero if no slot is available.
* Notes      : Manager lock required.
*********************************************************************************************************
*/
static uint64_t pending_dl_reserve_locked(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint64_t time_us)
{
	can_iso_tp_manager_t* manager = link->manager; // Manager handle for the active CAN bus.
	struct tp_pending_dl_t* pending; // Tracked lower-layer confirmation obligation.
	uint32_t i; // Iteration index for the current loop.
	if (manager->pending_dl_count >= ISO_TP_MAX_PENDING_DL)
		return 0;
	for (i = 0; i < ISO_TP_MAX_PENDING_DL; i++)
	{
		if (++manager->next_token == 0)
			++manager->next_token;
		pending = &manager->pending_dl[manager->next_token % ISO_TP_MAX_PENDING_DL];
		if (!pending->token)
		{
			pending->token = manager->next_token;
			pending->link = link;
			pending->msg = *msg;
			pending->request_time_us = time_us;
			pending->cancelled = 0;
			manager->pending_dl_count++;
			manager->diagnostics.dl_pending_confirmations = manager->pending_dl_count;
			return pending->token;
		}
	}
	return 0;
}

//Detach the token from its N-SDU; retain the physical confirmation obligation.
/*
*********************************************************************************************************
*                                        tp_pending_dl_cancel
* Description: Detach a tracked driver submission from its transport transfer.
* Parameters : link : [I/O] Logical channel handle.
*              token : [I] Unique token for the submitted CAN frame.
* Return     : None.
* Notes      : The token remains reserved until confirmation or explicit driver quiescence.
*********************************************************************************************************
*/
TP_INTERNAL void tp_pending_dl_cancel(can_iso_tp_link_t* link, uint64_t token)
{
	can_iso_tp_manager_t* manager = link->manager; // Manager handle for the active CAN bus.
	struct tp_pending_dl_t* pending; // Tracked lower-layer confirmation obligation.
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	if (!token)
		return;
	lock_state = tp_lock_enter(&manager->lock);
	pending = pending_dl_find_locked(manager, token);
	if (pending && !pending->cancelled)
	{
		pending->cancelled = 1;
		increment_counter(&manager->diagnostics.dl_cancelled_confirmations);
	}
	tp_lock_exit(&manager->lock, lock_state);
}

//A valid DL confirmation retires the physical request at admission, regardless of TP state.
/*
*********************************************************************************************************
*                                        tp_pending_dl_confirm_locked
* Description: Validate and retire a matching driver confirmation in the pending registry.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
*              event : [I] Transport event to inspect or admit.
* Return     : 1 for a matching confirmation; 0 otherwise.
* Notes      : Manager lock required; this also retires detached confirmations.
*********************************************************************************************************
*/
TP_INTERNAL int tp_pending_dl_confirm_locked(can_iso_tp_manager_t* manager, const struct tp_event_t* event)
{
	struct tp_pending_dl_t* pending = pending_dl_find_locked(manager, event->data.frame.token); // Tracked lower-layer confirmation obligation.
	if (!pending || pending->link != event->link || event->timestamp_us < pending->request_time_us ||
		!tp_can_frame_equal(&pending->msg, &event->data.frame.msg))
		return 0;
	if (pending->cancelled || manager->state != TP_MANAGER_RUNNING || manager->event_fault != TP_MANAGER_FAULT_NONE)
		increment_counter(&manager->diagnostics.dl_late_confirmations);
	if (manager->state != TP_MANAGER_RUNNING && manager->state != TP_MANAGER_STOPPED &&
		manager->stop_mode == TP_STOP_DRAIN && event->arrival_time_us > manager->stop_deadline_us)
		manager->stop_deadline_missed = 1;
	increment_counter(&manager->diagnostics.dl_confirmations_received);
	pending_dl_release_locked(manager, pending);
	return 1;
}

//The event owner alone updates the per-class round-robin cursors and burst counters.
/*
*********************************************************************************************************
*                                        manager_record_acceptance
* Description: Update priority-burst accounting after a driver accepts a frame.
* Parameters : link : [I/O] Logical channel handle.
*              schedule_class : [I] Scheduling priority class.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void manager_record_acceptance(can_iso_tp_link_t* link, tp_schedule_class_t schedule_class)
{
	can_iso_tp_manager_t* manager = link->manager; // Manager handle for the active CAN bus.
	uint16_t limit = manager->config.scheduler.priority_burst_limit; // Configured priority or capacity limit for the current operation.
	manager->next_channel_id[schedule_class] = link->channel_id + 1u < manager->channel_id_limit ?
		link->channel_id + 1u : 0;
	if (schedule_class == TP_SCHEDULE_FC)
	{
		if (manager->fc_burst_count < limit)
			manager->fc_burst_count++;
	}
	else if (schedule_class == TP_SCHEDULE_FUNCTIONAL)
		manager->fc_burst_count = 0;
	//Physical acceptance resets only the physical starvation counter; the functional lane
	//must still receive its turn when FC and physical traffic are both continuously offered.
	if (schedule_class == TP_SCHEDULE_PHYSICAL)
		manager->high_priority_burst_count = 0;
	else if (manager->high_priority_burst_count < limit)
		manager->high_priority_burst_count++;
}

//Submit one prepared frame from the event owner. Do not call DL under the manager lock.
/*
*********************************************************************************************************
*                                        tp_dl_request_frame
* Description: Track a submission, enforce its deadline and invoke the DL adapter.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              token : [O] Destination for the allocated DL token.
*              deadline_us : [I] Absolute deadline in microseconds.
*              confirm_timeout_ms : [I] Confirmation time budget in milliseconds.
*              request_time_us : [O] Destination for the DL submission reference time in microseconds.
*              schedule_class : [I] Scheduling priority class.
* Return     : Driver submission result (TP_DL_OK, TP_DL_BUSY, TP_DL_ERROR or TP_DL_EXPIRED).
* Notes      : Called by the event owner; the DL callback runs outside the manager lock.
*********************************************************************************************************
*/
TP_INTERNAL tp_dl_result_t tp_dl_request_frame(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg,
	uint64_t* token, uint64_t deadline_us, uint16_t confirm_timeout_ms,
	uint64_t* request_time_us, tp_schedule_class_t schedule_class)
{
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	tp_manager_fault_t fault; // Manager fault snapshot or fault classification.
	tp_manager_state_t state; // Manager lifecycle state under inspection.
	tp_dl_result_t result; // Driver frame submission result.
	can_iso_tp_manager_t* manager = link->manager; // Manager handle for the active CAN bus.
	//Use a single final clock sample, immediately before handing the frame to DL.
	lock_state = tp_lock_enter(&manager->lock);
	*request_time_us = tp_get_time_us_locked(manager);
	fault = manager->event_fault;
	state = manager->state;
	*token = 0;
	if (fault == TP_MANAGER_FAULT_NONE && state == TP_MANAGER_RUNNING && *request_time_us <= deadline_us)
	{
		*token = pending_dl_reserve_locked(link, msg, *request_time_us);
		if (!*token)
			increment_counter(&manager->diagnostics.dl_tracking_full);
	}
	tp_lock_exit(&manager->lock, lock_state);
	if (fault != TP_MANAGER_FAULT_NONE)
		return TP_DL_ERROR;
	if (state != TP_MANAGER_RUNNING)
		return TP_DL_BUSY;
	if (*request_time_us > deadline_us)
	{
		increment_counter(&manager->diagnostics.dl_expired);
		return TP_DL_EXPIRED;
	}
	if (!*token)
		return TP_DL_BUSY;
	//A successful L_Data.req begins the A timer; DL must not submit after either budget.
	deadline_us = min_deadline_us(deadline_us, deadline_from_ms(*request_time_us, confirm_timeout_ms));
	result = manager->config.L_Data_request(link, msg, *token, deadline_us);
	if (result != TP_DL_OK)
	{
		struct tp_pending_dl_t* pending; // Tracked lower-layer confirmation obligation.
		lock_state = tp_lock_enter(&manager->lock);
		pending = pending_dl_find_locked(manager, *token);
		if (pending)
			pending_dl_release_locked(manager, pending);
		tp_lock_exit(&manager->lock, lock_state);
	}
	if (result == TP_DL_OK)
	{
		increment_counter(&manager->diagnostics.dl_accepted);
		manager_record_acceptance(link, schedule_class);
	}
	else if (result == TP_DL_BUSY)
		increment_counter(&manager->diagnostics.dl_busy);
	else if (result == TP_DL_EXPIRED)
		increment_counter(&manager->diagnostics.dl_expired);
	else
		increment_counter(&manager->diagnostics.dl_errors);
	return result;
}
