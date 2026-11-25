#!/usr/bin/env bash
# WowokOS Next - build script (N1-N3)
# Toolchain: llvm-mingw (clang + lld). Tidak memerlukan libc host.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
TC="${WOS_TC:-$ROOT/../.toolchain/llvm-mingw-20240619-ucrt-x86_64/bin}"
CC="$TC/clang"
LD="$TC/ld.lld"
OBJCOPY="$TC/llvm-objcopy"

BUILD="$ROOT/build"
OBJK="$BUILD/obj/kernel"
OBJL="$BUILD/obj/loader"
ESP="$BUILD/esp"

for f in "$CC" "$LD"; do
    [ -x "$f" ] || { echo "toolchain tidak ditemukan: $f" >&2; exit 1; }
done

rm -rf "$OBJK" "$OBJL" "$ESP"
mkdir -p "$OBJK" "$OBJL" "$ESP/EFI/BOOT" "$ESP/EFI/WOWOK"

CFLAGS_COMMON=(
    -std=c11 -O2 -g
    -ffreestanding -fno-builtin -fno-stack-protector
    -Wall -Wextra -Wno-unused-parameter
    -I"$ROOT/include"
)

KCFLAGS=(
    "${CFLAGS_COMMON[@]}"
    --target=x86_64-unknown-none
    -mno-red-zone -mcmodel=kernel -fno-pic
    -mgeneral-regs-only -mno-mmx -mno-sse -mno-80387
    -nostdlib -DWOS_TEST_EXIT
)

echo "== kernel (N1) =="
for src in main console string; do
    "$CC" "${KCFLAGS[@]}" -c "$ROOT/kernel/src/$src.c" -o "$OBJK/$src.o"
    echo "   cc  kernel/$src.c"
done
"$CC" --target=x86_64-unknown-none -c "$ROOT/kernel/src/entry.S" -o "$OBJK/entry.o"
echo "   as  kernel/entry.S"

"$LD" -m elf_x86_64 -T "$ROOT/kernel/linker.ld" -z max-page-size=0x1000 \
      -o "$BUILD/KERNEL.ELF" "$OBJK/entry.o" "$OBJK/main.o" "$OBJK/console.o" "$OBJK/string.o"
echo "   ld  KERNEL.ELF"

echo "== loader (N2/N3) =="
LCFLAGS=(
    "${CFLAGS_COMMON[@]}"
    --target=x86_64-w64-windows-gnu
    -fno-asynchronous-unwind-tables -mno-stack-arg-probe
    -I"$ROOT/loader"
)
# Dipakai uji negatif CI, mis. WOS_EXTRA_LOADER_CFLAGS=-DWOS_FAULT_BOOTINFO
if [ -n "${WOS_EXTRA_LOADER_CFLAGS:-}" ]; then
    # shellcheck disable=SC2206
    LCFLAGS+=(${WOS_EXTRA_LOADER_CFLAGS})
fi
"$CC" "${LCFLAGS[@]}" -c "$ROOT/loader/loader.c" -o "$OBJL/loader.obj"
echo "   cc  loader/loader.c"
"$CC" --target=x86_64-w64-windows-gnu -c "$ROOT/loader/trampoline.S" -o "$OBJL/trampoline.obj"
echo "   as  loader/trampoline.S"

# lld-link memakai prefiks "-" (bukan "/") agar argumen tidak ditafsirkan
# sebagai path oleh shell MSYS di Windows.
# -timestamp:0 wajib agar PE bersifat reproducible (tanpa ini TimeDateStamp
# berubah setiap build dan hash artefak tidak stabil).
"$LD" -flavor link -subsystem:efi_application -entry:efi_main -nodefaultlib \
      -timestamp:0 -out:"$ESP/EFI/BOOT/BOOTX64.EFI" \
      "$OBJL/loader.obj" "$OBJL/trampoline.obj"
echo "   ld  BOOTX64.EFI"

cp "$BUILD/KERNEL.ELF" "$ESP/EFI/WOWOK/KERNEL.ELF"

echo
echo "== hasil =="
ls -l "$ESP/EFI/BOOT/BOOTX64.EFI" "$ESP/EFI/WOWOK/KERNEL.ELF"
"$TC/llvm-readobj" --file-headers --program-headers "$BUILD/KERNEL.ELF" 2>/dev/null | \
    grep -E "Type:|Machine:|Entry|VirtualAddress|PhysicalAddress|FileSize|MemSize|Align" | head -30 || true
