#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
tp_include="$(realpath -m "${1:-../TP/export}")"
tp_library="${2:-}"
IFS=';' read -ra backends <<< "${3:-Peak;Vector;ControlCAN;Kvaser}"
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
cc="${CC:-gcc}"
flags=(-std=c11 -O2 -Wall -Wextra -Werror -pthread -D_POSIX_C_SOURCE=200809L -DDL_MOCK_DRIVER -DDL_STATIC -Iexport -I"$tp_include" -ICommon -Itests)
san=()
if [[ "${SANITIZE:-0}" == 1 ]]; then san=(-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -no-pie); fi
# Linux mock uses copy of supplied SDK declarations with Windows LLP64 widths and pack pragmas.
# Production build always uses untouched SDK headers.
shim="$build/shim"; mkdir "$shim"
for p in 1 4 8; do echo "#pragma pack(push,$p)" > "$shim/pshpack$p.h"; done
echo '#pragma pack(pop)' > "$shim/poppack.h"
sed -e 's/typedef long          XLlong;/typedef int32_t XLlong;/' -e 's/typedef unsigned long XLulong;/typedef uint32_t XLulong;/' Vector/lib_Device/vxlapi.h > "$shim/vxlapi.h"
sed 's/typedef unsigned long       DWORD, ULONG;/typedef uint32_t DWORD, ULONG;/' ControlCAN/lib_Device/ControlCAN.h > "$shim/ControlCAN.h"
cat > "$shim/win_types.h" <<'HEADER'
#include <stdint.h>
#define __stdcall
#define __int64 long long
#define __declspec(x)
typedef void* HANDLE;
typedef void* HWND;
typedef unsigned int UINT;
typedef uint32_t DWORD;
typedef int BOOL;
HEADER
# CANlib's Windows-only SDK header is used unchanged for Linux functional mocks.
cat > "$shim/windows.h" <<'HEADER'
#ifndef KV_MOCK_WINDOWS_H
#define KV_MOCK_WINDOWS_H
#include <stdint.h>
#include <stddef.h>
#define __stdcall
#define __cdecl
#define __int64 long long
#define __declspec(x)
#define WINAPI
#define CALLBACK
#define WM_USER 0x400
typedef void* HANDLE;
typedef void* HWND;
typedef uint32_t DWORD;
typedef uint16_t WORD;
typedef uint8_t BYTE;
typedef unsigned int UINT;
typedef int BOOL;
#endif
HEADER
if [[ -n "$tp_library" ]]; then
    ln -s "$(realpath "$tp_library")" "$build/libISO_TP.so"
fi
for backend in "${backends[@]}"; do
    case "$backend" in
    Peak) vendor=(-IPeak/lib_Device); mock=mock_pcan;;
    Vector) vendor=(-I"$shim" -include "$shim/win_types.h"); mock=mock_vector;;
    ControlCAN) vendor=(-I"$shim" -include "$shim/win_types.h"); mock=mock_controlcan;;
    Kvaser) vendor=(-I"$shim" -IKvaser/lib_Device); mock=mock_kvaser;;
    esac
    "$cc" "${flags[@]}" "${san[@]}" "${vendor[@]}" -I"$backend/source" Common/*.c "$backend"/source/*.c tests/"$mock".c tests/test_common.c -o "$build/test_$backend"
    "$build/test_$backend"
    if [[ "$backend" == Peak ]]; then
        "$cc" "${flags[@]}" "${san[@]}" "${vendor[@]}" -I"$backend/source" Common/*.c "$backend"/source/*.c tests/"$mock".c tests/test_peak.c -o "$build/test_peak"
        "$build/test_peak"
    elif [[ "$backend" == Kvaser ]]; then
        "$cc" "${flags[@]}" "${san[@]}" "${vendor[@]}" -I"$backend/source" Common/*.c "$backend"/source/*.c tests/"$mock".c tests/test_kvaser.c -o "$build/test_kvaser_extra"
        "$build/test_kvaser_extra"
    fi
    if [[ -f "$build/libISO_TP.so" ]]; then
        "$cc" "${flags[@]}" "${san[@]}" "${vendor[@]}" -I"$backend/source" -DISO_TP_SHARED Common/*.c "$backend"/source/*.c tests/"$mock".c tests/test_tp_integration.c \
            -L"$build" -lISO_TP -Wl,-rpath,"$build" -o "$build/tp_$backend"
        "$build/tp_$backend"
    fi
    # Verify same exports and no unresolved TP symbols, independent of TP at link time.
    "$cc" "${flags[@]}" -UDL_STATIC "${vendor[@]}" -I"$backend/source" -fPIC -fvisibility=hidden -shared Common/*.c "$backend"/source/*.c tests/"$mock".c -o "$build/$backend.so"
    nm -D --defined-only "$build/$backend.so" | awk '{print $3}' | grep '^DL_' | sort > "$build/$backend.exports"
    if nm -D --undefined-only "$build/$backend.so" | grep 'can_iso_tp_'; then echo "Unexpected TP dependency"; exit 1; fi
    [[ $(wc -l < "$build/$backend.exports") == 17 ]]
done
for backend in "${backends[@]}"; do
    cmp "$build/${backends[0]}.exports" "$build/$backend.exports"
done
echo "PASS identical 17 exported symbols; no TP imports"
