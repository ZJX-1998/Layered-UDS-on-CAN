#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cd "$root"
cc="${CC:-gcc}"
core=(can_iso_tp/*.c tp_lock/tp_lock.c)
common=(-std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -pthread -I export -I can_iso_tp -I tp_lock)
if [[ "${1:-}" == "--sanitizers" ]]; then
    common+=(-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie)
fi
for mode in FD CLASSIC; do
    flags=()
    [[ "$mode" != CLASSIC ]] || flags+=(-DISO_TP_CLASSIC_ONLY)
    echo "=== $mode ==="
    "$cc" "${common[@]}" "${flags[@]}" -Wconversion -Wshadow -Wstrict-prototypes -Wmissing-prototypes \
        -fsyntax-only "${core[@]}"
    echo "PASS strict core warnings"
    for t in test_iso_tp test_loopback test_multichannel test_threads test_boundaries test_public_api test_fuzz test_pc_scale test_pc_worker; do
        echo "--- $t ---"
        extra=()
        [[ "$t" != test_pc_worker ]] || extra+=(examples/tp_pc_worker.c)
        "$cc" "${common[@]}" "${flags[@]}" tests/"$t".c "${extra[@]}" \
            "${core[@]}" -o "$work/$t"
        "$work/$t"
    done
    for e in examples/*.c; do
        "$cc" "${common[@]}" "${flags[@]}" -c "$e" -o "$work/$(basename "$e").o"
    done
    echo "PASS example source compilation"
done
