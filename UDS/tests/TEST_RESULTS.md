# UDS Client verification record

## BCM functional TX update (base 485e8c9)

The virtual transport verifies explicit functional TX, late confirmation ownership, P3Func,
physical response matching, negative responses and shared keep-alive timing. The TP integration
test first transmits a functional 10 83 SingleFrame and then exercises the two physical clients.
The five UDS CTest entries passed in Linux Debug and Release. The strict GCC AddressSanitizer and
UndefinedBehaviorSanitizer suite passed with leak detection disabled. The x86 compiler probe
validated the 37 UDS entry points. The supplier library and physical ECU were not tested.
See [the test matrix](../../TESTING.md) for the scope of offline verification.

## Historical regression — source baseline d28a8bf

Environment: Debian Linux, GCC/G++ 14.2, CMake 4.5.1, PowerShell 7.4.19.
The deleted unit, worker and integration tests were recovered from the earlier
project backup with matching UDS production sources. The example CMake file
was also restored. No production protocol or ABI source was changed.

| Check | Result |
|---|---|
| CMake Debug and Release protocol tests, including repeated NRC 0x78 (P2* and P6*) | PASS |
| 16 independent clients, 100 rounds and one synchronous request | PASS (1601 transactions) |
| Real ISO-TP with local virtual bus, 5000-byte TX and 6000-byte RX, every byte checked, concurrent second ECU | PASS |
| Shared UDS library runtime lookup | PASS (37 public names and 7 layout records) |
| GCC strict C11, AddressSanitizer and UndefinedBehaviorSanitizer | PASS (leak detection disabled due to host limitations) |
| ELF exports and x86 stdcall compiler probe | PASS (37; no unresolved TP/DL calls) |
| Standalone UDS Release CMake suite including example | PASS (4/4) |
| Windows MSVC x86/x64 and physical hardware | Not executed |

Run from the UDS directory on Linux:

```bash
TP_SOURCE_DIR=../TP bash tests/run_gcc_tests.sh
ASAN_OPTIONS=detect_leaks=0 SANITIZE=1 TP_SOURCE_DIR=../TP bash tests/run_gcc_tests.sh
python3 tests/check_exports.py --x86-probe
```

For the complete project commands, see [Testing](../../TESTING.md).

## Historical record

The following was the original verification record before recovery; its old
log files are not present in the current repository.

### UDS Client V1.0 verification record

Environment: Linux Debian, GCC, pthreads. Actual TP integration uses the previously delivered ISO_TP_V9_1_Commented.zip source with no logic modifications.

| Test | Result |
|---|---|
| Strict GCC C11, -Wall -Wextra -Werror -pedantic | PASS |
| Deterministic virtual-clock protocol scenarios (22 PASS lines) | PASS |
| Native worker: 16 independent clients, 100 rounds + one sync request = 1601 transactions | PASS |
| Actual V9.1 TP with virtual CAN: 5000-byte request, 6000-byte response, second ECU concurrent, 7 functional TesterPresent messages | PASS |
| AddressSanitizer + UndefinedBehaviorSanitizer (all above, actual TP included) | PASS, leak detection disabled because execution host cannot run LeakSanitizer under its supervision |
| Linux shared library build and linked protocol test | PASS |
| Shared library symbols | 37 C exports, no TP/DL library dependency |
| C++17 public headers smoke compile | PASS |
| Windows Win32/Win64 MSVC, PowerShell/C# example and real CAN adapter | Not executed; requires local Windows environment |
| CMake configuration/build | Provided, not executed (CMake absent on this host); GCC alternative tested |
| Formal ISO conformance / real ECU flashing | Not performed |

Logs: gcc.txt, asan_ubsan.txt, shared.txt, exports.txt, dependencies.txt within logs/. The virtual-bus test uses real TP protocol implementation, not real CAN hardware or firmware. All source/header files are UTF-8 with BOM; the bundled TP public header is the original commented V9.1 header (unchanged).
