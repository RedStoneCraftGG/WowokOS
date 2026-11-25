#!/usr/bin/env bash
# WowokOS Next - jalankan di QEMU + OVMF
#
#   bash scripts/run-qemu.sh            -> tampilkan serial di terminal
#   WOS_SERIAL=file bash scripts/run-qemu.sh
#
# Setiap run memakai salinan OVMF_VARS.fd sendiri supaya NVRAM tidak
# mencemari pengujian berikutnya (WOS-N0 bagian 19).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="${WOS_TC:-$ROOT/../.toolchain}"
QEMU="${WOS_QEMU:-$TC/qemu/qemu-system-x86_64.exe}"
CODE="${WOS_OVMF_CODE:-$TC/fw/OVMF_CODE.fd}"
VARS_SRC="${WOS_OVMF_VARS:-$TC/fw/OVMF_VARS.fd}"

ESP="$ROOT/build/esp"
RUN="$ROOT/build/run"
SERIAL_MODE="${WOS_SERIAL:-stdio}"

# QEMU adalah binary Windows: path MSYS (/c/...) harus dikonversi.
w() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"; else printf '%s' "$1"; fi
}


[ -f "$ESP/EFI/BOOT/BOOTX64.EFI" ] || { echo "belum di-build: jalankan build.sh" >&2; exit 1; }

rm -rf "$RUN"
mkdir -p "$RUN"
cp "$VARS_SRC" "$RUN/vars.fd"

SERIAL_ARG=(-serial stdio)
if [ "$SERIAL_MODE" != "stdio" ]; then
    SERIAL_ARG=(-serial "file:$(w "$RUN/serial.log")")
fi

exec "$QEMU" \
    -machine q35 \
    -m 512 \
    -drive "if=pflash,format=raw,readonly=on,file=$(w "$CODE")" \
    -drive "if=pflash,format=raw,file=$(w "$RUN/vars.fd")" \
    -drive "format=raw,file=fat:rw:$(w "$ESP"),media=disk" \
    -display none \
    "${SERIAL_ARG[@]}" \
    -monitor none \
    -device isa-debug-exit,iobase=0x501,iosize=0x4 \
    -no-reboot
