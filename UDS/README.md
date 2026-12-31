# UDS client

[Project](../README.md) · [Client header](export/uds.h) · [Transport adapter](export/uds_tp_adapter.h) · [Timing implementation](uds/uds_session.c) · [Tests](../TESTING.md)

The UDS library tracks requests, responses, sessions and timers. A client represents one ECU. The manager schedules its clients and shared functional traffic. Application code supplies complete service PDUs and decides what the returned data means.

## Object model

| Object      | Purpose                                                                      | Lifetime                                           |
| ----------- | ---------------------------------------------------------------------------- | -------------------------------------------------- |
| Manager     | Worker or external scheduling, clock and transport                           | Owns client storage until destruction              |
| Client      | One physical endpoint, optional functional endpoint and one transaction slot | Create before starting the manager                 |
| Endpoint    | Nonzero local identifier bound to a transport link                           | Stable while callbacks or sends may be outstanding |
| Transaction | Request copy, timing, matching criteria, result and pending count            | Retained until the result is consumed              |

ABI version 1 supports up to 64 clients and 32 functional groups per manager. Check capacity limits at each layer. An endpoint identifier is local to the transport binding and independent of the CAN identifier.

## Native integration

Start with [the standalone example](examples/main.c) for an in-process transport, or [the TP integration test](tests/test_tp_integration.c) for a complete virtual stack. Both avoid physical adapters.

1. Check `uds_get_abi_info` and `uds_get_abi_layout` against the headers and the caller's structure layout. Use matching pointer size and the declared calling conventions.
2. Call `uds_manager_init_defaults`, then supply a transport and one monotonic clock epoch. Create the manager with `uds_manager_create`.
3. Apply `uds_client_init_defaults` before setting each client's endpoints, capacities, timing and session policy. Create it with `uds_client_create`.
4. Finish transport registration, then start scheduling with `uds_manager_start`. In external mode the owner must drive `uds_manager_process` and service `uds_manager_next_deadline_us`. A waiting caller cannot be the only thread capable of advancing the transaction.
5. Stop new work, finish cancellation and collect results. Call `uds_manager_stop` and quiesce transport callbacks before freeing their targets. Use `uds_manager_destroy` when no user or transport can reference the manager.

### ISO-TP adapter

The [adapter header](export/uds_tp_adapter.h) defines the function table, binding contract and callbacks. The host supplies TP function pointers at runtime.

| Phase    | Calls and responsibilities                                                                                                                         |
| -------- | -------------------------------------------------------------------------------------------------------------------------------------------------- |
| Create   | `uds_tp_adapter_create` accepts the TP API. `uds_tp_adapter_get_transport` supplies the UDS transport callbacks                                    |
| Connect  | `uds_tp_adapter_attach` associates both managers. `uds_tp_adapter_bind` maps each endpoint to a link and lane                                      |
| Schedule | `uds_tp_wake_worker` wakes the scheduler when TP needs service. Use `uds_manager_clock_us` for the shared clock                                    |
| Transmit | `uds_tp_N_USData_confirm` reports the final transport outcome for an accepted request                                                              |
| Receive  | `uds_tp_N_USData_FF_indication` signals the beginning of a segmented response. `uds_tp_N_USData_indication` delivers the terminal transport result |
| Release  | Keep the adapter alive while either manager can invoke callbacks. Use `uds_tp_adapter_destroy` after detachment from active traffic                |

For a custom transport, `UDS_SEND_ACCEPTED` borrows the request buffer until exactly one confirmation. `UDS_SEND_BUSY` and `UDS_SEND_ERROR` leave ownership with the caller. Return immediately from transport callbacks. Bridge events with `uds_T_Data_confirm`, `uds_T_DataSOM_indication` and `uds_T_Data_indication`. Notify an external scheduler through its configured wake mechanism.

## Submit and collect

The following C fragment assumes a ready client with a running worker. It reads the standard VIN DID. Validate the final response length and payload before displaying any result.

```c
struct uds_request_options_t options = {0};
struct uds_result_t result = {0};
const uint8_t request[] = {0x22, 0xF1, 0x90};
uint8_t response[64];

options.echo_len = 2;
options.timeout_ms = 5000;

uds_status_t rc = uds_client_request(
    client, request, sizeof(request), &options,
    response, sizeof(response), &result);

if (rc == UDS_OK && result.response_len == 20) {
    /* The 17 VIN bytes start at response[3]. */
} else if (rc == UDS_NEGATIVE_RESPONSE) {
    /* Inspect result.nrc and the retained negative PDU. */
} else if (rc == UDS_E_BUFFER && result.status != UDS_E_BUFFER) {
    /* Retry uds_client_get_result with result.response_len bytes. */
}
```

For concurrency, call `uds_client_request_async` for each independent client first. A successful submission copies the caller's request and assigns a transaction. Call `uds_client_wait` and then `uds_client_get_result` separately for each client.

- A wait that returns `UDS_OK` means the result is ready. Read the final status from the result call.
- `UDS_E_WAIT_TIMEOUT` ends the caller's wait. The transaction can still be active. Continue waiting or use `uds_client_cancel` when appropriate.
- `UDS_PENDING` from the result call means no result is available. A successfully collected result normally consumes the slot.
- If only the output buffer is too small, retry with the reported size. Internal retention overflow loses response data and cannot be repaired by increasing only the caller's output buffer.
- A client can reject the next request as busy while the previous transaction or its unread result occupies the slot.

## Matching and addressing

A positive reply normally has the request SID plus `0x40`. `echo_len` selects the number of subsequent request bytes to compare. For a DID it is usually 2. For a subfunction followed by a two-byte routine identifier it is 3. Service-specific lengths and content remain the workflow's responsibility.

| Flag                            | Behavior                                                                                          |
| ------------------------------- | ------------------------------------------------------------------------------------------------- |
| `UDS_REQUEST_MASK_SUBFUNCTION`  | Ignore bit 7 of the first echoed parameter during matching                                        |
| `UDS_REQUEST_SUPPRESS_POSITIVE` | Observe the silent-response window. The request must already encode the suppression bit           |
| `UDS_REQUEST_FUNCTIONAL`        | Transmit through the functional endpoint and collect only the selected client's physical response |

Keep functional addressing and suppression independent. The [PowerShell helpers](../Application/README.md#diagnostic-helpers) restrict a functional request to one response owner and a Classic CAN Single Frame. A silent completion cannot prove that an ECU executed the command.

## Response timing

The values below come from the [shipped application defaults](../Application/config/ecus.json) and [native initialization](uds/uds.c). Time budgets use milliseconds. Transport clock timestamps and the reported elapsed time use microseconds.

| Profile key              | Native default | JSON default | Meaning                                                          |
| ------------------------ | -------------- | ------------ | ---------------------------------------------------------------- |
| `P2`                     | 100            | 1000         | Initial response start                                           |
| `P2Star`                 | 5100           | 5100         | Next response start after pending                                |
| `P6`                     | 1000           | 1000         | Initial complete response                                        |
| `P6Star`                 | 6000           | 6000         | Next complete response after pending                             |
| `P3Phys`, `P3Func`       | 100 each       | 100 each     | Physical and functional silent-request guards                    |
| `S3Client`               | 2000           | 2000         | Keep-alive scheduling interval                                   |
| `S3Server`               | 0              | 5000         | Optional upper bound for validating the client interval          |
| `DeltaP2`, `DeltaP2Star` | 50, 100        | 50, 100      | Margins for negotiated response start                            |
| `DeltaP6`, `DeltaP6Star` | 950, 1000      | 950, 1000    | Margins for negotiated complete responses                        |
| `TxTimeout`              | 10000          | 10000        | Submission and transmission budget                               |
| `RequestTimeout`         | 60000          | 60000        | Whole transaction limit                                          |
| `MaxPending`             | 0              | 0            | Maximum matching pending responses. Zero removes the count limit |

### Choose the response event

- `ResponseMode = 0` uses P2 and P2*. A valid transport start indication can satisfy the start deadline before reassembly finishes. TP still enforces frame timing.
- `ResponseMode = 1` uses P6 and P6*. The complete response must arrive in the selected window. Allow for multi-frame transmission and flow control.

```mermaid
sequenceDiagram
    participant C as Client
    participant T as Transport
    participant E as ECU
    C->>T: Submit request
    T->>E: Send complete request
    T-->>C: Confirm TX and start initial window
    E-->>T: Matching response pending
    T-->>C: Rearm enhanced window
    E-->>T: Another matching pending response
    T-->>C: Rearm enhanced window again
    E-->>T: First Frame of final response
    T-->>C: Response start for mode 0
    E-->>T: Remaining response frames
    T-->>C: Complete response for mode 1 and final matching
```

Each matching NRC `0x78` restarts the selected enhanced window without resending the request. It does not restart the whole transaction limit. With `MaxPending = 3`, the fourth matching pending response exceeds the limit.

For suppressed requests the effective guard is the larger of the selected P3 value and the initial P2 or P6 budget. An ECU can still send a negative response.

### Choose the timing source

`TimingMode = 0` keeps local budgets. `TimingMode = 1` permits a matching six-byte session response with valid nonzero timing fields to update all four budgets. The server P2 field is in milliseconds. The server P2* field uses 10 ms units.

For example, the session response `50 02 00 32 01 F4` advertises 50 ms and 5000 ms. With the shipped margins the new budgets are as follows.

| Budget | Calculation | Effective value |
| ------ | ----------- | --------------- |
| P2     | 50 + 50     | 100 ms          |
| P2*    | 5000 + 100  | 5100 ms         |
| P6     | 50 + 950    | 1000 ms         |
| P6*    | 5000 + 1000 | 6000 ms         |

Read back the effective values with `uds_client_get_timing`. To change them, modify the full profile and use `uds_client_set_timing` on an idle client. A suppressed session change supplies no positive timing fields.

## Sessions and keep-alive

| `KeepAlive` | Behavior                                                                                      |
| ----------- | --------------------------------------------------------------------------------------------- |
| 0           | Disabled                                                                                      |
| 1           | Schedule physical TesterPresent when the client is idle                                       |
| 2           | Schedule shared functional TesterPresent on its own lane, including during physical transfers |

The automatic PDU is `3E 80`. Scheduling requires a known non-default session. A nonzero `S3Server` requires `S3Client` to be smaller. Clients sharing a functional endpoint share traffic on that endpoint. Do not infer session acceptance from a transmit count.

Use `uds_client_set_keep_alive` to change policy and `uds_client_get_status` to inspect session and counters. A matching session response updates the local session. A confirmed reset clears cached session information. Use `uds_client_set_session` only when the application has established the session state independently. This call updates local state and sends no request.

## Results and troubleshooting

The native status, ECU NRC and TP status are separate fields. Use `uds_get_error_string` for native status text. Check the raw response before assigning a service-level meaning.

| Status       | Meaning and next check                                                          |
| ------------ | ------------------------------------------------------------------------------- |
| `0`          | API success or a positive result. Check the response schema                     |
| `1`          | Silent interval completed with no positive reply                                |
| `2`          | Final negative response. Inspect the NRC                                        |
| `3`          | No final result available                                                       |
| `-1` to `-4` | Invalid input, busy, allocation failure or bad lifecycle state, respectively    |
| `-5`         | Transport failure. Inspect TP detail, confirmation and channel state            |
| `-6`         | Transmit timeout. Compare queue admission and final TX confirmation             |
| `-7`, `-8`   | P2 or P2* expired. Check response start, routing and effective timing           |
| `-9`, `-10`  | P6 or P6* expired. Check complete-message delivery                              |
| `-11`, `-12` | Whole request expired or the pending count was exceeded                         |
| `-13`, `-14` | Cancellation or insufficient buffer capacity                                    |
| `-15`        | Client desynchronized. Establish a safe transport and ECU state before recovery |
| `-16`, `-17` | Malformed matching response or stopped manager                                  |
| `-18`        | Caller wait expired. The transaction may continue                               |

When a trace shows a response but the host reports P2 expiry, measure from the final request confirmation to the response start. Check the receiving channel, ID format, direction, link binding, FF notification, SID and echo. Then compare the trace against the **effective** timing after the last session change.

`uds_client_recover` clears local desynchronization and invalidates cached session information. It does not reset the ECU or prove the outcome of a write. Resolve late traffic and any uncertain ECU state before accepting new work.

See [Testing](../TESTING.md) for protocol, worker, adapter and export checks.
