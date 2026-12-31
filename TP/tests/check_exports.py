"""Check the public header, alias metadata and optional binary export table.

--x86-probe uses freestanding GCC i386 assembly to check stdcall stack cleanup.
It is not a Windows compiler/linker test; test_dll_exports.c covers the PE names
when CMake tests are run on Windows.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "export/can_iso_tp.h"
ALIASES = ROOT / "can_iso_tp/tp_exports.inc"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--shared-library", type=Path)
    parser.add_argument("--x86-probe", action="store_true")
    args = parser.parse_args()
    declarations = re.findall(
        r"TP_API\s+([^;]+?\bTP_CALL\s+(can_iso_tp_\w+)\([^;]+?\));",
        HEADER.read_text(),
        re.S,
    )
    expected = {name: decl for decl, name in declarations}
    aliases = {name: int(size) for name, size in
               re.findall(r"TP_EXPORT\((\w+),\s*(\d+)\)", ALIASES.read_text())}
    assert len(expected) == len(declarations) == len(aliases) == 32
    assert expected.keys() == aliases.keys()
    print(f"PASS {len(expected)} public declarations match alias metadata")

    if args.shared_library:
        output = subprocess.check_output(
            ["nm", "-D", "--defined-only", str(args.shared_library)], text=True)
        exported = {line.split()[-1] for line in output.splitlines() if line.strip()}
        assert exported == expected.keys(), (exported - expected.keys(), expected.keys() - exported)
        print(f"PASS shared library exports exactly {len(exported)} public functions; no private symbols")

    if args.x86_probe:
        # Compile real stdcall signatures into 32-bit ELF assembly without
        # requiring a 32-bit C runtime. Compare ret immediate to alias counts.
        with tempfile.TemporaryDirectory() as td:
            source = Path(td) / "probe.c"
            assembly = Path(td) / "probe.s"
            lines = ['#include "can_iso_tp.h"']
            for decl, _ in declarations:
                result = decl.split("TP_CALL")[0].strip()
                body = "{}" if result == "void" else "{ return 0; }"
                lines.append(decl + " " + body)
            source.write_text("\n".join(lines) + "\n")
            subprocess.run([os.environ.get("CC", "gcc"), "-m32", "-ffreestanding", "-std=c11",
                            "-O2", "-D_WIN32", "-D__stdcall=__attribute__((stdcall))",
                            "-fno-asynchronous-unwind-tables", "-I", str(HEADER.parent),
                            "-S", str(source), "-o", str(assembly)], check=True)
            code = assembly.read_text()
            for name, size in aliases.items():
                match = re.search(r"^" + name + r":\n(.*?)^\s*\.size\s+" + name + r",",
                                  code, re.S | re.M)
                assert match, name
                ret = re.search(r"\bret\s*\$(\d+)", match.group(1))
                assert ret and int(ret.group(1)) == size, (name, size, match.group(1))
            print(f"PASS x86 stdcall stack-byte probe for all {len(aliases)} public interfaces")


if __name__ == "__main__":
    main()
