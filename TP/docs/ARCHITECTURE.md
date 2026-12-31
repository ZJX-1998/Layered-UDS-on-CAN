# ISO-TP internals

[Transport guide](../README.md) · [Public API](../export/can_iso_tp.h) · [System architecture](../../SoftwareArchitecture.md)

This guide follows one bus manager through registration, delivery and shutdown. The shared library exports a narrow C interface. Protocol state, locks, routing tables and the event queue live behind that interface.

## Interface boundaries

![Upper and lower interfaces of the transport manager](TP_Interface_Architecture.png)

[Scalable diagram](TP_Interface_Architecture.svg) · [Graphviz source](TP_Interface_Architecture.dot)

The upper layer submits a complete message. The lower layer accepts individual frames and owes exactly one confirmation for each accepted frame. A token identifies one frame submission. The upper layer receives a single terminal send result for the message. A valid incoming First Frame can trigger a start indication before complete delivery.

## Core modules

![Event ownership and module responsibilities](TP_Core_Architecture.png)

[Scalable diagram](TP_Core_Architecture.svg) · [Graphviz source](TP_Core_Architecture.dot)

| Source                                                       | Responsibility                                                                 |
| ------------------------------------------------------------ | ------------------------------------------------------------------------------ |
| [can_iso_tp.c](../can_iso_tp/can_iso_tp.c)                   | Public entry points, configuration checks, registration, routing and lifecycle |
| [tp_manager.c](../can_iso_tp/tp_manager.c)                   | Event ownership, FIFO processing, timeout dispatch and scheduling              |
| [tp_tx.c](../can_iso_tp/tp_tx.c)                             | Physical sends, incoming Flow Control and functional Single Frame TX           |
| [tp_rx.c](../can_iso_tp/tp_rx.c)                             | Physical receive state, reassembly, buffer readiness and local Flow Control    |
| [tp_frame.c](../can_iso_tp/tp_frame.c)                       | DLC conversion, protocol control information, lengths and padding              |
| [tp_dl.c](../can_iso_tp/tp_dl.c)                             | Driver admission, pending tokens, confirmation and submission deadlines        |
| [tp_time.c](../can_iso_tp/tp_time.c)                         | Monotonic time, separation intervals and timing measurements                   |
| [tp_abi.c](../can_iso_tp/tp_abi.c)                           | ABI sizes, capacities and member layouts                                       |
| [tp_lock.c](../tp_lock/tp_lock.c)                            | Platform synchronization                                                       |
| [Private types](../can_iso_tp/can_iso_tp_private.h)          | Manager, link, physical lane, event and state storage                          |
| [Internal declarations](../can_iso_tp/can_iso_tp_internal.h) | Shared helpers and cross-module contracts                                      |

## Storage and lifetime

Query `can_iso_tp_get_abi_info` before allocating opaque manager, link or physical storage. Check the ABI version, build capacities, object sizes, alignments, frame layout and calling convention. The layout query reports public member offsets in declaration order. Avoid reproducing private structures in managed code.

| Resource                 | Owner obligation                                                                                            |
| ------------------------ | ----------------------------------------------------------------------------------------------------------- |
| Manager and link storage | Allocate zeroed, aligned, nonoverlapping regions. Keep them alive until successful destruction              |
| Physical storage         | Provide it for physical lanes. Functional-only links do not need physical reassembly state                  |
| TX payload               | Remains borrowed and immutable through terminal upper-layer confirmation                                    |
| RX reassembly buffer     | Retain for the life of the physical channel. Copy received data before leaving a borrowed-buffer callback   |
| DL event                 | Supply a complete frame. The API copies the event into manager storage                                      |
| Callback and context     | Keep function pointers, managed delegates, libraries and user contexts alive while any callback is possible |

Register routes before producers run. A channel ID selects a registered logical channel. The physical RX address steers incoming traffic. The outgoing addressing lane selects physical data or a functional Single Frame. A shared functional path does not create a second receive route.

## Event ownership

Only one event owner advances the state machines for a manager. Producers can enqueue requests, RX frames, driver confirmations and cancellations. Work on another manager uses independent state.

| Dispatch mode              | Owner                                        | Integration consequence                                                                    |
| -------------------------- | -------------------------------------------- | ------------------------------------------------------------------------------------------ |
| `TP_DISPATCH_INLINE`       | The first eligible producer can become owner | A callback can occur during a producer call. Never rely on an asynchronous return boundary |
| `TP_DISPATCH_PROCESS_ONLY` | The caller of `can_iso_tp_manager_process`   | Wake a dedicated worker and service deadlines even if no CAN frames arrive                 |

Use a latched nonblocking wake signal. The wake callback must not call the processing loop directly. After a processing pass, query the next deadline, then wait for either the deadline or a new signal. The [PC worker example](../examples/tp_pc_worker.c) shows one integration. Account for lock contention and timer resolution when choosing retry and preparation budgets.

### Transmit path

1. Admission reserves a free lane. Busy or invalid requests never create a new transfer.
2. The owner selects the frame type, encodes the payload and asks DL for admission. A busy driver can be retried within the local budget.
3. `TP_DL_OK` creates a confirmation obligation. Match the original frame, link and token exactly once. Rejection creates no confirmation.
4. A confirmed First Frame or a block-ending CF can require peer Flow Control. The TX lane then applies the peer's block size and separation rules.
5. The terminal callback releases the upper-layer message. Detached driver tokens may outlive the cancelled transfer and must still be retired.

### Receive path

1. Route the frame by identifier and format. Reject unrelated traffic before consuming protocol queue capacity.
2. Validate frame length, PCI and padding. For a First Frame, verify storage and notify the upper layer of the announced message length.
3. Schedule Flow Control according to receive readiness. Track its own DL admission and confirmation independently of data TX.
4. Check Consecutive Frame sequence and remaining length. At a nonfinal block boundary, schedule a new Flow Control frame.
5. Deliver the completed PDU or terminal transport error. Report a start indication only as a length notification.

### Clock and diagnostics

Use the same monotonic epoch for driver completion, RX arrival and manager deadlines. For explicit timestamps preserve per-link RX ordering. Wall-clock timestamps from a trace cannot be substituted directly for manager clock values.

Distinguish a local API refusal from a terminal transport error and an infrastructure fault. Capture timing samples and manager diagnostics before teardown. An event queue overflow, a clock regression or missing confirmation requires investigating the integration before sending more work.

## Shutdown

The managed host in [DiagnosticHost.cs](../../Application/DiagnosticHost.cs) illustrates the ordering.

1. Stop upper-layer submissions and the UDS worker.
2. Request TP shutdown. Keep advancing the manager until it reaches `TP_MANAGER_STOPPED`. A draining stop requires a nonzero timeout.
3. Stop and join DL workers. Confirm that no data or confirmation callbacks can arrive.
4. Call `can_iso_tp_manager_dl_quiesced` after the manager has stopped and the driver is demonstrably quiet. This retires remaining tracked submissions.
5. Destroy the manager when no concurrent user or confirmation remains. Release storage and libraries only after their last possible use.

On timeout, retain active storage. An elapsed deadline cannot prove that a worker or borrowed pointer has been released.

## Maintain the diagrams

The DOT files are the editable sources. Use Graphviz with the declared font installed. From the repository root, render both SVG and PNG with identical layout settings. Some Graphviz versions need the UTF-8 BOM stripped from the input stream. Preserve the BOM in the checked-in text files. PNG files are binary.

Run this Python 3 snippet at the repository root with Graphviz on PATH and Liberation Sans installed.

```python
import codecs
import subprocess
from pathlib import Path

for stem in ("TP_Core_Architecture", "TP_Interface_Architecture"):
    source = Path("TP/docs") / (stem + ".dot")
    data = source.read_text(encoding="utf-8-sig").encode("utf-8")
    svg = subprocess.check_output(["dot", "-Tsvg"], input=data)
    png = subprocess.check_output(["dot", "-Tpng", "-Gdpi=192"], input=data)
    source.with_suffix(".svg").write_bytes(codecs.BOM_UTF8 + svg)
    source.with_suffix(".png").write_bytes(png)
```

When changing a callback, capacity or state transition, review the [API reference](../README.md#api-reference), update the diagrams and rerun the [transport tests](../../TESTING.md).
