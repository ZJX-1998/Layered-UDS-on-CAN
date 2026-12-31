/*
*********************************************************************************************************
*                                        Physical receive state machine
* Description : Owns receive reassembly, FC preparation/send, WAIT allowance, N_Ar/N_Br/N_Cr.
*               Delivers N-SDU indications only at the same completion points as V9.
*********************************************************************************************************
*/
#include "can_iso_tp_internal.h"
#include <string.h>

//---------------Physical receiving task control logic----------------
//Complete or reject the current RX transaction, detaching any outstanding FC token.
/*
*********************************************************************************************************
*                                        tp_rx_complete
* Description: Finish a physical reception and release its state with the final result.
* Parameters : link : [I/O] Logical channel handle.
*              result : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_rx_complete(can_iso_tp_link_t* link, tp_result_t result)
{
	struct tp_rx_context_t* rx = &link->physical->rx_context; // Physical receive lane state.
	uint8_t indication_pending = rx->rx_indication_pending; // Saved flag indicating a receive indication is owed.
	uint32_t length = rx->rx_offset; // Length of the N-SDU or associated data range in bytes.
	tp_pending_dl_cancel(link, rx->tx_token);
	rx->state = TP_RX_IDLE;
	rx->tx_token = 0;
	rx->rx_indication_pending = 0;
	rx->early_cf_seen = 0;
	rx->wait_frames_confirmed = 0;
	rx->wait_limit_blocked = 0;
	if (indication_pending && link->config.callbacks.N_USData_indication)
	{
		increment_counter(&link->manager->diagnostics.rx_results[result]);
		link->config.callbacks.N_USData_indication(link, link->config.rx_buffer, length, result);
	}
	else if (!indication_pending && result != N_OK && result != N_CANCELLED && result != N_UNEXP_PDU)
	{
		tp_report_error_detail(link, TP_DETAIL_FC_FAILED);
		//A rejected FF has no payload; still notify the user if its FC fails.
		if (link->config.callbacks.N_USData_indication)
		{
			increment_counter(&link->manager->diagnostics.rx_results[result]);
			link->config.callbacks.N_USData_indication(link, link->config.rx_buffer, 0, result);
		}
	}
}

/*
*********************************************************************************************************
*                                        rx_br_timeout
* Description: Report local N_Br budget exhaustion.
* Parameters : link : [I/O] Logical channel handle.
* Return     : Receive error result selected for the N_Br violation.
* Notes      : None.
*********************************************************************************************************
*/
static tp_result_t rx_br_timeout(can_iso_tp_link_t* link)
{
	tp_report_error_detail(link, TP_DETAIL_N_BR);
	return N_ERROR;
}

/*
*********************************************************************************************************
*                                        rx_wait_overrun
* Description: Report exhaustion of locally permitted WAIT frames.
* Parameters : link : [I/O] Logical channel handle.
* Return     : Receive error result selected for local WAIT exhaustion.
* Notes      : None.
*********************************************************************************************************
*/
static tp_result_t rx_wait_overrun(can_iso_tp_link_t* link)
{
	tp_report_error_detail(link, TP_DETAIL_WFT_OVERRUN);
	return N_WFT_OVRN;
}

/*
*********************************************************************************************************
*                                        rx_readiness_timeout
* Description: Classify the final readiness failure using the WAIT allowance state.
* Parameters : link : [I/O] Logical channel handle.
* Return     : Receive error result corresponding to the failure.
* Notes      : None.
*********************************************************************************************************
*/
static tp_result_t rx_readiness_timeout(can_iso_tp_link_t* link)
{
	return link->physical->rx_context.wait_limit_blocked ?
		rx_wait_overrun(link) : rx_br_timeout(link);
}

//Submit CTS/WAIT/OVFLW without restarting N_Br when the driver reports BUSY.
/*
*********************************************************************************************************
*                                        tp_rx_try_request_fc
* Description: Attempt submission of the prepared FlowControl frame.
* Parameters : link : [I/O] Logical channel handle.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_rx_try_request_fc(can_iso_tp_link_t* link)
{
	struct tp_rx_context_t* rx = &link->physical->rx_context; // Physical receive lane state.
	tp_dl_result_t result; // Driver frame submission result.
	uint64_t deadline_us = rx->timer.deadline_us; // Absolute deadline in the monotonic microsecond clock domain.
	if (rx->preparation_pending)
		deadline_us = min_deadline_us(deadline_us, rx->preparation_timer.deadline_us);
	rx->state = TP_RX_FC_WAIT_CONFIRM;
	result = tp_dl_request_frame(link, &rx->pending_frame, &rx->tx_token, deadline_us, link->config.timing.n_ar_ms, &rx->request_time_us, TP_SCHEDULE_FC);
	if (result == TP_DL_EXPIRED)
	{
		if (deadline_from_ms(rx->request_time_us, link->config.timing.n_ar_ms) < deadline_us)
			tp_rx_complete(link, N_TIMEOUT_A);
		else if (rx->preparation_pending && rx->preparation_timer.deadline_us <= rx->timer.deadline_us)
			tp_rx_complete(link, rx_br_timeout(link));
		else
		{
			tp_report_error_detail(link, TP_DETAIL_SUBMIT_TIMEOUT);
			tp_rx_complete(link, N_TIMEOUT_A);
		}
		return;
	}
	if (result == TP_DL_OK)
	{
		tp_record_timer_sample(link, TP_TIMER_FC_SUBMIT, rx->timer.start_us, rx->request_time_us);
		if (rx->preparation_pending)
		{
			tp_record_timer_sample(link, TP_TIMER_BR, rx->preparation_timer.start_us, rx->request_time_us);
			rx->preparation_pending = 0;
		}
		timer_start(&rx->timer, rx->request_time_us, link->config.timing.n_ar_ms);
	}
	if (result != TP_DL_OK)
	{
		rx->state = TP_RX_FC_WAIT_REQUEST;
		rx->tx_token = 0;
		if (result != TP_DL_BUSY)
		{
			tp_report_error_detail(link, TP_DETAIL_DRIVER);
			tp_rx_complete(link, N_ERROR);
		}
	}
}

//Build the flow-control PDU and start the local submit budget.
/*
*********************************************************************************************************
*                                        rx_prepare_fc_frame
* Description: Construct a pending FC with the chosen FlowStatus and configured FC parameters.
* Parameters : link : [I/O] Logical channel handle.
*              flow_status : [I] FlowControl status to encode.
*              preparation_start_us : [I] Reference time of FC preparation in microseconds.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void rx_prepare_fc_frame(can_iso_tp_link_t* link, tp_flow_status_t flow_status, uint64_t preparation_start_us)
{
	struct tp_rx_context_t* rx = &link->physical->rx_context; // Physical receive lane state.
	struct tp_can_frame_t* msg = &rx->pending_frame; // CAN frame being encoded, copied, submitted or inspected.
	uint64_t now_us; // Current monotonic or simulated clock sample in microseconds.
	memset(msg, 0, sizeof(*msg));
	msg->id = link->config.address.physical_tx_id;
	msg->data[0] = (uint8_t)(TP_PCI_FC | flow_status);
	msg->data[1] = flow_status == TP_FC_CTS ? link->config.flow_control.fc_bs : 0;
	msg->data[2] = flow_status == TP_FC_CTS ? link->config.flow_control.stmin_code : 0;
	//FC is never longer than 8 bytes, also when TX_DL is 64.
	if (!tp_tx_finalize_frame_length(link, msg, 3))
	{
		tp_report_error_detail(link, TP_DETAIL_INTERNAL);
		tp_rx_complete(link, N_ERROR);
		return;
	}
	now_us = tp_get_time_us(link);
	timer_start(&rx->preparation_timer, preparation_start_us, link->config.timing.n_br_ms);
	if (timer_is_expired(&rx->preparation_timer, now_us))
	{
		tp_rx_complete(link, rx_br_timeout(link));
		return;
	}
	rx->preparation_pending = 1;
	rx->wait_limit_blocked = 0;
	rx->early_cf_seen = rx->early_block_complete = 0;
	rx->deferred_rx_result = N_OK;
	timer_start(&rx->timer, now_us, submit_timeout_ms(link, link->config.timing.n_ar_ms));
	rx->state = TP_RX_FC_WAIT_REQUEST;
}

//WAIT is scheduled strictly before the local N_Br deadline.
/*
*********************************************************************************************************
*                                        tp_rx_get_wait_interval_us
* Description: Resolve the interval for local FC.WAIT scheduling.
* Parameters : link : [I] Logical channel handle.
* Return     : WAIT interval in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint64_t tp_rx_get_wait_interval_us(const can_iso_tp_link_t* link)
{
	return link->config.flow_control.fc_wait_interval_ms ?
		(uint64_t)link->config.flow_control.fc_wait_interval_ms * TP_US_PER_MS :
		(uint64_t)link->config.timing.n_br_ms * (TP_US_PER_MS / 2u);
}

//Query optional buffer readiness. WFTmax counts locally confirmed WAIT frames, not peer WAITs.
/*
*********************************************************************************************************
*                                        tp_rx_process_fc_readiness
* Description: Evaluate buffer readiness and prepare CTS, WAIT or failure handling.
* Parameters : link : [I/O] Logical channel handle.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_rx_process_fc_readiness(can_iso_tp_link_t* link)
{
	struct tp_rx_context_t* rx = &link->physical->rx_context; // Physical receive lane state.
	uint64_t now_us /* Current monotonic or simulated clock sample in microseconds. */, wait_interval_us /* Local WAIT scheduling interval in microseconds. */;
	int ready; // Current readiness value returned by the receive callback.
	if (rx->state != TP_RX_WAIT_BUFFER_READY)
		return;
	now_us = tp_get_time_us(link);
	if (timer_is_expired(&rx->timer, now_us))
	{
		tp_print_debug_msg(link, TP_MODULE_PRINT "N_Br performance limit exceeded\n");
		tp_rx_complete(link, rx_readiness_timeout(link));
		return;
	}
	ready = link->config.callbacks.rx_ready ?
		link->config.callbacks.rx_ready(link, rx->rx_length - rx->rx_offset) : 1;
	rx->wait_limit_blocked = ready == 0 && rx->wait_frames_confirmed >= link->config.flow_control.n_wft_max;
	now_us = tp_get_time_us(link);
	if (timer_is_expired(&rx->timer, now_us))
	{
		tp_print_debug_msg(link, TP_MODULE_PRINT "N_Br performance limit exceeded\n");
		tp_rx_complete(link, rx_readiness_timeout(link));
	}
	else if (ready < 0)
		tp_rx_complete(link, N_ERROR);
	else if (ready)
		rx_prepare_fc_frame(link, TP_FC_CTS, rx->timer.start_us);
	else
	{
		//Schedule WAIT before the local N_Br performance deadline_us.
		wait_interval_us = tp_rx_get_wait_interval_us(link);
		if (rx->wait_frames_confirmed < link->config.flow_control.n_wft_max)
		{
			if (elapsed_us(now_us, rx->timer.start_us) >= wait_interval_us)
				rx_prepare_fc_frame(link, TP_FC_WAIT, rx->timer.start_us);
		}
		else if (elapsed_us(now_us, rx->timer.start_us) >= (uint64_t)link->config.timing.n_br_ms * TP_US_PER_MS)
			tp_rx_complete(link, rx_wait_overrun(link));
	}
}

//Enter the FC preparation phase using the FF/previous-block reference timestamp.
/*
*********************************************************************************************************
*                                        rx_start_fc_preparation
* Description: Start the receiver's next FC preparation window.
* Parameters : link : [I/O] Logical channel handle.
*              time_us : [I] Reference event time in microseconds.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void rx_start_fc_preparation(can_iso_tp_link_t* link, uint64_t time_us)
{
	link->physical->rx_context.state = TP_RX_WAIT_BUFFER_READY;
	link->physical->rx_context.wait_limit_blocked = 0;
	timer_start(&link->physical->rx_context.timer, time_us, link->config.timing.n_br_ms);
}

//Evaluate N_Ar/N_Br/N_Cr according to the receive state, with the original reference time.
/*
*********************************************************************************************************
*                                        tp_rx_process_timer
* Description: Apply receive-side preparation, submission and consecutive-frame deadlines.
* Parameters : link : [I/O] Logical channel handle.
*              now_us : [I] Current monotonic time in microseconds.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_rx_process_timer(can_iso_tp_link_t* link, uint64_t now_us)
{
	struct tp_rx_context_t* rx = &link->physical->rx_context; // Physical receive lane state.
	switch (rx->state)
	{
	case TP_RX_WAIT_CF:
		if (timer_is_expired(&rx->timer, now_us))
			tp_rx_complete(link, N_TIMEOUT_CR);
		break;
	case TP_RX_FC_WAIT_REQUEST:
	case TP_RX_FC_WAIT_CONFIRM:
		if (rx->preparation_pending && rx->preparation_timer.deadline_us <= rx->timer.deadline_us && timer_is_expired(&rx->preparation_timer, now_us))
			tp_rx_complete(link, rx_br_timeout(link));
		else if (timer_is_expired(&rx->timer, now_us))
		{
			if (rx->state == TP_RX_FC_WAIT_REQUEST)
				tp_report_error_detail(link, TP_DETAIL_SUBMIT_TIMEOUT);
			tp_rx_complete(link, N_TIMEOUT_A);
		}
		break;
	case TP_RX_WAIT_BUFFER_READY:
		if (timer_is_expired(&rx->timer, now_us))
		{
			tp_print_debug_msg(link, TP_MODULE_PRINT "N_Br performance limit exceeded\n");
			tp_rx_complete(link, rx_readiness_timeout(link));
		}
		break;
	default:
		break;
	}
}

//Validate CF length and SN before advancing reassembly; early CF data is provisional.
/*
*********************************************************************************************************
*                                        rx_on_consecutive_frame
* Description: Validate and reassemble a ConsecutiveFrame in the current receive block.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              time_us : [I] Reference event time in microseconds.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void rx_on_consecutive_frame(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint64_t time_us)
{
	struct tp_rx_context_t* rx = &link->physical->rx_context; // Physical receive lane state.
	uint32_t len; // Number of data bytes or desired payload length.
	uint8_t sn; // ConsecutiveFrame sequence number.
	int early /* Provisional data received before the related confirmation. */ = rx->state == TP_RX_FC_WAIT_CONFIRM && rx->pending_frame.data[0] == (TP_PCI_FC | TP_FC_CTS) &&
		time_us >= rx->request_time_us;
	//The first CF may predate a software CTS confirmation, but not the CTS request.
	if (!early && (rx->state != TP_RX_WAIT_CF || time_us < rx->request_time_us))
	{
		if ((rx->state == TP_RX_WAIT_CF || rx->state == TP_RX_FC_WAIT_CONFIRM) && time_us < rx->request_time_us)
			increment_counter(&link->manager->diagnostics.stale_cf);
		else
			increment_counter(&link->manager->diagnostics.unexpected_cf);
		return;
	}
	if (early && (rx->deferred_rx_result != N_OK || rx->early_block_complete))
	{
		increment_counter(&link->manager->diagnostics.unexpected_cf);
		return;
	}
	if (!tp_rx_validate_cf_length(link, msg, rx->rx_dl, rx->rx_length - rx->rx_offset, &len))
	{
		tp_record_invalid_pdu(link, &link->manager->diagnostics.invalid_cf_length);
		return;
	}
	if (!tp_rx_padding_bytes_valid(link, msg, len + 1u))
	{
		tp_record_invalid_pdu(link, &link->manager->diagnostics.invalid_padding);
		return;
	}

	if (early)
	{
		//Before CTS confirmation, keep the data provisional and defer all upper results.
		if (rx->early_cf_seen && interval_exceeded(time_us, rx->early_cf_time_us, link->config.timing.n_cr_ms))
		{
			rx->deferred_rx_result = N_TIMEOUT_CR;
			return;
		}
	}
	else if (timer_is_expired(&rx->timer, time_us))
	{
		tp_rx_complete(link, N_TIMEOUT_CR);
		return;
	}
	sn = (rx->rx_sequence_number + 1u) & TP_PCI_SN_MASK;
	if (sn != (msg->data[0] & TP_PCI_SN_MASK))
	{
		increment_counter(&link->manager->diagnostics.wrong_sequence_number);
		if (early)
			rx->deferred_rx_result = N_WRONG_SN;
		else
			tp_rx_complete(link, N_WRONG_SN);
		return;
	}
	rx->rx_sequence_number = sn;
	memcpy(&link->config.rx_buffer[rx->rx_offset], &msg->data[1], len);
	rx->rx_offset += len;
	if (early)
	{
		if (rx->early_cf_seen)
			tp_record_timer_sample(link, TP_TIMER_CR, rx->early_cf_time_us, time_us);
		rx->early_cf_seen = 1;
		rx->early_cf_time_us = time_us;
		if (rx->rx_offset < rx->rx_length && link->config.flow_control.fc_bs &&
			++rx->rx_block_count >= link->config.flow_control.fc_bs)
			rx->early_block_complete = 1;
		return;
	}
	tp_record_timer_sample(link, TP_TIMER_CR, rx->timer.start_us, time_us);
	timer_start(&rx->timer, time_us, link->config.timing.n_cr_ms);
	if (rx->rx_offset == rx->rx_length)
		tp_rx_complete(link, N_OK);
	else if (link->config.flow_control.fc_bs && ++rx->rx_block_count >= link->config.flow_control.fc_bs)
	{
		rx->rx_block_count = 0;
		rx_start_fc_preparation(link, time_us);
	}
}

//Only a successful CTS confirmation permits delivery of provisionally received CF payload.
/*
*********************************************************************************************************
*                                        tp_rx_on_fc_confirm
* Description: Process a FlowControl confirmation and advance or finish reception.
* Parameters : link : [I/O] Logical channel handle.
*              error : [I] Lower-layer completion status or transport result.
*              time_us : [I] Reference event time in microseconds.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_rx_on_fc_confirm(can_iso_tp_link_t* link, int8_t error, uint64_t time_us)
{
	struct tp_rx_context_t* rx = &link->physical->rx_context; // Physical receive lane state.
	tp_record_timer_sample(link, TP_TIMER_AR, rx->timer.start_us, time_us);
	rx->tx_token = 0;
	rx->state = TP_RX_IDLE;
	if (error)
		tp_rx_complete(link, N_ERROR);
	else if (rx->pending_frame.data[0] == (TP_PCI_FC | TP_FC_WAIT))
	{
		//Count only successfully transmitted WAIT frames.
		rx->wait_frames_confirmed++;
		rx_start_fc_preparation(link, time_us);
	}
	else if (rx->pending_frame.data[0] == (TP_PCI_FC | TP_FC_CTS))
	{
		uint64_t reference_us = rx->early_cf_seen ? rx->early_cf_time_us : time_us; // Reference time used to calculate the relevant deadline.
		rx->wait_frames_confirmed = 0;
		rx->state = TP_RX_WAIT_CF;
		timer_start(&rx->timer, reference_us, link->config.timing.n_cr_ms);
		if (rx->deferred_rx_result != N_OK)
			tp_rx_complete(link, rx->deferred_rx_result);
		else if (rx->rx_offset == rx->rx_length)
			tp_rx_complete(link, N_OK);
		else if (rx->early_block_complete)
		{
			rx->rx_block_count = 0;
			//The last accepted CF is the N_Br reference even if CTS confirmation arrived later.
			rx_start_fc_preparation(link, reference_us);
			if (timer_is_expired(&rx->timer, time_us))
				tp_rx_complete(link, rx_br_timeout(link));
		}
		else if (timer_is_expired(&rx->timer, time_us))
			tp_rx_complete(link, N_TIMEOUT_CR);
		rx->early_cf_seen = rx->early_block_complete = 0;
		rx->deferred_rx_result = N_OK;
	}
	else
		tp_rx_complete(link, N_OK); //FC.OVFLW; no N_USData_FF_indication was issued.
}

//Decode a standalone SF; report only a valid complete payload.
/*
*********************************************************************************************************
*                                        rx_on_single_frame
* Description: Validate and deliver a complete SingleFrame N-SDU.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void rx_on_single_frame(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg)
{
	uint8_t offset; // Byte offset into the structure, buffer or payload.
	uint8_t len = tp_rx_decode_single_frame(link, msg, &offset); // Number of data bytes or desired payload length.
	if (!len)
	{
		tp_record_invalid_pdu(link, &link->manager->diagnostics.invalid_sf_dl);
		return;
	}
	if (!tp_rx_padding_bytes_valid(link, msg, (uint32_t)offset + len))
	{
		tp_record_invalid_pdu(link, &link->manager->diagnostics.invalid_padding);
		return;
	}
	if (link->physical->rx_context.state != TP_RX_IDLE)
		tp_rx_complete(link, N_UNEXP_PDU);
	if (link->config.callbacks.N_USData_indication)
	{
		increment_counter(&link->manager->diagnostics.rx_results[N_OK]);
		link->config.callbacks.N_USData_indication(link, &msg->data[offset], len, N_OK);
	}
}

//Validate FF, check RX storage capacity and prepare the receiver flow-control response.
/*
*********************************************************************************************************
*                                        rx_on_first_frame
* Description: Validate a FirstFrame, initialize reassembly and start FC preparation.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              time_us : [I] Reference event time in microseconds.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static void rx_on_first_frame(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint64_t time_us)
{
	struct tp_rx_context_t* rx = &link->physical->rx_context; // Physical receive lane state.
	uint8_t offset /* Byte offset into the structure, buffer or payload. */, frame_len /* CAN frame data-field length in bytes. */;
	uint32_t total_len = tp_rx_decode_first_frame(msg, &offset, &frame_len); // Total announced N-SDU length.
	if (!total_len)
	{
		tp_record_invalid_pdu(link, &link->manager->diagnostics.invalid_ff_dl);
		return;
	}

	if (rx->state != TP_RX_IDLE)
		tp_rx_complete(link, N_UNEXP_PDU);

	memset(rx, 0, sizeof(*rx));
	rx->rx_length = total_len;
	rx->rx_dl = frame_len;
	if (total_len > link->config.rx_buffer_capacity)
	{
		//Permanent buffer shortage: FC.OVFLW, never FC.WAIT.
		//No FF indication was issued. Report local resource failure separately.
		increment_counter(&link->manager->diagnostics.rx_buffer_overflows);
		tp_report_error_detail(link, TP_DETAIL_RX_BUFFER_OVERFLOW);
		rx_prepare_fc_frame(link, TP_FC_OVFLW, time_us);
		return;
	}

	rx->rx_offset = frame_len - offset;
	memcpy(link->config.rx_buffer, &msg->data[offset], rx->rx_offset);
	rx->rx_indication_pending = 1;
	rx_start_fc_preparation(link, time_us);
	if (link->config.callbacks.N_USData_FF_indication)
		link->config.callbacks.N_USData_FF_indication(link, total_len);
}

//Dispatch an admitted non-FC frame to the receive state machine.
/*
*********************************************************************************************************
*                                        tp_rx_on_frame
* Description: Dispatch incoming SF, FF and CF PDUs to the physical receive state machine.
* Parameters : link : [I/O] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              time_us : [I] Reference event time in microseconds.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_rx_on_frame(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint64_t time_us)
{
	switch (frame_pci_type(msg))
	{
	case TP_PCI_SF:
		rx_on_single_frame(link, msg);
		break;
	case TP_PCI_FF:
		rx_on_first_frame(link, msg, time_us);
		break;
	case TP_PCI_CF:
		rx_on_consecutive_frame(link, msg, time_us);
		break;
	default:
		tp_record_invalid_pdu(link, &link->manager->diagnostics.invalid_pci);
		break;
	}
}
