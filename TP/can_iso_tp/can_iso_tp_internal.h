/*
*********************************************************************************************************
*                                        can_iso_tp_internal.h
* Description: Internal shared helpers and cross-module declarations.
*********************************************************************************************************
*/
#ifndef CAN_ISO_TP_INTERNAL_H
// Include guard for this header.
#define CAN_ISO_TP_INTERNAL_H

#include "can_iso_tp_private.h"

//Internal cross-module calls are never DLL exports.
#if defined(__GNUC__) || defined(__clang__)
#if !defined(_WIN32)
// Hide implementation-only symbols from the shared library interface.
#define TP_INTERNAL __attribute__((visibility("hidden")))
#else
// No special internal visibility attribute is needed for this build.
#define TP_INTERNAL
#endif
#else
// No special internal visibility attribute is needed for this build.
#define TP_INTERNAL
#endif

// Marker identifying initialized link storage.
#define TP_LINK_INIT_MAGIC ((unsigned int)0x74185295)
// Check link [I] for a non-null initialized link.
#define TP_LINK_IS_INITIALIZED(link) ((link) && (link)->init_magic == TP_LINK_INIT_MAGIC)
// Marker identifying initialized manager storage.
#define TP_MANAGER_INIT_MAGIC ((unsigned int)0x74185296)
// Check manager [I] for a non-null initialized manager.
#define TP_MANAGER_IS_INITIALIZED(manager) ((manager) && (manager)->init_magic == TP_MANAGER_INIT_MAGIC)
// Prefix attached to module debug messages.
#define TP_MODULE_PRINT "can_iso_tp: "

//Small shared helpers remain inline to avoid adding call overhead on hot paths.
/*
*********************************************************************************************************
*                                        can_id_equal
* Description: Compare the identifier and frame-format attributes of two CAN addresses.
* Parameters : a : [I] First operand or storage range.
*              b : [I] Second operand or storage range.
* Return     : 1 if equal; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static inline int can_id_equal(struct tp_can_id_t a, struct tp_can_id_t b)
{
	return a.id == b.id && a.is_extended == b.is_extended &&
		a.is_fd == b.is_fd && a.is_remote == b.is_remote;
}

/*
*********************************************************************************************************
*                                        frame_pci_type
* Description: Extract the PCI type from the high nibble of the first data byte.
* Parameters : msg : [I] CAN frame associated with the operation.
* Return     : Encoded PCI type.
* Notes      : None.
*********************************************************************************************************
*/
static inline tp_pci_type_t frame_pci_type(const struct tp_can_frame_t* msg)
{
	return (tp_pci_type_t)(msg->data[0] & TP_PCI_TYPE_MASK);
}

/*
*********************************************************************************************************
*                                        frame_flow_status
* Description: Extract FlowStatus from the low nibble of the FC PCI byte.
* Parameters : msg : [I] CAN frame associated with the operation.
* Return     : Decoded flow status.
* Notes      : None.
*********************************************************************************************************
*/
static inline tp_flow_status_t frame_flow_status(const struct tp_can_frame_t* msg)
{
	return (tp_flow_status_t)(msg->data[0] & TP_PCI_FS_MASK);
}

/*
*********************************************************************************************************
*                                        elapsed_us
* Description: Compute the nonnegative elapsed time between two timestamps.
* Parameters : now_us : [I] Current monotonic time in microseconds.
*              start_us : [I] Reference start time in microseconds.
* Return     : Elapsed microseconds, clamped to zero for reversed timestamps.
* Notes      : None.
*********************************************************************************************************
*/
static inline uint64_t elapsed_us(uint64_t now_us, uint64_t start_us)
{
	//A queued event can precede the actual request time.
	return now_us >= start_us ? now_us - start_us : 0;
}

/*
*********************************************************************************************************
*                                        interval_exceeded
* Description: Check whether the elapsed time strictly exceeds a millisecond budget.
* Parameters : now_us : [I] Current monotonic time in microseconds.
*              start_us : [I] Reference start time in microseconds.
*              timeout_ms : [I] Time budget in milliseconds.
* Return     : 1 if exceeded; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static inline int interval_exceeded(uint64_t now_us, uint64_t start_us, uint16_t timeout_ms)
{
	return elapsed_us(now_us, start_us) > (uint64_t)timeout_ms * TP_US_PER_MS;
}

/*
*********************************************************************************************************
*                                        add_us
* Description: Add a duration to a timestamp with saturation.
* Parameters : start_us : [I] Reference start time in microseconds.
*              duration_us : [I] Duration in microseconds.
* Return     : The sum, or UINT64_MAX on overflow.
* Notes      : None.
*********************************************************************************************************
*/
static inline uint64_t add_us(uint64_t start_us, uint64_t duration_us)
{
	return UINT64_MAX - start_us < duration_us ? UINT64_MAX : start_us + duration_us;
}

/*
*********************************************************************************************************
*                                        deadline_from_ms
* Description: Convert a millisecond time budget into an absolute microsecond deadline.
* Parameters : start_us : [I] Reference start time in microseconds.
*              time_ms : [I] Duration in milliseconds.
* Return     : Saturating absolute deadline.
* Notes      : None.
*********************************************************************************************************
*/
static inline uint64_t deadline_from_ms(uint64_t start_us, uint16_t time_ms)
{
	return add_us(start_us, (uint64_t)time_ms * TP_US_PER_MS);
}

/*
*********************************************************************************************************
*                                        timer_start
* Description: Record the reference time and absolute deadline of a timer.
* Parameters : timer : [O] Timer object or measurement category.
*              start_us : [I] Reference start time in microseconds.
*              timeout_ms : [I] Time budget in milliseconds.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static inline void timer_start(struct tp_timer_t* timer, uint64_t start_us, uint16_t timeout_ms)
{
	timer->start_us = start_us;
	timer->deadline_us = deadline_from_ms(start_us, timeout_ms);
}

/*
*********************************************************************************************************
*                                        timer_is_expired
* Description: Test whether the current time lies strictly beyond the timer deadline.
* Parameters : timer : [I] Timer object or measurement category.
*              now_us : [I] Current monotonic time in microseconds.
* Return     : 1 if expired; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static inline int timer_is_expired(const struct tp_timer_t* timer, uint64_t now_us)
{
	return now_us > timer->deadline_us;
}

/*
*********************************************************************************************************
*                                        min_deadline_us
* Description: Choose the earlier of two scheduling deadlines.
* Parameters : a : [I] First operand or storage range.
*              b : [I] Second operand or storage range.
* Return     : The smaller deadline.
* Notes      : None.
*********************************************************************************************************
*/
static inline uint64_t min_deadline_us(uint64_t a, uint64_t b)
{
	return a < b ? a : b;
}

/*
*********************************************************************************************************
*                                        increment_counter
* Description: Increment a diagnostic counter without wrapping.
* Parameters : counter : [I/O] Saturating or atomic counter.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
static inline void increment_counter(uint32_t* counter)
{
	if (*counter < UINT32_MAX)
		++*counter;
}

/*
*********************************************************************************************************
*                                        submit_timeout_ms
* Description: Resolve the channel-specific driver submission budget.
* Parameters : link : [I] Logical channel handle.
*              fallback : [I] Fallback submission budget in milliseconds.
* Return     : Configured budget, or the supplied fallback in milliseconds.
* Notes      : None.
*********************************************************************************************************
*/
static inline uint16_t submit_timeout_ms(const can_iso_tp_link_t* link, uint16_t fallback)
{
	return link->config.timing.submit_timeout_ms ? link->config.timing.submit_timeout_ms : fallback;
}

/*
*********************************************************************************************************
*                                        channel_has_physical
* Description: Check whether the configured channel enables physical transport.
* Parameters : init : [I] Initialization settings.
* Return     : 1 if enabled; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static inline int channel_has_physical(const struct can_iso_tp_init_t* init)
{
	return init->address.channel_mode == TP_CHANNEL_PHYSICAL_ONLY || init->address.channel_mode == TP_CHANNEL_PHYSICAL_AND_FUNCTIONAL;
}

/*
*********************************************************************************************************
*                                        channel_has_functional
* Description: Check whether the configured channel enables functional transmission.
* Parameters : init : [I] Initialization settings.
* Return     : 1 if enabled; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
static inline int channel_has_functional(const struct can_iso_tp_init_t* init)
{
	return init->address.channel_mode == TP_CHANNEL_FUNCTIONAL_ONLY || init->address.channel_mode == TP_CHANNEL_PHYSICAL_AND_FUNCTIONAL;
}

//Frame codec (no protocol state mutation).
/*
*********************************************************************************************************
*                                        tp_can_dlc_to_length
* Description: Convert a CAN data length code into its wire payload length.
* Parameters : dlc : [I] CAN data length code.
* Return     : Payload byte count, or zero for an unsupported code.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint8_t tp_can_dlc_to_length(uint8_t dlc);
/*
*********************************************************************************************************
*                                        tp_can_id_valid
* Description: Validate a CAN identifier and its format attributes.
* Parameters : id : [I] CAN identifier and frame-format bits.
* Return     : 1 if valid; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_can_id_valid(struct tp_can_id_t id);
/*
*********************************************************************************************************
*                                        tp_can_frame_valid
* Description: Validate CAN frame metadata and DLC against the supported frame format.
* Parameters : msg : [I] CAN frame associated with the operation.
* Return     : 1 if valid; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_can_frame_valid(const struct tp_can_frame_t* msg);
/*
*********************************************************************************************************
*                                        tp_can_frame_equal
* Description: Compare two CAN frames, including the bytes represented by the DLC.
* Parameters : a : [I] First operand or storage range.
*              b : [I] Second operand or storage range.
* Return     : 1 if equal; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_can_frame_equal(const struct tp_can_frame_t* a, const struct tp_can_frame_t* b);
/*
*********************************************************************************************************
*                                        tp_tx_single_frame_max_len
* Description: Determine the maximum N-SDU length for a single frame on the selected lane.
* Parameters : link : [I] Logical channel handle.
*              addressing_type : [I] Physical or functional addressing lane.
* Return     : Maximum payload size in bytes.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint8_t tp_tx_single_frame_max_len(const can_iso_tp_link_t* link, tp_addressing_type_t addressing_type);
/*
*********************************************************************************************************
*                                        tp_tx_finalize_frame_length
* Description: Set the transmitted DLC and write any required padding bytes.
* Parameters : link : [I] Logical channel handle.
*              msg : [I/O] CAN frame associated with the operation.
*              len : [I] Byte count of the relevant data.
* Return     : 1 on success; 0 if the length cannot be represented.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_tx_finalize_frame_length(const can_iso_tp_link_t* link, struct tp_can_frame_t* msg, uint32_t len);
/*
*********************************************************************************************************
*                                        tp_rx_short_length_valid
* Description: Check a received short frame against the configured DLC and padding policy.
* Parameters : link : [I] Logical channel handle.
*              frame_len : [I] CAN data-field length in bytes.
*              required : [I] Required byte count.
* Return     : 1 if valid; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_rx_short_length_valid(const can_iso_tp_link_t* link, uint8_t frame_len, uint32_t required);
/*
*********************************************************************************************************
*                                        tp_rx_padding_bytes_valid
* Description: Check optional received padding content beyond the meaningful data bytes.
* Parameters : link : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              used_len : [I] Number of meaningful frame bytes before padding.
* Return     : 1 if accepted; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_rx_padding_bytes_valid(const can_iso_tp_link_t* link, const struct tp_can_frame_t* msg,
	uint32_t used_len);
/*
*********************************************************************************************************
*                                        tp_tx_pack_single_frame
* Description: Encode the N-SDU as a normal-addressed SingleFrame.
* Parameters : link : [I] Logical channel handle.
*              msg : [O] Destination for the encoded CAN frame.
*              id : [I] CAN identifier and frame-format bits.
*              payload : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
* Return     : 1 on success; 0 if it cannot be encoded.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_tx_pack_single_frame(const can_iso_tp_link_t* link, struct tp_can_frame_t* msg,
	struct tp_can_id_t id, const uint8_t* payload, uint32_t size);
/*
*********************************************************************************************************
*                                        tp_tx_pack_first_frame
* Description: Encode a FirstFrame using the appropriate 12-bit or extended length field.
* Parameters : link : [I] Logical channel handle.
*              msg : [O] Destination for the encoded CAN frame.
*              payload : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
* Return     : Number of N-SDU bytes packed, or zero on failure.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint32_t tp_tx_pack_first_frame(const can_iso_tp_link_t* link, struct tp_can_frame_t* msg,
	const uint8_t* payload, uint32_t size);
/*
*********************************************************************************************************
*                                        tp_tx_pack_consecutive_frame
* Description: Encode the next ConsecutiveFrame with the supplied sequence number.
* Parameters : link : [I] Logical channel handle.
*              msg : [O] Destination for the encoded CAN frame.
*              payload : [I] N-SDU payload bytes.
*              remaining : [I] Number of remaining N-SDU bytes.
*              sn : [I] Four-bit ConsecutiveFrame sequence number.
* Return     : Number of N-SDU bytes packed, or zero on failure.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint32_t tp_tx_pack_consecutive_frame(const can_iso_tp_link_t* link, struct tp_can_frame_t* msg,
	const uint8_t* payload, uint32_t remaining, uint8_t sn);
/*
*********************************************************************************************************
*                                        tp_rx_decode_single_frame
* Description: Decode and validate the SingleFrame payload length and offset.
* Parameters : link : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              payload_offset : [O] Index of the first N-SDU data byte in the frame. Valid on
*                 successful decode.
* Return     : Payload byte count, or zero for an invalid frame.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint8_t tp_rx_decode_single_frame(const can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint8_t* payload_offset);
/*
*********************************************************************************************************
*                                        tp_rx_decode_first_frame
* Description: Decode the FirstFrame length and its data offset and RX_DL.
* Parameters : msg : [I] CAN frame associated with the operation.
*              payload_offset : [O] Index of the first N-SDU data byte in the frame. Valid on
*                 successful decode.
*              rx_dl : [O] Destination for the FirstFrame data-field length.
* Return     : Total N-SDU length in bytes, or zero for invalid encoding.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint32_t tp_rx_decode_first_frame(const struct tp_can_frame_t* msg, uint8_t* payload_offset, uint8_t* rx_dl);
/*
*********************************************************************************************************
*                                        tp_rx_validate_cf_length
* Description: Validate ConsecutiveFrame length and padding for the remaining N-SDU.
* Parameters : link : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              rx_dl : [I] Receive data-field length established for the transfer.
*              remaining : [I] Number of remaining N-SDU bytes.
*              payload_len : [O] Number of N-SDU data bytes present in the frame. Valid on successful
*                 validation.
* Return     : 1 if valid; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_rx_validate_cf_length(const can_iso_tp_link_t* link, const struct tp_can_frame_t* msg,
	uint8_t rx_dl, uint32_t remaining, uint32_t* payload_len);

//Clock, STmin conversion and statistics (clock lock contract is explicit).
/*
*********************************************************************************************************
*                                        tp_stmin_valid
* Description: Check whether an STmin encoding denotes a defined separation time.
* Parameters : stmin : [I] Encoded STmin separation time.
* Return     : 1 if defined; 0 for a reserved code.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_stmin_valid(uint8_t stmin);
/*
*********************************************************************************************************
*                                        tp_stmin_to_us
* Description: Convert an STmin code to a microsecond separation time.
* Parameters : stmin : [I] Encoded STmin separation time.
* Return     : Separation time in microseconds; reserved codes use the configured fallback constant.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint32_t tp_stmin_to_us(uint8_t stmin);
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
TP_INTERNAL void tp_print_debug_msg(can_iso_tp_link_t* link, const char* msg);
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
TP_INTERNAL void tp_record_invalid_pdu(can_iso_tp_link_t* link, uint32_t* reason);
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
TP_INTERNAL void tp_report_error_detail(can_iso_tp_link_t* link, tp_error_detail_t detail);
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
TP_INTERNAL void tp_timer_add_sample(struct can_iso_tp_timing_t* stat, uint64_t start_us, uint64_t end_us);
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
TP_INTERNAL void tp_record_timer_sample(can_iso_tp_link_t* link, tp_timer_id_t timer, uint64_t start_us, uint64_t end_us);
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
TP_INTERNAL void tp_timer_merge_samples(struct can_iso_tp_timing_t* dest, const struct can_iso_tp_timing_t* src);
/*
*********************************************************************************************************
*                                        tp_get_time_us_locked
* Description: Read and validate the monotonic clock while the manager lock is already held.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : Monotonic time in microseconds.
* Notes      : A backward clock sample is clamped and recorded as a fault.
*********************************************************************************************************
*/
TP_INTERNAL uint64_t tp_get_time_us_locked(can_iso_tp_manager_t* manager);
/*
*********************************************************************************************************
*                                        tp_get_time_us
* Description: Read the manager clock while protecting its shared clock state.
* Parameters : link : [I/O] Logical channel handle.
* Return     : Monotonic time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint64_t tp_get_time_us(can_iso_tp_link_t* link);

//DL tracking and submission (pending_*_locked requires the manager lock).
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
TP_INTERNAL void tp_pending_dl_cancel(can_iso_tp_link_t* link, uint64_t token);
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
TP_INTERNAL int tp_pending_dl_confirm_locked(can_iso_tp_manager_t* manager, const struct tp_event_t* event);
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
	uint64_t* request_time_us, tp_schedule_class_t schedule_class);

//Transmit state machine entry points (event owner only).
/*
*********************************************************************************************************
*                                        tp_tx_is_confirm_pending
* Description: Check whether the physical TX state awaits a DL confirmation.
* Parameters : state : [I] Manager lifecycle state or transmit state.
* Return     : 1 if a confirmation is pending; 0 otherwise.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL int tp_tx_is_confirm_pending(tp_tx_state_t state);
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
TP_INTERNAL void tp_tx_complete(can_iso_tp_link_t* link, tp_result_t result);
/*
*********************************************************************************************************
*                                        tp_tx_try_request_frame
* Description: Attempt submission of the pending physical data frame within its local budget.
* Parameters : link : [I/O] Logical channel handle.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_tx_try_request_frame(can_iso_tp_link_t* link);
/*
*********************************************************************************************************
*                                        tp_tx_prepare_and_request_cf
* Description: Prepare the next ConsecutiveFrame and advance to its submission state.
* Parameters : link : [I/O] Logical channel handle.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_tx_prepare_and_request_cf(can_iso_tp_link_t* link);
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
TP_INTERNAL void tp_tx_start_request(can_iso_tp_link_t* link, const uint8_t* payload, uint32_t size);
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
TP_INTERNAL void tp_tx_process_timer(can_iso_tp_link_t* link, uint64_t now_us);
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
TP_INTERNAL void tp_tx_on_flow_control(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint64_t time_us, uint8_t allow_defer);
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
TP_INTERNAL void tp_tx_on_data_confirm(can_iso_tp_link_t* link, int8_t error, uint64_t time_us);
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
TP_INTERNAL void tp_functional_tx_complete(can_iso_tp_link_t* link, tp_result_t result);
/*
*********************************************************************************************************
*                                        tp_functional_tx_try_request_sf
* Description: Attempt submission of the pending functional SingleFrame.
* Parameters : link : [I/O] Logical channel handle.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_functional_tx_try_request_sf(can_iso_tp_link_t* link);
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
TP_INTERNAL void tp_functional_tx_start_request(can_iso_tp_link_t* link, const uint8_t* payload, uint32_t size);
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
TP_INTERNAL void tp_functional_tx_process_timer(can_iso_tp_link_t* link, uint64_t now_us);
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
TP_INTERNAL void tp_functional_tx_on_confirm(can_iso_tp_link_t* link, int8_t error, uint64_t time_us);

//Receive state machine entry points (event owner only).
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
TP_INTERNAL void tp_rx_complete(can_iso_tp_link_t* link, tp_result_t result);
/*
*********************************************************************************************************
*                                        tp_rx_try_request_fc
* Description: Attempt submission of the prepared FlowControl frame.
* Parameters : link : [I/O] Logical channel handle.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_rx_try_request_fc(can_iso_tp_link_t* link);
/*
*********************************************************************************************************
*                                        tp_rx_get_wait_interval_us
* Description: Resolve the interval for local FC.WAIT scheduling.
* Parameters : link : [I] Logical channel handle.
* Return     : WAIT interval in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL uint64_t tp_rx_get_wait_interval_us(const can_iso_tp_link_t* link);
/*
*********************************************************************************************************
*                                        tp_rx_process_fc_readiness
* Description: Evaluate buffer readiness and prepare CTS, WAIT or failure handling.
* Parameters : link : [I/O] Logical channel handle.
* Return     : None.
* Notes      : Called from the event owner.
*********************************************************************************************************
*/
TP_INTERNAL void tp_rx_process_fc_readiness(can_iso_tp_link_t* link);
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
TP_INTERNAL void tp_rx_process_timer(can_iso_tp_link_t* link, uint64_t now_us);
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
TP_INTERNAL void tp_rx_on_fc_confirm(can_iso_tp_link_t* link, int8_t error, uint64_t time_us);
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
TP_INTERNAL void tp_rx_on_frame(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint64_t time_us);

//Event admission and owner dispatch.
/*
*********************************************************************************************************
*                                        tp_manager_process_events
* Description: Run queued transport events, timer transitions, scheduling and shutdown as event owner.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : None.
* Notes      : None.
*********************************************************************************************************
*/
TP_INTERNAL void tp_manager_process_events(can_iso_tp_manager_t* manager);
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
TP_INTERNAL tp_status_t tp_manager_enqueue_event(can_iso_tp_manager_t* manager, struct tp_event_t* event);

#endif
