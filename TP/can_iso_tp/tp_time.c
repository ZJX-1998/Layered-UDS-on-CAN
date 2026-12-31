/*
*********************************************************************************************************
*                                        Timers, clock and diagnostics
* Description : Monotonic clock access, STmin conversion, timing samples and diagnostic reporting.
*********************************************************************************************************
*/
#include "can_iso_tp_internal.h"
#include <string.h>

//--------------Time conversion and timer statistics----------------
/*
*********************************************************************************************************
*                                        tp_stmin_valid
* Description: Check whether an STmin encoding denotes a defined separation time.
* Parameters : stmin : [I] Encoded STmin separation time.
* Return     : 1 if defined; 0 for a reserved code.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_stmin_valid(uint8_t stmin)
{
	return stmin <= TP_STMIN_MS_MAX || (stmin >= TP_STMIN_US_CODE_MIN && stmin <= TP_STMIN_US_CODE_MAX);
}

//Convert a valid STmin code from milliseconds or hundred-microsecond units.
/*
*********************************************************************************************************
*                                        tp_stmin_to_us
* Description: Convert an STmin code to a microsecond separation time.
* Parameters : stmin : [I] Encoded STmin separation time.
* Return     : Separation time in microseconds; reserved codes use the configured fallback constant.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint32_t tp_stmin_to_us(uint8_t stmin)
{
	if (stmin <= TP_STMIN_MS_MAX)
		return (uint32_t)stmin * TP_US_PER_MS;
	if (stmin >= TP_STMIN_US_CODE_MIN && stmin <= TP_STMIN_US_CODE_MAX)
		return (uint32_t)(stmin - TP_STMIN_US_CODE_BASE) * TP_STMIN_US_STEP;
	return TP_STMIN_RESERVED_US;
}








/*
*********************************************************************************************************
*                                        tp_print_debug_msg
* Description: Forward a debug message to the channel's optional logging callback.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] Diagnostic text message.
* Return     : None.
* Notes      : The optional application callback executes outside the manager lock.
*********************************************************************************************************
*/
TP_INTERNAL void tp_print_debug_msg(can_iso_tp_link_t* link, const char* msg)
{
	if (link->config.callbacks.print_debug)
		link->config.callbacks.print_debug(msg);
}


//Malformed frames are counted without invoking application callbacks in a burst.
//Count one malformed PDU and its specific reason without invoking business callbacks.
/*
*********************************************************************************************************
*                                        tp_record_invalid_pdu
* Description: Count a malformed PDU and its diagnostic reason.
* Parameters : link : [I/O] Logical channel handle.
*              reason : [I/O] Specific malformed PDU diagnostic counter.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL void tp_record_invalid_pdu(can_iso_tp_link_t* link, uint32_t* reason)
{
	increment_counter(&link->manager->diagnostics.ignored_pdus);
	increment_counter(reason);
}

/*
*********************************************************************************************************
*                                        tp_report_error_detail
* Description: Record a diagnostic detail and notify the optional error callback.
* Parameters : link : [I/O] Logical channel handle.
*              detail : [I] Detailed diagnostic code.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL void tp_report_error_detail(can_iso_tp_link_t* link, tp_error_detail_t detail)
{
	increment_counter(&link->manager->diagnostics.error_details[detail]);
	if (link->config.callbacks.report_error)
		link->config.callbacks.report_error(link, detail);
}


//Record saturating counts and maximum duration; overlapping timestamps remain observable.
/*
*********************************************************************************************************
*                                        tp_timer_add_sample
* Description: Add an elapsed-time measurement to a timing accumulator.
* Parameters : stat : [I/O] Timing sample accumulator.
*              start_us : [I] Reference start time in microseconds.
*              end_us : [I] End timestamp in microseconds.
* Return     : None.
* Notes      : Reversed timestamps count as overlap samples.
*********************************************************************************************************
*/
TP_INTERNAL void tp_timer_add_sample(struct can_iso_tp_timing_t* stat, uint64_t start_us, uint64_t end_us)
{
	if (end_us < start_us)
		increment_counter(&stat->timestamp_overlap_samples);
	stat->last_us = elapsed_us(end_us, start_us);
	if (stat->last_us > stat->max_us)
		stat->max_us = stat->last_us;
	if (stat->samples < UINT32_MAX)
		stat->samples++;
}

/*
*********************************************************************************************************
*                                        tp_record_timer_sample
* Description: Record a sample for the selected channel transport timer.
* Parameters : link : [I/O] Logical channel handle.
*              timer : [I] Transport timing measurement category.
*              start_us : [I] Reference start time in microseconds.
*              end_us : [I] End timestamp in microseconds.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL void tp_record_timer_sample(can_iso_tp_link_t* link, tp_timer_id_t timer, uint64_t start_us, uint64_t end_us)
{
	tp_timer_add_sample(&link->timing_stats.timer[timer], start_us, end_us);
}

/*
*********************************************************************************************************
*                                        tp_timer_merge_samples
* Description: Merge timing accumulators without wrapping sample counts.
* Parameters : dest : [I/O] Destination timing accumulator.
*              src : [I] Source timing accumulator.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL void tp_timer_merge_samples(struct can_iso_tp_timing_t* dest, const struct can_iso_tp_timing_t* src)
{
	if (!src->samples)
		return;
	dest->last_us = src->last_us;
	if (src->max_us > dest->max_us)
		dest->max_us = src->max_us;
	dest->samples = UINT32_MAX - dest->samples < src->samples ? UINT32_MAX : dest->samples + src->samples;
	dest->timestamp_overlap_samples = UINT32_MAX - dest->timestamp_overlap_samples < src->timestamp_overlap_samples ?
		UINT32_MAX : dest->timestamp_overlap_samples + src->timestamp_overlap_samples;
}

//Sample the common monotonic clock while holding the manager lock; backward time is a fault.
/*
*********************************************************************************************************
*                                        tp_get_time_us_locked
* Description: Read and validate the monotonic clock while the manager lock is already held.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : Monotonic time in microseconds.
* Notes      : A backward clock sample is clamped and recorded as a fault.
*********************************************************************************************************
*/
TP_INTERNAL uint64_t tp_get_time_us_locked(can_iso_tp_manager_t* manager)
{
	uint64_t now_us = manager->config.get_time_us(manager->config.user_context); // Current monotonic or simulated clock sample in microseconds.
	if (now_us < manager->last_clock_us)
	{
		manager->event_fault = TP_MANAGER_FAULT_CLOCK;
		increment_counter(&manager->diagnostics.clock_faults);
		now_us = manager->last_clock_us;
	}
	manager->last_clock_us = now_us;
	return now_us;
}

//Acquire only for the clock sample. State machine callers do not hold the manager lock.
/*
*********************************************************************************************************
*                                        tp_get_time_us
* Description: Read the manager clock while protecting its shared clock state.
* Parameters : link : [I/O] Logical channel handle.
* Return     : Monotonic time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint64_t tp_get_time_us(can_iso_tp_link_t* link)
{
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	uint64_t now_us; // Current monotonic or simulated clock sample in microseconds.
	can_iso_tp_manager_t* manager = link->manager; // Manager handle for the active CAN bus.
	lock_state = tp_lock_enter(&manager->lock);
	now_us = tp_get_time_us_locked(manager);
	tp_lock_exit(&manager->lock, lock_state);
	return now_us;
}

//Pending slots are reserved before the DL call, even for synchronous confirmation.
//Only the event owner allocates tokens. Producers retire a matching slot under the lock.
