#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cd "$root"
cc="${CC:-gcc}"
core=(can_iso_tp/*.c tp_lock/tp_lock.c)
for mode in FD CLASSIC; do
    flags=()
    [[ "$mode" != CLASSIC ]] || flags+=(-DISO_TP_CLASSIC_ONLY)
    echo "=== $mode ==="
    for t in test_threads test_pc_worker; do
        extra=()
        [[ "$t" != test_pc_worker ]] || extra+=(examples/tp_pc_worker.c)
        "$cc" -std=c11 -O1 -g -Wall -Wextra -Wpedantic -Werror -pthread \
            -fno-omit-frame-pointer -fsanitize=thread -no-pie "${flags[@]}" \
            -I export -I can_iso_tp -I tp_lock tests/"$t".c "${extra[@]}" \
            "${core[@]}" -o "$work/$t"
        "$work/$t"
    done
done
