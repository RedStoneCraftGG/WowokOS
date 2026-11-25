#!/usr/bin/env bash
# WowokOS Next - CI lokal (WOS-N0 bagian 19)
#
# Uji positif:
#   exit code 33, marker BOOTOK tepat satu kali, dan BOOTOK hanya muncul
#   SETELAH BootInfo tervalidasi serta setelah kernel terbukti berjalan
#   di higher-half.
#
# Uji negatif (fault injection):
#   loader sengaja merusak magic BootInfo. Kernel wajib panic, tidak boleh
#   mencetak BOOTOK, dan keluar dengan kode 65.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="${WOS_TC:-$ROOT/../.toolchain}"
QEMU="${WOS_QEMU:-$TC/qemu/qemu-system-x86_64.exe}"
CODE="${WOS_OVMF_CODE:-$TC/fw/OVMF_CODE.fd}"
VARS_SRC="${WOS_OVMF_VARS:-$TC/fw/OVMF_VARS.fd}"

CI="$ROOT/build/ci"
mkdir -p "$CI"

# QEMU adalah binary Windows: path MSYS (/c/...) harus dikonversi.
w() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"; else printf '%s' "$1"; fi
}

step() { printf '\n\033[1m== %s ==\033[0m\n' "$1"; }
fail() { printf '\033[31mFAIL: %s\033[0m\n' "$1"; exit 1; }
ok()   { printf '  ok  %s\n' "$1"; }

boot() {
    local log="$1"; shift
    local vars="$CI/vars-$(basename "$log" .log).fd"
    rm -f "$log"
    cp "$VARS_SRC" "$vars"
    timeout 120 "$QEMU" \
        -machine q35 -m 512 \
        -drive "if=pflash,format=raw,readonly=on,file=$(w "$CODE")" \
        -drive "if=pflash,format=raw,file=$(w "$vars")" \
        -drive "format=raw,file=fat:rw:$(w "$ROOT/build/esp"),media=disk" \
        -display none -serial "file:$(w "$log")" -monitor none \
        -device isa-debug-exit,iobase=0x501,iosize=0x4 -no-reboot "$@"
}

line_of() { grep -n -m1 "$1" "$2" | cut -d: -f1; }

# ---------------------------------------------------------------- #
step "build"
bash "$ROOT/build.sh" > "$CI/build.log" 2>&1 || { tail -30 "$CI/build.log"; fail "build gagal"; }
ok "build.sh"

# ---------------------------------------------------------------- #
step "unit test host"
"$ROOT/build/test_render.exe" > "$CI/test-render.log" 2>&1 \
    || { cat "$CI/test-render.log"; fail "unit test renderer gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-render.log") (renderer/terminal)"

"$ROOT/build/test_acpi.exe" > "$CI/test-acpi.log" 2>&1 \
    || { cat "$CI/test-acpi.log"; fail "unit test ACPI gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-acpi.log") (ACPI/SPCR)"

# ---------------------------------------------------------------- #
step "boot positif"
LOG="$CI/serial.log"
NORM="$CI/serial.norm"
boot "$LOG"
rc=$?
# Serial memakai CRLF (benar untuk terminal). Normalisasi untuk assert.
sed 's/\r$//' "$LOG" > "$NORM"
[ "$rc" -eq 33 ] || fail "exit code $rc, bukan 33 (timeout atau panic)"
ok "qemu exit code 33"

# ---------------------------------------------------------------- #
step "assert positif"
n_bootok=$(grep -c '^BOOTOK$' "$NORM")
[ "$n_bootok" -eq 1 ] || fail "marker BOOTOK muncul $n_bootok kali, harus tepat 1"
ok "BOOTOK muncul tepat satu kali"

grep -q "BootInfo tervalidasi" "$NORM" || fail "validasi BootInfo tidak terjadi"
ok "validasi BootInfo tercatat"

grep -q "kernel_entry_runtime = 0xffffffff8" "$NORM" || fail "kernel tidak berjalan di higher-half"
ok "kernel dieksekusi di higher-half"

grep -q "kernel_phys_base = 0x0000000000200000" "$NORM" || fail "kernel tidak dimuat di p_paddr"
ok "kernel dimuat di p_paddr (2 MiB)"

grep -q "src_desc_size = 48" "$NORM" || fail "DescriptorSize asli tidak dipertahankan"
ok "DescriptorSize asli dipertahankan"

grep -q "pixel_format = bgr-reserved-8bit" "$NORM" || fail "format piksel GOP tidak terbaca"
ok "format piksel GOP terbaca"

l_valid=$(line_of "BootInfo tervalidasi" "$NORM")
l_hh=$(line_of "kernel_entry_runtime = 0xffffffff8" "$NORM")
l_map=$(line_of "usable_bytes" "$NORM")
l_ok=$(line_of '^BOOTOK$' "$NORM")

[ -n "$l_valid" ] && [ -n "$l_hh" ] && [ -n "$l_map" ] && [ -n "$l_ok" ] || fail "penanda tidak lengkap"
[ "$l_valid" -lt "$l_ok" ] || fail "BOOTOK dicetak sebelum validasi BootInfo (baris $l_valid vs $l_ok)"
[ "$l_hh" -lt "$l_ok" ]    || fail "BOOTOK dicetak sebelum bukti higher-half (baris $l_hh vs $l_ok)"
[ "$l_map" -lt "$l_ok" ]   || fail "BOOTOK dicetak sebelum memory map dikonsumsi (baris $l_map vs $l_ok)"
ok "urutan: validasi($l_valid) < higher-half($l_hh) < memmap($l_map) < BOOTOK($l_ok)"

# ---------------------------------------------------------------- #
step "boot headless (tanpa GOP)"
HLOG="$CI/serial-headless.log"
HNORM="$CI/serial-headless.norm"
boot "$HLOG" -vga none
hrc=$?
sed 's/\r$//' "$HLOG" > "$HNORM"
[ "$hrc" -eq 33 ] || fail "headless: exit code $hrc, bukan 33"
ok "headless: qemu exit code 33"
grep -q '^BOOTOK$' "$HNORM" || fail "headless: BOOTOK tidak muncul"
ok "headless: BOOTOK tercetak"
grep -q "tanpa framebuffer linear" "$HNORM" || fail "headless: loader tidak melaporkan GOP absen"
grep -q "tidak tersedia (headless)" "$HNORM" || fail "headless: kernel tidak melaporkan mode headless"
grep -q "framebuffer = tidak tersedia" "$HNORM" || fail "headless: terminal tetap aktif padahal tanpa GOP"
grep -q "serial = aktif" "$HNORM" || fail "headless: serial ikut mati"
ok "headless: serial tetap jalan, framebuffer dilewati"

# ---------------------------------------------------------------- #
step "boot negatif (BootInfo rusak)"
WOS_EXTRA_LOADER_CFLAGS="-DWOS_FAULT_BOOTINFO" bash "$ROOT/build.sh" > "$CI/build-neg.log" 2>&1 \
    || { tail -20 "$CI/build-neg.log"; fail "build negatif gagal"; }
NLOG="$CI/serial-neg.log"
NNORM="$CI/serial-neg.norm"
boot "$NLOG"
nrc=$?
sed 's/\r$//' "$NLOG" > "$NNORM"
[ "$nrc" -eq 65 ] || fail "panic seharusnya keluar dengan 65, dapat $nrc"
ok "panic exit code 65"
grep -q "\[PANIC\] magic BootInfo tidak cocok" "$NNORM" || fail "panic yang diharapkan tidak muncul"
ok "panic tepat pada pelanggaran magic"
if grep -q '^BOOTOK$' "$NNORM"; then fail "BOOTOK tetap tercetak walau BootInfo rusak"; fi
ok "BOOTOK tidak tercetak saat BootInfo rusak"

# ---------------------------------------------------------------- #
step "pulihkan build normal"
bash "$ROOT/build.sh" > "$CI/build-final.log" 2>&1 || fail "rebuild normal gagal"
ok "artefak kembali normal"

printf '\n\033[32msemua assert lulus\033[0m\n'
printf 'artefak: %s\n' "$LOG"
