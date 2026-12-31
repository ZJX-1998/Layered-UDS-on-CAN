/*
*********************************************************************************************************
*                                             uds_internal.h
* Description: Private client states, manager resources and timer helpers.
*********************************************************************************************************
*/
#ifndef UDS_INTERNAL_H
// Guard the private manager and transaction definitions.
#define UDS_INTERNAL_H
#include "uds.h"
#include "uds_pc.h"

// Client transaction phases. Only the scheduler or a synchronized callback advances these states.
enum uds_phase {
    // PH_IDLE accepts work. PH_QUEUED awaits admission. PH_WAIT_TX awaits confirmation.
    // PH_WAIT_START tracks the response deadline. PH_WAIT_RX tracks segmented reception.
    // PH_WAIT_P3 observes a silent request. PH_DONE retains a terminal result or outstanding TX loan.
    PH_IDLE, PH_QUEUED, PH_WAIT_TX, PH_WAIT_START, PH_WAIT_RX, PH_WAIT_P3, PH_DONE
};

// One manual TX slot and shared 3E 80 schedule per functional endpoint.
struct uds_functional {
    // endpoint identifies the group. token identifies its current TX. due limits BUSY retries.
    // tx_deadline bounds submission and confirmation. next_allowed enforces the group P3 guard (absolute
    // us).
    uint64_t endpoint, token, due, tx_deadline, next_allowed;
    // pending marks a TX loan. submitting protects the active send call. cancel_needed requests an abort.
    // failed prevents a timed-out keep-alive from being counted twice.
    uint8_t pending, submitting, cancel_needed, failed;
    uds_client_t* sender; // Manual functional TX owner until confirmation or rejected admission.
};

// Per-ECU state protected by the parent manager lock.
struct uds_client_t {
    // Parent manager, which owns this client and its synchronization objects.
    uds_manager_t* manager;
    // Private copy of policies, endpoint IDs, timing and storage limits.
    struct uds_client_config_t config;
    // Session cache and diagnostic counters used to build status snapshots.
    struct uds_client_status_t status;
    // Echo rules, suppression policy and optional timeout override for the current request.
    struct uds_request_options_t options;
    // Terminal metadata and in-progress NRC 0x78 counter.
    struct uds_result_t result;
    // Client-owned transmit buffer retained until the matching confirmation.
    uint8_t* tx;
    // Client-owned copy of the final matching response.
    uint8_t* rx;
    // Number of request bytes submitted to the transport.
    uint32_t tx_len;
    // Bytes retained in rx. Zero if the complete response exceeded the internal capacity.
    uint32_t stored_len;
    // phase is the live state. before_som is restored when a segmented candidate does not match.
    enum uds_phase phase, before_som;
    // token identifies this TX. begun records admission. total and tx_deadline bound the transaction and
    // TX.
    // response_deadline bounds the current P2, P6 or P3 wait. next_try schedules another admission
    // attempt.
    uint64_t token, begun, total, tx_deadline, response_deadline, next_try;
    // next_allowed enforces P3. keep_due schedules TesterPresent. som_prior_deadline saves the original
    // wait.
    uint64_t next_allowed, keep_due, som_prior_deadline;
    // tx_pending tracks the buffer loan. submitting guards inline callbacks. cancel_needed defers the
    // abort.
    // internal selects automatic 3E. enhanced selects the starred timer. consumed records result
    // collection.
    uint8_t tx_pending, submitting, cancel_needed, internal, enhanced, consumed;
};

// Shared scheduler and storage for one set of client connections.
struct uds_manager_t {
    // Immutable copy of transport and clock hooks, including their borrowed context pointers.
    struct uds_manager_config_t config;
    // Serializes client state, deadlines and lifecycle transitions.
    uds_mutex_t lock;
    uds_cond_t wake;                        // Result wait condition.
    uds_worker_wake_t worker_wake;         // Native scheduler wake source.
    // Joinable native worker, valid while worker is set.
    uds_thread_t thread;
    // Registered client pointers, released by manager destruction.
    uds_client_t* clients[UDS_MAX_CLIENTS];
    // Functional endpoints shared across eligible clients.
    struct uds_functional groups[UDS_MAX_FUNCTIONAL];
    // count is the occupied client count. group_count is the number of distinct functional routes.
    uint32_t count, group_count;
    // token allocates nonzero TX identifiers. generation changes on each wake to close the sleep race.
    uint64_t token, generation;
    // worker tracks the thread. stopping blocks admission. processing prevents overlapping passes.
    // sealed closes registration. fault records a transport processing failure.
    uint8_t worker, stopping, processing, sealed, fault;
};

/*
*********************************************************************************************************
*                                                uds_now
* Description: Read the configured clock, falling back to the platform clock.
* Parameters : manager : [I] Manager to inspect.
* Return     : Current monotonic time in microseconds.
* Notes      : None.
*********************************************************************************************************
*/
uint64_t uds_now(const uds_manager_t* manager);

/*
*********************************************************************************************************
*                                               uds_after
* Description: Convert an interval to an absolute deadline while preserving the infinite sentinel.
* Parameters : now : [I] Current monotonic timestamp in microseconds.
*              ms : [I] Time interval in milliseconds.
* Return     : Deadline in microseconds, saturated at UINT64_MAX minus one.
* Notes      : None.
*********************************************************************************************************
*/
uint64_t uds_after(uint64_t now, uint32_t ms);

/*
*********************************************************************************************************
*                                              uds_changed
* Description: Advance the wake generation and notify result waiters and the scheduler.
* Parameters : manager : [I/O] Manager whose state or lifetime changes.
* Return     : None.
* Notes      : The caller holds the manager lock.
*********************************************************************************************************
*/
void uds_changed(uds_manager_t* manager);

/*
*********************************************************************************************************
*                                            uds_timing_valid
* Description: Validate nonzero budgets, defined timing modes and the known S3 limit.
* Parameters : timing : [I] Complete client timing profile in milliseconds.
* Return     : Nonzero for a usable profile.
* Notes      : Zero overall timeout or pending limit disables that specific limit.
*********************************************************************************************************
*/
int uds_timing_valid(const struct uds_timing_t* timing);

/*
*********************************************************************************************************
*                                           uds_apply_session
* Description: Update cached session information on a confirmed 0x50 or 0x51 response.
* Parameters : client : [I/O] Client whose transaction or session state changes.
*              payload : [I] Borrowed incoming PDU bytes, potentially absent on transport error.
*              size : [I] Payload length in bytes.
*              now : [I] Current monotonic timestamp in microseconds.
* Return     : None.
* Notes      : Decode big-endian P2 in milliseconds and P2* in 10 ms steps. Only automatic mode updates
*              client timing.
*********************************************************************************************************
*/
void uds_apply_session(uds_client_t* client, const uint8_t* payload, uint32_t size, uint64_t now);

/*
*********************************************************************************************************
*                                              uds_p3_phys
* Description: Calculate the physical no-positive-response guard.
* Parameters : client : [I] Client to inspect.
* Return     : Larger of physical P3 and the initial P2 or P6 budget, in milliseconds.
* Notes      : None.
*********************************************************************************************************
*/
uint32_t uds_p3_phys(const uds_client_t* client);

/*
*********************************************************************************************************
*                                              uds_p3_func
* Description: Calculate one client's contribution to the shared functional guard.
* Parameters : client : [I] Client to inspect.
* Return     : Larger of functional P3 and the initial P2 or P6 budget, in milliseconds.
* Notes      : None.
*********************************************************************************************************
*/
uint32_t uds_p3_func(const uds_client_t* client);
#endif
