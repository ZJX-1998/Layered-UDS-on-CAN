# Layered UDS on CAN

Run Unified Diagnostic Services (UDS) workflows from PowerShell across one or more CAN adapters. JSON profiles describe where each ECU is connected. A workflow selects ECUs by name, so moving an ECU to another bus usually requires only a profile change.

[Quick start](#quick-start) · [Hardware setup](#hardware-setup) · [Architecture](SoftwareArchitecture.md) · [Workflow development](Application/README.md#write-a-workflow) · [Testing](TESTING.md)

## Quick start

Open PowerShell. The first check needs no CAN interface, vendor runtime or native build.

```powershell
git clone https://github.com/ZJX-1998/Layered-UDS-on-CAN.git
Set-Location Layered-UDS-on-CAN
.\Application\UdsClient.ps1 -Mode Validate -Workflow Template -Ecu BCM,ABS,TBOX
```

With the supplied profiles, two targets share the first channel. The third uses a second adapter. Look for these final lines.

```text
[VALIDATE] PASS PhysicalDevices=2 PhysicalChannels=2 ECUs=3 Errors=0
[WORKFLOW] Name=Template Mode=Validate Targets=BCM,ABS,TBOX
```

Run subsequent examples from the repository root. Validation checks configuration and workflow requirements offline. Device availability and ECU compatibility require separate checks.

| Mode                 | Action                                             | Output                                      |
| -------------------- | -------------------------------------------------- | ------------------------------------------- |
| `Validate` (default) | Check all profiles or a selected workflow          | Routes and validation errors                |
| `Enumerate`          | Discover ports through selected data link backends | Objects and an optional text log            |
| `Run`                | Open the selected channels and execute a workflow  | Workflow output and an optional JSON report |

## Architecture

```mermaid
flowchart TD
    P["JSON profiles"] --> H["C# host"]
    W["PowerShell workflow"] --> H
    W --> L["Console and optional report"]
    H --> U["UDS client"]
    U <--> T["ISO-TP"]
    T <--> D["Data link"]
    D <--> V["Vector"]
    D <--> K["Kvaser"]
    D <--> B["Peak"]
    D -.-> C["ControlCAN discovery only"]
```

The host connects independently built libraries through function pointers and callbacks. The diagram shows the data path. The [architecture guide](SoftwareArchitecture.md) explains how several ECUs share a channel.

| Component   | Responsibility                                   | Reference                                             |
| ----------- | ------------------------------------------------ | ----------------------------------------------------- |
| Application | Profiles, discovery, workflows and logs          | [Operator and developer guide](Application/README.md) |
| UDS         | Requests, response matching, timers and sessions | [Client API](UDS/README.md)                           |
| TP          | Segmentation, flow control and reassembly        | [Transport API](TP/README.md)                         |
| DL          | CAN channel lifecycle and frame confirmation     | [Backend guide](DL/README.md)                         |

## Hardware setup

The supplied PowerShell host uses Classic CAN and **32-bit Windows PowerShell** for hardware access. Use CMake 3.21 or later and Visual Studio 2022 with Desktop development with C++. Install the matching vendor driver and x86 runtime.

| Backend    | Project DLL         | Vendor runtime   | Application modes with hardware |
| ---------- | ------------------- | ---------------- | ------------------------------- |
| Peak       | `DL_Peak.dll`       | `PCANBasic.dll`  | Enumerate, Run                  |
| Vector     | `DL_Vector.dll`     | `vxlapi.dll`     | Enumerate, Run                  |
| ControlCAN | `DL_ControlCAN.dll` | `ControlCAN.dll` | Enumerate only                  |
| Kvaser     | `DL_Kvaser.dll`     | `canlib32.dll`   | Enumerate, Run                  |

1. Build the Win32 libraries with the [repository presets](CMakePresets.json).

   ```powershell
   cmake --preset x86
   cmake --build --preset x86-release
   ```

2. In a 32-bit Windows PowerShell session, confirm that the pointer size is `4`. Select the backend you installed.

   ```powershell
   [IntPtr]::Size
   .\Application\UdsClient.ps1 -Mode Enumerate -Backend Vector -NoFileLog
   ```

3. Copy the [sample profiles](Application/config) to a private directory. Match adapter serials and port labels to the enumeration results. Check bitrate, addressing and ECU identity against an authorized bench. See [profile setup](Application/README.md#configure-a-route).

4. Validate the private profiles before sending anything. The following example assumes that the directory and target already exist.

   ```powershell
   $profiles = Join-Path $HOME 'UdsProfiles'
   .\Application\UdsClient.ps1 -Mode Validate -Workflow Template -Ecu BCM -ConfigDir $profiles
   ```

### Read a VIN

Only on the intended bench, run the [read-only example](Application/workflows/TemplateWorkflow.ps1). It requests DID `0xF190` and checks the echoed identifier and 17 VIN bytes.

```powershell
.\Application\UdsClient.ps1 -Mode Run -Workflow Template -Ecu BCM -ConfigDir $profiles -NoFileLog
```

A successful run prints a VIN. Treat terminal output as private. To keep a JSON report, omit `-NoFileLog` and choose a restricted directory with `-LogDir`.

### Programming workflow

**BcmFlash can erase memory, interrupt communication and clear diagnostic information.** Read the [workflow guide](Application/workflows/BcmFlash.md) and [package requirements](Application/packages/BCM/README.md) first. The repository does not supply a production firmware package.

The following check stays offline and will fail if a required private file is missing. The workflow fixes its target, so omit `-Ecu`.

```powershell
.\Application\UdsClient.ps1 -Mode Validate -Workflow BcmFlash -ConfigDir $profiles
```

## Development

- Start with [Template](Application/workflows/TemplateWorkflow.ps1) for a selectable target list. See the [workflow contract](Application/README.md#write-a-workflow).
- Review [logging and privacy](Application/README.md#logging-and-privacy) before sharing any trace. Screen filters do not redact reports.
- Use the [test guide](TESTING.md) for Windows presets, Linux regression commands, the test matrix and known limitations.
