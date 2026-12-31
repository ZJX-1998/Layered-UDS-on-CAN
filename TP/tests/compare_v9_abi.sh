#!/usr/bin/env bash
# Compare the actual naturally aligned public layouts and opaque storage sizes.
# Usage: bash tests/compare_v9_abi.sh /path/to/TP_Optimized_V9
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
baseline="$(cd "$1" && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cc="${CC:-gcc}"
cat >"$work/layout.c" <<'C'
#include "can_iso_tp.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    struct tp_abi_info_t i;
    struct tp_abi_layout_t l;
    unsigned int type, member;
    assert(can_iso_tp_get_abi_info(&i, sizeof(i)) == TP_STATUS_OK);
    /* Versions intentionally differ; compare storage/configuration instead. */
    printf("%u %u %u %u %u %u %u %u %u %u %u %u %u\n",
        i.pointer_size, i.can_frame_size, i.manager_size, i.manager_alignment,
        i.link_size, i.link_alignment, i.physical_size, i.physical_alignment,
        i.channel_config_size, i.manager_config_size, i.max_channels, i.max_events,
        i.max_pending_dl);
    printf("fd=%u\n", i.supports_can_fd);
    for (type = TP_ABI_CAN_ID; type <= TP_ABI_INFO; type++)
    {
        assert(can_iso_tp_get_abi_layout((tp_abi_type_t)type, &l, sizeof(l)) == TP_STATUS_OK);
        printf("%u %u %u %u", type, l.size, l.alignment, l.member_count);
        for (member = 0; member < l.member_count; member++)
            printf(" %u:%u", l.offset[member], l.member_size[member]);
        puts("");
    }
    return 0;
}
C
for mode in FD CLASSIC; do
    flags=()
    [[ "$mode" != CLASSIC ]] || flags+=(-DISO_TP_CLASSIC_ONLY)
    for ver in old new; do
        path="$root"
        [[ "$ver" != old ]] || path="$baseline"
        "$cc" -std=c11 -O2 -pthread "${flags[@]}" -I "$path/export" -I "$path/can_iso_tp" -I "$path/tp_lock" \
            "$work/layout.c" "$path"/can_iso_tp/*.c "$path"/tp_lock/tp_lock.c -o "$work/layout"
        "$work/layout" > "$work/$ver"
    done
    diff -u "$work/old" "$work/new"
    echo "PASS $mode: all 14 public layouts and opaque storage sizes/alignments equal V9 on this host"
done
