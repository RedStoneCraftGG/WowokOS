#!/usr/bin/env bash
# WowokOS Next - uji keyboard -> IPC di QEMU (N7.7.5.4)
#
# Membangun kernel tanpa hook isa-debug-exit (agar shell sempat berjalan),
# menjalankan sesi keyboard lewat QMP send-key dengan skenario "ipc-kbd", lalu
# memeriksa log serial: attach, drop saat queue penuh, receiver yang benar-benar
# BLOCKED lalu dibangunkan IRQ1, FIFO, dan akuntansi IRQ1/EOI.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="${WOS_TC:-$ROOT/../.toolchain}"
QEMU="${WOS_QEMU:-$TC/qemu/qemu-system-x86_64.exe}"
CODE="${WOS_OVMF_CODE:-$TC/fw/OVMF_CODE.fd}"
VARS_SRC="${WOS_OVMF_VARS:-$TC/fw/OVMF_VARS.fd}"

RUN="$ROOT/build/ipc-kbd"
LOG="$RUN/serial.log"

w() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"; else printf '%s' "$1"; fi
}

fail() { printf '\033[31mFAIL: %s\033[0m\n' "$1"; exit 1; }
ok()   { printf '  ok  %s\n' "$1"; }

rm -rf "$RUN"
mkdir -p "$RUN"
cp "$VARS_SRC" "$RUN/vars.fd"

echo "== build (tanpa hook exit) =="
WOS_NO_TEST_EXIT=1 WOS_SKIP_TESTS=1 \
    WOS_EXTRA_KERNEL_CFLAGS="${WOS_EXTRA_KERNEL_CFLAGS:-}" \
    bash "$ROOT/build.sh" > "$RUN/build.log" 2>&1 \
    || { tail -20 "$RUN/build.log"; fail "build gagal"; }

echo "== sesi keyboard -> ipc =="
python "$ROOT/tools/keytest.py" \
    --qemu "$(w "$QEMU")" \
    --code "$(w "$CODE")" \
    --vars "$(w "$RUN/vars.fd")" \
    --esp "$(w "$ROOT/build/esp")" \
    --serial "$(w "$LOG")" \
    --scenario ipc-kbd \
    > "$RUN/session.out" 2>&1 \
    || { tail -20 "$RUN/session.out"; fail "sesi keyboard tidak selesai"; }

sed 's/\r$//' "$LOG" > "$RUN/serial.norm"
NORM="$RUN/serial.norm"

echo "== assert =="
grep -q "keyboard = siap" "$NORM" || fail "keyboard tidak terdeteksi"
ok "keyboard terdeteksi"

# --- attach + duplikat ---
grep -q "\[ipckbd\] attached cap=1" "$NORM" || fail "queue IPC tidak ter-attach"
n_att=$(grep -c "\[ipckbd\] attached cap=1" "$NORM")
[ "$n_att" -eq 1 ] || fail "attach terjadi $n_att kali (harus tepat 1)"
grep -q "\[ipckbd\] sudah terpasang" "$NORM" || fail "attach kedua tidak ditolak"
ok "queue IPC ter-attach sekali; percobaan kedua ditolak (attachment utuh)"

# --- drop saat queue penuh, tanpa konsumen ---
stat1=$(grep -m1 "\[ipckbd\] stat " "$NORM" || true)
[ -n "$stat1" ] || fail "baris stat pertama tidak ada"
echo "$stat1" | grep -q "q=1" || fail "queue tidak berisi tepat satu pesan: $stat1"
n_drop=$(echo "$stat1" | sed -n 's/.*drop=\([0-9]*\).*/\1/p')
[ -n "$n_drop" ] || fail "field drop tidak terbaca: $stat1"
[ "$n_drop" -ge 4 ] || fail "drop saat penuh tidak tercatat (drop=$n_drop): $stat1"
ok "queue penuh: $n_drop event dibuang, 1 tersimpan (tanpa mengganggu input)"

# --- konsumen benar-benar BLOCKED sebelum IRQ berikutnya ---
grep -q "\[ipckbd\] ready blocked=1" "$NORM" || fail "konsumen pertama tidak BLOCKED"
grep -q "\[ipckbd\] ready blocked=2" "$NORM" || fail "kedua konsumen tidak BLOCKED bersama"
ok "dua konsumen BLOCKED pada queue kosong sebelum IRQ berikutnya"

# --- IRQ1 membangunkan receiver dan payload benar ---
for want in "ch=a mods=0 down=1" "key=20 ch=. mods=0 down=0" "ch=b mods=0 down=1" "key=21 ch=. mods=0 down=0"; do
    grep -q "\[ipckbd#[0-9]\] ev .*$want" "$NORM" || fail "event '$want' tidak diterima konsumen"
done
ok "IRQ1 menerbitkan event dan membangunkan receiver (a/b, make+break)"

# --- kapasitas konsumen memakai task hidup ---
grep -q "\[ipckbd\] consumer sudah maksimum" "$NORM" \
    || fail "percobaan konsumen ketiga tidak ditolak"
ok "konsumen ketiga ditolak: kapasitas dihitung dari task hidup"

# --- dua receiver: keduanya menerima event SETELAH benar-benar BLOCKED ---
# Penting: konsumen sudah mencetak event selama fase drain SEBELUM mereka
# BLOCKED, jadi grep tanpa jangkar posisi akan lolos secara palsu.
l_blocked2=$(grep -n "\[ipckbd\] ready blocked=2" "$NORM" | head -1 | cut -d: -f1)
[ -n "$l_blocked2" ] || fail "penanda 'ready blocked=2' tidak ditemukan"
n_pre=$(awk -v s="$l_blocked2" 'NR<s && /\[ipckbd#[0-9]\] ev /' "$NORM" | wc -l)
l_c1=$(awk -v s="$l_blocked2" 'NR>s && /\[ipckbd#1\] ev /{print NR; exit}' "$NORM")
l_c2=$(awk -v s="$l_blocked2" 'NR>s && /\[ipckbd#2\] ev /{print NR; exit}' "$NORM")
[ -n "$l_c1" ] || fail "konsumen #1 tidak menerima event SETELAH blocked=2"
[ -n "$l_c2" ] || fail "konsumen #2 tidak menerima event SETELAH blocked=2"
ok "dua receiver menerima event setelah BLOCKED (penanda baris $l_blocked2; $n_pre event pra-penanda tidak dihitung)"

# --- urutan: BLOCKED dulu, baru event ---
l_ready=$(grep -n "\[ipckbd\] ready blocked=2" "$NORM" | head -1 | cut -d: -f1)
l_ev=$(grep -n "\[ipckbd#[0-9]\] ev .*ch=a mods=0 down=1" "$NORM" | head -1 | cut -d: -f1)
[ -n "$l_ready" ] && [ -n "$l_ev" ] || fail "penanda ready/event tidak ditemukan"
[ "$l_ready" -lt "$l_ev" ] || fail "event diterima sebelum konsumen BLOCKED"
ok "urutan terbukti: ready (BLOCKED) baris $l_ready < event pertama baris $l_ev"

# --- queue terkuras setelah konsumen berjalan ---
stat2=$(grep "\[ipckbd\] stat " "$NORM" | tail -1)
# Sisa isi queue paling banyak satu: event Enter dari perintah "stat" ini
# sendiri, yang diterbitkan tepat sebelum perintah dijalankan.
q2=$(echo "$stat2" | sed -n 's/.*q=\([0-9]*\).*/\1/p')
[ -n "$q2" ] || fail "field q tidak terbaca: $stat2"
[ "$q2" -le 1 ] || fail "konsumen tidak menguras queue: $stat2"
pub2=$(echo "$stat2" | sed -n 's/.*pub=\([0-9]*\).*/\1/p')
pub1=$(echo "$stat1" | sed -n 's/.*pub=\([0-9]*\).*/\1/p')
[ -n "$pub2" ] && [ -n "$pub1" ] || fail "field pub tidak terbaca"
[ "$pub2" -gt "$pub1" ] || fail "tidak ada publikasi lanjutan ($pub1 -> $pub2)"
ok "konsumen menguras queue; sisa q=$q2 hanya event Enter perintah ini ($stat2)"

# --- akuntansi IRQ1/EOI tetap seimbang setelah publikasi ---
grep -q "input_irq_matches = 1" "$NORM" || fail "IRQ1 count dan EOI tidak seimbang"
grep -q "input_overrun = 0" "$NORM" || fail "ada overrun i8042"
n_irq=$(sed -n 's/^  input_irq_count = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
n_eoi=$(sed -n 's/^  input_irq_eoi = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
ok "IRQ1: $n_irq interrupt / $n_eoi EOI, tanpa overrun"

# --- tidak ada korupsi / invariant rusak ---
grep -qi "panic\|invariant.*dilanggar" "$NORM" && fail "kernel panic selama sesi"
ok "tanpa panic"

echo
echo "ipc-kbd: semua assert lulus"
