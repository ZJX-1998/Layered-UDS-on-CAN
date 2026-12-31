# Software Architecture

**CAN diagnostic client** · Windows PowerShell x86 · C# host · Native C libraries

The workflow selects the ECUs and the diagnostic request. The host connects the protocol layers and manages the hardware.

## 1. Software layers

```mermaid
flowchart TB
    W["PowerShell · Workflow"] <-->|"Request and result"| H["C# · DiagnosticHost.cs"]
    H                          <-->|"Complete UDS PDU"| U["UDS · UDS.dll"]
    U                          <-->|"TP adapter"| T["ISO-TP · ISO_TP.dll"]
    T                          <-->|"CAN frames"| D["Data link · DL backend"]
    D                          <--> P["DL_Peak.dll"]
    D                          <--> V["DL_Vector.dll"]
    D                          <--> K["DL_Kvaser.dll"]
    P                          <--> PC["PCANBasic.dll"]
    V                          <--> XL["vxlapi.dll"]
    K                          <--> KV["canlib32.dll"]
    PC                         <--> A["PCAN adapter"]
    XL                         <--> B["Vector adapter"]
    KV                         <--> C["Kvaser adapter"]
    A                          <--> E["Vehicle CAN · ECUs"]
    B                          <--> E
    C                          <--> E

    classDef app  fill:#E6F0FF,stroke:#376398,color:#143259
    classDef lib  fill:#E1F5EF,stroke:#297967,color:#104C40
    classDef port fill:#F3F5F8,stroke:#748397,color:#23354B
    class W,H app
    class U,T,D,P,V,K lib
    class PC,XL,KV,A,B,C,E port
```

| Layer       | Responsibility                                                  |
| ----------- | --------------------------------------------------------------- |
| Application | Select routes, run the workflow and record each ECU result.     |
| C# host     | Load DLLs, verify ABI compatibility and bind function pointers. |
| UDS         | Match replies, manage sessions, timeouts and TesterPresent.     |
| ISO-TP      | Segment and reassemble PDUs and control frame timing.           |
| Data link   | Enumerate ports, send CAN frames and deliver receive callbacks. |

The host connects the DLLs at runtime. UDS passes a complete protocol data unit (PDU) to ISO-TP. ISO-TP sends CAN frames through `DL_L_Data_request`. Receive indications and transmit confirmations travel back through callbacks.

## 2. Project layout and build targets

```mermaid
flowchart TB
    R["Project root"] --> A["Application/"]
    R                 --> C["CMakeLists.txt"]
    A                 --> PS["UdsClient.ps1"]
    A                 --> CS["DiagnosticHost.cs"]
    C                 --> U["UDS/"]
    C                 --> T["TP/"]
    C                 --> D["DL/"]
    U                 --> UL["UDS.dll"]
    T                 --> TL["ISO_TP.dll"]
    D                 --> DL["DL backends"]

    classDef app fill:#E6F0FF,stroke:#376398,color:#143259
    classDef lib fill:#E1F5EF,stroke:#297967,color:#104C40
    class A,PS,CS app
    class U,T,D,UL,TL,DL lib
```

| Directory                                  | Main contents                                               |
| ------------------------------------------ | ----------------------------------------------------------- |
| `Application/config/`                      | Device, channel and ECU profiles                            |
| `Application/scripts/`                     | Validation, enumeration, registration and workflow dispatch |
| `Application/workflows/`                   | `TemplateWorkflow.ps1` and custom diagnostic procedures     |
| `Application/debug/`                       | Enumeration debugger and VS Code launch settings            |
| `UDS/uds/`, `UDS/port/`                    | Client state machine, worker and TP adapter                 |
| `TP/can_iso_tp/`, `TP/tp_lock/`            | Transport state machines, timers and locking                |
| `DL/Common/`                               | Shared channel handling, timing and platform support        |
| `DL/Peak/`, `DL/Vector/`, `DL/ControlCAN/`, `DL/Kvaser/` | Vendor backends                                             |

Each native layer exposes headers in `export/` and binaries in `export/x86/Debug/` or `export/x86/Release/`. Each layer has a `tests/` directory. PowerShell compiles the host with `Add-Type` on first use.

## 3. Entry point and execution modes

```mermaid
flowchart TB
    S["UdsClient.ps1"] --> E["Enumerate"]
    S                  --> V["Validate · default"]
    S                  --> R["Run"]
    E                  --> D["Scan DL backends"]
    D                  --> L["Channels and optional text log"]
    V                  --> C["Check JSON profiles"]
    C                  --> O["Routes or errors"]
    R                  --> P["Validate workflow and routes"]
    P                  --> B["Open channels and start clients"]
    B                  --> W["Execute workflow"]
    W                  --> F["Dispose host and optionally save report"]

    classDef mode fill:#E6F0FF,stroke:#376398,color:#143259
    classDef out  fill:#E1F5EF,stroke:#297967,color:#104C40
    class E,V,R mode
    class L,O,F out
```

- **Transfer display** is selected by the flash module. By default it asks `Invoke-UdsExchange` to print the request and any reply only if the exchange fails. `-ShowTransferData` enables normal per-block TX/RX. `Write-FlashProgress` starts below each accepted `74` and counts acknowledged bytes across the image. It refreshes the last row with a carriage return. For verbose and failed transfers the flash module forwards each host message between clearing and restoring that row. Redirected standard output gets one progress summary per segment. The journal fields remain unchanged.
- **File logging** defaults to enabled. `-NoFileLog` disables the Run report and Enumerate trace at the entry point. Console output stays active. In this mode the transaction journal retains only the latest batch.
- **Enumerate** uses DL alone. It also supports `DL_ControlCAN.dll` with `ControlCAN.dll`.
- **Validate** runs offline. Supplying `-Workflow` adds checks for required ECUs and PDU capacity.
- **Run** requires `-Workflow`. The host checks every required port for a unique match before opening any channel. The entry script saves the journal as JSON.

| PowerShell module             | Task                                                    |
| ----------------------------- | ------------------------------------------------------- |
| `ConfigurationValidation.ps1` | Check profiles and merge per-ECU settings.              |
| `ChannelEnumeration.ps1`      | Scan the requested backends.                            |
| `ChannelMatching.ps1`         | Resolve aliases, serial numbers and port labels.        |
| `WorkflowManager.ps1`         | Check the workflow definition and select targets.       |
| `DiagnosticRegistration.ps1`  | Register backends, channels and clients. Save JSON.     |
| `UdsDiagnostics.ps1`          | Submit a batch, collect replies and update the journal. |

A workflow exposes `Invoke-<Name>Workflow($Clients, [string[]]$EcuNames, $Journal)`.
Flash workflows also inherit a validated in-memory package from the dispatcher.

### BCM programming path

```text
BcmFlashWorkflow.ps1
  |-- FileParser/FirmwareParser.ps1   -> S-Record or Intel HEX -> FirmwareImage.Segments
  |-- Security/SecurityAccess.ps1     -> SecurityAlgorithm.cs  -> x86 supplier DLL
  |-- Flash/FlashTransfer.ps1         -> erase plan and per-segment transfers
  +-- UdsDiagnostics.ps1              -> DiagnosticHost.cs
                                          |-- physical TX and RX
                                          +-- shared functional TX and concurrent 3E 80
```

The workflow owns all five stage transitions. Stage 4 finishes every APP erase before the
first APP download and includes reset and extended-session re-entry. Stage 5 begins with
communication restoration. See the [BCM guide](Application/BcmFlash.md) for failure handling.

## 4. Configuration and shared channels

`ecus.json` selects a channel by `PhysicalChannel`. The entry in `physical_channels.json` names a `PhysicalDevice`. Its record in `physical_devices.json` supplies the backend and serial number.

```mermaid
flowchart TB
    D["DL_Vector.dll"] --> A["Vector_A · SN 100"]
    D                  --> B["Vector_B · SN 101"]
    D                  --> C["Vector_C · SN 102"]
    A                  --> X["Vector1 · CAN 1"]
    B                  --> Y["Vector2 · CAN 1"]
    C                  --> Z["Vector3 · CAN 1"]
    X                  --> BCM["BCM"]
    X                  --> ABS["ABS"]
    Y                  --> TBOX["TBOX"]
    Z                  --> ICM["ICM"]

    classDef dev fill:#F3F5F8,stroke:#748397,color:#23354B
    classDef bus fill:#E1F5EF,stroke:#297967,color:#104C40
    classDef ecu fill:#E6F0FF,stroke:#376398,color:#143259
    class A,B,C dev
    class D,X,Y,Z bus
    class BCM,ABS,TBOX,ICM ecu
```

**Supplied profiles** · One backend, three physical channels and four ECU clients. Only selected routes are opened.

| ECU  | Physical channel | Request ID   | Response ID  | Functional ID |
| ---- | ---------------- | ------------ | ------------ | ------------- |
| BCM  | Vector1          | `0x7C1`      | `0x7C2`      | `0x7DF`       |
| ABS  | Vector1          | `0x18DA0BF9` | `0x18DAF90B` | `0x18DBFFF9`  |
| TBOX | Vector2          | `0x7C3`      | `0x7C4`      | `0x7DF`       |
| ICM  | Vector3          | `0x7C5`      | `0x7C6`      | `0x7DF`       |

## 5. Inside one physical channel

**Vector1** · Each ECU has a dedicated UDS client and physical TP link. The two clients share one UDS worker, one TP adapter and one pair of protocol managers.

```mermaid
flowchart TB
    U["UDS manager · one worker"] --> B["BCM client"]
    U                             --> A["ABS client"]
    B                             --> X["UDS to TP adapter"]
    A                             --> X
    X                             --> L["BCM physical link"]
    X                             --> M["ABS physical link"]
    L                             --> T["ISO-TP manager"]
    M                             --> T
    T                             --> D["DL channel · Vector1"]

    classDef shared fill:#E1F5EF,stroke:#297967,color:#104C40
    classDef single fill:#E6F0FF,stroke:#376398,color:#143259
    class U,X,T,D shared
    class B,A,L,M single
```

The adapter maps each client endpoint to its TP link. With explicit functional requests or `KeepAlive = 2`, clients on the same channel also share one functional link per functional ID. The supplied profiles default to disabled keep-alive. A flash selection enables mode 2 in its own snapshot.

## 6. Request and response

**Example** · The template reads a 17-byte VIN from TBOX over classic CAN. The 20-byte positive response uses one First Frame and two Consecutive Frames (CF).

```mermaid
sequenceDiagram
    participant H as Workflow + host
    participant U as UDS
    participant T as ISO-TP
    participant D as DL
    participant E as TBOX

    H->>U: Submit 22 F1 90
    U->>T: Request PDU
    T->>D: Single Frame
    D->>E: 0x7C3 · Request
    E-->>D: 0x7C4 · First Frame
    D-->>T: First 6 bytes
    T->>D: Flow Control
    D->>E: 0x7C3 · Continue
    E-->>D: 0x7C4 · CF 1
    D-->>T: Next 7 bytes
    E-->>D: 0x7C4 · CF 2
    D-->>T: Last 7 bytes
    T-->>U: 62 F1 90 + VIN
    U-->>H: WaitForResult returns
```

`Invoke-UdsBatch` submits every selected request before collecting replies. It records each result in the journal. The workflow checks the response header and length before decoding the VIN.
