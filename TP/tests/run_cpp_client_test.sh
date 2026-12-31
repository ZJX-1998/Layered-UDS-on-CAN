#!/usr/bin/env bash
# Native C++ consumer smoke test; no private TP headers or C++ code in the core.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cd "$root"
cc="${CC:-gcc}"
cxx="${CXX:-g++}"
for mode in FD CLASSIC; do
    flags=()
    [[ "$mode" != CLASSIC ]] || flags+=(-DISO_TP_CLASSIC_ONLY)
    "$cc" -std=c11 -O2 -fPIC -fvisibility=hidden -DISO_TP_BUILD_DLL -pthread \
        "${flags[@]}" -I export -I can_iso_tp -I tp_lock -shared \
        can_iso_tp/*.c tp_lock/tp_lock.c -o "$work/libcan_iso_tp_core.so"
    "$cxx" -std=c++17 -Wall -Wextra -Werror -DISO_TP_SHARED "${flags[@]}" -I export -I can_iso_tp \
        tests/test_cpp_client.cpp -L"$work" -lcan_iso_tp_core -Wl,-rpath,"$work" -o "$work/test_cpp_client"
    "$work/test_cpp_client"
    echo "PASS $mode C++17 DLL-style consumer: public header only and named callback type"
done
