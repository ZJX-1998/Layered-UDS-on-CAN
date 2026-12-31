/*
*********************************************************************************************************
*                                        Physical and functional transmit state machines
* Description : Owns SF/FF/CF transmission, FC interpretation, STmin, BS and N_As/N_Bs/N_Cs.
*               Functional addressing uses a separate SingleFrame lane.
*********************************************************************************************************
*/
#include "can_iso_tp_internal.h"
#include <string.h>

//---------------Physical sending task control logic----------------
/*
*********************************************************************************************************
*                                        tp_tx_is_confirm_pending
* Description: Check whether the physical TX state awaits a DL confirmation.
* Parameters : state : [I] Manager lifecycle state or transmit state.
* Return     : 1 if a confirmation is pending; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_tx_is_confirm_pending(tp_tx_state_t state)
{
	return state == TP_TX_SF_WAIT_CONFIRM || state == TP_TX_FF_WAIT_CONFIRM ||
		state == TP_TX_CF_WAIT_CONFIRM;
}

//Clear the lane reservation before the final upper callback: a reentrant new request is permitted.
/*
*********************************************************************************************************
*                                        tx_release_request
* Description: Release a physical or functional lane reservation and notify the upper layer.
* Parameters : link : [I/O] Logical channel handle.
*              addressing_type : [I] Physical or functional addressing lane.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void tx_release_request(can_iso_tp_link_t* link, tp_addressing_type_t addressing_type,
	tp_result_t result)
{
	tp_cpu_status_t lock_state; // Platform critical-section state saved by tp_lock_enter.
	const uint8_t* payload; // Borrowed N-SDU payload bytes or pointer.
	uint32_t length; // Length of the N-SDU or associated data range in bytes.
	can_iso_tp_manager_t* manager = link->manager; // Manager handle for the active CAN bus.
	struct tp_tx_reservation_t* request = &link->tx_reservation[addressing_type]; // Transmit payload reservation for the selected lane.
	lock_state = tp_lock_enter(&manager->lock);
	payload = request->payload;
	length = request->length;
	request->reserved = 0;
	request->payload = 0;
	request->length = 0;
	tp_lock_exit(&manager->lock, lock_state);
	if (payload)
	{
		increment_counter(&manager->diagnostics.tx_results[result]);
		link->config.callbacks.N_USData_confirm(link, addressing_type, payload, length, result);
	}
}

//End the physical N-SDU without retracting a CAN request already accepted by DL.
/*
*********************************************************************************************************
*                                        tp_tx_complete
* Description: Complete a physical send and release the reservation with its final result.
* Parameters : link : [I/O] Logical channel handle.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_tx_complete(can_iso_tp_link_t* link, tp_result_t result)
{
	if (link->physical)
	{
		tp_pending_dl_cancel(link, link->physical->tx_context.tx_token);
		link->physical->tx_context.state = TP_TX_IDLE;
		link->physical->tx_context.tx_token = 0;
		link->physical->tx_context.early_fc_valid = 0;
		link->physical->tx_context.early_fc_timeout = 0;
	}
	tx_release_request(link, TP_PHYSICAL, result);
}

//Try the prepared SF/FF/CF. A BUSY driver keeps the original submit/preparation deadline.
/*
*********************************************************************************************************
*                                        tp_tx_try_request_frame
* Description: Attempt submission of the pending physical data frame within its local budget.
* Parameters : link : [I/O] Logical channel handle.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_tx_try_request_frame(can_iso_tp_link_t* link)
{
	struct tp_tx_context_t* tx = &link->physical->tx_context; // Physical transmit lane state.
	tp_tx_state_t pending = tx->state; // Physical transmit state under inspection.
	tp_dl_result_t result; // Driver frame submission result.
	uint64_t deadline_us = tx->timer.deadline_us; // Absolute deadline in the monotonic microsecond clock domain.
	if (tx->preparation_pending)
		deadline_us = min_deadline_us(deadline_us, tx->preparation_timer.deadline_us);
	switch (pending)
	{
	case TP_TX_SF_WAIT_REQUEST: tx->state = TP_TX_SF_WAIT_CONFIRM; break;
	case TP_TX_FF_WAIT_REQUEST: tx->state = TP_TX_FF_WAIT_CONFIRM; break;
	case TP_TX_CF_WAIT_REQUEST: tx->state = TP_TX_CF_WAIT_CONFIRM; break;
	default: return;
	}
	result = tp_dl_request_frame(link, &tx->pending_frame, &tx->tx_token, deadline_us, link->config.timing.n_as_ms, &tx->request_time_us, TP_SCHEDULE_PHYSICAL);
	if (result == TP_DL_EXPIRED)
	{
		if (deadline_from_ms(tx->request_time_us, link->config.timing.n_as_ms) < deadline_us)
			tp_tx_complete(link, N_TIMEOUT_A);
		else if (tx->preparation_pending && tx->preparation_timer.deadline_us <= tx->timer.deadline_us)
		{
			tp_report_error_detail(link, TP_DETAIL_N_CS);
			tp_tx_complete(link, N_ERROR);
		}
		else
		{
			tp_report_error_detail(link, TP_DETAIL_SUBMIT_TIMEOUT);
			tp_tx_complete(link, N_TIMEOUT_A);
		}
		return;
	}
	if (result == TP_DL_OK)
	{
		tp_record_timer_sample(link, TP_TIMER_PHYSICAL_SUBMIT, tx->timer.start_us, tx->request_time_us);
		if (tx->preparation_pending)
		{
			tp_record_timer_sample(link, TP_TIMER_CS, tx->preparation_timer.start_us, tx->request_time_us);
			tx->preparation_pending = 0;
		}
		timer_start(&tx->timer, tx->request_time_us, link->config.timing.n_as_ms);
	}
	if (result != TP_DL_OK)
	{
		tx->state = pending;
		tx->tx_token = 0;
		if (result != TP_DL_BUSY)
		{
			tp_report_error_detail(link, TP_DETAIL_DRIVER);
			tp_tx_complete(link, N_ERROR);
		}
	}
}

//Observe STmin from the previous CF confirmation; keep N_Cs until the next CF is accepted.
/*
*********************************************************************************************************
*                                        tp_tx_prepare_and_request_cf
* Description: Prepare the next ConsecutiveFrame and advance to its submission state.
* Parameters : link : [I/O] Logical channel handle.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_tx_prepare_and_request_cf(can_iso_tp_link_t* link)
{
	struct tp_tx_context_t* tx = &link->physical->tx_context; // Physical transmit lane state.
	uint64_t now_us; // Current monotonic or simulated clock sample in microseconds.
	uint32_t len; // Number of data bytes or desired payload length.
	if (tx->state != TP_TX_CF_WAIT_STMIN)
		return;
	now_us = tp_get_time_us(link);
	if (timer_is_expired(&tx->timer, now_us))
	{
		tp_print_debug_msg(link, TP_MODULE_PRINT "N_Cs performance limit exceeded\n");
		tp_report_error_detail(link, TP_DETAIL_N_CS);
		tp_tx_complete(link, N_ERROR);
		return;
	}

	//STmin applies from the preceding successful CF confirmation, including across BS.
	if (tx->has_cf_confirm && elapsed_us(now_us, tx->last_cf_confirm_us) < tx->peer_stmin_us)
		return;

	len = tp_tx_pack_consecutive_frame(link, &tx->pending_frame, &tx->tx_payload[tx->tx_offset],
		tx->tx_length - tx->tx_offset, tx->tx_sequence_number);

	if (!len)
	{
		tp_report_error_detail(link, TP_DETAIL_INTERNAL);
		tp_tx_complete(link, N_ERROR);
		return;
	}

	//Start the local submit budget; keep N_Cs active until DL accepts the CF.
	now_us = tp_get_time_us(link);
	if (timer_is_expired(&tx->timer, now_us))
	{
		tp_print_debug_msg(link, TP_MODULE_PRINT "N_Cs performance limit exceeded\n");
		tp_report_error_detail(link, TP_DETAIL_N_CS);
		tp_tx_complete(link, N_ERROR);
		return;
	}
	tx->tx_offset += len;
	tx->preparation_timer = tx->timer;
	tx->preparation_pending = 1;
	timer_start(&tx->timer, now_us, submit_timeout_ms(link, link->config.timing.n_as_ms));
	tx->state = TP_TX_CF_WAIT_REQUEST;
	tp_tx_try_request_frame(link);
}

//Start exactly one reserved physical N-SDU, selecting the SF or FF encoding.
/*
*********************************************************************************************************
*                                        tp_tx_start_request
* Description: Initialize a physical transmission and encode its first data frame.
* Parameters : link : [I/O] Logical channel handle.
*              payload : [I] Borrowed N-SDU payload; keep unchanged until final confirmation.
*              size : [I] Payload or storage size in bytes.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_tx_start_request(can_iso_tp_link_t* link, const uint8_t* payload, uint32_t size)
{
	struct tp_tx_context_t* tx = &link->physical->tx_context; // Physical transmit lane state.
	memset(tx, 0, sizeof(*tx));
	tx->tx_payload = payload;
	tx->tx_length = size;

	if (size <= tp_tx_single_frame_max_len(link, TP_PHYSICAL))
	{
		//Single frame
		if (!tp_tx_pack_single_frame(link, &tx->pending_frame, link->config.address.physical_tx_id, payload, size))
		{
			tp_report_error_detail(link, TP_DETAIL_INTERNAL);
			tp_tx_complete(link, N_ERROR);
			return;
		}
		tx->state = TP_TX_SF_WAIT_REQUEST;
	}
	else
	{
		tx->tx_offset = tp_tx_pack_first_frame(link, &tx->pending_frame, payload, size);
		if (!tx->tx_offset)
		{
			tp_report_error_detail(link, TP_DETAIL_INTERNAL);
			tp_tx_complete(link, N_ERROR);
			return;
		}
		tx->tx_sequence_number = 1;
		tx->state = TP_TX_FF_WAIT_REQUEST;
	}
	timer_start(&tx->timer, tp_get_time_us(link), submit_timeout_ms(link, link->config.timing.n_as_ms));
}

//The current TX state determines which protocol or local deadline is active.
/*
*********************************************************************************************************
*                                        tp_tx_process_timer
* Description: Apply physical transmit timeouts and advance separation-time waits.
* Parameters : link : [I/O] Logical channel handle.
*              now_us : [I] Current monotonic time in microseconds.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_tx_process_timer(can_iso_tp_link_t* link, uint64_t now_us)
{
	struct tp_tx_context_t* tx = &link->physical->tx_context; // Physical transmit lane state.
	switch (tx->state)
	{
	case TP_TX_IDLE:
		break;
	case TP_TX_WAIT_FC:
		if (timer_is_expired(&tx->timer, now_us))
			tp_tx_complete(link, N_TIMEOUT_BS);
		break;
	case TP_TX_CF_WAIT_STMIN:
		if (timer_is_expired(&tx->timer, now_us))
		{
			tp_print_debug_msg(link, TP_MODULE_PRINT "N_Cs performance limit exceeded\n");
			tp_report_error_detail(link, TP_DETAIL_N_CS);
			tp_tx_complete(link, N_ERROR);
		}
		break;
	default:
		if (tx->preparation_pending && tx->preparation_timer.deadline_us <= tx->timer.deadline_us && timer_is_expired(&tx->preparation_timer, now_us))
		{
			tp_report_error_detail(link, TP_DETAIL_N_CS);
			tp_tx_complete(link, N_ERROR);
		}
		else if (timer_is_expired(&tx->timer, now_us))
		{
			if (!tp_tx_is_confirm_pending(tx->state))
				tp_report_error_detail(link, TP_DETAIL_SUBMIT_TIMEOUT);
			tp_tx_complete(link, N_TIMEOUT_A);
		}
		break;
	}
}

//Validate FC before use; defer FC received before the matching FF/block-tail CF confirmation.
/*
*********************************************************************************************************
*                                        tp_tx_on_flow_control
* Description: Process a received FC for an active physical send, including eligible early FC
*              handling.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              time_us : [I] Reference event time in microseconds.
*              allow_defer : [I] Nonzero to allow provisional FC processing.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_tx_on_flow_control(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint64_t time_us, uint8_t allow_defer)
{
	struct tp_tx_context_t* tx = &link->physical->tx_context; // Physical transmit lane state.
	uint8_t len = tp_can_dlc_to_length(msg->dlc); // Number of data bytes or desired payload length.
	int extended_padding /* Flag indicating optional extended FD FC padding was received. */ = len > TP_CLASSIC_CAN_DL && msg->id.is_fd &&
		link->config.padding.rx_fc_mode == TP_RX_FC_ALLOW_FD_PADDING &&
		link->config.padding.rx_padding_mode != TP_RX_PADDING_REQUIRE_OPTIMIZED;
	if (len < 3 || (!extended_padding && !tp_rx_short_length_valid(link, len, 3)))
	{
		tp_record_invalid_pdu(link, &link->manager->diagnostics.invalid_fc_length);
		return;
	}
	if (!tp_rx_padding_bytes_valid(link, msg, 3))
	{
		tp_record_invalid_pdu(link, &link->manager->diagnostics.invalid_padding);
		return;
	}

	if (allow_defer && (tp_tx_is_confirm_pending(tx->state) || tx->state == TP_TX_WAIT_FC) &&
		time_us < tx->request_time_us)
	{
		increment_counter(&link->manager->diagnostics.stale_fc);
		return;
	}
	if (extended_padding && allow_defer)
		increment_counter(&link->manager->diagnostics.extended_fc_padding_received);
	if (allow_defer && time_us >= tx->request_time_us && (tx->state == TP_TX_FF_WAIT_CONFIRM ||
		(tx->state == TP_TX_CF_WAIT_CONFIRM && tx->tx_offset < tx->tx_length &&
		tx->peer_block_size && tx->tx_block_count + 1u == tx->peer_block_size)))
	{
		//Keep the first FC time and validate every WAIT interval before compression.
		if (tx->early_fc_timeout)
			return;
		if (!tx->early_fc_valid)
		{
			tx->early_fc_first_us = time_us;
			memset(&tx->early_fc_intervals, 0, sizeof(tx->early_fc_intervals));
		}
		else if (frame_flow_status(&tx->early_fc.msg) == TP_FC_WAIT &&
			interval_exceeded(time_us, tx->early_fc.time_us, link->config.timing.n_bs_ms))
		{
			tx->early_fc_timeout = 1;
			return;
		}
		if (!tx->early_fc_valid || frame_flow_status(&tx->early_fc.msg) == TP_FC_WAIT)
		{
			if (tx->early_fc_valid)
				tp_timer_add_sample(&tx->early_fc_intervals, tx->early_fc.time_us, time_us);
			tx->early_fc.msg = *msg;
			tx->early_fc.time_us = time_us;
			tx->early_fc_valid = 1;
		}
		return;
	}
	//With mixed timestamp sources, the first FC can predate the software confirmation.
	//It must never predate the actual preceding L_Data.req.
	if (tx->state != TP_TX_WAIT_FC)
	{
		increment_counter(&link->manager->diagnostics.unexpected_fc);
		return;
	}
	if (timer_is_expired(&tx->timer, time_us))
	{
		tp_tx_complete(link, N_TIMEOUT_BS);
		return;
	}

	if (allow_defer)
		tp_record_timer_sample(link, TP_TIMER_BS, tx->timer.start_us, time_us);
	switch (frame_flow_status(msg))
	{
	case TP_FC_CTS:
		tx->peer_block_size = msg->data[1];
		tx->tx_block_count = 0;
		//ISO 15765-2:2016/2024, 9.6.5.5: reserved STmin applies to the rest of this N-SDU.
		if (!tp_stmin_valid(msg->data[2]))
		{
			increment_counter(&link->manager->diagnostics.reserved_stmin_received);
			tx->peer_stmin_reserved = 1;
		}
		tx->peer_stmin_us = tx->peer_stmin_reserved ? TP_STMIN_RESERVED_US : tp_stmin_to_us(msg->data[2]);
		timer_start(&tx->timer, time_us, link->config.timing.n_cs_ms);
		tx->state = TP_TX_CF_WAIT_STMIN;
		break;
	case TP_FC_WAIT:
		//N_WFTmax belongs to the receiver. Every received WAIT restarts N_Bs.
		timer_start(&tx->timer, time_us, link->config.timing.n_bs_ms);
		break;
	case TP_FC_OVFLW:
		tp_tx_complete(link, N_BUFFER_OVFLW);
		break;
	default:
		increment_counter(&link->manager->diagnostics.invalid_flow_status);
		tp_tx_complete(link, N_INVALID_FS);
		break;
	}
}

//Only matching DL confirmations reach this handler. Start N_Bs or N_Cs at the actual event time.
/*
*********************************************************************************************************
*                                        tp_tx_on_data_confirm
* Description: Advance or complete the physical TX state machine after a data-frame confirmation.
* Parameters : link : [I/O] Logical channel handle.
*              error : [I] Lower-layer completion status or transport result.
*              time_us : [I] Reference event time in microseconds.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_tx_on_data_confirm(can_iso_tp_link_t* link, int8_t error, uint64_t time_us)
{
	struct tp_tx_context_t* tx = &link->physical->tx_context; // Physical transmit lane state.
	tp_tx_state_t state = tx->state; // Physical transmit state under inspection.
	tp_record_timer_sample(link, TP_TIMER_AS, tx->timer.start_us, time_us);
	//This confirmation consumed the pending driver request.
	tx->tx_token = 0;
	tx->state = TP_TX_IDLE;
	if (error)
	{
		tp_tx_complete(link, N_ERROR);
		return;
	}
	if (state == TP_TX_SF_WAIT_CONFIRM)
	{
		tp_tx_complete(link, N_OK);
		return;
	}
	if (state == TP_TX_CF_WAIT_CONFIRM)
	{
		tx->tx_sequence_number = (tx->tx_sequence_number + 1u) & TP_PCI_SN_MASK;
		tx->tx_block_count++;
		tx->has_cf_confirm = 1;
		tx->last_cf_confirm_us = time_us;
		if (tx->tx_offset == tx->tx_length)
		{
			tp_tx_complete(link, N_OK);
			return;
		}
		tx->state = (tx->peer_block_size && tx->tx_block_count == tx->peer_block_size)
			? TP_TX_WAIT_FC : TP_TX_CF_WAIT_STMIN;
	}
	else
		tx->state = TP_TX_WAIT_FC;

	timer_start(&tx->timer, time_us, tx->state == TP_TX_WAIT_FC ? link->config.timing.n_bs_ms : link->config.timing.n_cs_ms);
	//A WAIT chain prior to confirmation is represented by its last WAIT or first decisive FC.
	if (tx->early_fc_valid && tx->state == TP_TX_WAIT_FC)
	{
		if (tx->early_fc_timeout || interval_exceeded(tx->early_fc_first_us, time_us, link->config.timing.n_bs_ms))
		{
			tp_tx_complete(link, N_TIMEOUT_BS);
			return;
		}
		tp_record_timer_sample(link, TP_TIMER_BS, time_us, tx->early_fc_first_us);
		tp_timer_merge_samples(&link->timing_stats.timer[TP_TIMER_BS], &tx->early_fc_intervals);
		tx->early_fc_valid = 0;
		//All first/intermediate WAIT gaps were checked; permit the chain to extend N_Bs.
		timer_start(&tx->timer, tx->early_fc.time_us, link->config.timing.n_bs_ms);
		tp_tx_on_flow_control(link, &tx->early_fc.msg, tx->early_fc.time_us, 0);
		//A deferred WAIT may already be overdue at the confirmation timestamp.
		if (tx->state == TP_TX_WAIT_FC && timer_is_expired(&tx->timer, time_us))
			tp_tx_complete(link, N_TIMEOUT_BS);
	}
}

//---------------Functional sending task control logic----------------
/*
*********************************************************************************************************
*                                        functional_tx_get_timeout_ms
* Description: Resolve the functional transmission's N_As budget.
* Parameters : link : [I] Logical channel handle.
* Return     : Effective functional N_As timeout in milliseconds.
* Notes      : None.
*********************************************************************************************************
*/
static uint16_t functional_tx_get_timeout_ms(const can_iso_tp_link_t* link)
{
	return link->config.timing.functional_n_as_ms ? link->config.timing.functional_n_as_ms : link->config.timing.n_as_ms;
}

/*
*********************************************************************************************************
*                                        tp_functional_tx_complete
* Description: Complete a functional send and release its independent reservation.
* Parameters : link : [I/O] Logical channel handle.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_functional_tx_complete(can_iso_tp_link_t* link, tp_result_t result)
{
	struct tp_functional_tx_context_t* tx = &link->functional_tx_context; // Independent functional transmit lane state.
	tp_pending_dl_cancel(link, tx->tx_token);
	tx->state = TP_FUNCTIONAL_TX_IDLE;
	tx->tx_token = 0;
	tx_release_request(link, TP_FUNCTIONAL, result);
}

/*
*********************************************************************************************************
*                                        tp_functional_tx_try_request_sf
* Description: Attempt submission of the pending functional SingleFrame.
* Parameters : link : [I/O] Logical channel handle.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_functional_tx_try_request_sf(can_iso_tp_link_t* link)
{
	struct tp_functional_tx_context_t* tx = &link->functional_tx_context; // Independent functional transmit lane state.
	tp_dl_result_t result; // Driver frame submission result.
	if (tx->state != TP_FUNCTIONAL_TX_WAIT_REQUEST)
		return;
	tx->state = TP_FUNCTIONAL_TX_WAIT_CONFIRM;
	result = tp_dl_request_frame(link, &tx->pending_frame, &tx->tx_token, tx->timer.deadline_us, functional_tx_get_timeout_ms(link), &tx->request_time_us, TP_SCHEDULE_FUNCTIONAL);
	if (result == TP_DL_OK)
	{
		tp_record_timer_sample(link, TP_TIMER_FUNCTIONAL_SUBMIT, tx->timer.start_us, tx->request_time_us);
		timer_start(&tx->timer, tx->request_time_us, functional_tx_get_timeout_ms(link));
	}
	else if (result == TP_DL_EXPIRED)
	{
		if (deadline_from_ms(tx->request_time_us, functional_tx_get_timeout_ms(link)) >= tx->timer.deadline_us)
			tp_report_error_detail(link, TP_DETAIL_SUBMIT_TIMEOUT);
		tp_functional_tx_complete(link, N_TIMEOUT_A);
	}
	else if (result != TP_DL_OK)
	{
		tx->state = TP_FUNCTIONAL_TX_WAIT_REQUEST;
		tx->tx_token = 0;
		if (result != TP_DL_BUSY)
		{
			tp_report_error_detail(link, TP_DETAIL_DRIVER);
			tp_functional_tx_complete(link, N_ERROR);
		}
	}
}

//Functional TX owns an independent SF lane; it never borrows the physical TX state.
/*
*********************************************************************************************************
*                                        tp_functional_tx_start_request
* Description: Initialize an independent functional SingleFrame transmission.
* Parameters : link : [I/O] Logical channel handle.
*              payload : [I] Borrowed N-SDU payload; keep unchanged until final confirmation.
*              size : [I] Payload or storage size in bytes.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_functional_tx_start_request(can_iso_tp_link_t* link, const uint8_t* payload, uint32_t size)
{
	struct tp_functional_tx_context_t* tx = &link->functional_tx_context; // Independent functional transmit lane state.
	memset(tx, 0, sizeof(*tx));
	if (!tp_tx_pack_single_frame(link, &tx->pending_frame, link->config.address.functional_tx_id, payload, size))
	{
		tp_report_error_detail(link, TP_DETAIL_INTERNAL);
		tp_functional_tx_complete(link, N_ERROR);
		return;
	}
	timer_start(&tx->timer, tp_get_time_us(link), submit_timeout_ms(link, functional_tx_get_timeout_ms(link)));
	tx->state = TP_FUNCTIONAL_TX_WAIT_REQUEST;
}

//Functional SF uses its own submit and N_As confirmation budget.
/*
*********************************************************************************************************
*                                        tp_functional_tx_process_timer
* Description: Apply the functional submission and confirmation deadlines.
* Parameters : link : [I/O] Logical channel handle.
*              now_us : [I] Current monotonic time in microseconds.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_functional_tx_process_timer(can_iso_tp_link_t* link, uint64_t now_us)
{
	struct tp_functional_tx_context_t* tx = &link->functional_tx_context; // Independent functional transmit lane state.
	if (tx->state != TP_FUNCTIONAL_TX_IDLE && timer_is_expired(&tx->timer, now_us))
	{
		if (tx->state == TP_FUNCTIONAL_TX_WAIT_REQUEST)
			tp_report_error_detail(link, TP_DETAIL_SUBMIT_TIMEOUT);
		tp_functional_tx_complete(link, N_TIMEOUT_A);
	}
}

/*
*********************************************************************************************************
*                                        tp_functional_tx_on_confirm
* Description: Complete the functional send from its driver confirmation.
* Parameters : link : [I/O] Logical channel handle.
*              error : [I] Lower-layer completion status or transport result.
*              time_us : [I] Reference event time in microseconds.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_functional_tx_on_confirm(can_iso_tp_link_t* link, int8_t error, uint64_t time_us)
{
	tp_record_timer_sample(link, TP_TIMER_FUNCTIONAL_AS, link->functional_tx_context.timer.start_us, time_us);
	//A matching confirmation consumes the outstanding request, including failures.
	tp_functional_tx_complete(link, error ? N_ERROR : N_OK);
}
