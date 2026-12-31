# Software architecture

[Project overview](README.md) · [Application](Application/README.md) · [UDS](UDS/README.md) · [Transport](TP/docs/ARCHITECTURE.md) · [Data link](DL/README.md)

A **device** is a CAN adapter. A **physical channel** is one port on that adapter. A **link** carries one ISO-TP conversation. A **client** owns a UDS transaction and its timers. Keeping these identities separate lets clients share a bus without sharing request state.

## Runtime components

```mermaid
flowchart TD
    CLI["UdsClient.ps1"] --> R["Profile and workflow selection"]
    P["Device, channel and ECU profiles"] --> R
    R -->|Validate| V["Offline checks"]
    R -->|Enumerate| E["Port discovery"]
    R -->|Run| W["PowerShell workflow"]
    E --> D["Selected DL backend"]
    W --> H["DiagnosticHost.cs"]
    H --> M["UDS manager and clients"]
    M <--> A["UDS transport adapter"]
    A <--> T["ISO-TP manager and links"]
    T <--> D
    D <--> B["Vendor runtime and physical CAN port"]
```

The host loads the libraries, checks binary compatibility and wires the callbacks. Requests move down the stack. TX confirmations, RX indications and failure notifications travel back up. An accepted frame, a completed PDU and a positive UDS response are three different events.

| Boundary             | Contract                                                                                                         | Unit of work                              |
| -------------------- | ---------------------------------------------------------------------------------------------------------------- | ----------------------------------------- |
| Workflow to host     | [PowerShell helpers](Application/scripts/UdsDiagnostics.ps1) and [managed bridge](Application/DiagnosticHost.cs) | ECU name, PDU, options and result         |
| Client to transport  | [UDS API](UDS/export/uds.h) and [ISO-TP adapter](UDS/export/uds_tp_adapter.h)                                    | Endpoint, token and complete service data |
| Transport to backend | [TP API](TP/export/can_iso_tp.h) and [DL API](DL/export/Data_Link.h)                                             | Frame, timestamp and confirmation token   |
| Backend to device    | Vendor runtime                                                                                                   | Driver handle and device events           |

## Routing and ownership

In the supplied [profiles](Application/config), four clients share three ports. The [quick start](README.md#quick-start) selects BCM, ABS and TBOX, so it needs only the first two ports. The channel aliases below are independent of physical port numbers.

```mermaid
flowchart LR
    A["BCM client"] --> L1["Physical link A"]
    B["ABS client"] --> L2["Physical link B"]
    C["TBOX client"] --> L3["Physical link C"]
    D["ICM client"] --> L4["Physical link D"]
    L1 --> P["Vector1"]
    L2 --> P
    L3 --> Q["Vector2"]
    L4 --> R["Vector3"]
    P --> X["Vector_A"]
    Q --> Y["Vector_B"]
    R --> Z["Vector_C"]
```

- Each selected port owns a DL channel, a TP manager, a UDS transport adapter and a UDS manager.
- Each ECU has a separate client and physical link. A functional transmit path may be shared by clients on the same channel using the same functional address.
- A functional request has one selected response owner in the host. Other ECUs can still observe the broadcast.
- The batch helper submits all selected clients before waiting for their results. The driver and the physical bus determine actual wire order.

## Startup and shutdown

| Mode      | What the host creates                                                   | Where it stops                       |
| --------- | ----------------------------------------------------------------------- | ------------------------------------ |
| Validate  | Configuration snapshot, workflow metadata and any required package plan | Before native diagnostic loading     |
| Enumerate | Selected data link backends and port descriptions                       | Before protocol registration         |
| Run       | Validated snapshot, native libraries, channels, links and clients       | After workflow execution and cleanup |

[ConfigurationValidation.ps1](Application/scripts/ConfigurationValidation.ps1) checks references and ranges. [WorkflowManager.ps1](Application/scripts/WorkflowManager.ps1) selects the required clients and channels. [ChannelMatching.ps1](Application/scripts/ChannelMatching.ps1) maps selectors to enumerated ports. [DiagnosticRegistration.ps1](Application/scripts/DiagnosticRegistration.ps1) registers the selected resources and exports reports.

Preflight requires every selected port to resolve uniquely before opening any of them. During shutdown, stop submissions and drain callbacks before releasing their targets. Keep native libraries loaded while callbacks may still run. The entry script attempts cleanup and report export even after a workflow error.

## One physical request

```mermaid
sequenceDiagram
    participant W as Workflow
    participant U as UDS client
    participant T as ISO-TP
    participant D as Data link
    participant E as ECU
    W->>U: Submit request PDU
    U->>T: Send on physical endpoint
    T->>D: Submit frame
    D->>E: CAN frame
    D-->>T: Confirm transmission
    T-->>U: Confirm complete request
    E-->>D: First Frame
    D-->>T: Indicate frame
    T-->>U: Indicate response start
    T->>D: Request Flow Control transmission
    D->>E: Flow Control
    E-->>D: Consecutive Frames
    D-->>T: Indicate frames
    T-->>U: Deliver reassembled response
    U-->>W: Return result and timing
```

This example uses a short request and a multi-frame response. A Single Frame response arrives complete. The [UDS timing guide](UDS/README.md#response-timing) explains how the selected response mode changes the deadline.

## Programming resources

```mermaid
flowchart TD
    F["Local driver and application images"] --> P["S-Record or Intel HEX reader"]
    P --> S["Ordered address segments"]
    S --> V["Layout validation and erase plan"]
    V --> W["Programming workflow"]
    K["Local supplier DLL"] --> G["Security provider"]
    G --> W
    W --> X["Flash transfer helpers"]
    X --> U["UDS exchanges"]
    W --> U
    U --> J["Journal and console"]
```

The parser owns file syntax. Layout checks operate on normalized segments. The workflow owns policy, stage order and recovery decisions. Transfer helpers handle per-segment negotiation, counters and progress. The [BCM guide](Application/workflows/BcmFlash.md) describes the constraints on this workflow.

## Extension points

| Change                     | Start here                                                     | Preserve                                                     |
| -------------------------- | -------------------------------------------------------------- | ------------------------------------------------------------ |
| Move an ECU to another bus | [Route configuration](Application/README.md#configure-a-route) | ECU name and workflow contract                               |
| Add a diagnostic procedure | [Workflow guide](Application/README.md#write-a-workflow)       | Complete request PDUs and explicit response checks           |
| Add a device family        | [Backend contract](DL/README.md#add-a-backend)                 | DL ABI and TX confirmation semantics                         |
| Port the transport         | [TP internals](TP/docs/ARCHITECTURE.md)                        | Clock epoch, ownership, event ordering and callback lifetime |

Use [offline tests](TESTING.md) for integration changes before any hardware validation.
