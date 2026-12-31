"""Verify that the V9 core function bodies were moved, not rewritten.

Usage: python3 tests/verify_v9_logic.py /path/to/V9/can_iso_tp/can_iso_tp.c
This ignores comments, whitespace, external visibility and the TP prefix
added to cross-file helper names. It does not compare generated machine code,
performance, the public calling convention or the complete ABI.
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
FUNC = re.compile(
    r"^(?:(?:static(?: inline)?|TP_INTERNAL) )?(?:struct \w+\*|void\*|void|uint(?:8|16|32|64)_t|int|int8_t|tp_\w+|can_iso_tp_link_t\*)\s+(?:TP_CALL\s+)?(\w+)\([^;{}]*?\)\n\{\n(.*?)^\}\s*$",
    re.M | re.S,
)
# C literals are matched first so that comments inside a literal aren't removed.
TOKEN = re.compile(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*|\w+|[^\s]', re.S)


def functions(files):
    found = {}
    for file in files:
        for match in FUNC.finditer(file.read_text(encoding="utf-8")):
            name, body = match.groups()
            if name in found:
                raise AssertionError(f"Duplicate function: {name}")
            found[name] = body
    return found


def tokens(body):
    return [t for t in TOKEN.findall(body) if not t.startswith(("//", "/*"))]


def main():
    old = functions([Path(sys.argv[1])])
    new = functions(sorted((ROOT / "can_iso_tp").glob("*.c")) +
                    [ROOT / "can_iso_tp/can_iso_tp_internal.h"])
    rename = {name if name in new else "tp_" + name: name for name in old}
    assert len(rename) == len(old) == len(new), (len(rename), len(old), len(new))
    assert set(rename) == set(new), set(rename) ^ set(new)
    for new_name, old_name in rename.items():
        expected = tokens(old[old_name])
        actual = [rename.get(t, t) for t in tokens(new[new_name])]
        assert expected == actual, f"Changed function body: {old_name}"
    print(f"PASS all {len(old)} V9 core function bodies token-identical after helper-prefix normalization")


if __name__ == "__main__":
    main()
