# BCM programming workflow

[Application](../README.md) · [Package files](../packages/BCM/README.md) · [Workflow definition](BcmFlashWorkflow.ps1) · [Tests](../../TESTING.md)

> **Bench use only.** This fixed-target workflow can disable communication and DTC recording, erase application memory, reset the ECU and clear stored faults. A functional request can affect other controllers on the same network. Use an authorized, isolated setup with stable power, an approved package and a documented recovery procedure. Save the original fault information before programming.

## Offline validation

Use the project root as the working directory. Supply the [three local files](../packages/BCM/README.md) and a matching BCM route in the profiles. Omit `-Ecu`. The target is fixed in the workflow definition.

```powershell
.\Application\UdsClient.ps1 -Mode Validate -Workflow BcmFlash
```

For private profiles, append `-ConfigDir` with the directory containing all three JSON files. The script parses the workflow metadata, checks the selected profile, inspects the provider file and reads both images. It prints `[PLAN]` entries without opening a CAN port or executing the supplier library. A separate run repeats the checks.

The workflow requires a PDU capacity of at least 4095 bytes, a functional transmit route and one BCM client. It sets concurrent functional keep-alive in the selected snapshot only. The profile files remain unchanged.

## Review the memory plan

[Read-FirmwareImage](../scripts/FileParser/FirmwareParser.ps1) normalizes Motorola S-Record and Intel HEX input into address-sorted segments. Adjacent data is combined. Gaps remain separate. A segment contains its start address, length and bytes. Its inclusive final address is `Address + Length - 1`.

- Check the checksum and record errors reported by the parser. A compatibility warning for S3 data ending in an S9 record means the parser ignored the termination entry address. Confirm the image origin and intended layout independently.
- Review the RAM driver and application intervals separately. Application erase ranges must not overlap the driver.
- Confirm that each application segment can be erased independently using the supplier's actual sector map. The planner neither fills gaps nor rounds boundaries to larger sectors.

| Workflow field      | Rule                                                                     |
| ------------------- | ------------------------------------------------------------------------ |
| `DriverRanges`      | Each driver segment must fit inside one configured allowed interval      |
| `ApplicationRanges` | Each application segment must fit inside one configured allowed interval |
| `ProtectedRanges`   | Any intersection with either image fails validation                      |
| `EraseUnit`         | A positive byte count requires aligned application starts and lengths    |

Ranges are inclusive hexadecimal pairs in the form `0xSTART-0xEND`. The supplied definition leaves the lists empty and the erase unit at zero. These defaults cannot establish safe boundaries. Treat an incomplete-limits warning as a reason to stop and obtain the correct map. A single alignment unit cannot describe all nonuniform sector layouts.

## Runtime requirements

Use the [x86 build and runtime](../../README.md#hardware-setup), a matching driver, the selected port and an approved x86 cdecl provider. The [provider wrapper](../scripts/Security/SecurityAlgorithm.cs) checks the PE format and expected export. Only Run loads the provider. Its interface takes the ECU name as the variant and uses a 32-byte output buffer. Keep the provider and all security exchanges private.

Before selecting Run, independently confirm ECU identity, hardware compatibility, vehicle state, power, memory layout and recovery access. The workflow displays returned identifiers. It does not compare their contents against an approved target version. A final negative programming precheck can be logged as a warning and allow execution to continue. Do not rely on that check as a safety interlock.

## Stage boundaries

| Stage                  | Responsibility                                                                                                                        | What to verify                                                      |
| ---------------------- | ------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------- |
| 1. Preparation         | Establish the diagnostic context, perform the preliminary check, manage communication and DTC settings, read identifiers              | Review warnings and confirm the intended unit                       |
| 2. Programming session | Enter programming, request authorized access and write the configured fingerprint                                                     | Confirm that the fixed fingerprint is approved for the job          |
| 3. Driver              | Transfer the RAM image and run the configured checks                                                                                  | All driver segments and checks complete                             |
| 4. Application         | Complete all planned erases before the first application download, transfer segments, verify, reset and re-enter the required session | Record the active segment and reset outcome                         |
| 5. Restoration         | Restore communication and DTC settings, return to the default session, clear faults and read back the software version                | Independently verify the version, network operation and fault state |

The workflow uses the profile's session timing. Addressing and positive-response suppression are independent options. The application maintains the selected session state after a suppressed session change. Absence of a positive response alone cannot establish the actual ECU state.

## Transfer progress and reports

[FlashTransfer.ps1](../scripts/Flash/FlashTransfer.ps1) negotiates each segment independently. The data capacity per block is the smallest of the ECU's advertised maximum, client capacity and 4095 bytes, minus two bytes for the SID and block counter. The counter starts at one for each segment, wraps after 255 and advances only after a matching response.

Progress starts below the accepted download response and stays on the final console line. The percentage is cumulative across actual image bytes. Gaps do not count. A completed segment leaves its final line above the transfer exit. Redirected output uses summaries.

| Option              | Effect                                                                                |
| ------------------- | ------------------------------------------------------------------------------------- |
| Default             | Display progress and failures. Retain complete exchanges in the report                |
| `-ShowTransferData` | Temporarily clear the progress line, print each transfer exchange and redraw below it |
| `-NoFileLog`        | Disable application file output. Terminal output still contains sensitive information |

See [logging and privacy](../README.md#logging-and-privacy) before sharing any output.

## Failure handling

- **Before hardware access** — Correct profile, package, provider or address-plan errors first. A missing file during offline validation is expected without the private package.
- **Before erase** — The script can attempt to restore settings if preparation changed them. Check the actual state even when the cleanup reports success.
- **After erase begins and before reset confirmation** — The script avoids an automatic reset. Preserve power, capture the stage, address, block counter and error, and follow the authorized recovery procedure. A timeout does not tell you whether the ECU completed the last operation.
- **After reset** — Check that communications and DTC recording have resumed. Confirm the installed version and any remaining faults using approved service procedures.
