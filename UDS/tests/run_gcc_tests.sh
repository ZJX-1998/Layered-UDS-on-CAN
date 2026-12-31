#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ -z "${BUILD_DIR:-}" ]]; then
    BUILD_DIR="$(mktemp -d)"
    trap 'rm -rf "$BUILD_DIR"' EXIT
fi
mkdir -p "$BUILD_DIR"
CC="${CC:-gcc}"
FLAGS=(-std=c11 -Wall -Wextra -Werror -pedantic -pthread -Iexport -Iuds -Iport -I"${TP_INCLUDE_DIR:-${TP_SOURCE_DIR:-../TP}/export}")
if [[ "${SANITIZE:-0}" == 1 ]]; then
    FLAGS+=(-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie)
fi
CORE=(uds/uds.c uds/uds_session.c uds/uds_abi.c uds/uds_pc.c port/uds_tp_adapter.c port/uds_exports.c)
"$CC" "${FLAGS[@]}" "${CORE[@]}" tests/test_uds.c -o "$BUILD_DIR/test_uds"
"$BUILD_DIR/test_uds"
"$CC" "${FLAGS[@]}" "${CORE[@]}" tests/test_worker.c -o "$BUILD_DIR/test_worker"
"$BUILD_DIR/test_worker"
"$CC" "${FLAGS[@]}" "${CORE[@]}" examples/main.c -o "$BUILD_DIR/uds_example"
"$BUILD_DIR/uds_example"
if [[ -n "${TP_SOURCE_DIR:-}" ]]; then
    TP_SOURCE_DIR="$(realpath "$TP_SOURCE_DIR")"
    "$CC" "${FLAGS[@]}" -I"$TP_SOURCE_DIR/can_iso_tp" -I"$TP_SOURCE_DIR/tp_lock" \
        "${CORE[@]}" "$TP_SOURCE_DIR"/can_iso_tp/*.c "$TP_SOURCE_DIR/tp_lock/tp_lock.c" \
        tests/test_tp_integration.c -o "$BUILD_DIR/test_tp_integration"
    "$BUILD_DIR/test_tp_integration"
fi
echo "All selected tests passed."
