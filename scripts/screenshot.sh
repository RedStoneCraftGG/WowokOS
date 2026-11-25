#!/usr/bin/env bash
# WowokOS Next - ambil screenshot framebuffer dari QEMU.
#
# Build tanpa hook isa-debug-exit supaya QEMU tetap hidup setelah BOOTOK,
# ambil screendump lewat monitor, lalu pulihkan build normal.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="${WOS_TC:-$ROOT/../.toolchain}"
QEMU="${WOS_QEMU:-$TC/qemu/qemu-system-x86_64.exe}"
CODE="${WOS_OVMF_CODE:-$TC/fw/OVMF_CODE.fd}"
VARS_SRC="${WOS_OVMF_VARS:-$TC/fw/OVMF_VARS.fd}"

w() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"; else printf '%s' "$1"; fi
}

RUN="$ROOT/build/shot"
rm -rf "$RUN"
mkdir -p "$RUN"
cp "$VARS_SRC" "$RUN/vars.fd"

echo "== build tanpa hook exit =="
WOS_NO_TEST_EXIT=1 WOS_SKIP_TESTS=1 WOS_EXTRA_KERNEL_CFLAGS="${WOS_SHOT_CFLAGS:-}" \
    bash "$ROOT/build.sh" > "$RUN/build.log" 2>&1

echo "== boot + screendump =="
if [ "${WOS_SHOT_INPUT:-0}" = "1" ]; then
    python "$ROOT/tools/keytest.py" \
        --qemu "$(w "$QEMU")" \
        --code "$(w "$CODE")" \
        --vars "$(w "$RUN/vars.fd")" \
        --esp "$(w "$ROOT/build/esp")" \
        --serial "$(w "$RUN/serial.log")" \
        --screenshot "$(w "$RUN/screen.png")"
else
python "$ROOT/tools/screenshot.py" \
    --qemu "$(w "$QEMU")" \
    --code "$(w "$CODE")" \
    --vars "$(w "$RUN/vars.fd")" \
    --esp "$(w "$ROOT/build/esp")" \
    --serial "$(w "$RUN/serial.log")" \
    --marker "${WOS_SHOT_MARKER:-BOOTOK}" \
    --out "$(w "$RUN/screen.ppm")" \
    --png "$(w "$RUN/screen.png")"
fi

echo "== pulihkan build normal =="
bash "$ROOT/build.sh" > "$RUN/build-restore.log" 2>&1
echo "ok  $RUN/screen.png"
