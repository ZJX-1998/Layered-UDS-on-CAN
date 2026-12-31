/*
*********************************************************************************************************
*                                        Data Link Public Interface
* Description : Device-independent CAN data-link ABI, channel configuration, lifecycle management,
*               TP callback integration and diagnostic queries.
*********************************************************************************************************
*/
#ifndef DATA_LINK_H
// Include guard for the device-independent public DL interface.
#define DATA_LINK_H

#include <stddef.h>
#include <stdint.h>
//Share only the public ABI; do not link the TP import library or call exported TP functions.
#include "can_iso_tp.h"
#ifdef ISO_TP_CLASSIC_ONLY
#error DL requires the 76-byte FD-enabled TP ABI
#endif
#ifdef _WIN32
#if defined(DL_STATIC)
// No symbol import/export annotation for static linkage.
#define DL_API
#elif defined(DL_BUILD_DLL)
// Mark public functions for export when building the Windows DLL.
#define DL_API __declspec(dllexport)
#else
// Mark public functions for import when consuming the Windows DLL.
#define DL_API __declspec(dllimport)
#endif
// Use the stdcall calling convention on Windows.
#define DL_CALL __stdcall
#else
#ifdef DL_STATIC
// No symbol import/export annotation for static linkage.
#define DL_API
#else
// Expose public functions from the non-Windows shared library.
#define DL_API __attribute__((visibility("default")))
#endif
// Use the native calling convention on non-Windows platforms.
#define DL_CALL
#endif
#ifdef __cplusplus
extern "C" {
#endif

// Version of the public Data Link binary interface.
#define DL_ABI_VERSION 2u
// Maximum number of registered physical channels in one DL DLL.
#define DL_MAX_CHANNELS 32u
// Maximum number of TP link-to-physical-channel bindings in one DL DLL.
#define DL_MAX_LINKS 1024u
// Opaque per-physical-channel DL handle; its private layout is not exposed.
typedef struct DL_Handle_t DL_Handle_t;
typedef enum {
	// DL_OK: Operation completed successfully.
	// DL_INVALID_PARAM: Invalid argument, handle, buffer or channel configuration.
	// DL_NOT_READY: Required channel configuration or native status is not available.
	// DL_BUSY: The requested resource, state or operation is currently busy.
	DL_OK = 0, DL_INVALID_PARAM, DL_NOT_READY, DL_BUSY,
	// DL_RESOURCE_ERROR: Unable to allocate or acquire a required resource.
	// DL_DRIVER_ERROR: Native driver operation failed.
	// DL_BUFFER_TOO_SMALL: The caller-provided output buffer has insufficient capacity.
	DL_RESOURCE_ERROR, DL_DRIVER_ERROR, DL_BUFFER_TOO_SMALL,
	// DL_NOT_SUPPORTED: Requested operation, mode or capability is unsupported.
	// DL_TIMEOUT: Operation exceeded its configured time budget.
	// DL_FAULT: A data-link fault prevents normal operation.
	DL_NOT_SUPPORTED, DL_TIMEOUT, DL_FAULT
// Common result codes returned by DL management and query functions.
} dl_status_t;
typedef enum {
	// DL_CHANNEL_OPEN: Channel resources have been opened; hardware is not necessarily initialized.
	// DL_CHANNEL_INITIALIZED: Channel configuration has been successfully applied.
	// DL_CHANNEL_RUNNING: Channel and its native receive/confirmation worker are running.
	// DL_CHANNEL_STOPPING: A stop request is in progress; pending completion may be drained.
	DL_CHANNEL_OPEN = 0, DL_CHANNEL_INITIALIZED, DL_CHANNEL_RUNNING, DL_CHANNEL_STOPPING,
	// DL_CHANNEL_STOPPED: Channel has stopped or requires cleanup after an initialization failure.
	// DL_CHANNEL_FAULT: Channel has detected a fault that prevents further normal submission.
	DL_CHANNEL_STOPPED, DL_CHANNEL_FAULT
// Software lifecycle states of a physical DL channel.
} dl_channel_state_t;
// DL_CLASSIC_CAN: Classic CAN protocol mode, with at most eight data bytes.
// DL_ISO_CAN_FD: ISO-compliant CAN FD protocol mode.
// DL_NON_ISO_CAN_FD: Non-ISO CAN FD protocol mode.
// Supported CAN protocol mode selection.
typedef enum { DL_CLASSIC_CAN = 0, DL_ISO_CAN_FD = 1, DL_NON_ISO_CAN_FD = 2 } dl_can_mode_t;
// Compile-time assertion of the required four-byte DL status ABI.
typedef char dl_status_abi_check[(sizeof(dl_status_t) == 4) ? 1 : -1];
// Compile-time assertion of the required four-byte lifecycle-state ABI.
typedef char dl_state_abi_check[(sizeof(dl_channel_state_t) == 4) ? 1 : -1];
// Compile-time assertion of the required four-byte CAN mode ABI.
typedef char dl_mode_abi_check[(sizeof(dl_can_mode_t) == 4) ? 1 : -1];

//Backend capabilities are an upper bound; actual channel capabilities are reported in DL_ChannelInfo and checked again during initialization.
// Backend supports automatic physical-channel enumeration.
#define DL_CAP_AUTO_ENUM           (1u << 0)
// Backend supports enumeration using an explicit device selector.
#define DL_CAP_MANUAL_ENUM         (1u << 1)
// Backend or physical channel supports Classic CAN.
#define DL_CAP_CLASSIC_CAN          (1u << 2)
// Backend or physical channel supports ISO CAN FD.
#define DL_CAP_ISO_CAN_FD           (1u << 3)
// Backend or physical channel supports non-ISO CAN FD.
#define DL_CAP_NON_ISO_CAN_FD       (1u << 4)
// Backend supports independent hardware transmit-completion events.
#define DL_CAP_TX_CONFIRM           (1u << 5) //Independent hardware transmit-completion events.
// Backend supports event-driven receive notification.
#define DL_CAP_RX_EVENT             (1u << 6)
// Backend supports explicit opt-in to driver-reported transmit success.
#define DL_CAP_DRIVER_REPORTED_TX   (1u << 7) //Driver-reported transmit count, not an independent completion event.
// Backend or physical channel supports listen-only operation.
#define DL_CAP_LISTEN_ONLY          (1u << 8)

typedef enum {
	// DL_TX_CONFIRM_VERIFIED: Require independent verified transmit completion from the driver.
	// DL_TX_CONFIRM_DRIVER_REPORTED: Explicitly accept driver-reported transmit success without independent completion.
	DL_TX_CONFIRM_VERIFIED = 0, DL_TX_CONFIRM_DRIVER_REPORTED = 1
// Selectable transmission-confirmation policy.
} dl_tx_confirm_mode_t;
typedef enum {
	// DL_CHANNEL_AVAILABLE: Backend reports that the physical channel is available.
	// DL_CHANNEL_OCCUPIED: Backend reports that the physical channel is already occupied.
	// DL_CHANNEL_UNKNOWN: Backend cannot determine the physical channel availability.
	DL_CHANNEL_AVAILABLE = 0, DL_CHANNEL_OCCUPIED, DL_CHANNEL_UNKNOWN
// Channel availability classification returned by enumeration.
} dl_channel_condition_t;
// Device-independent capability summary for the selected backend.
struct DL_Capabilities {
	uint32_t flags; // Backend-wide capability bitmask composed of DL_CAP_* flags.
	char backend_name[32]; // Null-terminated name of the selected DL backend.
};
// Explicit native device selection for manual-enumeration backends.
struct DL_DeviceSelector {
	uint32_t device_type; // Native vendor device type used for explicit enumeration. Values are defined by the vendor SDK.
	uint32_t device_index; // Zero-based native device index used for explicit enumeration.
};
//channel_id is an opaque backend-provided identifier, not an enumeration array index.
// Physical CAN channel identity, availability, capabilities and descriptive metadata.
struct DL_ChannelInfo {
	uint64_t channel_id; // Opaque backend-defined identifier used by DL_OpenChannel.
	uint32_t capabilities; // Channel-specific capability bitmask composed of DL_CAP_* flags.
	uint32_t channel_condition; // Physical channel availability as a dl_channel_condition_t value.
	char device_name[64]; // Null-terminated descriptive name of the physical device.
	char channel_name[32]; // Null-terminated descriptive name of the physical CAN channel.
	char serial_number[32]; // Null-terminated hardware serial number, when provided by the backend.
};
// Device-independent CAN channel configuration and transmit-confirmation policy.
struct DL_ChannelConfig {
	dl_can_mode_t can_mode; // Selected Classic CAN, ISO CAN FD or non-ISO CAN FD mode.
	uint32_t arbitration_bitrate; // Nominal/arbitration bit rate in bits per second.
	uint32_t data_bitrate; // Data-phase bit rate in bits per second; applies to CAN FD.
	uint16_t arbitration_sample_point_permille; // Nominal sample-point position in permille; 875 represents 87.5%.
	uint16_t data_sample_point_permille; // CAN FD data-phase sample-point position in permille.
	uint8_t brs; // Nonzero to enable CAN FD bit-rate switching; must be zero for Classic CAN.
	uint8_t listen_only; // Nonzero to configure the physical channel for listen-only operation.
	uint8_t tx_confirm_mode; // Confirmation policy encoded as a dl_tx_confirm_mode_t value.
	uint8_t reserved; // Reserved byte; must be zero.
	uint32_t tx_confirm_timeout_ms; // Maximum wait for a pending transmit confirmation in milliseconds; zero selects the default.
};
/*
*********************************************************************************************************
*                                        DL_L_Data_indication_t
* Description : Deliver a received CAN frame to the registered TP manager.
* Parameters  : manager : [I] Borrowed TP manager handle.
*               msg : [I] Received CAN frame; valid during the callback.
* Return      : TP admission status; TP_STATUS_OK indicates acceptance.
* Notes       : Executed by the DL worker outside the channel lock. The manager handles logical channel
*               routing.
*********************************************************************************************************
*/
typedef tp_status_t (DL_CALL *DL_L_Data_indication_t)(
	can_iso_tp_manager_t* manager, const struct tp_can_frame_t* msg);
/*
*********************************************************************************************************
*                                        DL_L_Data_confirm_t
* Description : Deliver the final confirmation of a previously accepted DL transmit request.
* Parameters  : manager : [I] Borrowed TP manager handle.
*               msg : [I] Original submitted CAN frame.
*               error : [I] Zero on successful confirmation; nonzero if transmission could not be
*                 confirmed.
*               token : [I] Original unique TP submission token.
* Return      : TP admission status; TP_STATUS_OK indicates acceptance.
* Notes       : Executed outside the DL channel lock. A nonzero error does not prove that the frame
*               never reached the bus.
*********************************************************************************************************
*/
typedef tp_status_t (DL_CALL *DL_L_Data_confirm_t)(
	can_iso_tp_manager_t* manager, const struct tp_can_frame_t* msg,
	int8_t error, uint64_t token);
// TP manager and callback function pointers registered with a physical DL channel.
struct DL_Callbacks {
	can_iso_tp_manager_t* manager; // Borrowed opaque TP manager handle passed unchanged to both callbacks.
	DL_L_Data_indication_t L_Data_indication; // Callback used to submit received CAN frames to the TP manager.
	DL_L_Data_confirm_t L_Data_confirm; // Callback used to deliver the final DL transmit confirmation and original token.
};
// Coherent snapshot of saturating per-channel diagnostic counters and lifecycle state.
struct DL_Statistics {
	// tx_accepted: Count of CAN frame submissions accepted by the backend.
	// tx_busy: Count of requests rejected because the channel or backend was busy.
	// tx_expired: Count of requests that missed the transmit-submission deadline.
	// tx_rejected: Count of requests rejected after channel validation or native submission failure.
	uint64_t tx_accepted, tx_busy, tx_expired, tx_rejected;
	// tx_confirmed: Count of successful independent hardware transmit confirmations.
	// tx_unconfirmed: Count of accepted transmissions completed with an error instead of a successful confirmation.
	// tx_unmatched: Count of unexpected or mismatched transmit-completion events.
	uint64_t tx_confirmed, tx_unconfirmed, tx_unmatched;
	uint64_t tx_driver_reported; // Count of successful confirmations based only on driver-reported transmission.
	// rx_frames: Count of valid received data frames selected for delivery to TP.
	// rx_ignored: Count of received events or frames intentionally ignored.
	// rx_invalid: Count of malformed or unsupported received CAN frames.
	// rx_unrelated: Count of frames reported as unrelated by the TP indication callback.
	uint64_t rx_frames, rx_ignored, rx_invalid, rx_unrelated;
	// rx_overruns: Count of reported native receive queue overruns.
	// callback_errors: Count of upper-layer callback failures requiring channel fault handling.
	// driver_errors: Count of native driver errors recorded by the channel.
	// clock_faults: Count of invalid or backward monotonic clock samples.
	uint64_t rx_overruns, callback_errors, driver_errors, clock_faults;
	uint32_t last_driver_status; // Most recently recorded native driver status code.
	uint32_t last_callback_status; // Most recently recorded failing TP callback status.
	uint32_t pending; // Number of accepted submissions still awaiting completion (zero or one).
	dl_channel_state_t state; // Current software lifecycle state of the physical channel.
};
typedef enum {
	// DL_BUS_UNKNOWN: No conclusive native bus-state information is available.
	// DL_BUS_ACTIVE: Controller reports the active bus state.
	// DL_BUS_WARNING: Controller reports an error warning condition.
	// DL_BUS_PASSIVE: Controller reports an error-passive condition.
	// DL_BUS_OFF: Controller reports a bus-off condition.
	DL_BUS_UNKNOWN = 0, DL_BUS_ACTIVE, DL_BUS_WARNING, DL_BUS_PASSIVE, DL_BUS_OFF
// Normalized native CAN controller bus-state classification.
} dl_bus_state_t;
// Compile-time assertion of the required four-byte bus-state ABI.
typedef char dl_bus_state_abi_check[(sizeof(dl_bus_state_t)==4)?1:-1];
// Normalized software lifecycle state and available native CAN bus status.
struct DL_ChannelStatus {
	dl_channel_state_t state; // Current software lifecycle state of the physical channel.
	dl_bus_state_t bus_state; // Normalized native controller bus state; UNKNOWN is not evidence of a healthy bus.
	uint32_t driver_status;   // Native driver status code returned by the selected backend. Use DL_GetErrorText to interpret this value.
	uint32_t pending; // Number of accepted submissions still awaiting completion (zero or one).
};
// Public binary interface version, structure sizes and compiled registry capacities.
struct DL_AbiInfo {
	// abi_version: Public DL binary interface version of this build.
	// pointer_size: Native pointer size in bytes.
	// tp_abi_version: TP public ABI version used by this DL binary.
	// frame_size: Size in bytes of the shared tp_can_frame_t structure.
	uint32_t abi_version, pointer_size, tp_abi_version, frame_size;
	// channel_info_size: Size in bytes of DL_ChannelInfo.
	// channel_config_size: Size in bytes of DL_ChannelConfig.
	// callbacks_size: Size in bytes of DL_Callbacks.
	// statistics_size: Size in bytes of DL_Statistics.
	uint32_t channel_info_size, channel_config_size, callbacks_size, statistics_size;
	// max_channels: Compiled maximum number of physical DL channels.
	// max_links: Compiled maximum number of TP logical link bindings.
	uint32_t max_channels, max_links;
	// capabilities_size: Size in bytes of DL_Capabilities.
	// device_selector_size: Size in bytes of DL_DeviceSelector.
	// channel_status_size: Size in bytes of DL_ChannelStatus.
	uint32_t capabilities_size, device_selector_size, channel_status_size;
};

//-----------------------------Device and lifecycle management-----------------------------
//The application must serialize lifecycle operations on the same handle; do not call Stop/Close from a callback.
//Open acquires or retains resources, Init configures hardware, and Start launches the receive and confirmation worker.
//Close after an Init failure inside the backend; a pre-validation failure allows correcting the configuration and retrying. Close after Stop.
/*
*********************************************************************************************************
*                                        DL_GetAbiInfo
* Description : Report binary interface versions, structure sizes and compiled capacities.
* Parameters  : info : [O] Destination for DL ABI information.
*               size : [I] Available output buffer size in bytes.
* Return      : DL_OK on success; DL_INVALID_PARAM for an invalid output buffer.
* Notes       : Query the ABI before allocating structures or connecting function pointers from a
*               foreign language.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_GetAbiInfo(struct DL_AbiInfo* info, size_t size);
/*
*********************************************************************************************************
*                                        DL_GetCapabilities
* Description : Copy the selected backend's capability flags and name.
* Parameters  : caps : [O] Destination for the backend capability record.
* Return      : DL_OK on success; DL_INVALID_PARAM for a null destination.
* Notes       : Backend-wide flags do not guarantee that every physical channel supports a capability.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_GetCapabilities(struct DL_Capabilities* caps);
/*
*********************************************************************************************************
*                                        DL_InitDefaults
* Description : Initialize the default Classic CAN channel configuration.
* Parameters  : config : [O] Destination for the default channel configuration.
* Return      : DL_OK on success; DL_INVALID_PARAM for a null destination.
* Notes       : Defaults: 500 kbit/s nominal, 2 Mbit/s data, 875/800 permille sample points and a 1000
*               ms confirmation timeout.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_InitDefaults(struct DL_ChannelConfig* config);
//Use selector=NULL for automatic enumeration. Legacy ControlCAN requires an explicit selector and may temporarily open the selected device.
//Use channels=NULL and capacity=0 to query the count; insufficient capacity returns DL_BUFFER_TOO_SMALL.
/*
*********************************************************************************************************
*                                        DL_EnumerateChannels
* Description : Enumerate available physical channels using the selected device backend.
* Parameters  : selector : [I] Optional native device selector; NULL requests automatic enumeration.
*               channels : [O] Output channel records, or NULL for a count-only query.
*               capacity : [I] Number of DL_ChannelInfo records that the output array can hold.
*               count : [O] Required or returned channel count.
*               driver_status : [O] Native driver status, when available.
* Return      : DL_OK on success; DL_BUFFER_TOO_SMALL if capacity is insufficient; otherwise a DL error.
* Notes       : Legacy ControlCAN requires a selector and may temporarily open the selected device.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_EnumerateChannels(const struct DL_DeviceSelector* selector,
	struct DL_ChannelInfo* channels, uint32_t capacity, uint32_t* count, uint32_t* driver_status);
/*
*********************************************************************************************************
*                                        DL_OpenChannel
* Description : Validate the physical channel identifier, allocate a handle and open the backend
*               context.
* Parameters  : channel_id : [I] Opaque channel identifier returned by enumeration.
*               handle : [O] Destination for the allocated DL handle.
*               driver_status : [O] Native driver status, when available.
* Return      : DL_OK on success; otherwise a DL error.
* Notes       : A failed open can return a non-NULL handle if the backend retains resources requiring
*               cleanup.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_OpenChannel(uint64_t channel_id, DL_Handle_t** handle, uint32_t* driver_status);
/*
*********************************************************************************************************
*                                        DL_InitChannel
* Description : Validate and apply CAN mode, bit timing, confirmation mode and notification
*               configuration.
* Parameters  : handle : [I/O] Open DL handle whose configuration and lifecycle state are updated.
*               config : [I] Requested physical CAN channel configuration.
*               driver_status : [O] Native driver status, when available.
* Return      : DL_OK on success; otherwise a DL initialization error.
* Notes       : A backend initialization failure requires Close; on pre-validation failure correct the
*               configuration and retry.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_InitChannel(DL_Handle_t* handle,
	const struct DL_ChannelConfig* config, uint32_t* driver_status);
/*
*********************************************************************************************************
*                                        DL_SetCallbacks
* Description : Register the TP manager and its data indication and confirmation callbacks.
* Parameters  : handle : [I/O] Registered DL handle whose callback table is updated.
*               callbacks : [I] Callback table to copy; referenced manager and callbacks must remain
*                 valid.
* Return      : DL_OK on success; DL_INVALID_PARAM or DL_BUSY otherwise.
* Notes       : Call before the receive and confirmation worker is started.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_SetCallbacks(DL_Handle_t* handle, const struct DL_Callbacks* callbacks);
/*
*********************************************************************************************************
*                                        DL_BindLink
* Description : Associate an opaque TP logical link with the selected physical DL channel.
* Parameters  : handle : [I/O] Registered physical DL handle to which the route is added.
*               link : [I] Opaque TP link pointer used as the routing key.
* Return      : DL_OK on success; otherwise a DL error.
* Notes       : A physical channel may serve multiple logical links; each logical link belongs to one
*               physical handle per DLL.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_BindLink(DL_Handle_t* handle, can_iso_tp_link_t* link);
/*
*********************************************************************************************************
*                                        DL_StartChannel
* Description : Start the native backend and launch the receive and transmit-confirmation worker.
* Parameters  : handle : [I/O] Initialized DL handle to activate.
* Return      : DL_OK on success; otherwise a DL error.
* Notes       : Register callbacks and link routes before starting.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_StartChannel(DL_Handle_t* handle);
//Stop accepting new requests; continue processing pending confirmations for up to drain_ms and report nonzero error if unconfirmed.
//Successful return means the worker has joined and hardware has stopped; this handle cannot be restarted.
/*
*********************************************************************************************************
*                                        DL_StopChannel
* Description : Request worker termination, optionally drain confirmation and stop the native backend.
* Parameters  : handle : [I/O] Registered DL handle whose worker and hardware are stopped.
*               drain_ms : [I] Maximum pending-confirmation drain interval in milliseconds.
* Return      : DL_OK on success; otherwise a DL error.
* Notes       : Do not call from the worker callback. A successful stop joins the worker; the same
*               handle cannot restart.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_StopChannel(DL_Handle_t* handle, uint32_t drain_ms);
//Call only in OPEN, INITIALIZED or STOPPED state. After a successful close the handle is invalid.
/*
*********************************************************************************************************
*                                        DL_CloseChannel
* Description : Close the native channel, remove its link bindings and release its resources.
* Parameters  : handle : [I/O] Registered DL handle to release; becomes invalid on success.
* Return      : DL_OK on success; otherwise a DL error.
* Notes       : Only an OPEN, INITIALIZED or STOPPED channel without an active worker may be closed. A
*               failed close retains the handle for retry.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_CloseChannel(DL_Handle_t* handle);
//Release driver DLL references after closing every handle; serialize shutdown with all other API calls.
//If shutdown fails, do not unload this DLL; retry cleanup.
/*
*********************************************************************************************************
*                                        DL_Shutdown
* Description : Release backend-wide resources and unload the vendor DLL after every channel has closed.
* Parameters  : None.
* Return      : DL_OK on success; DL_BUSY if channels remain open; otherwise a backend-specific error.
* Notes       : Serialize with other API calls. If shutdown fails, retain the DL DLL and retry cleanup.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_Shutdown(void);

//-----------------------------TP integration interface-----------------------------
//Function signatures match V9.1 TP and may be connected directly; DL does not dereference link or manager.
//Each physical CAN bus permits at most one pending frame to avoid ambiguity between identical frame confirmations.
/*
*********************************************************************************************************
*                                        DL_L_Data_request
* Description : Route a TP CAN frame submission to its bound physical channel and enforce the absolute
*               deadline.
* Parameters  : link : [I] Opaque TP link pointer registered by DL_BindLink.
*               msg : [I] CAN frame to submit; copied before returning on acceptance.
*               token : [I] Unique nonzero TP submission token.
*               deadline_us : [I] Absolute transmit-submission deadline in the shared microsecond clock
*                 domain.
* Return      : TP_DL_OK, TP_DL_BUSY, TP_DL_EXPIRED or TP_DL_ERROR.
* Notes       : Only TP_DL_OK creates a confirmation obligation. The deadline applies to submission, not
*               the subsequent confirmation timeout.
*********************************************************************************************************
*/
DL_API tp_dl_result_t DL_CALL DL_L_Data_request(can_iso_tp_link_t* link,
	const struct tp_can_frame_t* msg, uint64_t token, uint64_t deadline_us);
/*
*********************************************************************************************************
*                                        DL_GetTimeUs
* Description : Provide the shared monotonic clock used by DL and TP.
* Parameters  : context : [I] Unused opaque context, retained for TP clock callback compatibility.
* Return      : Current monotonic time in microseconds; zero on clock failure.
* Notes       : None.
*********************************************************************************************************
*/
DL_API uint64_t DL_CALL DL_GetTimeUs(void* context);

//-----------------------------Queries and utility functions-----------------------------
/*
*********************************************************************************************************
*                                        DL_GetStatistics
* Description : Copy a coherent physical-channel statistics snapshot.
* Parameters  : handle : [I] Registered DL handle to query.
*               stats : [O] Destination for the statistics snapshot.
* Return      : DL_OK on success; DL_INVALID_PARAM for an invalid handle or destination.
* Notes       : None.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_GetStatistics(DL_Handle_t* handle, struct DL_Statistics* stats);
//Vector/ControlCAN bus state is the worker's most recent observation; it is UNKNOWN before the first observation.
/*
*********************************************************************************************************
*                                        DL_GetChannelStatus
* Description : Query the channel lifecycle state and available native CAN controller status.
* Parameters  : handle : [I] Registered DL handle to query.
*               status : [O] Destination for normalized channel and native driver status.
* Return      : DL_OK on success, including unavailable native status; otherwise a DL error.
* Notes       : Vector/ControlCAN report observed bus state; UNKNOWN does not imply a healthy bus.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_GetChannelStatus(DL_Handle_t* handle, struct DL_ChannelStatus* status);
/*
*********************************************************************************************************
*                                        DL_GetErrorText
* Description : Convert a native backend driver status to a printable error string.
* Parameters  : driver_status : [I] Native status returned by the same DL backend.
*               text : [O] Caller-provided destination text buffer.
*               capacity : [I] Available text buffer size in bytes.
* Return      : DL_OK on success; otherwise a DL error.
* Notes       : Use the backend that produced the status because native error codes differ.
*********************************************************************************************************
*/
DL_API dl_status_t DL_CALL DL_GetErrorText(uint32_t driver_status, char* text, size_t capacity);
#ifdef __cplusplus
}
#endif
#endif
