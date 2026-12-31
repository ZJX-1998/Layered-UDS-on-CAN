# Testing

## Application logging update

Run `pwsh -NoProfile -File Application/tests/TestBcmFlash.ps1` from the project root. On Windows PowerShell 5.1 use `powershell.exe` in place of `pwsh`. The test uses mock clients and temporary files. It covers all four combinations of `-ShowTransferData` and `-NoFileLog` using the corresponding journal options. It checks the progress line after each `74` and before each `37`, cumulative percentages across address gaps, the 200 ms refresh interval, forced completion, complete JSON exchanges, the 4095-byte transfer boundary, and failure output for a negative response, a timeout and a mismatched block counter. The test deletes its temporary report.

The tests replay captured carriage returns and line endings. In both quiet and verbose modes, only one progress row per segment should remain. The tests verify that TX/RX data stays intact and that redirected standard output contains no temporary redraws.

For a visual check in a terminal, use the offline test fixtures or a trusted bench trace. Confirm that progress starts below the accepted 74 response, moves below each visible message without overwriting it, and ends on its own line before 37 or an error. Check a narrow terminal with long requests. The offline tests do not verify a specific Windows console host.

For a mode-level check on a configured bench, use an unused `-LogDir` and compare the same invocation with and without `-NoFileLog`. Use Enumerate or a read-only Template workflow. Expect a file path only in the default mode and no new directory in console-only mode. Validate never creates a log.

## Original BCM update

Base commit `485e8c9e3137fddeb4cf512177d3d1873825b64e`. The patch adds the functional UDS TX flag and an Application workflow.
The existing public ABI layout and exported names are unchanged. Rebuild UDS before using the new flag.

- `application_firmware` checks S1/S2/S3 and Intel HEX normalization, holes, checksums, control records and overflow.
- `workflow_bcm_flash` uses temporary records, PE header bytes and mock clients. It checks the complete request order,
  suppressed broadcasts, stage boundaries, final NRC policy, transfer counters, erase failure and transaction reporting.
- `uds_protocol` verifies functional TX ownership, P3Func and physical response routing.
- `uds_tp_v91_integration` verifies one manual broadcast through the actual ISO-TP stack before the concurrent transfer.

Run these checks offline. They do not validate a production security DLL, ECU memory layout, electrical recovery or Windows hardware.

## Historical results for the original BCM update

| Environment or check | Result |
| --- | --- |
| Linux x86-64, GCC 14.2, PowerShell 7.4.19, CMake 4.5.1 | Debug 28/28 and Release 28/28 |
| Clean base plus the extracted delta | Debug build and all 28 tests passed |
| Strict UDS build with ASan and UBSan including actual TP integration | Passed, leak detection disabled |
| 37 public names and x86 stdcall stack sizes for the UDS library | Compiler probe passed |
| Managed host compilation, fixture-only package validation and effective BCM route settings | Passed |
| Windows PowerShell 5.1, real x86 supplier DLL and physical BCM | Not tested |

## Test matrix

| Layer | Tests | Examples |
|---|---|---|
| DL | All four mock backends, lifecycle, enumeration, channel isolation, transmit confirmation, CAN FD where supported, TP integration, DLL exports | `dl_example`: runtime-loaded adapter enumeration; requires installed driver and hardware for physical results |
| TP | Protocol, boundary, loopback, multichannel, scheduling, malformed frames/fuzz, public ABI, C++ client, scaling, native worker, DLL exports | `tp_example`: deterministic loopback; worker lifecycle smoke |
| UDS | Deterministic virtual clock (P2/P2*, P6/P6*, TX and total deadlines, NRC 0x78, recovery, suppression, keep-alive), 16-client worker, full-payload TP integration, runtime export/ABI checks | `uds_example`: in-process callback, no vehicle communication |
| Application | Ten offline PowerShell tests for profiles, JSON, channel selection, preflight, topology, workflow selection, firmware formats, flash sequencing and template | Template workflow; real execution requires a configured, authorized bench |

The Windows CTest suite registers each DL backend separately; Linux builds
and tests the four mock backends in one CTest entry. The POSIX stress tests
for TP remain Linux-only; the native worker lifecycle smoke test is portable.
The DL example is not automatically run against a real hardware adapter.

## Build and run on Windows

Use Visual Studio 2022 and CMake. Run from the repository root.

```powershell
cmake --preset x86-tests
cmake --build --preset x86-tests-debug
ctest --preset x86-tests-debug --output-on-failure

cmake --build --preset x86-tests-release
ctest --preset x86-tests-release --output-on-failure
```

Use the corresponding `x64-tests` presets for native 64-bit verification.
The offline Application tests run with Windows PowerShell (prefer x86);
they require neither vendor drivers nor attached devices.

Filter the registered tests:

```powershell
ctest --preset x86-tests-debug -N
ctest --preset x86-tests-debug -R "^uds_" --output-on-failure
ctest --preset x86-tests-debug -R "^(application_|workflow_)" --output-on-failure
```

Run the native offline examples:

```powershell
.\build\x86-tests\examples\Debug\tp_example.exe
.\build\x86-tests\examples\Debug\uds_example.exe
```

For a real adapter, install the matching driver and use the full DLL path.
The enumeration example does not send diagnostic requests.

```powershell
.\build\x86-tests\examples\Debug\dl_example.exe "$PWD\DL\export\x86\Debug\DL_Kvaser.dll"
```

## Linux regression

```bash
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING=ON -DBUILD_EXAMPLES=ON -DBUILD_INTEGRATION_TESTS=ON
cmake --build build-linux
ctest --test-dir build-linux --output-on-failure
```

Install PowerShell and make `pwsh` available on PATH to include the eight
offline Application tests. The configure output explicitly reports if they
are not registered.

To exercise the standalone TP Classic CAN ABI and strict compiler checks:

```bash
cmake -S TP -B build-tp-classic -DISO_TP_CLASSIC_ONLY=ON \
    -DBUILD_TESTING=ON -DBUILD_EXAMPLES=ON
cmake --build build-tp-classic
ctest --test-dir build-tp-classic --output-on-failure

bash TP/tests/run_gcc_tests.sh
bash TP/tests/run_shared_tests.sh
bash TP/tests/run_cpp_client_test.sh
bash TP/tests/run_tsan_tests.sh
python3 TP/tests/check_exports.py --x86-probe
python3 UDS/tests/check_exports.py --x86-probe
```

The classic-only ABI is for a standalone TP build, not the integrated host.

## Review findings

| Finding | Resolution |
|---|---|
| Missing UDS test source files and CMake files, including the example CMake file | Recovered; configurations with tests and/or examples enabled now work |
| TP multichannel duplicate-ID rejection test used an obsolete address after an ID edit | Corrected to use shared fixture constants and independent conflict cases |
| TP and UDS Windows DLL staging only ran as an ALL target | Made staging an explicit dependency of relevant test/example executables, including DL-to-TP integration consumers |
| UDS TP integration checked only selected bytes of long PDUs | Patterned data and complete request/response byte checks |
| P6* test did not cover multiple pending responses | Added boundary/reload coverage |
| UDS ABI runtime lookups and x86 alias checks were absent | Added 37-export runtime test and optional x86 compiler probe |
| TP worker example Windows path was not covered by the POSIX worker stress test | Added portable start/stop/cleanup test that also compiles the native worker on Windows |
| Offline examples not registered as tests; Application scripts only registered for integration builds | Added example smoke tests and register Application tests whenever BUILD_TESTING is enabled |
| DL native example relied on unchecked selector/count input | Reject malformed, overflowing and negative selectors; reject oversized or changed channel counts |
| Unbounded native CTest waits and temporary UDS GCC build directory | Test timeouts and cleanup of auto-created build directories |

## Historical verification results (before BCM changes)

Environment: Debian Linux, GCC/G++ 14.2.0, CMake 4.5.1, PowerShell 7.4.19.

| Check | Result |
|---|---|
| Main project Debug CTest | 26/26 passed |
| Main project Release CTest | 26/26 passed |
| Final strengthened UDS/TP targeted regression, both configurations | 8/8 per configuration |
| Standalone Classic CAN TP Release CTest | 12/12 passed |
| Standalone UDS Release CTest | 4/4 passed |
| Examples-only Release build and TP/UDS offline execution | Passed |
| TP strict GCC test suite in FD and Classic modes, shared exports, C++ client and x86 alias probe | Passed |
| TP ThreadSanitizer stress tests in FD and Classic modes | Passed |
| UDS strict GCC/ASan/UBSan, actual TP integration | Passed (LeakSanitizer disabled) |
| UDS ELF shared exports & x86 alias compiler probe | Passed (37 public functions, no unresolved TP/DL calls) |
| All four DL mock backends and actual TP integration | Passed in both main regression builds |
| Windows MSVC builds, native DLL loader/example, actual CAN hardware | Not run |

The x86 compiler probes validate argument stack-byte metadata using 32-bit
assembly; they are not actual Win32 DLL builds. Historical TP comparison
scripts `compare_v9_abi.sh` and `verify_v9_logic.py` require the original
V9 baseline, which is not part of this review. No formal ISO conformance or
real ECU flashing was performed.

## Further improvements

- Run the x86 and x64 MSVC test presets before distributing DLLs; use hardware
  bench tests for enumeration, disconnect/reconnect, TX confirmation, timing,
  and bus-off recovery.
- Add a complete Application/C# host → UDS → TP → DL mock integration test.
  Current coverage includes offline Application tests and pairwise native
  integration tests, not a complete end-to-end managed/native hardware path.
- Consider distinguishing explicit ControlCAN device absence from actual driver
  failure in the adapter. This is a production behavior decision and was not
  changed in the test/examples update; do not suppress genuine driver errors.
