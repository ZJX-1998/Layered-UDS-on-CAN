# Application guide

[Project](../README.md) · [Architecture](../SoftwareArchitecture.md) · [BCM workflow](workflows/BcmFlash.md) · [Offline tests](../TESTING.md)

[UdsClient.ps1](UdsClient.ps1) is the command-line entry point. It reads profiles, selects a workflow, loads the managed host when needed and owns cleanup. Workflows supply diagnostic requests and interpret application data. Use the repository root as the working directory in the examples below.

## Select a mode

| Mode        | Prerequisites                                       | Effect                                                            |
| ----------- | --------------------------------------------------- | ----------------------------------------------------------------- |
| `Validate`  | PowerShell and readable profiles                    | Checks references, values and optional workflow resources offline |
| `Enumerate` | Matching x86 DL backend, Windows runtime and driver | Scans ports and returns channel objects                           |
| `Run`       | x86 host, native stack and an authorized bench      | Opens hardware and executes the selected workflow                 |

```powershell
Get-Help .\Application\UdsClient.ps1 -Full
.\Application\UdsClient.ps1 -Mode Validate
.\Application\UdsClient.ps1 -Mode Validate -Workflow Template -Ecu BCM,TBOX
```

For hardware access, follow [hardware setup](../README.md#hardware-setup). On 64-bit Windows, launch `%SystemRoot%\SysWOW64\WindowsPowerShell\v1.0\powershell.exe`. Confirm `[IntPtr]::Size` returns `4`. After changing managed types, restart that PowerShell process so `Add-Type` loads the new definitions.

## Command-line options

| Option              | Use                                                                                             |
| ------------------- | ----------------------------------------------------------------------------------------------- |
| `-Mode`             | Defaults to `Validate`. Use `Enumerate` or `Run` explicitly                                     |
| `-Workflow`         | File stem without `Workflow.ps1`. Required for Run                                              |
| `-Ecu`              | One or more profile names for selectable workflows. Omit for fixed workflows                    |
| `-Configuration`    | Select existing `Release` (default) or `Debug` binaries                                         |
| `-ConfigDir`        | Directory containing all three profiles. Defaults to `Application/config`                       |
| `-Backend`          | Enumerate only. Defaults to Peak, Vector and ControlCAN in that order. Select Kvaser explicitly |
| `-ControlCanType`   | Board type for the manual probe. 3 selects USBCAN1, 4 selects USBCAN2 (default)                 |
| `-ControlCanIndex`  | Zero-based board index, default 0                                                               |
| `-CompareExample`   | During enumeration, compare with a separate `dl_example.exe` process when available             |
| `-LogDir`           | Location for text or JSON logs. Defaults to `Application/logs`                                  |
| `-NoFileLog`        | Disable application log files and their directory creation. Overrides `-LogDir`                 |
| `-ShowTransferData` | Print successful transfer blocks on the console. File logging is independent                    |

Pass arrays inside PowerShell. If starting from a batch file, `powershell.exe -File` can bind comma-separated names as a single string. Use `-Command` to let PowerShell parse array syntax, or call a small PowerShell wrapper.

## Configure a route

Keep the repository profiles as examples. Copy the directory to a private location once, then edit the copy.

```powershell
$profiles = Join-Path $HOME 'UdsProfiles'
Copy-Item .\Application\config -Destination $profiles -Recurse
.\Application\UdsClient.ps1 -Mode Enumerate -Backend Peak,Vector,Kvaser -NoFileLog |
    Format-Table Backend,DeviceLabel,ChannelLabel,Serial,ChannelId,Condition -AutoSize
```

Scan only installed backends. A backend failure can produce a final error after other scans have returned results. Narrow the list before troubleshooting a particular adapter. For a manual ControlCAN probe, use `-Backend ControlCAN -ControlCanType 4 -ControlCanIndex 0` with the appropriate selector.

| Profile                                                 | Structure                 | Mapping                                                                                                 |
| ------------------------------------------------------- | ------------------------- | ------------------------------------------------------------------------------------------------------- |
| [physical_devices.json](config/physical_devices.json)   | Array of devices          | `Name` selects `Backend` and the hardware `Serial` string                                               |
| [physical_channels.json](config/physical_channels.json) | Array of ports            | `Name` references a `PhysicalDevice` and specifies `DeviceLabel`, `ChannelLabel` and `Bitrate` in bit/s |
| [ecus.json](config/ecus.json)                           | `Defaults` plus `Clients` | Each client selects `PhysicalChannel` and defines `Tx`, `Rx` and `Functional` IDs                       |

The host uses device names and channel names as local aliases. Copy the driver labels exactly. Keep serial numbers as strings. A blank serial removes one constraint and can leave several matching devices. Select the unique physical port before running. The runtime `ChannelId` can change after a reconnect.

### Example route

The sample BCM client references `Vector1`, which references `Vector_A`. The ABS client shares that port. TBOX uses `Vector2` and ICM uses `Vector3`. Those aliases do not imply port numbers on one board. The sample addresses and labels must be reviewed before use.

- For an ECU move, edit its `PhysicalChannel`. For an adapter replacement, update the device and channel selectors.
- Set `Tx` to the tester's physical request ID, `Rx` to the ECU response ID and `Functional` to the relevant broadcast ID. Use the hexadecimal string format in the sample.
- A nonzero `KeepAlive` mode or a functional workflow may require a separate transmit path. Avoid collisions with physical IDs on the same port.
- The application supports Classic CAN for diagnostic traffic. ControlCAN can be enumerated, but a diagnostic channel that selects it fails validation.
- Check the entire profile set. A workflow narrows runtime resources after the common consistency checks.

```powershell
.\Application\UdsClient.ps1 -Mode Validate -ConfigDir $profiles -Workflow Template -Ecu BCM,TBOX
```

Verify every `[ROUTE]` line. On an authorized bench, the following read-only example requests a VIN from both targets.

```powershell
.\Application\UdsClient.ps1 -Mode Run -ConfigDir $profiles -Workflow Template -Ecu BCM,TBOX -NoFileLog
```

### Per-client settings

Use `Defaults` for shared values. Override individual fields in a client's `Uds` or `Tp` object. Set `PduCapacity` at the profile or client level, in bytes, including the SID and service parameters.

| Group           | Profile keys                                                         | Interpretation                                               |
| --------------- | -------------------------------------------------------------------- | ------------------------------------------------------------ |
| UDS response    | `TimingMode`, `ResponseMode`, `P2`, `P2Star`, `P6`, `P6Star`         | Local or negotiated limits and the event that satisfies them |
| UDS margin      | `DeltaP2`, `DeltaP2Star`, `DeltaP6`, `DeltaP6Star`                   | Additions to advertised server timings, in ms                |
| UDS transaction | `TxTimeout`, `RequestTimeout`, `MaxPending`                          | TX deadline, total deadline and pending-response limit       |
| UDS session     | `KeepAlive`, `S3Client`, `S3Server`, `P3Phys`, `P3Func`              | Session maintenance and silent-request timing                |
| TP deadlines    | `NAs`, `NAr`, `NBs`, `NBr`, `NCs`, `NCr`                             | Frame and flow control budgets, in ms                        |
| TP channel      | `SubmitTimeout`, `FunctionalNAs`, `BS`, `STmin`, `WftMax`, `Padding` | Submission, functional TX, receiver flow control and padding |

See [UDS timing](../UDS/README.md#response-timing) and [TP timing](../TP/README.md#timing-and-flow-control) for units, inheritance and zero-value semantics.

## Write a workflow

Start with [TemplateWorkflow.ps1](workflows/TemplateWorkflow.ps1). The file name, entry point and command-line name must agree. For example, `ReadVinWorkflow.ps1` defines `Invoke-ReadVinWorkflow` and is selected with `-Workflow ReadVin`.

1. Start the name with a letter. Continue with letters, digits or underscores.
2. Place a literal `$WorkflowDefinition` hashtable first. Follow it with unique, local function definitions. Avoid executable top-level statements. Validate parses this structure without executing the workflow.
3. Use the parameters `Clients`, `EcuNames` and `Journal` in that order. Keep all three even for one target.
4. Validate the new workflow before opening hardware. Check each reply and aggregate failures after examining all selected ECUs.

| Metadata             | Meaning                                                                                   |
| -------------------- | ----------------------------------------------------------------------------------------- |
| `RequiredEcus`       | `@()` requires caller selection. A nonempty array fixes the targets and rejects overrides |
| `MinimumPduCapacity` | Integer of at least 2 bytes. Size for the largest complete request or response            |
| `FunctionalRequests` | Optional Boolean requesting functional transmit support                                   |
| `FlashPackage`       | Optional literal table for one fixed ECU. See [package layout](packages/BCM/README.md)    |

The following excerpt illustrates the contract. The supplied Template also checks the echoed DID, response length and VIN characters.

```powershell
$WorkflowDefinition = @{
    RequiredEcus = @()
    MinimumPduCapacity = 20
}

function Invoke-ReadVinWorkflow($Clients, [string[]]$EcuNames, $Journal) {
    $options = @{
        Clients       = $Clients
        EcuNames      = $EcuNames
        RequestPdu    = [byte[]](0x22, 0xF1, 0x90)
        EchoByteCount = 2
        Journal       = $Journal
    }
    $results = Invoke-UdsBatch @options
    foreach ($name in $EcuNames) {
        $row = $results[$name]
        Write-Host "$name $($row.State) $($row.Detail)"
    }
}
```

### Diagnostic helpers

[UdsDiagnostics.ps1](scripts/UdsDiagnostics.ps1) accepts complete UDS PDUs. Leave ISO-TP frame headers and padding to the transport.

| Helper or parameter        | Contract                                                                                                                                              |
| -------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------- |
| `Invoke-UdsBatch`          | Submit the same PDU to selected clients, then collect an ordered result map keyed by name                                                             |
| `Invoke-UdsExchange`       | Use a single workflow context with `Clients`, `Name`, `Journal` and `Stage`. Return response bytes or raise an error according to the workflow policy |
| `EchoByteCount`            | Compare this many bytes immediately after the SID. A single DID uses 2, a subfunction uses 1, a subfunction plus a two-byte RID uses 3                |
| `AddressingType`           | `Physical` by default. `Functional` requires one response owner and a PDU of at most 7 bytes on this host                                             |
| `SuppressPositiveResponse` | Set separately from addressing. Encode the suppression bit in the subfunction before calling                                                          |
| `TimeoutMs`                | A zero value selects the client's request timeout                                                                                                     |

A positive read response contains service data after the echo. A positive single-DID write response must contain exactly the response SID and the two DID bytes. For failures, inspect `State`, `Status`, `NRC`, `Transport`, `Pending`, `ElapsedUs` and `Detail`. A successful submission only assigns a transaction ID.

### Shared programming modules

| Module                                                 | Main entry points                                                                          | Responsibility                                                      |
| ------------------------------------------------------ | ------------------------------------------------------------------------------------------ | ------------------------------------------------------------------- |
| [File parser](scripts/FileParser/FirmwareParser.ps1)   | `Read-FirmwareImage`, `Test-FirmwareImage`                                                 | Decode S-Record or Intel HEX into sorted segments                   |
| [Security access](scripts/Security/SecurityAccess.ps1) | `Invoke-SecurityAccess`                                                                    | Coordinate an authorized supplier provider and the selected client  |
| [Flash transfer](scripts/Flash/FlashTransfer.ps1)      | `Import-FlashPackage`, `Get-FlashErasePlan`, `Invoke-FlashDownload`, `Invoke-TransferData` | Validate layout, plan ranges, negotiate blocks and present progress |

The dispatcher supplies validated package resources through `$WorkflowResources` during execution. See [BCM workflow](workflows/BcmFlash.md) for integration constraints.

## Logging and privacy

| Switches            | Successful transfer blocks on screen | Failed exchanges | Run file  |
| ------------------- | ------------------------------------ | ---------------- | --------- |
| Default             | Hidden                               | Shown            | Full JSON |
| `-ShowTransferData` | Shown                                | Shown            | Full JSON |
| `-NoFileLog`        | Hidden                               | Shown            | Disabled  |
| Both switches       | Shown                                | Shown            | Disabled  |

The switches do not redact security exchanges. Logs and terminal capture can contain VINs, hardware serials, seed/key data and firmware bytes. Keep original traces private. Review both payloads and error messages before sharing a copy. A custom log directory may fall outside repository ignore rules.

## Troubleshooting

| Symptom                                              | First check                                                                                 |
| ---------------------------------------------------- | ------------------------------------------------------------------------------------------- |
| `NOT_FOUND` or zero matches                          | Enumerate the same backend and compare both labels, serial and port                         |
| `AMBIGUOUS`                                          | Add a serial or a more specific selector                                                    |
| `DUPLICATE_PORT`                                     | Point all ECUs on one bus at the same channel alias                                         |
| Scan failed for one backend                          | Inspect its summary. Check DLL architecture, driver and manual board type                   |
| Fixed-target error                                   | Remove `-Ecu` and verify the required client exists                                         |
| Configuration passes but Run fails                   | Verify 32-bit PowerShell, the selected build configuration and all runtime dependencies     |
| ECU trace shows a response but the request timed out | Compare response timing, CAN ID, channel, frame direction, TP callbacks and UDS echo checks |

For isolated tests and the known BCM fixture mismatch, see [Testing](../TESTING.md).
