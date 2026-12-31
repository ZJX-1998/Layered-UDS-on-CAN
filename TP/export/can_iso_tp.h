/*
*********************************************************************************************************
*                                        can_iso_tp.h
* Description: Public ISO-TP interface and stable DLL ABI.
*********************************************************************************************************
*/
#ifndef CAN_ISO_TP_H
// Include guard for this header.
#define CAN_ISO_TP_H

#ifdef __cplusplus
extern "C" {
#endif
#include <stdint.h>
#include <stddef.h>

//DLL boundary: define ISO_TP_BUILD_DLL in the DLL project, ISO_TP_SHARED in
//DLL consumers, and neither macro for a static library. The build macro wins.
#if defined(ISO_TP_BUILD_DLL) && !defined(ISO_TP_SHARED)
// Select the shared-library interface when building the DLL.
#define ISO_TP_SHARED
#endif
#if defined(_WIN32) && defined(ISO_TP_SHARED)
#ifdef ISO_TP_BUILD_DLL
// Export public API symbols when building the Windows DLL.
#define TP_API __declspec(dllexport)
#else
// Import public API symbols when consuming the Windows DLL.
#define TP_API __declspec(dllimport)
#endif
#elif defined(ISO_TP_SHARED) && (defined(__GNUC__) || defined(__clang__))
// Expose public API symbols from the shared library.
#define TP_API __attribute__((visibility("default")))
#else
// No visibility annotation is needed for this build.
#define TP_API
#endif
//The exported functions and callback pointers use the same Win32 calling
//convention. On Win64 the platform's native calling convention applies.
#ifdef _WIN32
// Use the Win32 stdcall convention for public functions and callbacks.
#define TP_CALL __stdcall
#else
// Use the native calling convention on non-Windows platforms.
#define TP_CALL
#endif
// Major transport library version.
#define TP_VERSION_MAJOR 9u
// Minor transport library version.
#define TP_VERSION_MINOR 1u
// Patch transport library version.
#define TP_VERSION_PATCH 0u
// Revision of the public binary layout and function contract.
#define TP_ABI_VERSION 10u

//CAN FD is enabled unless the caller explicitly selects the Classic-only ABI.
#ifndef ISO_TP_CLASSIC_ONLY
// Enable CAN FD frame storage and codec support.
#define SUPPORT_CAN_FD
#endif

//API status and transport result are intentionally independent.
//-----------------------------Status / protocol result types-----------------------------
typedef enum {
	TP_STATUS_OK /* Operation accepted or completed successfully. */ = 0
	, TP_STATUS_INVALID_PARAM /* Invalid API argument or configuration. */
	, TP_STATUS_NOT_INITIALIZED /* Required transport object has not been initialized. */
	, TP_STATUS_BUSY /* Requested resource or event ownership is currently busy. */
	, TP_STATUS_QUEUE_FULL /* No space remains for the queued event. */
	, TP_STATUS_CHANNEL_NOT_FOUND /* Requested logical channel is not registered. */
	, TP_STATUS_ADDRESS_CONFLICT /* Registration conflicts with another address or storage range. */
	, TP_STATUS_UNRELATED_FRAME /* CAN frame does not belong to the relevant transport route. */
	, TP_STATUS_FAULT /* Manager is handling a transport infrastructure fault. */
	, TP_STATUS_RESOURCE_ERROR /* Required platform resource could not be initialized. */
	, TP_STATUS_INVALID_TIMESTAMP /* Supplied event timestamp violates the clock contract. */
	, TP_STATUS_STOPPED //New work refused after stop was requested
}tp_status_t /* Type for status. */;

//Only TP_DL_OK means the driver accepted a frame and owes a confirmation.
typedef enum {
	TP_DL_OK /* Driver accepted the frame and owes exactly one confirmation. */ = 0
	, TP_DL_BUSY /* Driver cannot currently accept the frame. */
	, TP_DL_ERROR /* Driver rejected the frame with an error. */
	, TP_DL_EXPIRED /* Submission deadline elapsed before acceptance. */
}tp_dl_result_t /* Type for dl result. */;
typedef uint8_t tp_addressing_type_t; // Type for addressing type.
enum { TP_PHYSICAL /* Physical addressing transport lane. */ = 0, TP_FUNCTIONAL /* Functional SingleFrame transmit lane. */ = 1 };

//Enabled lanes of a logical channel. Defaults enable physical TX/RX only.
typedef enum {
	TP_CHANNEL_PHYSICAL_ONLY /* Enable only physical transmission and reception. */ = 0
	, TP_CHANNEL_FUNCTIONAL_ONLY /* Enable only functional SingleFrame transmission. */
	, TP_CHANNEL_PHYSICAL_AND_FUNCTIONAL /* Enable independent physical and functional lanes. */
}tp_channel_mode_t /* Type for channel mode. */;

typedef enum {
	TP_RX_PADDING_ACCEPT_BOTH /* Accept padded and optimized short-frame lengths. */ = 0
	, TP_RX_PADDING_REQUIRE_PADDED /* Require the padded short-frame length policy. */
	, TP_RX_PADDING_REQUIRE_OPTIMIZED /* Require the optimized short-frame length policy. */
}tp_rx_padding_mode_t /* Type for rx padding mode. */;

typedef enum {
	TP_TX_PADDING_PAD_TO_8 /* Pad transmitted short frames to eight data bytes. */ = 0
	, TP_TX_PADDING_OPTIMIZE_LENGTH /* Use the smallest supported DLC for short frames. */
}tp_tx_padding_mode_t /* Type for tx padding mode. */;

//Padding bytes are checked only when explicitly enabled, independently of DLC policy.
typedef enum {
	TP_RX_PADDING_CONTENT_IGNORE /* Do not compare received padding byte values. */ = 0
	, TP_RX_PADDING_CONTENT_CHECK /* Check received padding against the configured byte value. */
}tp_rx_padding_content_t /* Type for rx padding content. */;

typedef enum {
	TP_RX_FC_STANDARD /* Apply standard FlowControl frame length validation. */ = 0
	, TP_RX_FC_ALLOW_FD_PADDING //Allow extra FD padding on received FC only
}tp_rx_fc_mode_t /* Type for rx fc mode. */;

//-----------------------------Timing measurements and error details-----------------------------
typedef enum {
	TP_TIMER_AS /* Physical data-frame request-to-confirmation measurement. */ = 0, TP_TIMER_AR /* FlowControl request-to-confirmation measurement. */, TP_TIMER_BS /* Sender FlowControl wait measurement. */, TP_TIMER_BR /* Receiver FlowControl preparation measurement. */, TP_TIMER_CS /* Sender ConsecutiveFrame preparation measurement. */, TP_TIMER_CR /* Receiver ConsecutiveFrame wait measurement. */, TP_TIMER_FUNCTIONAL_AS /* Functional data-frame confirmation measurement. */,
	TP_TIMER_PHYSICAL_SUBMIT /* Physical frame pre-acceptance timing measurement. */, TP_TIMER_FC_SUBMIT /* FlowControl pre-acceptance timing measurement. */, TP_TIMER_FUNCTIONAL_SUBMIT /* Functional frame pre-acceptance timing measurement. */,
	TP_TIMER_COUNT /* Number of supported transport timing measurement categories. */
}tp_timer_id_t /* Type for timer id. */;
// Timing structure.
struct can_iso_tp_timing_t {
	uint64_t last_us; // Duration of the most recent timing sample, in microseconds.
	uint64_t max_us; // Largest recorded duration in microseconds.
	uint32_t samples; // Number of recorded timing samples.
	uint32_t timestamp_overlap_samples; //End timestamp precedes start; duration clamped to zero
};
// Timing stats structure.
struct can_iso_tp_timing_stats_t {
	struct can_iso_tp_timing_t timer[TP_TIMER_COUNT]; // Transport timer state or per-timer measurement array.
	uint64_t snapshot_time_us; // Monotonic publication timestamp in microseconds.
};

typedef enum {
	TP_DETAIL_N_BR = 0, //Local FC preparation time budget exceeded
	TP_DETAIL_N_CS, //Local CF preparation time budget exceeded
	TP_DETAIL_EVENT_OVERFLOW, //A critical RX/confirmation event was lost
	TP_DETAIL_CLOCK, //Monotonic clock moved backwards
	TP_DETAIL_DRIVER, //Driver rejected a frame with an error
	TP_DETAIL_FC_FAILED, //FC for a rejected FF did not complete successfully
	TP_DETAIL_WFT_OVERRUN, //Local WAIT allowance exhausted
	TP_DETAIL_SUBMIT_TIMEOUT, //Local pre-acceptance time budget exceeded
	TP_DETAIL_RX_BUFFER_OVERFLOW, //FF_DL exceeds local RX storage; FC.OVFLW will be attempted
	TP_DETAIL_INTERNAL, //Internal frame assembly invariant failed
	TP_DETAIL_COUNT /* Number of supported detailed error categories. */
}tp_error_detail_t /* Type for error detail. */;
//-----------------------------Opaque handles and CAN frame ABI-----------------------------
typedef struct can_iso_tp_link_t can_iso_tp_link_t; // Opaque handle type for a transport link.
typedef struct can_iso_tp_manager_t can_iso_tp_manager_t; // Opaque handle type for a transport manager.
struct can_iso_tp_physical_t;
// CAN address and frame-format flags shared across the DLL boundary.
struct tp_can_id_t {
	uint32_t id; //11 or 29 bit identifier, never silently truncated
	uint8_t is_extended;//0:std frame, 1: ext frame
	uint8_t is_fd;//0:classical frame, 1: CANFD frame
	uint8_t is_remote;//0:data frame, 1: remote frame
	uint8_t reserved;//must be zero
};
// Public CAN frame representation independent of the driver ABI.
struct tp_can_frame_t {
	struct tp_can_id_t id; // CAN identifier and frame-format attributes.
	uint8_t dlc; // CAN data length code.
#ifdef SUPPORT_CAN_FD
	uint8_t data[64]; // Frame or N-SDU data bytes, depending on the enclosing object.
#else
	uint8_t data[8]; // Frame or N-SDU data bytes, depending on the enclosing object.
#endif
};
//ABI checks also work with MSVC C builds without _Static_assert.
typedef char tp_can_id_size_check[(sizeof(struct tp_can_id_t) == 8) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_can_dlc_offset_check[(offsetof(struct tp_can_frame_t, dlc) == 8) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_can_data_offset_check[(offsetof(struct tp_can_frame_t, data) == 9) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
#ifdef SUPPORT_CAN_FD
typedef char tp_can_frame_size_check[(sizeof(struct tp_can_frame_t) == 76) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
#else
typedef char tp_can_frame_size_check[(sizeof(struct tp_can_frame_t) == 20) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
#endif

typedef enum {
	N_OK /* N-SDU transfer completed successfully. */ = 0
	, N_TIMEOUT_A /* Data or FlowControl confirmation timed out. */
	, N_TIMEOUT_BS /* Sender timed out waiting for FlowControl. */
	, N_TIMEOUT_CR /* Receiver timed out waiting for a ConsecutiveFrame. */
	, N_WRONG_SN /* Received ConsecutiveFrame sequence number is incorrect. */
	, N_INVALID_FS /* Received FlowControl status is invalid. */
	, N_UNEXP_PDU /* Received an unexpected protocol data unit. */
	, N_WFT_OVRN /* Local WAIT-frame allowance was exhausted. */
	, N_BUFFER_OVFLW /* Receive buffer overflow was reported or detected. */
	, N_ERROR /* General local transport failure. */
	, N_CANCELLED //Local abort; not a wire protocol result
}tp_result_t /* Type for result. */;

//Do not compile the DLL boundary with short-enum options.
typedef char tp_api_status_abi_check[(sizeof(tp_status_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_dl_result_abi_check[(sizeof(tp_dl_result_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_channel_mode_abi_check[(sizeof(tp_channel_mode_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_rx_padding_mode_abi_check[(sizeof(tp_rx_padding_mode_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_tx_padding_mode_abi_check[(sizeof(tp_tx_padding_mode_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_rx_padding_content_abi_check[(sizeof(tp_rx_padding_content_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_rx_fc_mode_abi_check[(sizeof(tp_rx_fc_mode_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_result_abi_check[(sizeof(tp_result_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_timer_id_abi_check[(sizeof(tp_timer_id_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_error_detail_abi_check[(sizeof(tp_error_detail_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.

//Group PC channel settings by responsibility; all durations use explicit units.
//-----------------------------Channel configuration-----------------------------
// Address config structure.
struct tp_address_config_t {
	struct tp_can_id_t physical_tx_id; // CAN address used to send physical frames.
	struct tp_can_id_t physical_rx_id; // CAN address used to receive physical frames.
	struct tp_can_id_t functional_tx_id; // CAN address used to send functional SingleFrames.
	tp_channel_mode_t channel_mode; //Physical, functional-only or both
};

/*
*********************************************************************************************************
*                                        Upper-layer callback types
* Description : Callbacks execute in the event owner, outside the TP lock.
*               The receive payload is borrowed; copy it before returning.
*               No callback may block while waiting for TP work to complete.
*********************************************************************************************************
*/
/*
*********************************************************************************************************
*                                        tp_n_usdata_indication_fn
* Description: Notify the upper layer of the final receive result.
* Parameters : link : [I] Logical channel handle.
*              payload : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              error : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : The receive payload is borrowed and must be copied before return.
*********************************************************************************************************
*/
typedef void (TP_CALL *tp_n_usdata_indication_fn)(can_iso_tp_link_t* link,
	const uint8_t payload[], uint32_t size, tp_result_t error);
/*
*********************************************************************************************************
*                                        tp_n_usdata_confirm_fn
* Description: Notify the upper layer of the final physical or functional send result.
* Parameters : link : [I] Logical channel handle.
*              addressing_type : [I] Physical or functional addressing lane.
*              payload : [I] N-SDU payload bytes.
*              size : [I] Payload or storage size in bytes.
*              error : [I] Final N-SDU transport result.
* Return     : None.
* Notes      : Releases the caller's borrowed transmit payload.
*********************************************************************************************************
*/
typedef void (TP_CALL *tp_n_usdata_confirm_fn)(can_iso_tp_link_t* link,
	tp_addressing_type_t addressing_type, const uint8_t payload[], uint32_t size, tp_result_t error);
/*
*********************************************************************************************************
*                                        tp_n_usdata_ff_indication_fn
* Description: Notify the upper layer of the accepted FirstFrame and total N-SDU length.
* Parameters : link : [I] Logical channel handle.
*              size : [I] Payload or storage size in bytes.
* Return     : None.
* Notes      : Optional; executes in the event owner.
*********************************************************************************************************
*/
typedef void (TP_CALL *tp_n_usdata_ff_indication_fn)(can_iso_tp_link_t* link, uint32_t size);
/*
*********************************************************************************************************
*                                        tp_print_debug_fn
* Description: Deliver an optional diagnostic text message to the application.
* Parameters : str : [I] Diagnostic message string.
* Return     : None.
* Notes      : The message includes a newline; do not block the event owner.
*********************************************************************************************************
*/
typedef void (TP_CALL *tp_print_debug_fn)(const char* str);
/*
*********************************************************************************************************
*                                        tp_rx_ready_fn
* Description: Ask the upper layer whether it can accept the remaining receive data.
* Parameters : link : [I] Logical channel handle.
*              remaining_bytes : [I] Number of N-SDU bytes still to receive.
* Return     : 1 if ready, 0 to wait, negative on failure.
* Notes      : Do not wait for transport work inside the callback.
*********************************************************************************************************
*/
typedef int (TP_CALL *tp_rx_ready_fn)(can_iso_tp_link_t* link, uint32_t remaining_bytes);
/*
*********************************************************************************************************
*                                        tp_report_error_fn
* Description: Report a detailed local transport fault to the application.
* Parameters : link : [I] Logical channel handle.
*              detail : [I] Detailed diagnostic code.
* Return     : None.
* Notes      : Optional diagnostic callback.
*********************************************************************************************************
*/
typedef void (TP_CALL *tp_report_error_fn)(can_iso_tp_link_t* link, tp_error_detail_t detail);

// Callback config structure.
struct tp_callback_config_t {
	tp_n_usdata_indication_fn N_USData_indication; //Final RX indication (borrowed payload)
	tp_n_usdata_confirm_fn N_USData_confirm; //Final physical/functional N-SDU result, exactly once
	tp_n_usdata_ff_indication_fn N_USData_FF_indication; //Optional start of valid segmented RX
	tp_print_debug_fn print_debug; //Optional messages include newline
	tp_rx_ready_fn rx_ready; //Optional: 1 = ready, 0 = wait, negative = failure
	tp_report_error_fn report_error; //Optional diagnostic detail
};

// Timing config structure.
struct tp_timing_config_t {
	uint16_t n_as_ms;//Time budget from data frame request to confirmation
	uint16_t n_ar_ms;//Time budget from flow control request to confirmation
	uint16_t n_bs_ms;//Maximum time to wait for flow control
	uint16_t n_br_ms;//Local time budget to prepare the next flow control
	uint16_t n_cs_ms;//Local time budget to request the next consecutive frame
	uint16_t n_cr_ms;//Maximum time to wait for consecutive frame
	uint16_t submit_timeout_ms; //Local pre-acceptance budget; 0: inherit the corresponding N_A timer
	uint16_t functional_n_as_ms; //0: use n_as_ms
};

// Flow control config structure.
struct tp_flow_control_config_t {
	uint16_t fc_wait_interval_ms;//WAIT scheduling interval in ms; 0 = half N_Br
	uint8_t n_wft_max;//Maximum consecutive FC.WAIT sent locally; 0 = no WAIT
	uint8_t fc_bs;//Local receive block size; 0 = unlimited
	uint8_t stmin_code;//Local receive separation time code
	uint8_t tx_dlc;//Maximum tx DLC, 8 for classical CAN
};

// Padding config structure.
struct tp_padding_config_t {
	tp_rx_padding_mode_t rx_padding_mode; //Policy for short received frames
	tp_rx_fc_mode_t rx_fc_mode; //Strict by default; optional extra FD FC padding
	tp_rx_padding_content_t rx_padding_content; //Optional check of received padding bytes
	tp_tx_padding_mode_t tx_padding_mode; //Policy for short transmitted frames
	uint8_t padding_byte; //TX padding value
	uint8_t rx_padding_byte; //Expected RX padding value when content checking is enabled
};

// Init structure.
struct can_iso_tp_init_t {
	void* user_context; //used by user
	struct tp_address_config_t address; // CAN identifiers and enabled transport lanes.
	struct tp_callback_config_t callbacks; // Application callback table for the logical channel.
	struct tp_timing_config_t timing; // Transport timing configuration or measurements.
	struct tp_flow_control_config_t flow_control; // Local flow control and frame-size configuration.
	struct tp_padding_config_t padding; // Transmit and receive padding policy.
	uint8_t* rx_buffer; //For multi-frame reception, caller-owned byte storage
	uint32_t rx_buffer_capacity; //For multi-frame reception, rx buffer length
};

//Runtime ABI information for callers that do not include private structures.
//-----------------------------ABI information and diagnostics-----------------------------
// Abi info structure.
struct tp_abi_info_t {
	uint32_t abi_version; // Public binary interface revision.
	uint32_t version_major /* Major library version. */, version_minor /* Minor library version. */, version_patch /* Patch library version. */;
	uint32_t pointer_size /* Native pointer width in bytes. */, can_frame_size /* Size of the public CAN frame structure in bytes. */;
	uint32_t manager_size /* Required manager storage size in bytes. */, manager_alignment /* Required manager storage alignment in bytes. */;
	uint32_t link_size /* Required link storage size in bytes. */, link_alignment /* Required link storage alignment in bytes. */;
	uint32_t physical_size /* Required physical context storage size in bytes. */, physical_alignment /* Required physical context storage alignment in bytes. */;
	uint32_t channel_config_size /* Size of a public channel configuration in bytes. */, manager_config_size /* Size of a public manager configuration in bytes. */;
	uint32_t max_channels /* Compiled logical channel capacity per manager. */, max_events /* Compiled event queue capacity. */, max_pending_dl /* Compiled capacity of the pending confirmation registry. */;
	uint32_t supports_can_fd; // Nonzero when the binary supports CAN FD frames.
};

//ABI member offsets/sizes in declaration order, generated by the compiler for this build.
typedef enum {
	TP_ABI_CAN_ID /* ABI layout selector for can id. */ = 0, TP_ABI_CAN_FRAME /* ABI layout selector for can frame. */, TP_ABI_ADDRESS /* ABI layout selector for address. */, TP_ABI_CALLBACKS /* ABI layout selector for callbacks. */,
	TP_ABI_TIMING_CONFIG /* ABI layout selector for timing config. */, TP_ABI_FLOW_CONTROL /* ABI layout selector for flow control. */, TP_ABI_PADDING /* ABI layout selector for padding. */, TP_ABI_CHANNEL_CONFIG /* ABI layout selector for channel config. */,
	TP_ABI_SCHEDULER /* ABI layout selector for scheduler. */, TP_ABI_MANAGER_CONFIG /* ABI layout selector for manager config. */, TP_ABI_TIMING_SAMPLE /* ABI layout selector for timing sample. */, TP_ABI_TIMING_STATS /* ABI layout selector for timing stats. */,
	TP_ABI_DIAGNOSTICS /* ABI layout selector for diagnostics. */, TP_ABI_INFO /* ABI layout selector for info. */
}tp_abi_type_t /* Type for abi type. */;
typedef char tp_abi_type_abi_check[(sizeof(tp_abi_type_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
// Maximum number of member layout entries reported per structure.
#define TP_ABI_MAX_MEMBERS 48u
// Abi layout structure.
struct tp_abi_layout_t {
	uint32_t size /* Number of payload bytes or allocated storage bytes. */, alignment /* Required structure alignment in bytes. */, member_count /* Number of available member layout entries. */;
	uint32_t offset[TP_ABI_MAX_MEMBERS]; // Byte offset into the structure, buffer or payload.
	uint32_t member_size[TP_ABI_MAX_MEMBERS]; // Size in bytes of each structure member in declaration order.
};


//Saturating bus-level counters; coherent snapshots may be older than live counters.
// Diagnostics structure.
struct tp_diagnostics_t {
	uint32_t event_queue_peak; // Largest observed event queue occupancy.
	uint32_t event_overflows; // Count of event queue overflow faults.
	uint32_t clock_faults; // Count of backward clock faults.
	uint32_t invalid_timestamps; // Count of rejected event timestamps.
	uint32_t discarded_events; //Queued events discarded during fault recovery or stop
	uint32_t dl_events_rejected; //DL events rejected during event admission
	uint32_t unmatched_confirmations; // Count of confirmations that do not match a tracked submission.
	uint32_t ignored_pdus; //Malformed PDU, total of invalid PCI/length/padding below
	uint32_t unexpected_fc; //Valid FC outside an active FC window
	uint32_t unexpected_cf; //Valid CF outside an active CF window
	uint32_t stale_fc; //FC timestamp precedes the current request
	uint32_t stale_cf; //CF timestamp precedes the current request
	uint32_t extended_fc_padding_received; // Count of accepted FC frames using optional extended FD padding.
	uint32_t invalid_pci; // Count of malformed PCI type encodings.
	uint32_t invalid_sf_dl; // Count of invalid SingleFrame length fields.
	uint32_t invalid_ff_dl; // Count of invalid FirstFrame length fields.
	uint32_t invalid_cf_length; // Count of ConsecutiveFrames with invalid lengths.
	uint32_t invalid_fc_length; // Count of FlowControl frames with invalid lengths.
	uint32_t invalid_padding; // Count of frames failing padding validation.
	uint32_t wrong_sequence_number; // Count of ConsecutiveFrame sequence errors.
	uint32_t invalid_flow_status; // Count of invalid FlowControl status values.
	uint32_t reserved_stmin_received; //Actionable CTS using reserved STmin
	uint32_t rx_buffer_overflows; //Local RX capacity, not received FC.OVFLW
	uint32_t stop_requests; //Accepted transition to STOP_REQUESTED
	uint32_t dl_pending_confirmations; //Current tracked DL frames (including a callback in progress)
	uint32_t dl_cancelled_confirmations; //Outstanding frames detached from a TP transfer
	uint32_t dl_late_confirmations; //Detached or stopping frame confirmations received
	uint32_t dl_confirmations_received; // Count of matched lower-layer confirmations received.
	uint32_t dl_abandoned_confirmations; //Explicitly released after driver quiescence
	uint32_t dl_tracking_full; //Backpressure, never reuse an outstanding token
	uint32_t stop_timeouts; // Count of shutdown drain deadline violations.
	uint32_t dl_accepted; // Count of driver-accepted frame submissions.
	uint32_t dl_busy; // Count of frame submissions reporting driver busy.
	uint32_t dl_errors; // Count of frame submissions reporting driver error.
	uint32_t dl_expired; // Count of frame submissions reporting an expired deadline.
	uint32_t tx_results[N_CANCELLED + 1]; // Final transmit result counts indexed by tp_result_t.
	uint32_t rx_results[N_CANCELLED + 1]; // Final receive result counts indexed by tp_result_t.
	uint32_t error_details[TP_DETAIL_COUNT]; // Detailed fault counts indexed by tp_error_detail_t.
	uint64_t snapshot_time_us; // Monotonic publication timestamp in microseconds.
};

//In process-only mode the application owns the native worker thread.
//-----------------------------Manager scheduling and lifecycle-----------------------------
typedef enum {
	TP_DISPATCH_INLINE = 0, //First producer may become the event owner
	TP_DISPATCH_PROCESS_ONLY //Only manager_process() may run the state machines
}tp_dispatch_mode_t /* Type for dispatch mode. */;

typedef enum {
	TP_MANAGER_RUNNING /* Manager admits ordinary transport work. */ = 0,
	TP_MANAGER_STOP_REQUESTED /* Shutdown is requested; new transport work is rejected. */,
	TP_MANAGER_STOP_DRAINING /* Manager is draining outstanding driver confirmation obligations. */,
	TP_MANAGER_STOPPED /* Shutdown processing has finished. */
}tp_manager_state_t /* Type for manager state. */;

typedef enum {
	TP_STOP_IMMEDIATE /* Stop without waiting for outstanding DL confirmations. */ = 0
	, TP_STOP_DRAIN //Cancel TP transfers, consume outstanding DL confirmations until timeout
}tp_stop_mode_t /* Type for stop mode. */;
typedef char tp_stop_mode_abi_check[(sizeof(tp_stop_mode_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_dispatch_mode_abi_check[(sizeof(tp_dispatch_mode_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.
typedef char tp_manager_state_abi_check[(sizeof(tp_manager_state_t) == 4) ? 1 : -1]; // Compile-time assertion of the required public ABI layout.

// Scheduler config structure.
struct tp_scheduler_config_t {
	//Wake-up interval for retry/readiness and FC urgency window, 0 = 1000 us. Not a wire parameter.
	uint32_t retry_interval_us; // Scheduler retry and readiness polling interval in microseconds.
	//Accepted higher-priority burst before offering a lower-priority lane.
	//0: use default (4). Urgent FC is exempt; deadline checks apply to every submission.
	uint16_t priority_burst_limit; // Configured accepted higher-priority burst limit.
	tp_dispatch_mode_t dispatch_mode; // Event owner dispatch policy.
};

/*
*********************************************************************************************************
*                                        Platform and data-link callback types
* Description : Connect TP to a clock, CAN driver adapter and optional worker wake signal.
*               The TP frame and token are independent of the driver's own CAN structure.
*********************************************************************************************************
*/
/*
*********************************************************************************************************
*                                        tp_get_time_us_fn
* Description: Sample the application's monotonic microsecond clock.
* Parameters : user_context : [I] Opaque application context configured by the caller.
* Return     : Current time in microseconds.
* Notes      : Must be callable from all event contexts and must not reenter TP.
*********************************************************************************************************
*/
typedef uint64_t (TP_CALL *tp_get_time_us_fn)(void* user_context);
/*
*********************************************************************************************************
*                                        tp_l_data_request_fn
* Description: Request submission of a CAN frame through the driver adapter.
* Parameters : link : [I] Logical channel handle.
*              msg : [I] CAN frame associated with the operation.
*              token : [I] Unique token for the submitted CAN frame.
*              deadline_us : [I] Absolute deadline in microseconds.
* Return     : TP_DL_OK if accepted; TP_DL_BUSY, TP_DL_ERROR or TP_DL_EXPIRED otherwise.
* Notes      : Copy the frame before return. Only TP_DL_OK requires an eventual confirmation.
*********************************************************************************************************
*/
typedef tp_dl_result_t (TP_CALL *tp_l_data_request_fn)(can_iso_tp_link_t* link,
	const struct tp_can_frame_t* msg, uint64_t token, uint64_t deadline_us);
/*
*********************************************************************************************************
*                                        tp_wake_worker_fn
* Description: Signal the application's process-only transport worker.
* Parameters : user_context : [I] Opaque application context configured by the caller.
* Return     : None.
* Notes      : Use a nonblocking latched signal; do not call process from this callback.
*********************************************************************************************************
*/
typedef void (TP_CALL *tp_wake_worker_fn)(void* user_context);

// Manager init structure.
struct can_iso_tp_manager_init_t {
	void* user_context; // Opaque application context supplied at initialization.
	//One monotonic microsecond clock and one lower-layer driver per CAN bus.
	//The clock is mandatory, callable from all event contexts; it must not reenter TP.
	tp_get_time_us_fn get_time_us; // Mandatory monotonic clock callback.
	//DL must copy msg before returning. Check deadline_us against the same clock
	//at actual submission, and return TP_DL_EXPIRED if the deadline has passed.
	//Only TP_DL_OK creates an obligation to confirm the original frame and token exactly once.
	tp_l_data_request_fn L_Data_request; // Mandatory data-link frame submission callback.
	//Optional nonblocking wake signal, outside the lock in process-only mode.
	//If NULL, the application schedules process() itself, including stop deadlines.
	//Use a latched event/semaphore. Do not call process() or wait on TP in this callback.
	tp_wake_worker_fn wake_worker; // Optional application worker wake callback.
	struct tp_scheduler_config_t scheduler; // Manager retry, priority and dispatch settings.
};

//Warnings for a known peer timeout profile. Zero peer timeout means unknown; skip that check.
enum {
	TP_TIMING_WARNING_NONE /* No timing budget warning is present. */ = 0
	, TP_TIMING_WARNING_CS_AS /* Local N_Cs plus N_As exceeds the conservative peer N_Cr budget. */ = 1u
	, TP_TIMING_WARNING_BR_AR /* Local N_Br plus N_Ar exceeds the conservative peer N_Bs budget. */ = 2u
	, TP_TIMING_WARNING_CS_STMIN = 4u //Local N_Cs cannot cover the largest legal peer STmin
};
//-----------------------------Public DLL interface-----------------------------

/*
*********************************************************************************************************
*                                        Version, ABI and configuration
* Description : Use the ABI query before allocating storage or marshaling DLL structures.
*               Initialize defaults before filling in addresses, callbacks and buffers.
*********************************************************************************************************
*/
//Caller supplies sizeof(struct tp_abi_info_t) or larger.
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
TP_API tp_status_t TP_CALL can_iso_tp_get_abi_info(struct tp_abi_info_t* info, size_t info_size);
//Member offsets and sizes are reported in declaration order.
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
TP_API tp_status_t TP_CALL can_iso_tp_get_abi_layout(tp_abi_type_t type,
	struct tp_abi_layout_t* layout, size_t layout_size);
/*
*********************************************************************************************************
*                                        can_iso_tp_init_defaults
* Description: Initialize the channel configuration with default transport settings.
* Parameters : init : [O] Channel configuration to initialize with the defaults.
* Return     : None.
* Notes      : Set addresses, callbacks and receive storage before registration.
*********************************************************************************************************
*/
TP_API void TP_CALL can_iso_tp_init_defaults(struct can_iso_tp_init_t* init);
//Optional conservative check; peer timeout 0 means unknown. warnings is a bitmask.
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
TP_API tp_status_t TP_CALL can_iso_tp_check_timing_budget(const struct can_iso_tp_init_t* init,
	uint32_t peer_N_Bs_ms, uint32_t peer_N_Cr_ms, uint32_t* warnings);

/*
*********************************************************************************************************
*                                        Manager and channel registration
* Description : Use the storage APIs from other DLLs; allocate zeroed and correctly aligned memory.
*               Register all channels before starting DL callbacks or the worker.
*********************************************************************************************************
*/
//Returns an opaque manager handle; manager storage must survive destroy.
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_create_in_storage(void* storage, size_t storage_size,
	const struct can_iso_tp_manager_init_t* init, can_iso_tp_manager_t** manager);
//Physical storage is mandatory for physical lanes; NULL for functional-only.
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_add_channel_in_storage(can_iso_tp_manager_t* manager, uint16_t channel_id,
	void* link_storage, size_t link_size, void* physical_storage, size_t physical_size,
	const struct can_iso_tp_init_t* init, can_iso_tp_link_t** link);
//Native/source integration only: needs the private structure definition.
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_create(can_iso_tp_manager_t* manager, const struct can_iso_tp_manager_init_t* init);
//Native/source integration only: caller owns link and physical storage.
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_add_channel(can_iso_tp_manager_t* manager, uint16_t channel_id,
	can_iso_tp_link_t* link, struct can_iso_tp_physical_t* physical, const struct can_iso_tp_init_t* init);

/*
*********************************************************************************************************
*                                        Upper-layer services (N_USData)
* Description : Request sends by manager/channel ID or by link handle. One active N-SDU per lane.
*               TP_STATUS_OK means accepted, not transmitted; hold TX payload unchanged
*               until N_USData_confirm. Failed admission does not generate a confirmation.
*********************************************************************************************************
*/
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_N_USData_request(can_iso_tp_manager_t* manager, uint16_t channel_id,
	tp_addressing_type_t addressing_type, const uint8_t payload[], uint32_t size);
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
TP_API tp_status_t TP_CALL can_iso_tp_N_USData_request(can_iso_tp_link_t* link, tp_addressing_type_t addressing_type, const uint8_t payload[], uint32_t size);
//Abort events are queued; they do not retract already submitted CAN frames.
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
TP_API tp_status_t TP_CALL can_iso_tp_abort_tx(can_iso_tp_link_t* link, tp_addressing_type_t addressing_type);
/*
*********************************************************************************************************
*                                        can_iso_tp_abort_rx
* Description: Enqueue cancellation of the physical receive lane.
* Parameters : link : [I/O] Logical channel handle.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : Cancellation is handled by the event owner.
*********************************************************************************************************
*/
TP_API tp_status_t TP_CALL can_iso_tp_abort_rx(can_iso_tp_link_t* link);
/*
*********************************************************************************************************
*                                        can_iso_tp_manager_abort_all
* Description: Enqueue cancellation of active transfers on all registered channels.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : TP_STATUS_OK for accepted admission; otherwise a TP status describing the rejection.
* Notes      : Outstanding driver confirmations remain tracked.
*********************************************************************************************************
*/
TP_API tp_status_t TP_CALL can_iso_tp_manager_abort_all(can_iso_tp_manager_t* manager);

/*
*********************************************************************************************************
*                                        Lower-layer services (L_Data)
* Description : DL supplies actual received frames and exactly one confirmation per TP_DL_OK.
*               Confirmations identify the original frame and token. The optional _at
*               timestamp must use the manager clock epoch and not exceed arrival time.
*********************************************************************************************************
*/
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_L_Data_indication(can_iso_tp_manager_t* manager, const struct tp_can_frame_t* msg);
//Per-link RX event timestamps must be nondecreasing.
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_L_Data_indication_at(can_iso_tp_manager_t* manager,
	const struct tp_can_frame_t* msg, uint64_t timestamp_us);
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_L_Data_confirm(can_iso_tp_manager_t* manager, const struct tp_can_frame_t* msg,
	int8_t error, uint64_t token);
//Late confirmations can retire tokens; they cannot revive a timed-out N-SDU.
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_L_Data_confirm_at(can_iso_tp_manager_t* manager,
	const struct tp_can_frame_t* msg, int8_t error, uint64_t token, uint64_t timestamp_us);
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
TP_API tp_status_t TP_CALL can_iso_tp_L_Data_indication(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg);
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
TP_API tp_status_t TP_CALL can_iso_tp_L_Data_indication_at(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, uint64_t timestamp_us);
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
TP_API tp_status_t TP_CALL can_iso_tp_L_Data_confirm(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg, int8_t error, uint64_t token);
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
TP_API tp_status_t TP_CALL can_iso_tp_L_Data_confirm_at(can_iso_tp_link_t* link, const struct tp_can_frame_t* msg,
	int8_t error, uint64_t token, uint64_t timestamp_us);

/*
*********************************************************************************************************
*                                        Event processing and status queries
* Description : In process-only mode a native worker calls manager_process().
*               Deadline: 0 = immediate, UINT64_MAX = no work. BUSY = owner active.
*               Diagnostics/timing getters return coherent snapshots, not necessarily live data.
*********************************************************************************************************
*/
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_process(can_iso_tp_manager_t* manager);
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_get_next_deadline_us(can_iso_tp_manager_t* manager, uint64_t* deadline_us);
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
TP_API tp_status_t TP_CALL can_iso_tp_get_timing_stats(can_iso_tp_link_t* link, struct can_iso_tp_timing_stats_t* stats);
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_get_diagnostics(can_iso_tp_manager_t* manager, struct tp_diagnostics_t* stats);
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_get_state(can_iso_tp_manager_t* manager, tp_manager_state_t* state);
//UINT16_MAX if invalid.
/*
*********************************************************************************************************
*                                        can_iso_tp_get_channel_id
* Description: Obtain the identifier of a registered link.
* Parameters : link : [I] Logical channel handle.
* Return     : The channel identifier, or UINT16_MAX for an invalid link.
* Notes      : None.
*********************************************************************************************************
*/
TP_API uint16_t TP_CALL can_iso_tp_get_channel_id(can_iso_tp_link_t* link);
/*
*********************************************************************************************************
*                                        can_iso_tp_get_user_context
* Description: Obtain the opaque upper-layer context stored in the link.
* Parameters : link : [I] Logical channel handle.
* Return     : The configured context, or NULL for an invalid link.
* Notes      : None.
*********************************************************************************************************
*/
TP_API void* TP_CALL can_iso_tp_get_user_context(can_iso_tp_link_t* link);
/*
*********************************************************************************************************
*                                        can_iso_tp_manager_get_user_context
* Description: Obtain the opaque context supplied at manager initialization.
* Parameters : manager : [I] Manager instance for the CAN bus.
* Return     : The configured context, or NULL for an invalid manager.
* Notes      : None.
*********************************************************************************************************
*/
TP_API void* TP_CALL can_iso_tp_manager_get_user_context(can_iso_tp_manager_t* manager);

/*
*********************************************************************************************************
*                                        Controlled shutdown
* Description : Reject new N-SDUs, cancel existing transfers and handle outstanding DL tokens.
*               DRAIN uses a nonzero timeout_ms; IMMEDIATE does not wait for DL.
*               Stop/join all producers and close/drain DL before quiesced or destroy.
*********************************************************************************************************
*/
//Both stop modes cancel N-SDUs; matching DL confirmation remains admissible.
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
TP_API tp_status_t TP_CALL can_iso_tp_manager_request_stop(can_iso_tp_manager_t* manager,
	tp_stop_mode_t mode, uint32_t timeout_ms);
//Only after STOPPED and proof no more DL callbacks can occur. Never simulate success.
/*
*********************************************************************************************************
*                                        can_iso_tp_manager_dl_quiesced
* Description: Retire remaining tracked submissions after the driver is proven quiescent.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : TP_STATUS_OK on success; otherwise a TP status describing the failure.
* Notes      : Call only after STOPPED and after all DL callbacks have ceased.
*********************************************************************************************************
*/
TP_API tp_status_t TP_CALL can_iso_tp_manager_dl_quiesced(can_iso_tp_manager_t* manager);
//Requires STOPPED, no pending DL obligations, and no concurrent API/callback.
/*
*********************************************************************************************************
*                                        can_iso_tp_manager_destroy
* Description: Release the stopped manager and invalidate its registered links.
* Parameters : manager : [I/O] Manager instance for the CAN bus.
* Return     : TP_STATUS_OK on success; otherwise a TP status describing the failure.
* Notes      : Requires no pending confirmations or concurrent access.
*********************************************************************************************************
*/
TP_API tp_status_t TP_CALL can_iso_tp_manager_destroy(can_iso_tp_manager_t* manager);


#ifdef __cplusplus
}
#endif
#endif
