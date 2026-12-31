# ISO-TP transport

[Public header](export/can_iso_tp.h) · [Internal architecture](docs/ARCHITECTURE.md) · [UDS adapter](../UDS/export/uds_tp_adapter.h) · [Tests](../TESTING.md)

ISO-TP 9.1.0 exposes ABI 10. The library sends and reassembles complete network service data units (N-SDUs) over CAN. A manager owns the logical channels on one physical bus. Its callbacks separate transport state from driver and diagnostic policy.

![Transport interfaces and frame ownership](docs/TP_Interface_Architecture.svg)

## Supported traffic

| Capability                  | Scope                                                                                             |
| --------------------------- | ------------------------------------------------------------------------------------------------- |
| Physical transport          | Single and segmented sends, reception, reassembly and Flow Control                                |
| Functional transport        | Transmit one Single Frame on the functional lane                                                  |
| Address format              | Normal addressing with standard or extended CAN identifiers                                       |
| Bus format                  | Classic CAN and CAN FD with compatible builds and backends                                        |
| Long messages               | Extended First Frame length where supported by the configured buffers and peer                    |
| Outside this implementation | Extended and mixed addressing formats, functional reception and segmented functional transmission |

A 29-bit CAN identifier does not imply an extra addressing byte. For Classic CAN with normal addressing a functional request carries at most seven UDS bytes. The programming helper's 4095-byte block limit is an application decision. TP can also transfer larger physical PDUs.

## Build

Run these commands from the repository root. The integrated build supplies headers to the other native layers.

```powershell
cmake --preset x86
cmake --build --preset x86-release --target ISO_TP
```

The Windows output is `TP/export/x86/Release/ISO_TP.dll`. Use [Testing](../TESTING.md) for offline examples and the standalone Classic CAN configuration.

| CMake setting           | Default                  | Effect                                                                   |
| ----------------------- | ------------------------ | ------------------------------------------------------------------------ |
| `ISO_TP_CLASSIC_ONLY`   | OFF                      | ON removes FD storage and changes the frame ABI                          |
| `ISO_TP_MAX_CHANNELS`   | 32                       | Maximum links registered per manager                                     |
| `ISO_TP_MAX_EVENTS`     | 512                      | Queued events per manager                                                |
| `ISO_TP_MAX_PENDING_DL` | 608 at the default sizes | Tracked submissions. Initial default is three times channels plus events |

Use a fresh build directory when changing capacity or frame representation. Recheck binary layout at every boundary. Integrated DL and UDS builds require the FD-capable frame ABI even for an eight-byte bus.

## Register a channel

The [standalone example](examples/tp_example.c) illustrates local usage. Foreign-language callers should query the ABI and use aligned opaque storage. See [storage and lifetime](docs/ARCHITECTURE.md#storage-and-lifetime).

1. Configure a monotonic clock, dispatch mode and worker notification. Create one manager per bus.
2. Initialize the link configuration with `can_iso_tp_init_defaults`. Assign a channel ID, addressing mode, applicable CAN IDs and upper-layer callbacks.
3. Provide receive storage for physical reception. Confirm that it covers the largest expected PDU. Select padding and timing compatible with the peer.
4. Register the link and bind it to the correct data link channel before enabling producer callbacks.
5. Submit an N-SDU and keep its bytes unchanged until terminal confirmation. Continue driving the manager for deadlines and local retries.

| Channel mode                         | Physical TX/RX | Functional TX                 |
| ------------------------------------ | -------------- | ----------------------------- |
| `TP_CHANNEL_PHYSICAL_ONLY`           | Enabled        | Disabled                      |
| `TP_CHANNEL_FUNCTIONAL_ONLY`         | Disabled       | Single Frame                  |
| `TP_CHANNEL_PHYSICAL_AND_FUNCTIONAL` | Enabled        | Independent Single Frame lane |

The default channel is physical only. Enable a functional path explicitly. One active send can occupy each enabled lane. Keep session scheduling and UDS response ownership in the upper layer.

## Timing and flow control

Native defaults come from [can_iso_tp.c](can_iso_tp/can_iso_tp.c). The application supplies its own [profile defaults](../Application/config/ecus.json). Timer fields are in milliseconds, while API timestamps and statistics use microseconds.

| JSON key        | Native field         | Native / JSON | Interval or policy                                               |
| --------------- | -------------------- | ------------- | ---------------------------------------------------------------- |
| `NAs`           | `n_as_ms`            | 1000 / 1000   | Data-frame submission to TX confirmation                         |
| `NAr`           | `n_ar_ms`            | 1000 / 1000   | Flow Control submission to confirmation                          |
| `NBs`           | `n_bs_ms`            | 1000 / 1000   | Wait for peer Flow Control after a First Frame or block boundary |
| `NBr`           | `n_br_ms`            | 100 / 100     | Local budget to prepare and submit Flow Control                  |
| `NCs`           | `n_cs_ms`            | 200 / 1000    | Prepare the next Consecutive Frame, including separation time    |
| `NCr`           | `n_cr_ms`            | 1000 / 1000   | Wait for the next valid Consecutive Frame                        |
| `SubmitTimeout` | `submit_timeout_ms`  | 0 / 0         | Pre-acceptance budget. Zero inherits the relevant A timer        |
| `FunctionalNAs` | `functional_n_as_ms` | 0 / 0         | Functional TX confirmation. Zero inherits N_As                   |
| `BS`            | `fc_bs`              | 0 / 8         | Local receive block size. Zero permits all remaining frames      |
| `STmin`         | `stmin_code`         | 0 / 0         | Encoded minimum separation advertised to the peer                |
| `WftMax`        | `n_wft_max`          | 0 / 0         | Consecutive local WAIT allowance. Zero disables sending WAIT     |
| `Padding`       | `padding_byte`       | 0 / 0         | Transmit padding byte                                            |

Use `can_iso_tp_check_timing_budget` with a known peer profile. A zero peer timeout represents an unknown value. Evaluate warnings against measured driver latency and scheduling delays.

### Flow Control on a segmented transfer

```mermaid
sequenceDiagram
    participant S as Sender
    participant R as Receiver
    S->>R: First Frame
    R-->>S: Continue to send, BS = 2
    S->>R: Consecutive Frame 1
    S->>R: Consecutive Frame 2
    R-->>S: Continue to send for next block
    S->>R: Consecutive Frame 3, final data
```

- A nonzero BS counts Consecutive Frames. At a block boundary another Flow Control frame is needed only if bytes remain. The transmitter uses the peer's advertised parameters.
- Each accepted WAIT from the peer restarts N_Bs. Local `WftMax` controls the receiver's outgoing WAIT frames. The optional native `fc_wait_interval_ms` defaults to half N_Br when zero and otherwise must be below N_Br.
- STmin codes `0x00` through `0x7F` represent 0 through 127 ms. Codes `0xF1` through `0xF9` represent 100 through 900 microseconds. The sender measures separation from the previous CF confirmation, including across block boundaries.
- When a peer supplies a reserved STmin code, the current TX implementation keeps the conservative 127 ms value for the rest of that N-SDU. Check `reserved_stmin_received` when a transfer slows unexpectedly.
- ISO-TP sequence numbers wrap on four bits. They are independent of the UDS TransferData block counter.

### Frame length and padding

The default transmit DLC is 8. For CAN FD, DLC values 9 through 15 represent 12, 16, 20, 24, 32, 48 and 64 bytes. Count payload bytes separately from the DLC code.

The default TX policy pads short frames to eight bytes. RX accepts padded and optimized short frames and ignores padding content. Length policy and byte-value validation are separate options. Enable `TP_RX_FC_ALLOW_FD_PADDING` only when the required FD interoperation calls for extended Flow Control padding.

## API reference

All entry points below are declared in [can_iso_tp.h](export/can_iso_tp.h). The module uses `TP_CALL` for functions and callbacks. Keep Win32 calling conventions consistent across every library.

| Task                  | Entry points                                                                                        |
| --------------------- | --------------------------------------------------------------------------------------------------- |
| Discover layout       | `can_iso_tp_get_abi_info`, `can_iso_tp_get_abi_layout`                                              |
| Initialize and assess | `can_iso_tp_init_defaults`, `can_iso_tp_check_timing_budget`                                        |
| Native registration   | `can_iso_tp_manager_create`, `can_iso_tp_manager_add_channel`                                       |
| Opaque registration   | `can_iso_tp_manager_create_in_storage`, `can_iso_tp_manager_add_channel_in_storage`                 |
| Submit an N-SDU       | `can_iso_tp_N_USData_request`, `can_iso_tp_manager_N_USData_request`                                |
| Cancel                | `can_iso_tp_abort_tx`, `can_iso_tp_abort_rx`, `can_iso_tp_manager_abort_all`                        |
| Dispatch              | `can_iso_tp_manager_process`, `can_iso_tp_manager_get_next_deadline_us`                             |
| Inspect               | `can_iso_tp_get_timing_stats`, `can_iso_tp_manager_get_diagnostics`, `can_iso_tp_manager_get_state` |
| Identify              | `can_iso_tp_get_channel_id`, `can_iso_tp_get_user_context`, `can_iso_tp_manager_get_user_context`   |
| Stop                  | `can_iso_tp_manager_request_stop`, `can_iso_tp_manager_dl_quiesced`, `can_iso_tp_manager_destroy`   |

For DL input, choose either the manager-routed or link-specific pair. The `_at` variants take explicit timestamps in the manager's clock epoch.

| Destination       | Receive frame                             | Confirm accepted transmission          |
| ----------------- | ----------------------------------------- | -------------------------------------- |
| Manager           | `can_iso_tp_manager_L_Data_indication`    | `can_iso_tp_manager_L_Data_confirm`    |
| Manager with time | `can_iso_tp_manager_L_Data_indication_at` | `can_iso_tp_manager_L_Data_confirm_at` |
| Link              | `can_iso_tp_L_Data_indication`            | `can_iso_tp_L_Data_confirm`            |
| Link with time    | `can_iso_tp_L_Data_indication_at`         | `can_iso_tp_L_Data_confirm_at`         |

## Diagnose a stalled transfer

| Observation                                       | Check                                                                                     |
| ------------------------------------------------- | ----------------------------------------------------------------------------------------- |
| No confirmation after queue acceptance            | Trace the original token, driver acknowledgement and N_As or N_Ar                         |
| No next block of frames                           | Inspect the last FC status, BS counter and N_Bs                                           |
| Local CF or FC preparation timeout                | Inspect scheduler latency, STmin, retries and N_Cs or N_Br                                |
| Missing CF or sequence error                      | Check receive queue loss, frame order and N_Cr                                            |
| First Frame exceeds storage                       | Compare the declared total with the physical RX buffer                                    |
| TX completed and no next diagnostic block appears | Inspect the [UDS response deadline](../UDS/README.md#response-timing) and workflow result |

Record the immediate API status, final N-SDU result and internal diagnostic detail separately. Cancellation does not retract frames already accepted by a driver. Follow the [shutdown contract](docs/ARCHITECTURE.md#shutdown) before freeing storage.
