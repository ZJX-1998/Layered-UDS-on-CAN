# Testing

[Project](README.md) · [Application](Application/README.md) · [Data link](DL/README.md) · [Transport](TP/README.md) · [UDS](UDS/README.md)

Start in the repository root. The default `x86` and `x64` presets build libraries. Use a `-tests` preset to register unit tests, examples and cross-layer checks. The scripts below use mock clients or virtual traffic and require no vehicle or supplier security DLL.

## Current verification

These offline results were recorded on 2027-01-01 using clean Linux x86-64 builds with GCC/G++ 14.2.0, CMake 3.31.10 and PowerShell 7.4.19. Both integrated builds enabled tests, examples and integration tests.

| Check                     | Result          | Observation                                                   |
| ------------------------- | --------------- | ------------------------------------------------------------- |
| Integrated Debug          | 28 of 28 passed | Includes `workflow_bcm_flash`                                 |
| Integrated Release        | 28 of 28 passed | Includes `workflow_bcm_flash`                                 |
| Standalone Classic CAN TP | 12 of 12 passed | Separate build with `ISO_TP_CLASSIC_ONLY=ON`                  |
| Template validation       | Passed          | Three sample clients resolved to two devices and two channels |
| BCM package renaming      | 3 of 3 passed   | Additional runs in separate copies of the application         |

Windows binaries, Windows PowerShell 5.1, physical adapters, the supplier library, live timing and real ECU programming require separate validation. These results do not establish ISO conformance or authorization for deployment.

### BCM test package

[TestBcmFlash.ps1](Application/tests/TestBcmFlash.ps1) reads the validated [workflow definition](Application/workflows/BcmFlashWorkflow.ps1). It uses `RequiredEcus[0]` for the temporary directory name and `FlashPackage.Driver`, `FlashPackage.Application` and `FlashPackage.Algorithm` for the three files. Change package names in the workflow only.

The test generates each image in the format selected by its extension. The driver and application can use different formats. Both formats describe the same driver and two separate application segments. The mock DLL contains only header data for validation. An in-memory provider handles the simulated requests. No real [BCM package](Application/packages/BCM/README.md) or CAN adapter is needed.

To repeat the rename check, use a disposable copy of `Application`. Change all three names in the workflow for each case below and run `pwsh -NoProfile -File Application/tests/TestBcmFlash.ps1` from the project root. Leave the test script unchanged. Each run passed all 22 checks.

| Case                   | Driver extension | Application extension | Provider extension |
| ---------------------- | ---------------- | --------------------- | ------------------ |
| Renamed S-Record files | `.s19`           | `.s19`                | `.dll`             |
| Intel HEX files        | `.HEX`           | `.ihex`               | `.dll`             |
| Mixed formats          | `.srec`          | `.hex`                | `.dll`             |

## Windows builds

Install Visual Studio 2022 with Desktop development with C++ and CMake 3.21 or later. Inspect [CMakePresets.json](CMakePresets.json) or run `cmake --list-presets=all`. The PowerShell application uses x86 hardware libraries. The x64 presets exercise the native components separately.

```powershell
cmake --preset x86-tests
cmake --build --preset x86-tests-debug
ctest --preset x86-tests-debug --output-on-failure
cmake --build --preset x86-tests-release
ctest --preset x86-tests-release --output-on-failure
```

For a 64-bit native comparison, configure `x64-tests` and use `x64-tests-debug` or `x64-tests-release` for both build and test. Keep each configuration's runtime DLLs together. Check the list of discovered tests before comparing totals across platforms.

```powershell
ctest --preset x86-tests-debug -N
ctest --preset x86-tests-debug -R "^uds_" --output-on-failure
ctest --preset x86-tests-debug -R "^application_|^workflow_" --output-on-failure
```

## Linux regression

Use C and C++ compilers, CMake, Bash and pthreads. Make `pwsh` available on PATH **before** configuring to register all ten application tests. If PowerShell is missing, the configure output reports that the tests were omitted.

```bash
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON -DBUILD_EXAMPLES=ON -DBUILD_INTEGRATION_TESTS=ON
cmake --build build-linux --parallel
ctest --test-dir build-linux --output-on-failure
```

For Debug, repeat with `-DCMAKE_BUILD_TYPE=Debug` and a separate directory. A standalone Classic CAN build has a different frame layout. Build it separately from the integrated stack.

```bash
cmake -S TP -B build-tp-classic -DISO_TP_CLASSIC_ONLY=ON \
  -DBUILD_TESTING=ON -DBUILD_EXAMPLES=ON
cmake --build build-tp-classic --parallel
ctest --test-dir build-tp-classic --output-on-failure
```

## Test matrix

| Area        | Coverage                                                                                                 | Registration                                          |
| ----------- | -------------------------------------------------------------------------------------------------------- | ----------------------------------------------------- |
| Transport   | Frame codec, loopback, multiple channels, boundaries, public ABI, fuzz input, scale, worker and examples | [TP tests](TP/tests/CMakeLists.txt)                   |
| Data link   | Vendor mocks, lifecycle, capabilities, confirmation and optional real TP integration                     | [DL tests](DL/tests/CMakeLists.txt)                   |
| Diagnostics | Protocol state, native worker, TP integration, exported functions and example                            | [UDS tests](UDS/tests/CMakeLists.txt)                 |
| Application | Profiles, discovery, workflow selection, parser, read-only template and simulated programming            | [Application tests](Application/tests/CMakeLists.txt) |

On Linux, `dl_mock_tests` runs the enabled backend checks as one CTest entry. Windows registers separate backend tests. Some TP tests depend on POSIX threads. The number of CTest entries is therefore platform-dependent.

### Application checks

| Test                                | What it checks                                                                         |
| ----------------------------------- | -------------------------------------------------------------------------------------- |
| `application_validate`              | Complete and invalid offline configurations                                            |
| `application_json_profiles`         | JSON arrays, record counts and schema handling                                         |
| `application_channel_selection`     | Hardware labels, serials and unique selection                                          |
| `application_enumeration_preflight` | Scan summaries, partial failures and preflight decisions                               |
| `application_profile`               | ECU timing and transport values                                                        |
| `application_topology`              | Device and port relationships                                                          |
| `application_workflow_manager`      | Workflow selection, argument guards and response echo                                  |
| `workflow_template`                 | Single and multiple VIN responses and invalid replies                                  |
| `application_firmware`              | S-Record and Intel HEX decoding and address checks                                     |
| `workflow_bcm_flash`                | Workflow-defined package names, segment order, transfer errors, progress and reporting |

Run selected scripts directly from PowerShell when diagnosing a fixture. Use `powershell.exe` in place of `pwsh` on Windows PowerShell 5.1.

```powershell
pwsh -NoProfile -File Application/tests/TestTemplateWorkflow.ps1
pwsh -NoProfile -File Application/tests/TestFirmwareImage.ps1
pwsh -NoProfile -File Application/tests/TestBcmFlash.ps1
```

### Optional native checks

Run these separately on a compatible Linux toolchain. Review each script for compiler and sanitizer requirements. The x86 probes require a suitable cross-compiler. Comparisons against an external historical baseline are outside the normal build.

```bash
bash TP/tests/run_gcc_tests.sh
bash TP/tests/run_shared_tests.sh
bash TP/tests/run_cpp_client_test.sh
bash TP/tests/run_tsan_tests.sh
bash UDS/tests/run_gcc_tests.sh
python3 TP/tests/check_exports.py --x86-probe
python3 UDS/tests/check_exports.py --x86-probe
```

## Review before a hardware run

1. Record the platform, build configuration, compiler, driver version and selected backend. Check all ABI queries before opening a port.
2. Verify enumeration against an authorized adapter. Check identity, exclusive access and bitrate. Keep manual probes separate from unrelated devices.
3. Compare an approved read-only request with an independent bus trace. Measure final TX confirmation, response start and completion separately.
4. For simulated transfers check all four combinations of `-NoFileLog` and `-ShowTransferData`. In a terminal, progress should remain below complete messages. Review error output for sensitive payloads.
5. Treat a hardware programming procedure as a separate qualification activity with its own package review, bench controls and recovery plan.

When reporting a regression, include the first failing test, expected and observed status, timing and environment. Remove private identifiers, provider data and firmware bytes from shared traces.
