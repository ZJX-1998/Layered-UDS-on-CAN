# Layered UDS on CAN

A diagnostic client for running **Unified Diagnostic Services (UDS)** workflows across multiple CAN adapters, physical channels and ECUs.

Write a procedure once in PowerShell and select its targets by name. JSON profiles map each ECU to a CAN channel and adapter. Moving an ECU to another bus changes its profile, while the workflow and the native protocol libraries stay the same.

[Quick start](#quick-start) · [Architecture](#architecture) · [Hardware setup](#hardware-setup) · [Custom workflows](#custom-workflows) · [Tests](#tests)

## Quick start

Try the supplied profiles in PowerShell. This check works **without a CAN adapter, vendor drivers or a native build**.

```powershell
git clone https://github.com/ZJX-1998/Layered-UDS-on-CAN.git
Set-Location Layered-UDS-on-CAN

.\Application\UdsClient.ps1 -Mode Validate -Workflow Template -Ecu BCM,ABS,TBOX
```

The sample routes place BCM and ABS on `Vector1` and TBOX on `Vector2`. Three ECUs therefore need only two physical channels. The final lines should look like this.

```text
[VALIDATE] PASS PhysicalDevices=2 PhysicalChannels=2 ECUs=3 Errors=0
[WORKFLOW] Name=Template Mode=Validate Targets=BCM,ABS,TBOX
```

Run all remaining commands from the repository root.

| Mode                 | What it does                                               | Output                            |
| -------------------- | ---------------------------------------------------------- | --------------------------------- |
| `Validate` (default) | Checks profiles and optional workflow requirements offline | Routes or validation errors       |
| `Enumerate`          | Lists adapter channels without sending UDS requests        | Channel objects, optional log     |
| `Run`                | Opens the selected channels and executes a named workflow  | Per-ECU results, optional JSON    |

## Architecture

```mermaid
flowchart TB
    W["PowerShell workflows"] <--> H["C# host · DiagnosticHost.cs"]
    H                         <--> U["UDS.dll · Diagnostic services"]
    U                         <--> T["ISO_TP.dll · Transport"]
    T                         <--> P["DL_Peak.dll"]
    T                         <--> V["DL_Vector.dll"]
    T                         <--> K["DL_Kvaser.dll"]
    P                         <--> A["PCAN adapter"]
    V                         <--> B["Vector adapter"]
    K                         <--> C["Kvaser adapter"]

    classDef app fill:#E6F0FF,stroke:#376398,color:#143259
    classDef lib fill:#E1F5EF,stroke:#297967,color:#104C40
    classDef can fill:#F3F5F8,stroke:#748397,color:#23354B
    class W,H app
    class U,T,P,V,K lib
    class A,B,C can
```

The C# host loads the native DLLs and connects them through function pointers and callbacks. Each physical channel has its own UDS manager, ISO-TP manager and adapter. ECUs on the same channel share those resources but keep independent clients and transport links.

| Module                               | Responsibility                                                                 |
| ------------------------------------ | ------------------------------------------------------------------------------ |
| [Application](Application/README.md) | Select routes, register clients, run workflows and save reports                |
| [UDS](UDS/README.md)                 | Match responses, handle NRC `0x78`, track sessions and schedule TesterPresent  |
| [TP](TP/README.md)                   | Segment and reassemble messages, handle flow control and enforce ISO-TP timing |
| [DL](DL/README.md)                   | Discover devices, open channels and exchange CAN frames through vendor drivers |

See [Software Architecture](SoftwareArchitecture.md) for the complete channel map and a frame-by-frame VIN read.

## Hardware setup

The supplied application uses **classic CAN** and **32-bit Windows PowerShell** for hardware access. Install the driver and matching x86 runtime for your adapter.

| Backend      | Project DLL         | Vendor runtime   | Application support |
| ------------ | ------------------- | ---------------- | ------------------- |
| `Peak`       | `DL_Peak.dll`       | `PCANBasic.dll`  | Enumerate and Run   |
| `Vector`     | `DL_Vector.dll`     | `vxlapi.dll`     | Enumerate and Run   |
| `ControlCAN` | `DL_ControlCAN.dll` | `ControlCAN.dll` | Enumerate only      |
| `Kvaser`     | `DL_Kvaser.dll`     | `canlib32.dll`   | Enumerate and Run   |

### 1. Build the native libraries

Use CMake 3.21 or later and Visual Studio 2022 with the **Desktop development with C++** workload. The [x86 preset](CMakePresets.json) selects Win32.

```powershell
cmake --preset x86
cmake --build --preset x86-release
```

Each native layer writes its DLLs to its own `export/x86/Release/` directory. PowerShell compiles [DiagnosticHost.cs](Application/DiagnosticHost.cs) on first use. For a debug build, use `x86-debug` and pass `-Configuration Debug` to the script.

### 2. Identify the adapter

Open **Windows PowerShell (x86)** in the repository root. Check that the pointer size is `4`, then scan only the backend you use.

```powershell
[IntPtr]::Size
.\Application\UdsClient.ps1 -Mode Enumerate -Backend Vector |
    Format-Table Backend, Serial, DeviceLabel, ChannelLabel, ChannelId -AutoSize
```

For PCAN or Kvaser, replace `Vector` with `Peak` or `Kvaser` respectively. Kvaser requires the installed CANlib runtime; both Windows architectures use the name `canlib32.dll`. See [Kvaser setup](DL/Kvaser/README.md). If a vendor runtime cannot be loaded, check its architecture and place the matching runtime beside the corresponding DL DLL.

### 3. Map the ECU to a physical port

The checked-in serial numbers and CAN IDs are examples. Update these three profiles for your bench, or pass `-ConfigDir` to use a separate directory containing all three files.

| Profile                                                             | What to configure                                                    |
| ------------------------------------------------------------------- | -------------------------------------------------------------------- |
| [physical_devices.json](Application/config/physical_devices.json)   | Device alias, backend and serial number as a string                  |
| [physical_channels.json](Application/config/physical_channels.json) | Channel alias, device reference, port labels and bitrate             |
| [ecus.json](Application/config/ecus.json)                           | ECU name, channel reference, CAN IDs, timing and keep-alive settings |

For example, `TBOX` references `Vector2`, which selects `CAN 1` on `Vector_B`. The channel alias and the adapter's port number are independent. The host requires a unique match for every selected port before opening any channel.

### 4. Read a VIN

The [template](Application/workflows/TemplateWorkflow.ps1) sends `22 F1 90` and expects `62 F1 90` followed by 17 VIN bytes. It leaves the diagnostic session unchanged and sends no write requests.

> **Before running** — Verify the bitrate, CAN IDs and target ECU on an authorized bench. Offline validation cannot confirm wiring or whether the ECU supports DID `0xF190` in its current session.

```powershell
.\Application\UdsClient.ps1 -Mode Validate -Workflow Template -Ecu TBOX
```

After validation succeeds, the following command sends the request to the ECU.

```powershell
.\Application\UdsClient.ps1 -Mode Run -Workflow Template -Ecu TBOX
```

For multiple targets, pass `-Ecu BCM,TBOX` in PowerShell. The workflow submits both requests before collecting replies. Check the console for `[VIN]` and the `[REPORT]` path. Logs default to `Application/logs/`. Remove VINs, serial numbers and sensitive payloads before sharing reports.

## BCM programming

The fixed [BcmFlash workflow](Application/workflows/BcmFlashWorkflow.ps1) performs pre-programming,
session and security preparation, RAM driver transfer, application erase/download and post-programming.
Read the [installation, memory layout and recovery guide](Application/BcmFlash.md) before use.
Rebuild the x86 UDS library and provide the three local [package files](Application/packages/BCM/README.md).
Check the intended hardware, allowed areas, protected sectors and the erase plan on an isolated bench.

```powershell
.\Application\UdsClient.ps1 -Mode Validate -Workflow BcmFlash
```

Omit `-Ecu`. Validation is offline. The programming workflow overrides keep-alive only for the selected
run. Its functional broadcasts may affect other controllers. The requested F002 exception records a
warning and continues on a final negative response. Confirm preconditions independently before running.
The console shows SecurityAccess exchanges and download progress. After each accepted `74` response, the flash module starts an inline progress bar and leaves the final segment update above `37`. During verbose transfers, each trace temporarily clears the last line and restores the bar below the complete message. Redirected standard output keeps one progress summary per segment. It hides successful TransferData requests and replies by default. Append `-ShowTransferData` for per-block TX/RX. Failed transfers always show the request, any received reply and the error. Enabled JSON reports retain all blocks in either display mode. Keep reports and terminal captures private because they can contain Seed, Key and firmware bytes.

## File logging

Run and Enumerate save files by default. Append `-NoFileLog` to skip the JSON report or enumeration trace and its directory creation. This switch overrides `-LogDir` for that invocation. Console messages, progress, errors and returned channel objects stay available. Validate always runs without log files.

```powershell
.\Application\UdsClient.ps1 -Mode Enumerate -Backend Peak -NoFileLog
.\Application\UdsClient.ps1 -Mode Run -Workflow Template -Ecu BCM -NoFileLog
```

Use `-ShowTransferData` independently of `-NoFileLog`. For a BCM flash, see the [logging examples and precautions](Application/BcmFlash.md). The switch has no effect on external transcripts or shell redirection.

## Custom workflows

1. Copy [TemplateWorkflow.ps1](Application/workflows/TemplateWorkflow.ps1) to `Application/workflows/ReadVinWorkflow.ps1`.
2. Rename its entry function to `Invoke-ReadVinWorkflow`. Keep the parameters `$Clients`, `[string[]]$EcuNames` and `$Journal` in that order.
3. Set `RequiredEcus = @()` for caller-selected targets or supply a fixed list such as `@('TBOX')`. Set `MinimumPduCapacity` to fit the largest complete request or response, including the UDS header.
4. Adapt the request and response checks, then validate the new workflow. Omit `-Ecu` for fixed targets.

```powershell
.\Application\UdsClient.ps1 -Mode Validate -Workflow ReadVin -Ecu TBOX
```

The entry script discovers workflows by filename. Adding a workflow requires no changes to the host or native libraries.

## Tests

The test preset builds the native examples, unit tests and cross-layer integration tests. Run the suite from the repository root.

```powershell
cmake --preset x86-tests
cmake --build --preset x86-tests-release
ctest --preset x86-tests-release --output-on-failure
```

To run only the PowerShell application and workflow tests, add `-R "^(application_|workflow_)"` to the CTest command.

The TP and UDS offline examples are also exercised by CTest. For the full test matrix, standalone builds, and verification limits, see [Testing](TESTING.md).
