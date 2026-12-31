"""Validate UDS public declarations, Win32 aliases and optional ELF symbols.

The x86 probe compiles actual signatures into 32-bit ELF assembly, not a
Windows DLL. Native Windows GetProcAddress tests are still required.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HEADERS = [ROOT / "export/uds.h", ROOT / "export/uds_tp_adapter.h"]
ALIASES = ROOT / "port/uds_exports.c"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--shared-library", type=Path)
    parser.add_argument("--x86-probe", action="store_true")
    parser.add_argument("--tp-include", type=Path, default=ROOT.parent / "TP/export")
    args = parser.parse_args()
    declarations = []
    for header in HEADERS:
        declarations.extend(re.findall(
            r"UDS_API\s+([^;]+?\b(?:UDS_CALL|TP_CALL)\s+(uds_\w+)\s*\([^;]+?\));",
            header.read_text(encoding="utf-8-sig"), re.S))
    expected = {name: decl for decl, name in declarations}
    matches = re.findall(r"/EXPORT:(uds_\w+)=_(uds_\w+)@(\d+)",
                         ALIASES.read_text(encoding="utf-8-sig"))
    aliases = {name: int(size) for name, decorated, size in matches if name == decorated}
    assert len(declarations) == len(expected) == len(aliases) == len(matches) == 37
    assert expected.keys() == aliases.keys()
    print("PASS 37 UDS public declarations match Win32 alias names")

    if args.shared_library:
        path = str(args.shared_library.resolve())
        output = subprocess.check_output(["nm", "-D", "--defined-only", path], text=True)
        exports = {line.split()[-1] for line in output.splitlines() if line.strip()}
        assert exports == expected.keys(), (exports - expected.keys(), expected.keys() - exports)
        undefined = subprocess.check_output(["nm", "-D", "--undefined-only", path], text=True)
        assert not re.search(r"\b(?:can_iso_tp_|DL_)\w+", undefined)
        print("PASS exactly 37 ELF public exports; no unresolved TP/DL calls")

    if args.x86_probe:
        with tempfile.TemporaryDirectory() as tmp:
            source, assembly = Path(tmp) / "probe.c", Path(tmp) / "probe.s"
            lines = ['#include "uds_tp_adapter.h"']
            for declaration, _ in declarations:
                result = re.split(r"\b(?:UDS_CALL|TP_CALL)\b", declaration)[0].strip()
                lines.append(declaration + (" {}" if result == "void" else " { return 0; }"))
            source.write_text("\n".join(lines) + "\n", encoding="utf-8")
            subprocess.run([
                os.environ.get("CC", "gcc"), "-m32", "-ffreestanding", "-std=c11",
                "-O2", "-D_WIN32", "-D__stdcall=__attribute__((stdcall))",
                "-fno-asynchronous-unwind-tables", "-I", str(ROOT / "export"),
                "-I", str(args.tp_include.resolve()), "-S", str(source), "-o", str(assembly)
            ], check=True)
            code = assembly.read_text()
            for name, size in aliases.items():
                match = re.search(r"^" + name + r":\n(.*?)^\s*\.size\s+" + name + r",",
                                  code, re.S | re.M)
                assert match, name
                ret = re.search(r"\bret\s*\$(\d+)", match.group(1))
                assert ret and int(ret.group(1)) == size, (name, size, match.group(1))
            print("PASS Win32 stdcall stack-byte probe for all 37 UDS entry points")


if __name__ == "__main__":
    main()
