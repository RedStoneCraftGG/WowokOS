#!/usr/bin/env bash
# WowokOS Next - uji input keyboard di QEMU (N6-B)
#
# Membangun kernel tanpa hook isa-debug-exit (agar shell sempat berjalan),
# menjalankan sesi keyboard lewat QMP send-key, lalu memeriksa log serial.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TC="${WOS_TC:-$ROOT/../.toolchain}"
QEMU="${WOS_QEMU:-$TC/qemu/qemu-system-x86_64.exe}"
CODE="${WOS_OVMF_CODE:-$TC/fw/OVMF_CODE.fd}"
VARS_SRC="${WOS_OVMF_VARS:-$TC/fw/OVMF_VARS.fd}"

RUN="$ROOT/build/input"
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
# WOS_INPUT_FAULT_CONFLICT=1: build dengan injeksi konflik registry, untuk
# membuktikan keyboard tetap melayani IRQ SETELAH penolakan klaim.
CONFLICT_CFLAGS=""
if [ "${WOS_INPUT_FAULT_CONFLICT:-0}" = "1" ]; then
    CONFLICT_CFLAGS="-DWOS_FAULT_IRQ_CONFLICT"
fi
# N7.6a: sesi dengan timer gagal (IF=0) untuk membuktikan tidak ada HLT.
if [ "${WOS_INPUT_FAULT_TCAL:-0}" = "1" ]; then
    CONFLICT_CFLAGS="$CONFLICT_CFLAGS -DWOS_FAULT_TIMER_CALIB"
fi
WOS_NO_TEST_EXIT=1 WOS_SKIP_TESTS=1 \
    WOS_EXTRA_KERNEL_CFLAGS="${WOS_EXTRA_KERNEL_CFLAGS:-} $CONFLICT_CFLAGS" \
    bash "$ROOT/build.sh" > "$RUN/build.log" 2>&1 \
    || { tail -20 "$RUN/build.log"; fail "build gagal"; }

echo "== sesi keyboard =="
python "$ROOT/tools/keytest.py" \
    --qemu "$(w "$QEMU")" \
    --code "$(w "$CODE")" \
    --vars "$(w "$RUN/vars.fd")" \
    --esp "$(w "$ROOT/build/esp")" \
    --serial "$(w "$LOG")" \
    > "$RUN/session.out" 2>&1 \
    || { tail -20 "$RUN/session.out"; fail "sesi keyboard tidak selesai"; }

sed 's/\r$//' "$LOG" > "$RUN/serial.norm"
NORM="$RUN/serial.norm"

echo "== assert =="
grep -q "keyboard = siap" "$NORM" || fail "keyboard tidak terdeteksi"
grep -q "scancode_set = 1" "$NORM" || fail "scancode set bukan 1"
ok "i8042 terdeteksi, scancode set 1"

grep -q "^halo dunia$" "$NORM" || fail "karakter dasar tidak sampai"
ok "karakter dasar (echo halo dunia)"

grep -q "^AbC$" "$NORM" || fail "shift tidak menghasilkan huruf besar"
ok "shift menghasilkan AbC"

grep -q "^CAPS$" "$NORM" || fail "caps lock tidak bekerja"
ok "caps lock menghasilkan CAPS"

grep -q "^abcyz$" "$NORM" || fail "backspace tidak bekerja"
ok "backspace (abcX -> abcyz)"

grep -q "perintah: help echo clear cpu mem hist irq work idle inputtask ipckbd version" "$NORM" \
    || fail "tab completion tidak menghasilkan help"
ok "tab completion (he + Tab -> help)"

n_satu=$(grep -c "^satu$" "$NORM")
[ "$n_satu" -eq 2 ] || fail "riwayat tidak mengulang perintah (satu muncul $n_satu kali)"
ok "riwayat: Up Up mengulang perintah pertama"

grep -q "buffer penuh" "$NORM" || fail "peringatan buffer penuh tidak muncul"
ok "buffer penuh dilaporkan"

grep -q "echo dua" "$NORM" || fail "hist tidak memuat riwayat"
grep -q "8  hist" "$NORM" || fail "hist tidak menampilkan entri terakhir"
ok "perintah hist menampilkan riwayat"

EXPECT="${WOS_INPUT_EXPECT:-irq}"
if [ "$EXPECT" = "irq" ]; then    grep -q "input_mode = interrupt" "$NORM" || fail "input bukan mode interrupt"
    n_irq=$(sed -n 's/^  input_irq_count = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
    n_eoi=$(sed -n 's/^  input_irq_eoi = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
    [ -n "$n_irq" ] && [ "$n_irq" -gt 0 ] || fail "tidak ada interrupt keyboard"
    [ "$n_irq" = "$n_eoi" ] || fail "IRQ=$n_irq tetapi EOI=$n_eoi"
    grep -q "input_irq_matches = 1" "$NORM" || fail "jumlah EOI tidak cocok"
    grep -q "i8042_irq12 = 0" "$NORM" || fail "IRQ12 aktif"
    grep -q "input_overrun = 0" "$NORM" || fail "budget ISR habis"
    grep -q "irq_unhandled = 0" "$NORM" || fail "ada interrupt tanpa handler"
    grep -q "irq_spurious = 0" "$NORM" || fail "ada spurious interrupt"
    grep -q "irq_route_failures = 0" "$NORM" || fail "ada kegagalan routing"
    grep -q "irqres\[0\] owner=lapic-timer" "$NORM" || fail "timer tidak terdaftar"
    grep -q "irqres\[1\] owner=i8042-kbd gsi=1 vector=0x0000000000000031" "$NORM" \
        || fail "keyboard tidak terdaftar pada GSI/vector yang benar"
    grep -q "owner=i8042-kbd .* routed=1" "$NORM" || fail "resource keyboard belum routed"
    grep -q "owner=lapic-timer .* storm=0" "$NORM" || fail "timer ditandai storm"

    # Bandingkan jumlah tombol yang dikirim dengan interrupt yang diterima:
    # satu tombol = make + break = 2 byte, tombol E0 (panah) = 4 byte.
    keys=$(sed -n 's/^keys_sent = \([0-9]*\)$/\1/p' "$RUN/session.out" | tail -1)
    [ -n "$keys" ] || fail "jumlah tombol terkirim tidak terbaca"
    [ "$n_irq" -ge $((keys * 2)) ] || fail "interrupt ($n_irq) < 2x tombol ($keys)"
    [ "$n_irq" -le $((keys * 4)) ] || fail "interrupt ($n_irq) > 4x tombol ($keys)"
    n_pushed=$(sed -n 's/^  input_queue_pushed = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
    n_qdrop=$(sed -n 's/^  input_queue_dropped = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
    [ -n "$n_pushed" ] && [ "$n_pushed" -gt 0 ] || fail "tidak ada event masuk queue"
    [ "$n_qdrop" = "0" ] || fail "queue membuang $n_qdrop event"
    ok "IRQ1: $n_irq interrupt, $n_eoi EOI untuk $keys tombol; queue $n_pushed, dibuang $n_qdrop"

    # --- N7.5f: bukti handoff ISR timer -> worker ---------------------------
    grep -q "kwork_capacity = 64" "$NORM" || fail "kapasitas queue bukan 64"
    grep -q "kwork_budget = 8" "$NORM" || fail "budget worker bukan 8"
    grep -q "kwork_demo_scheduled = 1" "$NORM" || fail "ISR tidak menjadwalkan pekerjaan demo"
    grep -q "kwork_demo_runs = 1" "$NORM" || fail "callback demo tidak berjalan tepat sekali"
    grep -q "kwork_demo_in_interrupt = 0" "$NORM" || fail "callback berjalan di konteks interrupt"
    grep -q "kwork_demo_if = 1" "$NORM" || fail "callback berjalan dengan IF=0"
    grep -q "kwork_in_interrupt = 0" "$NORM" || fail "worker melihat konteks interrupt"
    grep -q "kwork_pending = 0" "$NORM" || fail "pekerjaan masih tertunda setelah sesi"
    grep -q "kwork_rejected_full = 0" "$NORM" || fail "ada pekerjaan ditolak karena penuh"

    sched_tick=$(sed -n 's/^  kwork_demo_sched_tick = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
    run_tick=$(sed -n 's/^  kwork_demo_run_tick = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
    [ -n "$sched_tick" ] && [ -n "$run_tick" ] || fail "tick handoff tidak terbaca"
    [ "$run_tick" -ge "$sched_tick" ] || fail "callback berjalan sebelum dijadwalkan"
    ok "kwork: ISR menjadwalkan pada tick $sched_tick, callback berjalan pada tick $run_tick (IF=1, bukan ISR)"

    # --- N7.6a: idle loop benar-benar menidurkan CPU -----------------------
    grep -q "idle_timer_running = 1" "$NORM" || fail "timer tidak berjalan saat idle"
    grep -q "idle_if_enabled = 1" "$NORM" || fail "IF tidak aktif saat idle"
    grep -q "idle_in_interrupt = 0" "$NORM" || fail "perintah idle berjalan di konteks interrupt"
    grep -q "idle_can_hlt = 1" "$NORM" || fail "idle menyatakan tidak boleh HLT"
    grep -q "idle_if_invalid_count = 0" "$NORM" || fail "ada permintaan tidur dengan IF=0"

    n_hlt=$(sed -n 's/^  idle_hlt_count = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
    n_wake=$(sed -n 's/^  idle_wakeup_count = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
    n_tick=$(sed -n 's/^  idle_tick = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
    [ -n "$n_hlt" ] && [ -n "$n_wake" ] && [ -n "$n_tick" ] || fail "penghitung idle tidak terbaca"
    [ "$n_hlt" -gt 0 ] || fail "CPU tidak pernah HLT (busy-wait)"
    [ "$n_wake" = "$n_hlt" ] || fail "HLT=$n_hlt tetapi wakeup=$n_wake"
    [ "$n_hlt" -ge $((n_tick / 4)) ] || fail "HLT terlalu jarang: $n_hlt untuk $n_tick tick"
    ok "idle: $n_hlt HLT / $n_wake wakeup untuk $n_tick tick (tidak busy-wait)"

    # --- N7.6c.4: task menerima salinan event tanpa mencuri dari shell ------
    grep -q "\[input-task\] dibuat" "$NORM" || fail "task input tidak dibuat"
    grep -q "\[input-task\] jalan" "$NORM" || fail "task input tidak berjalan"
    grep -q "\[input-task\] #1 key=28 ch=i mods=0 down=1" "$NORM" \
        || fail "event pertama task bukan 'i' (make)"
    grep -q "\[input-task\] #2 key=28 ch=\. mods=0 down=0" "$NORM" \
        || fail "event kedua task bukan 'i' (break)"
    grep -q "\[input-task\] #7 key=40 ch=u mods=0 down=1" "$NORM" \
        || fail "event ketujuh task bukan 'u' (make)"

    n_ev=$(sed -n 's/^\[input-task\] selesai: \([0-9]*\) event$/\1/p' "$NORM" | head -1)
    [ -n "$n_ev" ] || fail "ringkasan task input tidak terbaca"
    { [ "$n_ev" -ge 19 ] && [ "$n_ev" -le 21 ]; } \
        || fail "jumlah event task input di luar rentang 19..21 ($n_ev)"
    ok "input-task: $n_ev event diterima task ('inputtask' + Enter, make+break)"

    # Reclamation: pemanggilan kedua melihat used=0, stack 0, reaped bertambah.
    n_stat=$(grep -c "^\[input-task\] stat " "$NORM")
    [ "$n_stat" -eq 2 ] || fail "stat task input muncul $n_stat kali, bukan 2"
    u2=$(sed -n 's/^\[input-task\] stat used=\([0-9]*\) stack_bytes=.*/\1/p' "$NORM" | tail -1)
    s2=$(sed -n 's/^\[input-task\] stat used=[0-9]* stack_bytes=\([0-9]*\) .*/\1/p' "$NORM" | tail -1)
    r1=$(sed -n 's/^\[input-task\] stat .* reaped=\([0-9]*\) .*/\1/p' "$NORM" | head -1)
    r2=$(sed -n 's/^\[input-task\] stat .* reaped=\([0-9]*\) .*/\1/p' "$NORM" | tail -1)
    [ "$u2" = "0" ] || fail "slot task masih terpakai setelah reap ($u2)"
    [ "$s2" = "0" ] || fail "stack task masih teralokasi setelah reap ($s2)"
    [ -n "$r1" ] && [ -n "$r2" ] && [ "$r2" -gt "$r1" ] \
        || fail "reaped tidak bertambah ($r1 -> $r2)"
    ok "input-task: setelah task keluar, used=0 stack=0 reaped $r1 -> $r2"

    # --- N7.5e.1: skenario injeksi konflik registry -----------------------
    # Yang dibuktikan di sini: penolakan terjadi saat boot, lalu SETELAH itu
    # keyboard masih menghasilkan interrupt nyata (dump `irq` di akhir sesi).
    if [ "${WOS_INPUT_FAULT_CONFLICT:-0}" = "1" ]; then
        grep -q "irq_conflict_gsi_rejected = 1" "$NORM" || fail "konflik GSI tidak ditolak"
        grep -q "irq_conflict_vector_rejected = 1" "$NORM" || fail "konflik vector tidak ditolak"
        grep -q "irq_reserved_rejected = 1" "$NORM" || fail "vector reserved tidak ditolak"
        grep -q "irq_conflict_out_null = 1" "$NORM" || fail "out-pointer ditulis saat penolakan"
        grep -q "irq_conflict_done = 1" "$NORM" || fail "penanda selesai injeksi tidak ada"
        grep -q "irqres_post\[1\] owner=i8042-kbd gsi=1 vector=0x0000000000000031 handler=1 routed=1" "$NORM" \
            || fail "resource keyboard berubah setelah penolakan"

        l_done=$(grep -n -m1 "irq_conflict_done = 1" "$NORM" | cut -d: -f1)
        l_run=$(grep -n "irqres\[1\] owner=i8042-kbd .* irq=" "$NORM" | tail -1 | cut -d: -f1)
        [ -n "$l_done" ] && [ -n "$l_run" ] || fail "dump runtime tidak ditemukan"
        [ "$l_run" -gt "$l_done" ] || fail "dump runtime bukan dari setelah injeksi"

        kb_irq=$(sed -n 's/.*irqres\[1\] owner=i8042-kbd .* irq=\([0-9][0-9]*\) eoi=\([0-9][0-9]*\).*/\1/p' \
                 "$NORM" | tail -1)
        kb_eoi=$(sed -n 's/.*irqres\[1\] owner=i8042-kbd .* irq=\([0-9][0-9]*\) eoi=\([0-9][0-9]*\).*/\2/p' \
                 "$NORM" | tail -1)
        [ -n "$kb_irq" ] && [ "$kb_irq" -gt 0 ] || fail "keyboard tidak menghasilkan IRQ setelah penolakan"
        [ "$kb_irq" = "$kb_eoi" ] || fail "IRQ=$kb_irq tetapi EOI=$kb_eoi setelah penolakan"
        ok "konflik: keyboard tetap melayani $kb_irq IRQ / $kb_eoi EOI setelah penolakan"
    fi
else
    # Fallback: IRQ1 gagal, input tetap polling dan tetap berfungsi.
    grep -q "mode = polling (IRQ1 nonaktif" "$NORM" || fail "fallback bukan polling"
    grep -q "input_mode = polling" "$NORM" || fail "mode runtime bukan polling"

    ok "fallback: mode polling, keyboard tetap berfungsi"

    if [ "${WOS_INPUT_FAULT_TCAL:-0}" = "1" ]; then
        # Timer gagal: IF=0, jadi HLT dilarang dan loop memakai fallback.
        grep -q "idle_timer_running = 0" "$NORM" || fail "timer dilaporkan berjalan"
        grep -q "idle_if_enabled = 0" "$NORM" || fail "IF dilaporkan aktif"
        grep -q "idle_can_hlt = 0" "$NORM" || fail "idle mengizinkan HLT tanpa wake-up"
        grep -q "idle_hlt_count = 0" "$NORM" || fail "HLT dieksekusi meski IF=0"
        grep -q "idle_if_invalid_count = 0" "$NORM" || fail "penolakan IF tercatat sebagai anomali"
        n_fb=$(sed -n 's/^  idle_poll_fallback_count = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
        [ -n "$n_fb" ] && [ "$n_fb" -gt 0 ] || fail "loop tidak mencatat fallback polling"
        ok "fallback tcal: tanpa HLT, $n_fb iterasi fallback, keyboard tetap berfungsi"

        # N7.6c.4: tanpa IF=1 tidak ada context switch, jadi task input ditolak.
        grep -q "input-task butuh IF=1" "$NORM" \
            || fail "input-task tidak menolak saat IF=0"
    fi
fi

echo
printf '\033[32msemua assert input lulus\033[0m\n'
echo "artefak: $LOG"
