#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cd "$root"
cc="${CC:-gcc}"
core=(can_iso_tp/*.c tp_lock/tp_lock.c)
common=(-std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -pthread -I export -I can_iso_tp -I tp_lock)
for mode in FD CLASSIC; do
    flags=()
    [[ "$mode" != CLASSIC ]] || flags+=(-DISO_TP_CLASSIC_ONLY)
    echo "=== $mode ==="
    "$cc" "${common[@]}" "${flags[@]}" -fPIC -fvisibility=hidden -DISO_TP_SHARED -DISO_TP_BUILD_DLL \
        -shared "${core[@]}" -o "$work/libcan_iso_tp_core.so"
    "$cc" "${common[@]}" "${flags[@]}" -DISO_TP_SHARED tests/test_public_api.c \
        -L"$work" -lcan_iso_tp_core -Wl,-rpath,"$work" -o "$work/test_public_api"
    "$work/test_public_api"
    python3 tests/check_exports.py --shared-library "$work/libcan_iso_tp_core.so"
done
