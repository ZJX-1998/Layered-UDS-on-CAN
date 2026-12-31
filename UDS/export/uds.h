/*
*********************************************************************************************************
*                                                 uds.h
* Description: Public C ABI for timing, diagnostic transactions, callbacks and native scheduling.
*********************************************************************************************************
*/
#ifndef UDS_H
// Guard the public UDS declarations against repeated inclusion.
#define UDS_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Public ABI: fixed-width types, native pointer alignment and stdcall on Win32. */
#if defined(_WIN32)
// Use stdcall on Windows for exported functions and callbacks.
#define UDS_CALL __stdcall
#if defined(UDS_BUILD_DLL)
// Export functions from the Windows DLL.
#define UDS_API __declspec(dllexport)
#elif defined(UDS_SHARED)
// Import functions from the Windows DLL.
#define UDS_API __declspec(dllimport)
#else
// Use undecorated declarations for direct source integration.
#define UDS_API
#endif
#else
// Use the native calling convention on non-Windows hosts.
#define UDS_CALL
// Keep public symbols visible in a hidden-visibility build.
#define UDS_API __attribute__((visibility("default")))
#endif

#define UDS_ABI_VERSION 1u                 // Public interface version.
#define UDS_VERSION_MAJOR 1u               // Major release number.
#define UDS_MAX_CLIENTS 64u                // Maximum clients per manager.
#define UDS_MAX_FUNCTIONAL 32u             // Maximum functional groups per manager.
#define UDS_NO_DEADLINE UINT64_MAX         // No scheduled deadline.
#define UDS_NO_ENDPOINT UINT64_C(0)         // Unbound transport endpoint.

/* Status values are distinct from the ECU's negative response code. */
typedef int32_t uds_status_t;              // Stable signed 32-bit result.
// Request outcomes, polling states and local errors.
enum {
    UDS_OK = 0,                             // Positive response / API success.
    UDS_NO_POSITIVE_RESPONSE = 1,           // Suppressed request elapsed without a response; not ECU success.
    UDS_NEGATIVE_RESPONSE = 2,              // Final ECU negative response; raw PDU available.
    UDS_PENDING = 3,                        // Transaction not yet complete.
    UDS_E_INVALID = -1,                     // Invalid argument or configuration.
    UDS_E_BUSY = -2,                        // Active transaction or result not collected.
    UDS_E_MEMORY = -3,                      // Allocation failure.
    UDS_E_STATE = -4,                       // Invalid lifecycle state.
    UDS_E_TRANSPORT = -5,                   // Transport failed.
    UDS_E_TX_TIMEOUT = -6,                  // Submission/confirmation deadline expired.
    UDS_E_P2 = -7,                          // Response start timeout.
    UDS_E_P2_STAR = -8,                     // Enhanced response start timeout.
    UDS_E_P6 = -9,                          // Complete response timeout.
    UDS_E_P6_STAR = -10,                    // Enhanced complete response timeout.
    UDS_E_TOTAL_TIMEOUT = -11,              // Whole transaction deadline expired.
    UDS_E_PENDING_LIMIT = -12,              // Matching NRC 0x78 count exceeded the nonzero configured limit.
    UDS_E_CANCELLED = -13,                  // Explicit local cancellation.
    UDS_E_BUFFER = -14,                     // Client retention capacity or caller output capacity exceeded.
    UDS_E_DESYNC = -15,                     // Explicit resynchronization required.
    UDS_E_PROTOCOL = -16,                   // Malformed matching response.
    UDS_E_STOPPED = -17,                     // Manager stopped.
    UDS_E_WAIT_TIMEOUT = -18                // Caller wait expired; request remains active.
};

typedef struct uds_manager_t uds_manager_t; // Opaque manager owner.
typedef struct uds_client_t uds_client_t;   // Opaque ECU connection.
typedef uint32_t uds_send_result_t;        // Transport admission result.
// Admission decisions returned synchronously by T_Data_request.
enum {
    UDS_SEND_ACCEPTED = 0,                  // Exactly one confirmation is owed; TX buffer borrowed.
    UDS_SEND_BUSY = 1,                      // Not accepted; no confirmation.
    UDS_SEND_ERROR = 2                      // Not accepted; no confirmation.
};
// Source of response timing values after a session transition.
enum {
    UDS_TIMING_MANUAL = 0,                  // Use local timing values.
    UDS_TIMING_FROM_SERVER = 1              // Update P2/P2* from valid 0x50 responses.
};
// Select the transport event that completes the response timing window.
enum {
    UDS_RESPONSE_START = 0,                 // P2/P2*: transport provides start-of-message.
    UDS_RESPONSE_COMPLETE = 1              // P6/P6*: transport only provides complete messages.
};
// Choose at most one automatic TesterPresent policy for a client.
enum {
    UDS_KEEP_ALIVE_DISABLED = 0,            // No automatic TesterPresent.
    UDS_KEEP_ALIVE_PHYSICAL_SEQUENTIAL = 1, // Send physical 3E80 when idle.
    UDS_KEEP_ALIVE_FUNCTIONAL_CONCURRENT = 2 // Send shared functional 3E80.
};
// Bit flags that can be combined in uds_request_options_t.flags.
enum {
    UDS_REQUEST_SUPPRESS_POSITIVE = 1u,     // Caller already encoded the SPRMIB. Observe the P3 wait.
    UDS_REQUEST_MASK_SUBFUNCTION = 2u,     // Ignore bit 7 in first echoed parameter.
    UDS_REQUEST_FUNCTIONAL = 4u            // Functional TX, collect only this client's physical RX.
};

/* Transport functions are non-blocking, called outside the UDS state lock.
 * An accepted buffer remains valid until its confirmation, even on timeout.
 * Clock values used by all transports and manager must share one monotonic epoch. */

/*
*********************************************************************************************************
*                                              uds_clock_fn
* Description: Read the host clock from any API or worker thread.
* Parameters : context : [I] Caller-owned context passed through to the callback.
* Return     : Monotonic microseconds in the shared transport epoch.
* Notes      : Must be fast, thread-safe and non-reentrant.
*********************************************************************************************************
*/
typedef uint64_t (UDS_CALL *uds_clock_fn)(void* context);

/*
*********************************************************************************************************
*                                         uds_t_data_request_fn
* Description: Submit a complete UDS payload through the configured transport.
* Parameters : context : [I] Caller-owned context passed through to the callback.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              token : [I] Local token supplied with this transmission.
*              payload : [I] Borrowed transmit payload, immutable through confirmation.
*              size : [I] Payload length in bytes.
* Return     : UDS_SEND_ACCEPTED, UDS_SEND_BUSY or UDS_SEND_ERROR.
* Notes      : Only ACCEPTED borrows the bytes until exactly one TX confirmation. BUSY may be retried.
*********************************************************************************************************
*/
typedef uds_send_result_t (UDS_CALL *uds_t_data_request_fn)(
    void* context, uint64_t endpoint, uint64_t token,
    const uint8_t* payload, uint32_t size);

/*
*********************************************************************************************************
*                                          uds_t_data_cancel_fn
* Description: Request a best-effort cancellation of the matching transport activity.
* Parameters : context : [I] Caller-owned context passed through to the callback.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              token : [I] Local token supplied with this transmission.
* Return     : None.
* Notes      : An accepted TX still requires a confirmation. Do not wait inside this callback.
*********************************************************************************************************
*/
typedef void (UDS_CALL *uds_t_data_cancel_fn)(
    void* context, uint64_t endpoint, uint64_t token);

/*
*********************************************************************************************************
*                                        uds_transport_process_fn
* Description: Advance transport queues and timers during a manager pass.
* Parameters : context : [I] Caller-owned context passed through to the callback.
* Return     : Zero on success, nonzero for a transport fault.
* Notes      : Pair this hook with next_deadline_us.
*********************************************************************************************************
*/
typedef int32_t (UDS_CALL *uds_transport_process_fn)(void* context);

/*
*********************************************************************************************************
*                                       uds_transport_deadline_fn
* Description: Read the transport scheduler's next absolute deadline.
* Parameters : context : [I] Caller-owned context passed through to the callback.
* Return     : Microseconds, zero for immediate work or UDS_NO_DEADLINE.
* Notes      : Use the same epoch as the manager clock.
*********************************************************************************************************
*/
typedef uint64_t (UDS_CALL *uds_transport_deadline_fn)(void* context);

// Host-provided transport hooks. Only accepted submissions transfer temporary buffer ownership.
struct uds_transport_t {
    void* context;                          // Borrowed transport context.
    uds_t_data_request_fn T_Data_request;   // Required: submit complete PDU.
    uds_t_data_cancel_fn T_Data_cancel;     // Optional: abort pending transport transaction.
    uds_transport_process_fn process;      // Optional: drive transport worker.
    uds_transport_deadline_fn next_deadline_us; // Required with process: next scheduler deadline.
};

// Clock and transport policy shared by all clients of one manager.
struct uds_manager_config_t {
    uds_clock_fn get_time_us;              // Optional: native monotonic clock if NULL.
    void* clock_context;                   // Borrowed clock context.
    struct uds_transport_t transport;      // Transport dispatch table, copied by manager.
    uint32_t retry_interval_ms;             // Retry of unaccepted BUSY submission.
};

// Per-client budgets in milliseconds, plus the pending limit and timing selectors.
struct uds_timing_t {
    uint32_t p2_client_ms;                   // Initial response start timeout.
    uint32_t p2_star_client_ms;              // Enhanced response start timeout.
    uint32_t p6_client_ms;                   // Initial complete response timeout.
    uint32_t p6_star_client_ms;              // Enhanced complete response timeout.
    uint32_t p3_client_phys_ms;              // Suppressed physical request minimum interval.
    uint32_t p3_client_func_ms;              // Functional minimum interval contribution.
    uint32_t s3_client_ms;                   // Keep-alive period.
    uint32_t s3_server_ms;                   // Known ECU timeout, zero = unknown.
    uint32_t delta_p2_ms;                    // Server-derived initial P2 allowance.
    uint32_t delta_p2_star_ms;               // Server-derived enhanced P2 allowance.
    uint32_t delta_p6_ms;                    // Server-derived initial P6 allowance.
    uint32_t delta_p6_star_ms;               // Server-derived enhanced P6 allowance.
    uint32_t tx_timeout_ms;                  // Maximum submit/confirm duration.
    uint32_t request_timeout_ms;             // Entire transaction, zero = unlimited.
    uint32_t max_pending_count;              // Maximum 0x78 count, zero = unlimited.
    uint32_t timing_mode;                    // UDS_TIMING_*.
    uint32_t response_mode;                  // UDS_RESPONSE_*.
};

// Endpoint identifiers, timing policy and per-client storage limits copied during registration.
struct uds_client_config_t {
    struct uds_timing_t timing;             // Independent timing configuration.
    uint64_t physical_endpoint;              // Unique nonzero transport endpoint.
    uint64_t functional_endpoint;            // Shared functional TX endpoint, or zero.
    uint32_t keep_alive_mode;                 // UDS_KEEP_ALIVE_*.
    uint32_t max_request_size;                // Largest copied transmit payload.
    uint32_t max_response_size;               // Largest retained response payload.
};

// Per-request overrides. An all-zero value selects the normal positive-response path.
struct uds_request_options_t {
    uint32_t flags;                          // UDS_REQUEST_*.
    uint32_t echo_len;                       // Number of request bytes after SID to check in positive response.
    uint32_t timeout_ms;                     // Whole-transaction override, zero = client setting.
};

// Outcome of one user request. The ECU NRC and local status have separate fields.
struct uds_result_t {
    int32_t status;                         // UDS_OK, NRC, no-positive or error.
    int32_t transport_status;               // Original lower-layer result, if available.
    uint32_t response_len;                  // Total final response length (even if too large).
    uint32_t pending_count;                 // Number of matching response-pending messages.
    uint32_t nrc;                           // Final NRC, zero if not applicable.
    uint32_t reserved;                      // Always zero.
    uint64_t transaction_id;                // Unique local transaction token.
    uint64_t elapsed_us;                    // Elapsed transaction time.
};

// Snapshot obtained under the manager lock. Values describe local observations only.
struct uds_client_status_t {
    uint32_t session;                       // Known session type, zero = unknown.
    uint32_t server_p2_ms;                  // Last reported P2ServerMax; zero if unavailable.
    uint32_t server_p2_star_ms;              // Last reported P2*ServerMax.
    uint32_t active;                        // Transaction/transport active.
    uint32_t desynchronized;                // Explicit recovery required.
    uint32_t pending_count;                 // Current or most recently started transaction, including internal requests.
    uint32_t keep_alive_sent;                // Successful group TX or completed physical keep-alive. No ECU acknowledgement implied.
    uint32_t keep_alive_failed;              // Failed/missed keep-alive count.
    uint32_t unexpected_responses;          // Unmatched/unsolicited response count.
    uint32_t result_ready;                  // Application result available.
};

// Runtime dimensions used to check the compiled ABI before marshalling a configuration.
struct uds_abi_info_t {
    uint32_t abi_version;                   // Public ABI version.
    uint32_t pointer_size;                  // Pointer width in bytes.
    uint32_t manager_config_size;           // Size of manager configuration.
    uint32_t transport_size;                // Size of transport dispatch table.
    uint32_t timing_size;                   // Size of timing configuration.
    uint32_t client_config_size;            // Size of client configuration.
    uint32_t request_options_size;          // Size of request options.
    uint32_t result_size;                   // Size of transaction result.
    uint32_t client_status_size;            // Size of client status.
    uint32_t max_clients;                   // Maximum supported clients.
    uint32_t max_functional;                // Maximum functional endpoints.
};

// Structure selectors accepted by uds_get_abi_layout.
enum {
    UDS_ABI_MANAGER_CONFIG = 0,             // Manager configuration layout.
    UDS_ABI_TRANSPORT,                       // Transport layout.
    UDS_ABI_TIMING,                          // Timing layout.
    UDS_ABI_CLIENT_CONFIG,                   // Client configuration layout.
    UDS_ABI_REQUEST_OPTIONS,                 // Options layout.
    UDS_ABI_RESULT,                          // Result layout.
    UDS_ABI_CLIENT_STATUS                   // Client status layout.
};
// Storage limit for one structure layout returned to foreign-language callers.
#define UDS_ABI_MAX_MEMBERS 24u
// Field offsets and widths, in bytes, for one selected public structure.
struct uds_abi_layout_t {
    uint32_t size;                          // Structure size.
    uint32_t alignment;                     // Structure alignment.
    uint32_t count;                         // Number of members.
    uint32_t offset[UDS_ABI_MAX_MEMBERS];    // Member offsets in declaration order.
    uint32_t member_size[UDS_ABI_MAX_MEMBERS]; // Member sizes.
};

/* ABI and defaults: [O] output structure; [I] its byte capacity. */

/*
*********************************************************************************************************
*                                            uds_get_abi_info
* Description: Report the sizes and limits compiled into this UDS binary.
* Parameters : info : [O] Native version, capacity and object sizes.
*              size : [I] Destination capacity in bytes.
* Return     : UDS_OK, or UDS_E_INVALID for a null or undersized output.
* Notes      : Compare the ABI revision and pointer size before passing handles between modules.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_get_abi_info(struct uds_abi_info_t* info, uint32_t size);

/*
*********************************************************************************************************
*                                           uds_get_abi_layout
* Description: Report native alignment, member offsets and widths for one public structure.
* Parameters : type : [I] Public structure selector from UDS_ABI_*.
*              layout : [O] Native layout and member dimensions.
*              size : [I] Destination capacity in bytes.
* Return     : UDS_OK, or UDS_E_INVALID for an unknown type or unusable destination.
* Notes      : Entries follow the declaration order in uds.h.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_get_abi_layout(uint32_t type, struct uds_abi_layout_t* layout, uint32_t size);

/*
*********************************************************************************************************
*                                       uds_manager_init_defaults
* Description: Clear the manager configuration and select a 1 ms admission retry interval.
* Parameters : config : [O] Manager configuration to initialize.
* Return     : None.
* Notes      : Assign the transport request callback before creation.
*********************************************************************************************************
*/
UDS_API void UDS_CALL uds_manager_init_defaults(struct uds_manager_config_t* config);

/*
*********************************************************************************************************
*                                        uds_client_init_defaults
* Description: Initialize client timing, capacities and policy defaults.
* Parameters : config : [O] Client configuration to initialize.
* Return     : None.
* Notes      : Choose a unique nonzero physical endpoint before creation.
*********************************************************************************************************
*/
UDS_API void UDS_CALL uds_client_init_defaults(struct uds_client_config_t* config);

/* Lifecycle: create and register clients before start. Stop joins worker.
 * [I] config, manager; [O] out. Destroy requires all lower-layer producers
 * quiescent, no active API callers and no outstanding borrowed TX buffers.
 * Manual process mode: do not start native worker; a single owner calls process.
 */

/*
*********************************************************************************************************
*                                           uds_manager_create
* Description: Copy host hooks and initialize the manager's synchronization resources.
* Parameters : config : [I] Manager settings and borrowed callback addresses.
*              out : [O] New manager handle, cleared on failure.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_MEMORY.
* Notes      : Supply both transport scheduler hooks or leave both null. Keep callback contexts alive.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_manager_create(const struct uds_manager_config_t* config, uds_manager_t** out);

/*
*********************************************************************************************************
*                                           uds_client_create
* Description: Register an ECU and reserve independent request and response storage.
* Parameters : manager : [I/O] Manager whose state or lifetime changes.
*              config : [I] Per-ECU timing, endpoint and buffer settings.
*              out : [O] New manager-owned client handle, cleared on failure.
* Return     : UDS_OK, UDS_E_INVALID, UDS_E_STATE or UDS_E_MEMORY.
* Notes      : Register every client before the first process call or worker start. The manager owns the
*              client.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_client_create(uds_manager_t* manager, const struct uds_client_config_t* config, uds_client_t** out);

/*
*********************************************************************************************************
*                                           uds_manager_start
* Description: Seal registration and start the native scheduler for this manager.
* Parameters : manager : [I/O] Manager whose state or lifetime changes.
* Return     : UDS_OK, UDS_E_STATE, UDS_E_INVALID or UDS_E_MEMORY.
* Notes      : Requires at least one client. Do not call manual process with a running worker.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_manager_start(uds_manager_t* manager);

/*
*********************************************************************************************************
*                                            uds_manager_stop
* Description: Stop admission, finish outstanding user requests locally and join the worker.
* Parameters : manager : [I/O] Manager whose state or lifetime changes.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_BUSY during a manual pass.
* Notes      : Call from the owner thread. Continue draining the transport before destroying this
*              manager.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_manager_stop(uds_manager_t* manager);

/*
*********************************************************************************************************
*                                          uds_manager_destroy
* Description: Release the stopped manager, its clients and all client buffers.
* Parameters : manager : [I/O] Manager whose state or lifetime changes.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_BUSY if work or TX loans remain.
* Notes      : Quiesce every producer and API caller first. All client handles expire on success.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_manager_destroy(uds_manager_t* manager);

/*
*********************************************************************************************************
*                                          uds_manager_process
* Description: Run one nonblocking transport and UDS scheduling pass in manual mode.
* Parameters : manager : [I/O] Manager whose state or lifetime changes.
* Return     : UDS_OK, UDS_E_BUSY, UDS_E_STOPPED, UDS_E_TRANSPORT or UDS_E_INVALID.
* Notes      : Use one scheduling owner. Pump timers even when no new frames arrive.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_manager_process(uds_manager_t* manager);

/*
*********************************************************************************************************
*                                      uds_manager_next_deadline_us
* Description: Inspect the earliest UDS deadline and, in idle manual mode, the transport deadline.
* Parameters : manager : [I] Manager to inspect.
* Return     : Absolute microseconds, zero for immediate work, or UDS_NO_DEADLINE.
* Notes      : A newly admitted request or receive event can advance the deadline.
*********************************************************************************************************
*/
UDS_API uint64_t UDS_CALL uds_manager_next_deadline_us(uds_manager_t* manager);

/*
*********************************************************************************************************
*                                            uds_manager_wake
* Description: Signal a change so the worker can recompute its next deadline.
* Parameters : manager : [I/O] Manager whose state or lifetime changes.
* Return     : None.
* Notes      : The hook schedules work without recursively running the state machine.
*********************************************************************************************************
*/
UDS_API void UDS_CALL uds_manager_wake(uds_manager_t* manager);

/*
*********************************************************************************************************
*                                          uds_manager_clock_us
* Description: Read the manager clock or the native monotonic clock for a null context.
* Parameters : manager : [I] Manager context or NULL for the platform clock.
* Return     : Monotonic microseconds.
* Notes      : Never configure this callback to call itself through the same manager.
*********************************************************************************************************
*/
UDS_API uint64_t UDS_CALL uds_manager_clock_us(void* manager);

/* Client configuration: [I] client, timing/mode/session; [O] timing/status.
 * Only idle clients may change timing/mode or assert a session manually. */

/*
*********************************************************************************************************
*                                         uds_client_set_timing
* Description: Replace the complete timing profile of an idle client and reschedule its keep-alive.
* Parameters : client : [I/O] Client whose transaction or session state changes.
*              timing : [I] Complete client timing profile in milliseconds.
* Return     : UDS_OK, UDS_E_BUSY or UDS_E_INVALID.
* Notes      : Use get_timing first to retain fields that should stay unchanged.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_client_set_timing(uds_client_t* client, const struct uds_timing_t* timing);

/*
*********************************************************************************************************
*                                         uds_client_get_timing
* Description: Copy the effective timing profile under the manager lock.
* Parameters : client : [I] Client to inspect.
*              timing : [O] Snapshot of the effective timing profile.
* Return     : UDS_OK or UDS_E_INVALID.
* Notes      : Server-derived timing may differ from the original client configuration.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_client_get_timing(uds_client_t* client, struct uds_timing_t* timing);

/*
*********************************************************************************************************
*                                       uds_client_set_keep_alive
* Description: Change the keep-alive policy and reset the next due time.
* Parameters : client : [I/O] Client whose transaction or session state changes.
*              mode : [I] Disabled, physical sequential or functional concurrent mode.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_BUSY.
* Notes      : Concurrent mode requires a configured functional endpoint and a known non-default session
*              to transmit.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_client_set_keep_alive(uds_client_t* client, uint32_t mode);

/*
*********************************************************************************************************
*                                         uds_client_set_session
* Description: Record a session already established by the application and clear cached server values.
* Parameters : client : [I/O] Client whose transaction or session state changes.
*              session : [I] Session type from 0 to 127, with zero indicating unknown.
* Return     : UDS_OK, UDS_E_INVALID or UDS_E_BUSY.
* Notes      : This operation sends no diagnostic request and does not restore earlier client timing.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_client_set_session(uds_client_t* client, uint32_t session);

/*
*********************************************************************************************************
*                                         uds_client_get_status
* Description: Read a synchronized snapshot of transaction, session and keep-alive state.
* Parameters : client : [I] Client to inspect.
*              status : [O] Client state and diagnostic counters.
* Return     : UDS_OK or UDS_E_INVALID.
* Notes      : Read result_ready separately from active. An error can be available before a late TX
*              confirmation.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_client_get_status(uds_client_t* client, struct uds_client_status_t* status);

/*
*********************************************************************************************************
*                                           uds_client_recover
* Description: Clear local desynchronization and invalidate the cached session and server values.
* Parameters : client : [I/O] Client whose transaction or session state changes.
* Return     : UDS_OK, UDS_E_BUSY or UDS_E_INVALID.
* Notes      : Call only after draining late replies and checking the ECU state. This routine does not
*              flush the bus.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_client_recover(uds_client_t* client);

/* Requests: [I] client, req, req_len, options, response capacity, wait_ms;
 * [O] transaction token, resp, result. Request bytes copied before returning.
 * get_result consumes a ready result except when the caller's buffer is too small.
 * wait does not consume; UINT32_MAX waits indefinitely. Sync requires native worker.
 */

/*
*********************************************************************************************************
*                                        uds_client_request_async
* Description: Copy a physical request and queue one transaction for the client.
* Parameters : client : [I/O] Client whose transaction or session state changes.
*              req : [I] Request bytes including the service identifier.
*              req_len : [I] Payload length in bytes.
*              options : [I] Optional echo, suppression and transaction timeout settings, or NULL.
*              transaction_id : [O] Optional destination for the local transaction token.
* Return     : UDS_OK on admission, or a negative status before transmission.
* Notes      : The optional local token tracks TX confirmation only. Consume the result before reusing
*              the client.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_client_request_async(uds_client_t* client, const uint8_t* req,
    uint32_t req_len, const struct uds_request_options_t* options, uint64_t* transaction_id);

/*
*********************************************************************************************************
*                                            uds_client_wait
* Description: Wait for a user transaction to become readable without consuming its result.
* Parameters : client : [I] Client to inspect.
*              wait_ms : [I] Wait limit in milliseconds, or UINT32_MAX for an indefinite wait.
* Return     : UDS_OK when ready, UDS_E_WAIT_TIMEOUT, UDS_E_STATE or UDS_E_INVALID.
* Notes      : A caller wait timeout leaves the transaction active. Another thread must service the
*              manager.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_client_wait(uds_client_t* client, uint32_t wait_ms);

/*
*********************************************************************************************************
*                                         uds_client_get_result
* Description: Copy a completed transaction's metadata and retained payload to the caller.
* Parameters : client : [I/O] Client whose transaction or session state changes.
*              resp : [O] Destination for the final response, nullable only with zero capacity.
*              resp_cap : [I] Available response buffer bytes.
*              result : [O] Terminal metadata, including required response length and NRC.
* Return     : Transaction status, UDS_PENDING, UDS_E_BUFFER or UDS_E_INVALID.
* Notes      : If the caller buffer is too small, retry with result.response_len bytes. Internal overflow
*              has no retained PDU.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_client_get_result(uds_client_t* client, uint8_t* resp,
    uint32_t resp_cap, struct uds_result_t* result);

/*
*********************************************************************************************************
*                                           uds_client_request
* Description: Queue a physical request, wait for completion and retrieve the final result.
* Parameters : client : [I/O] Client whose transaction or session state changes.
*              req : [I] Request bytes including the service identifier.
*              req_len : [I] Payload length in bytes.
*              options : [I] Optional echo, suppression and transaction timeout settings, or NULL.
*              resp : [O] Destination for the final response, nullable only with zero capacity.
*              resp_cap : [I] Available response buffer bytes.
*              result : [O] Terminal metadata, including required response length and NRC.
* Return     : Final transaction status or a negative admission, wait or copy error.
* Notes      : Requires a running worker. Early admission errors need not write the result. Never block
*              the worker here.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_client_request(uds_client_t* client, const uint8_t* req,
    uint32_t req_len, const struct uds_request_options_t* options, uint8_t* resp,
    uint32_t resp_cap, struct uds_result_t* result);

/*
*********************************************************************************************************
*                                           uds_client_cancel
* Description: Cancel the current application transaction and notify waiting callers.
* Parameters : client : [I/O] Client whose transaction or session state changes.
* Return     : UDS_OK, UDS_E_STATE or UDS_E_INVALID.
* Notes      : Collect the cancellation result. A submitted request can still execute at the ECU.
*********************************************************************************************************
*/
UDS_API uds_status_t UDS_CALL uds_client_cancel(uds_client_t* client);

/* Transport callbacks: [I] manager, endpoint, token, transport_status,
 * borrowed payload, size. Zero transport_status means successful transport.
 * May be called from native worker or external producer threads.
 * The core copies only the final matching response before returning. */

/*
*********************************************************************************************************
*                                           uds_T_Data_confirm
* Description: Retire the matching TX loan and advance physical response timing or functional pacing.
* Parameters : manager : [I/O] Manager whose state or lifetime changes.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              token : [I] Local token supplied with this transmission.
*              transport_status : [I] Lower-layer status, with zero indicating successful transport.
* Return     : None.
* Notes      : Report exactly one confirmation per accepted submission. A mismatched token is ignored.
*********************************************************************************************************
*/
UDS_API void UDS_CALL uds_T_Data_confirm(uds_manager_t* manager, uint64_t endpoint,
    uint64_t token, int32_t transport_status);

/*
*********************************************************************************************************
*                                        uds_T_DataSOM_indication
* Description: Suspend a start-of-response timer while the transport reassembles a candidate response.
* Parameters : manager : [I/O] Manager whose state or lifetime changes.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              size : [I] Total reassembled PDU length announced at reception start.
* Return     : None.
* Notes      : Complete-message timing ignores this event. Only the final PDU can establish the SID
*              match.
*********************************************************************************************************
*/
UDS_API void UDS_CALL uds_T_DataSOM_indication(uds_manager_t* manager, uint64_t endpoint, uint32_t size);

/*
*********************************************************************************************************
*                                         uds_T_Data_indication
* Description: Validate the complete received PDU, extend pending timing or publish the terminal result.
* Parameters : manager : [I/O] Manager whose state or lifetime changes.
*              endpoint : [I] Nonzero logical endpoint identifier, independent of CAN IDs.
*              payload : [I] Borrowed incoming PDU bytes, potentially absent on transport error.
*              size : [I] Payload length in bytes.
*              transport_status : [I] Lower-layer status, with zero indicating successful transport.
* Return     : None.
* Notes      : Borrowed data is read during the call. A matching 7F SID 78 never retransmits the request.
*********************************************************************************************************
*/
UDS_API void UDS_CALL uds_T_Data_indication(uds_manager_t* manager, uint64_t endpoint,
    const uint8_t* payload, uint32_t size, int32_t transport_status);

/*
*********************************************************************************************************
*                                          uds_get_error_string
* Description: Translate the signed UDS API status into a short English diagnostic string.
* Parameters : status : [I] Signed UDS status code.
* Return     : Borrowed static string valid while this module is loaded.
* Notes      : Inspect result.nrc separately for the ECU rejection reason.
*********************************************************************************************************
*/
UDS_API const char* UDS_CALL uds_get_error_string(uds_status_t status);

#ifdef __cplusplus
}
#endif
#endif
