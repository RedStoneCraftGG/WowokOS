#!/usr/bin/env bash
# WowokOS Next - uji reproducibility
#
# Dua clean build berturut-turut harus menghasilkan artefak byte-identik,
# dan dua boot berturut-turut harus menghasilkan log serial identik.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build/repro"
rm -rf "$OUT"
mkdir -p "$OUT"

TC="${WOS_TC:-$ROOT/../.toolchain}"
QEMU="${WOS_QEMU:-$TC/qemu/qemu-system-x86_64.exe}"
CODE="${WOS_OVMF_CODE:-$TC/fw/OVMF_CODE.fd}"
VARS_SRC="${WOS_OVMF_VARS:-$TC/fw/OVMF_VARS.fd}"

w() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"; else printf '%s' "$1"; fi
}

for i in 1 2; do
    echo "== run $i: clean build =="
    bash "$ROOT/build.sh" > "$OUT/build-$i.log" 2>&1 || { echo "build gagal"; exit 1; }
    sha256sum "$ROOT/build/KERNEL.ELF" "$ROOT/build/esp/EFI/BOOT/BOOTX64.EFI" \
        | sed "s#$ROOT/##" > "$OUT/sha-$i.txt"

    echo "== run $i: boot =="
    cp "$VARS_SRC" "$OUT/vars-$i.fd"
    timeout 120 "$QEMU" \
        -machine q35 -m 512 \
        -drive "if=pflash,format=raw,readonly=on,file=$(w "$CODE")" \
        -drive "if=pflash,format=raw,file=$(w "$OUT/vars-$i.fd")" \
        -drive "format=raw,file=fat:rw:$(w "$ROOT/build/esp"),media=disk" \
        -display none -serial "file:$(w "$OUT/serial-$i.log")" -monitor none \
        -device isa-debug-exit,iobase=0x501,iosize=0x4 -no-reboot
    echo "   qemu exit = $?"
done

rc=0
echo
if diff -u "$OUT/sha-1.txt" "$OUT/sha-2.txt"; then
    echo "OK  artefak byte-identik"
else
    echo "FAIL artefak berbeda"; rc=1
fi

if diff -u "$OUT/serial-1.log" "$OUT/serial-2.log"; then
    echo "OK  log serial identik"
else
    echo "FAIL log serial berbeda"; rc=1
fi

cat "$OUT/sha-1.txt"
exit $rc
