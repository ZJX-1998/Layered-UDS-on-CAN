/*
*********************************************************************************************************
*                                        Public ABI introspection
* Description : Reports actual compiler-derived layout and storage sizes to DLL consumers.
*********************************************************************************************************
*/
#include "can_iso_tp_internal.h"
#include <string.h>

//Return this binary configuration and the actual sizes/alignments of opaque caller-owned objects.
/*
*********************************************************************************************************
*                                        can_iso_tp_get_abi_info
* Description: Report the binary interface version, structure sizes, alignments and compiled
*              capacities.
* Parameters : info : [O] Destination for runtime ABI information.
*              info_size : [I] Available size of the ABI information buffer in bytes.
* Return     : TP_STATUS_OK on success; TP_STATUS_INVALID_PARAM for an invalid output buffer.
* Notes      : Query before allocating opaque storage or marshaling structures.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_get_abi_info(struct tp_abi_info_t* info, size_t info_size)
{
	if (!info || info_size < sizeof(*info))
		return TP_STATUS_INVALID_PARAM;
	memset(info, 0, sizeof(*info));
	info->abi_version = TP_ABI_VERSION;
	info->version_major = TP_VERSION_MAJOR;
	info->version_minor = TP_VERSION_MINOR;
	info->version_patch = TP_VERSION_PATCH;
	info->pointer_size = sizeof(void*);
	info->can_frame_size = sizeof(struct tp_can_frame_t);
	info->manager_size = sizeof(can_iso_tp_manager_t);
	info->manager_alignment = _Alignof(can_iso_tp_manager_t);
	info->link_size = sizeof(can_iso_tp_link_t);
	info->link_alignment = _Alignof(can_iso_tp_link_t);
	info->physical_size = sizeof(struct can_iso_tp_physical_t);
	info->physical_alignment = _Alignof(struct can_iso_tp_physical_t);
	info->channel_config_size = sizeof(struct can_iso_tp_init_t);
	info->manager_config_size = sizeof(struct can_iso_tp_manager_init_t);
	info->max_channels = ISO_TP_MAX_CHANNELS;
	info->max_events = ISO_TP_MAX_EVENTS;
	info->max_pending_dl = ISO_TP_MAX_PENDING_DL;
#ifdef SUPPORT_CAN_FD
	info->supports_can_fd = 1;
#endif
	return TP_STATUS_OK;
}

//Explicit compiler-derived layouts for native and managed callers.
// Record offset and size for member [I] of structure type [I].
#define TP_ABI_MEMBER(type, member) \
	layout->offset[layout->member_count] = (uint32_t)offsetof(struct type, member); \
	layout->member_size[layout->member_count++] = (uint32_t)sizeof(((struct type*)0)->member)
// Initialize the layout report for structure type [I].
#define TP_ABI_STRUCT(type) \
	layout->size = (uint32_t)sizeof(struct type); \
	layout->alignment = (uint32_t)_Alignof(struct type)

//Use compiler offsetof/sizeof; member entries follow the header declaration order.
/*
*********************************************************************************************************
*                                        can_iso_tp_get_abi_layout
* Description: Report the size, alignment and member offsets of a selected public structure.
* Parameters : type : [I] Public ABI structure selector.
*              layout : [O] Destination for the structure layout report.
*              layout_size : [I] Available size of the layout buffer in bytes.
* Return     : TP_STATUS_OK on success; TP_STATUS_INVALID_PARAM for an unsupported type or invalid
*              output buffer.
* Notes      : Members are listed in declaration order.
*********************************************************************************************************
*/
tp_status_t TP_CALL can_iso_tp_get_abi_layout(tp_abi_type_t type, struct tp_abi_layout_t* layout, size_t layout_size)
{
	if (!layout || layout_size < sizeof(*layout))
		return TP_STATUS_INVALID_PARAM;
	memset(layout, 0, sizeof(*layout));
	switch (type)
	{
	case TP_ABI_CAN_ID:
		TP_ABI_STRUCT(tp_can_id_t);
		TP_ABI_MEMBER(tp_can_id_t, id);
		TP_ABI_MEMBER(tp_can_id_t, is_extended);
		TP_ABI_MEMBER(tp_can_id_t, is_fd);
		TP_ABI_MEMBER(tp_can_id_t, is_remote);
		TP_ABI_MEMBER(tp_can_id_t, reserved);
		break;
	case TP_ABI_CAN_FRAME:
		TP_ABI_STRUCT(tp_can_frame_t);
		TP_ABI_MEMBER(tp_can_frame_t, id);
		TP_ABI_MEMBER(tp_can_frame_t, dlc);
		TP_ABI_MEMBER(tp_can_frame_t, data);
		break;
	case TP_ABI_ADDRESS:
		TP_ABI_STRUCT(tp_address_config_t);
		TP_ABI_MEMBER(tp_address_config_t, physical_tx_id);
		TP_ABI_MEMBER(tp_address_config_t, physical_rx_id);
		TP_ABI_MEMBER(tp_address_config_t, functional_tx_id);
		TP_ABI_MEMBER(tp_address_config_t, channel_mode);
		break;
	case TP_ABI_CALLBACKS:
		TP_ABI_STRUCT(tp_callback_config_t);
		TP_ABI_MEMBER(tp_callback_config_t, N_USData_indication);
		TP_ABI_MEMBER(tp_callback_config_t, N_USData_confirm);
		TP_ABI_MEMBER(tp_callback_config_t, N_USData_FF_indication);
		TP_ABI_MEMBER(tp_callback_config_t, print_debug);
		TP_ABI_MEMBER(tp_callback_config_t, rx_ready);
		TP_ABI_MEMBER(tp_callback_config_t, report_error);
		break;
	case TP_ABI_TIMING_CONFIG:
		TP_ABI_STRUCT(tp_timing_config_t);
		TP_ABI_MEMBER(tp_timing_config_t, n_as_ms);
		TP_ABI_MEMBER(tp_timing_config_t, n_ar_ms);
		TP_ABI_MEMBER(tp_timing_config_t, n_bs_ms);
		TP_ABI_MEMBER(tp_timing_config_t, n_br_ms);
		TP_ABI_MEMBER(tp_timing_config_t, n_cs_ms);
		TP_ABI_MEMBER(tp_timing_config_t, n_cr_ms);
		TP_ABI_MEMBER(tp_timing_config_t, submit_timeout_ms);
		TP_ABI_MEMBER(tp_timing_config_t, functional_n_as_ms);
		break;
	case TP_ABI_FLOW_CONTROL:
		TP_ABI_STRUCT(tp_flow_control_config_t);
		TP_ABI_MEMBER(tp_flow_control_config_t, fc_wait_interval_ms);
		TP_ABI_MEMBER(tp_flow_control_config_t, n_wft_max);
		TP_ABI_MEMBER(tp_flow_control_config_t, fc_bs);
		TP_ABI_MEMBER(tp_flow_control_config_t, stmin_code);
		TP_ABI_MEMBER(tp_flow_control_config_t, tx_dlc);
		break;
	case TP_ABI_PADDING:
		TP_ABI_STRUCT(tp_padding_config_t);
		TP_ABI_MEMBER(tp_padding_config_t, rx_padding_mode);
		TP_ABI_MEMBER(tp_padding_config_t, rx_fc_mode);
		TP_ABI_MEMBER(tp_padding_config_t, rx_padding_content);
		TP_ABI_MEMBER(tp_padding_config_t, tx_padding_mode);
		TP_ABI_MEMBER(tp_padding_config_t, padding_byte);
		TP_ABI_MEMBER(tp_padding_config_t, rx_padding_byte);
		break;
	case TP_ABI_CHANNEL_CONFIG:
		TP_ABI_STRUCT(can_iso_tp_init_t);
		TP_ABI_MEMBER(can_iso_tp_init_t, user_context);
		TP_ABI_MEMBER(can_iso_tp_init_t, address);
		TP_ABI_MEMBER(can_iso_tp_init_t, callbacks);
		TP_ABI_MEMBER(can_iso_tp_init_t, timing);
		TP_ABI_MEMBER(can_iso_tp_init_t, flow_control);
		TP_ABI_MEMBER(can_iso_tp_init_t, padding);
		TP_ABI_MEMBER(can_iso_tp_init_t, rx_buffer);
		TP_ABI_MEMBER(can_iso_tp_init_t, rx_buffer_capacity);
		break;
	case TP_ABI_SCHEDULER:
		TP_ABI_STRUCT(tp_scheduler_config_t);
		TP_ABI_MEMBER(tp_scheduler_config_t, retry_interval_us);
		TP_ABI_MEMBER(tp_scheduler_config_t, priority_burst_limit);
		TP_ABI_MEMBER(tp_scheduler_config_t, dispatch_mode);
		break;
	case TP_ABI_MANAGER_CONFIG:
		TP_ABI_STRUCT(can_iso_tp_manager_init_t);
		TP_ABI_MEMBER(can_iso_tp_manager_init_t, user_context);
		TP_ABI_MEMBER(can_iso_tp_manager_init_t, get_time_us);
		TP_ABI_MEMBER(can_iso_tp_manager_init_t, L_Data_request);
		TP_ABI_MEMBER(can_iso_tp_manager_init_t, wake_worker);
		TP_ABI_MEMBER(can_iso_tp_manager_init_t, scheduler);
		break;
	case TP_ABI_TIMING_SAMPLE:
		TP_ABI_STRUCT(can_iso_tp_timing_t);
		TP_ABI_MEMBER(can_iso_tp_timing_t, last_us);
		TP_ABI_MEMBER(can_iso_tp_timing_t, max_us);
		TP_ABI_MEMBER(can_iso_tp_timing_t, samples);
		TP_ABI_MEMBER(can_iso_tp_timing_t, timestamp_overlap_samples);
		break;
	case TP_ABI_TIMING_STATS:
		TP_ABI_STRUCT(can_iso_tp_timing_stats_t);
		TP_ABI_MEMBER(can_iso_tp_timing_stats_t, timer);
		TP_ABI_MEMBER(can_iso_tp_timing_stats_t, snapshot_time_us);
		break;
	case TP_ABI_DIAGNOSTICS:
		TP_ABI_STRUCT(tp_diagnostics_t);
		TP_ABI_MEMBER(tp_diagnostics_t, event_queue_peak);
		TP_ABI_MEMBER(tp_diagnostics_t, event_overflows);
		TP_ABI_MEMBER(tp_diagnostics_t, clock_faults);
		TP_ABI_MEMBER(tp_diagnostics_t, invalid_timestamps);
		TP_ABI_MEMBER(tp_diagnostics_t, discarded_events);
		TP_ABI_MEMBER(tp_diagnostics_t, dl_events_rejected);
		TP_ABI_MEMBER(tp_diagnostics_t, unmatched_confirmations);
		TP_ABI_MEMBER(tp_diagnostics_t, ignored_pdus);
		TP_ABI_MEMBER(tp_diagnostics_t, unexpected_fc);
		TP_ABI_MEMBER(tp_diagnostics_t, unexpected_cf);
		TP_ABI_MEMBER(tp_diagnostics_t, stale_fc);
		TP_ABI_MEMBER(tp_diagnostics_t, stale_cf);
		TP_ABI_MEMBER(tp_diagnostics_t, extended_fc_padding_received);
		TP_ABI_MEMBER(tp_diagnostics_t, invalid_pci);
		TP_ABI_MEMBER(tp_diagnostics_t, invalid_sf_dl);
		TP_ABI_MEMBER(tp_diagnostics_t, invalid_ff_dl);
		TP_ABI_MEMBER(tp_diagnostics_t, invalid_cf_length);
		TP_ABI_MEMBER(tp_diagnostics_t, invalid_fc_length);
		TP_ABI_MEMBER(tp_diagnostics_t, invalid_padding);
		TP_ABI_MEMBER(tp_diagnostics_t, wrong_sequence_number);
		TP_ABI_MEMBER(tp_diagnostics_t, invalid_flow_status);
		TP_ABI_MEMBER(tp_diagnostics_t, reserved_stmin_received);
		TP_ABI_MEMBER(tp_diagnostics_t, rx_buffer_overflows);
		TP_ABI_MEMBER(tp_diagnostics_t, stop_requests);
		TP_ABI_MEMBER(tp_diagnostics_t, dl_pending_confirmations);
		TP_ABI_MEMBER(tp_diagnostics_t, dl_cancelled_confirmations);
		TP_ABI_MEMBER(tp_diagnostics_t, dl_late_confirmations);
		TP_ABI_MEMBER(tp_diagnostics_t, dl_confirmations_received);
		TP_ABI_MEMBER(tp_diagnostics_t, dl_abandoned_confirmations);
		TP_ABI_MEMBER(tp_diagnostics_t, dl_tracking_full);
		TP_ABI_MEMBER(tp_diagnostics_t, stop_timeouts);
		TP_ABI_MEMBER(tp_diagnostics_t, dl_accepted);
		TP_ABI_MEMBER(tp_diagnostics_t, dl_busy);
		TP_ABI_MEMBER(tp_diagnostics_t, dl_errors);
		TP_ABI_MEMBER(tp_diagnostics_t, dl_expired);
		TP_ABI_MEMBER(tp_diagnostics_t, tx_results);
		TP_ABI_MEMBER(tp_diagnostics_t, rx_results);
		TP_ABI_MEMBER(tp_diagnostics_t, error_details);
		TP_ABI_MEMBER(tp_diagnostics_t, snapshot_time_us);
		break;
	case TP_ABI_INFO:
		TP_ABI_STRUCT(tp_abi_info_t);
		TP_ABI_MEMBER(tp_abi_info_t, abi_version);
		TP_ABI_MEMBER(tp_abi_info_t, version_major);
		TP_ABI_MEMBER(tp_abi_info_t, version_minor);
		TP_ABI_MEMBER(tp_abi_info_t, version_patch);
		TP_ABI_MEMBER(tp_abi_info_t, pointer_size);
		TP_ABI_MEMBER(tp_abi_info_t, can_frame_size);
		TP_ABI_MEMBER(tp_abi_info_t, manager_size);
		TP_ABI_MEMBER(tp_abi_info_t, manager_alignment);
		TP_ABI_MEMBER(tp_abi_info_t, link_size);
		TP_ABI_MEMBER(tp_abi_info_t, link_alignment);
		TP_ABI_MEMBER(tp_abi_info_t, physical_size);
		TP_ABI_MEMBER(tp_abi_info_t, physical_alignment);
		TP_ABI_MEMBER(tp_abi_info_t, channel_config_size);
		TP_ABI_MEMBER(tp_abi_info_t, manager_config_size);
		TP_ABI_MEMBER(tp_abi_info_t, max_channels);
		TP_ABI_MEMBER(tp_abi_info_t, max_events);
		TP_ABI_MEMBER(tp_abi_info_t, max_pending_dl);
		TP_ABI_MEMBER(tp_abi_info_t, supports_can_fd);
		break;
	default:
		return TP_STATUS_INVALID_PARAM;
	}
	return TP_STATUS_OK;
}
#undef TP_ABI_MEMBER
#undef TP_ABI_STRUCT
