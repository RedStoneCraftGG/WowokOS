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

# CI menjalankan banyak build berturut-turut. Bila lingkungan memblokir
# penghapusan massal berulang (guard sandbox), WOS_CI_REUSE=1 membuat build
# memakai direktori yang ada: semua sumber tetap dikompilasi dan ditautkan
# ulang, hanya `rm -rf` yang dilewati. Default tetap build bersih.
if [ "${WOS_CI_REUSE:-0}" = "1" ]; then
    export WOS_KEEP_BUILD=1
fi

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

"$ROOT/build/test_exception.exe" > "$CI/test-exception.log" 2>&1 \
    || { cat "$CI/test-exception.log"; fail "unit test dump exception gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-exception.log") (dump exception)"

"$ROOT/build/test_scancode.exe" > "$CI/test-scancode.log" 2>&1 \
    || { cat "$CI/test-scancode.log"; fail "unit test decoder scancode gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-scancode.log") (decoder scancode)"

"$ROOT/build/test_kbqueue.exe" > "$CI/test-kbqueue.log" 2>&1 \
    || { cat "$CI/test-kbqueue.log"; fail "unit test queue keyboard gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-kbqueue.log") (queue keyboard)"

"$ROOT/build/test_pmm.exe" > "$CI/test-pmm.log" 2>&1 \
    || { cat "$CI/test-pmm.log"; fail "unit test PMM gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-pmm.log") (PMM)"

"$ROOT/build/test_paging.exe" > "$CI/test-paging.log" 2>&1 \
    || { cat "$CI/test-paging.log"; fail "unit test page table gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-paging.log") (page table)"

"$ROOT/build/test_vmm_root.exe" > "$CI/test-vmm-root.log" 2>&1 \
    || { cat "$CI/test-vmm-root.log"; fail "unit test pemetaan berakar gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-vmm-root.log") (vmm root: isolasi, validasi, rollback, unmap)"

"$ROOT/build/test_mmio_plan.exe" > "$CI/test-mmio-plan.log" 2>&1 \
    || { cat "$CI/test-mmio-plan.log"; fail "unit test rencana MMIO gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-mmio-plan.log") (mmio plan: batas, dedupe, LAPIC/IOAPIC)"

"$ROOT/build/test_spcr.exe" > "$CI/test-spcr.log" 2>&1 \
    || { cat "$CI/test-spcr.log"; fail "unit test alur SPCR gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-spcr.log") (SPCR: interface/GAS, halaman, urutan UC)"

"$ROOT/build/test_vmm_guard.exe" > "$CI/test-vmm-guard.log" 2>&1 \
    || { cat "$CI/test-vmm-guard.log"; fail "unit test guard VMM gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-vmm-guard.log") (vmm guard: shared slot, range kanonik)"

"$ROOT/build/test_aspace.exe" > "$CI/test-aspace.log" 2>&1 \
    || { cat "$CI/test-aspace.log"; fail "unit test address space gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-aspace.log") (aspace: create, isolasi, destroy, rollback, stress)"

"$ROOT/build/test_heap.exe" > "$CI/test-heap.log" 2>&1 \
    || { cat "$CI/test-heap.log"; fail "unit test heap gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-heap.log") (heap)"

"$ROOT/build/test_apic.exe" > "$CI/test-apic.log" 2>&1 \
    || { cat "$CI/test-apic.log"; fail "unit test APIC gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-apic.log") (APIC/routing)"

"$ROOT/build/test_pat.exe" > "$CI/test-pat.log" 2>&1 \
    || { cat "$CI/test-pat.log"; fail "unit test PAT gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-pat.log") (PAT)"

"$ROOT/build/test_timer.exe" > "$CI/test-timer.log" 2>&1 \
    || { cat "$CI/test-timer.log"; fail "unit test timer gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-timer.log") (timer)"

"$ROOT/build/test_irq.exe" > "$CI/test-irq.log" 2>&1 \
    || { cat "$CI/test-irq.log"; fail "unit test dispatcher IRQ gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-irq.log") (dispatcher IRQ)"

"$ROOT/build/test_irqres.exe" > "$CI/test-irqres.log" 2>&1 \
    || { cat "$CI/test-irqres.log"; fail "unit test registry IRQ gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-irqres.log") (registry IRQ)"

"$ROOT/build/test_kwork.exe" > "$CI/test-kwork.log" 2>&1 \
    || { cat "$CI/test-kwork.log"; fail "unit test work queue gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-kwork.log") (work queue)"

"$ROOT/build/test_idle.exe" > "$CI/test-idle.log" 2>&1 \
    || { cat "$CI/test-idle.log"; fail "unit test idle gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-idle.log") (loop idle)"

"$ROOT/build/test_task.exe" > "$CI/test-task.log" 2>&1 \
    || { cat "$CI/test-task.log"; fail "unit test model task gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-task.log") (model task)"

"$ROOT/build/test_task_guard.exe" > "$CI/test-task-guard.log" 2>&1 \
    || { cat "$CI/test-task-guard.log"; fail "unit test guard callback gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-task-guard.log") (guard callback)"

"$ROOT/build/test_kwork_task.exe" > "$CI/test-kwork-task.log" 2>&1 \
    || { cat "$CI/test-kwork-task.log"; fail "unit test integrasi deferred work -> task gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-kwork-task.log") (deferred work -> task)"

"$ROOT/build/test_task_input.exe" > "$CI/test-task-input.log" 2>&1 \
    || { cat "$CI/test-task-input.log"; fail "unit test antrean input task gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-task-input.log") (antrean input task)"

"$ROOT/build/test_waitq.exe" > "$CI/test-waitq.log" 2>&1 \
    || { cat "$CI/test-waitq.log"; fail "unit test wait queue gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-waitq.log") (wait queue + blocking)"

"$ROOT/build/test_sync.exe" > "$CI/test-sync.log" 2>&1 \
    || { cat "$CI/test-sync.log"; fail "unit test mutex/semaphore gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-sync.log") (mutex + semaphore)"

"$ROOT/build/test_ipc.exe" > "$CI/test-ipc.log" 2>&1 \
    || { cat "$CI/test-ipc.log"; fail "unit test IPC gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-ipc.log") (IPC non-blocking + blocking)"

"$ROOT/build/test_integration.exe" > "$CI/test-integration.log" 2>&1 \
    || { cat "$CI/test-integration.log"; fail "unit test integrasi IPC + sinkronisasi gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-integration.log") (integrasi IPC + mutex/sem/event)"

"$ROOT/build/test_lifecycle.exe" > "$CI/test-lifecycle.log" 2>&1 \
    || { cat "$CI/test-lifecycle.log"; fail "unit test lifecycle task gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-lifecycle.log") (lifecycle task + stress slot)"

"$ROOT/build/test_preempt.exe" > "$CI/test-preempt.log" 2>&1 \
    || { cat "$CI/test-preempt.log"; fail "unit test scheduler preemptive gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-preempt.log") (scheduler preemptive: bookkeeping)"

"$ROOT/build/test_syscall.exe" > "$CI/test-syscall.log" 2>&1 \
    || { cat "$CI/test-syscall.log"; fail "unit test syscall gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-syscall.log") (syscall: layout, dispatch, counter, MSR)"

"$ROOT/build/test_process.exe" > "$CI/test-process.log" 2>&1 \
    || { cat "$CI/test-process.log"; fail "unit test process gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-process.log") (process: tabel, snapshot, exit, reklamasi)"

"$ROOT/build/test_input_ipc.exe" > "$CI/test-input-ipc.log" 2>&1 \
    || { cat "$CI/test-input-ipc.log"; fail "unit test input->ipc gagal"; }
ok "$(grep -o '[0-9]* lulus, 0 gagal' "$CI/test-input-ipc.log") (input -> ipc)"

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

grep -q "GDT 64-bit + TSS terpasang" "$NORM" || fail "GDT/TSS tidak terpasang"
grep -q "IDT 256 entri terpasang" "$NORM" || fail "IDT tidak terpasang"
grep -q "interrupt global tetap nonaktif" "$NORM" || fail "status interrupt tidak dilaporkan"
ok "GDT, TSS, dan IDT terpasang; IF tetap 0"

grep -q "vendor = " "$NORM" || fail "vendor CPU tidak terdeteksi"
grep -q "terdeteksi =" "$NORM" || fail "daftar fitur terdeteksi tidak dicetak"
grep -q "belum aktif =" "$NORM" || fail "daftar fitur belum aktif tidak dicetak"
ok "CPUID terdeteksi dan fitur dilaporkan"

if grep -q '^\[debug\]' "$NORM"; then fail "pesan DEBUG lolos pada level INFO"; fi
ok "filter level log bekerja (tidak ada DEBUG pada INFO)"

grep -qE "pmm_usable_pages = [1-9][0-9]*" "$NORM" || fail "PMM tidak melaporkan halaman usable"
grep -q "pmm_allocated_pages = 0" "$NORM" || fail "PMM menyisakan halaman teralokasi setelah self-test"
grep -q "self-test alokasi/free/double-free lulus" "$NORM" || fail "self-test PMM tidak lulus"
ok "PMM: statistik dilaporkan, allocated kembali 0 setelah self-test"

grep -q "vmm_switched = 1" "$NORM" || fail "CR3 tidak berpindah"
grep -q "vmm_identity_kept = 1" "$NORM" || fail "identity mapping tidak dipertahankan"
# 4 tabel level atas + 8 page directory identitas + PT kernel + PT alias identity
# + tabel physmap PML4[511] PDPT[0..7]: 1 PD (PDPT[0]) + PT head/tail 4 KiB.
grep -q "vmm_table_pages = 22" "$NORM" || fail "jumlah halaman page table tidak sesuai"
grep -q "vmm_loader_tables_freed = 0" "$NORM" || fail "page table loader dibebaskan terlalu awal"
grep -q "  spcr_present = 0" "$NORM" || fail "normal boot: SPCR tak terduga"
grep -q "  spcr_fallback_com1 = 1" "$NORM" || fail "normal boot: COM1 bukan fallback"
grep -q "  spcr_reserved_ok = 1" "$NORM" || fail "normal boot: reservasi SPCR gagal"
old_cr3=$(grep -o 'vmm_old_cr3 = 0x[0-9a-f]*' "$NORM" | awk '{print $3}')
new_cr3=$(grep -o 'vmm_new_cr3 = 0x[0-9a-f]*' "$NORM" | awk '{print $3}')
[ -n "$old_cr3" ] && [ -n "$new_cr3" ] || fail "CR3 tidak dilaporkan"
[ "$old_cr3" != "$new_cr3" ] || fail "CR3 tidak berubah setelah migrasi"
ok "CR3 berpindah dari loader ($old_cr3) ke kernel ($new_cr3)"

grep -q "CR3 berpindah; proteksi NX/WP aktif dan akses terverifikasi" "$NORM" \
    || fail "verifikasi pasca-migrasi tidak tercatat"
ok "akses kernel, BootInfo, memmap, framebuffer, serial terverifikasi setelah migrasi"

grep -q "prot_nx_supported = 1" "$NORM" || fail "NX tidak terdeteksi CPUID"
grep -q "prot_nx_active = 1" "$NORM" || fail "EFER.NXE tidak aktif"
grep -q "prot_cr0_wp = 1" "$NORM" || fail "CR0.WP tidak aktif"
grep -qE "prot_text_pages = [1-9]" "$NORM" || fail "tidak ada halaman .text terproteksi"
grep -qE "prot_rodata_pages = [1-9]" "$NORM" || fail "tidak ada halaman .rodata terproteksi"
grep -qE "prot_data_pages = [1-9]" "$NORM" || fail "tidak ada halaman .data terproteksi"
ok "NX aktif (EFER.NXE=1), CR0.WP=1, permission per region diterapkan"

grep -q "heap_size = 2097152" "$NORM" || fail "ukuran heap tidak sesuai"
grep -q "heap_pmm_pages = 512" "$NORM" || fail "halaman PMM heap tidak sesuai"
grep -q "heap_table_pages = 1" "$NORM" || fail "halaman page table heap tidak sesuai"
grep -q "heap_used_bytes = 0" "$NORM" || fail "heap menyisakan blok terpakai setelah self-test"
grep -q "heap_blocks = 1" "$NORM" || fail "heap tidak menyatu kembali setelah self-test"
grep -q "heap_healthy = 1" "$NORM" || fail "invarian heap tidak sehat"
grep -q "self-test alignment/split/coalesce/exhaustion lulus" "$NORM" \
    || fail "self-test heap tidak lulus"
ok "heap: 2 MiB di 0xffffffff88000000, 512 halaman PMM, kembali ke 1 blok kosong"

grep -q "MADT tervalidasi" "$NORM" || fail "MADT tidak tervalidasi"
grep -qE "madt_lapic_count = [1-9]" "$NORM" || fail "Local APIC tidak terdeteksi"
grep -qE "madt_ioapic_count = [1-9]" "$NORM" || fail "I/O APIC tidak terdeteksi"
grep -q "irq_pic_masked = 1" "$NORM" || fail "PIC tidak ter-mask setelah remap"
grep -q "irq_pic1_imr = 0x00000000000000ff" "$NORM" || fail "IMR PIC master bukan 0xff"
grep -q "irq_global_enabled = 0" "$NORM" || fail "interrupt global aktif padahal belum boleh"
grep -q "PIC di-remap ke 0x20; seluruh IRQ dimask; IF tetap 0" "$NORM" \
    || fail "status remap PIC tidak dilaporkan"
ok "MADT tervalidasi, PIC di-remap+dimask, RFLAGS.IF tetap 0"

grep -q "apic_status = ok" "$NORM" || fail "status APIC bukan ok"
grep -q "apic_ready = 1" "$NORM" || fail "APIC tidak siap"
grep -q "apic_fallback_pic = 0" "$NORM" || fail "fallback PIC aktif padahal APIC siap"
grep -q "apic_lapic_mmio_split = 1" "$NORM" || fail "halaman 2 MiB LAPIC tidak dipecah"
grep -q "apic_lapic_mmio_pages = 1" "$NORM" || fail "halaman MMIO LAPIC tidak dipetakan"
grep -q "apic_lapic_enabled = 0" "$NORM" || fail "Local APIC diaktifkan padahal belum boleh"
grep -q "apic_lapic_svr = 0x00000000000000ff" "$NORM" || fail "spurious vector bukan 0xFF"
grep -q "apic_lapic_tpr = 0x00000000000000ff" "$NORM" || fail "TPR bukan 0xFF"
grep -q "apic_lapic_lvt_masked = 6" "$NORM" || fail "LVT tidak seluruhnya dimask"
grep -q "apic_lapic_id_matches = 1" "$NORM" || fail "APIC ID MMIO tidak cocok dengan CPUID"
grep -q "apic_ioapic_count = 1" "$NORM" || fail "I/O APIC tidak terinisialisasi"
grep -q "redir=24 masked=24" "$NORM" || fail "redirection entry tidak seluruhnya dimask"
grep -q "irq_route_valid = 15" "$NORM" || fail "jumlah route valid tidak sesuai"
grep -q "irq_route_cascade = 1" "$NORM" || fail "IRQ2 kaskade tidak dilaporkan"
grep -q "irq_route_conflicts = 0" "$NORM" || fail "ada konflik routing"
grep -q "apic_irq_global_enabled = 0" "$NORM" || fail "IF aktif setelah inisialisasi APIC"
ok "APIC: LAPIC MMIO UC, 24 redirection entry dimask, 15 route, IF tetap 0"

grep -q "pat_msr = 0x0007040600070406" "$NORM" || fail "IA32_PAT tidak sesuai nilai reset"
grep -q "pat_default_value = 1" "$NORM" || fail "IA32_PAT bukan nilai default"
grep -q 'pat\[3\] = 0 UC' "$NORM" || fail "entri PAT indeks 3 bukan UC"
grep -q "pat_mmio_index = 3" "$NORM" || fail "indeks PAT MMIO bukan 3"
grep -q "pat_mmio_type = UC" "$NORM" || fail "tipe MMIO bukan UC"
grep -q "pat_mmio_uc = 1" "$NORM" || fail "MMIO tidak terverifikasi UC"
grep -q "cache_kernel_type = WB" "$NORM" || fail "kernel bukan WB"
grep -q "cache_heap_type = WB" "$NORM" || fail "heap bukan WB"
grep -q "cache_ram_type = WB" "$NORM" || fail "RAM identitas bukan WB"
grep -q "cache_fb_type = UC-" "$NORM" || fail "framebuffer bukan UC-"
grep -q "cache_audit_ok = 1" "$NORM" || fail "audit cache gagal"
grep -q "mtrr_audited = 0" "$NORM" || fail "klaim MTRR berubah tanpa audit"
ok "PAT: indeks 3 = UC, kernel/heap/RAM WB, framebuffer UC-, tidak ada yang berubah"

grep -q "timer_attempted = 1" "$NORM" || fail "timer tidak dicoba"
grep -q "timer_calibrated = 1" "$NORM" || fail "kalibrasi timer gagal"
grep -q "timer_ready = 1" "$NORM" || fail "timer tidak berjalan"
grep -q "timer_verified = 1" "$NORM" || fail "laju timer tidak terverifikasi"
grep -q "timer_failed = 0" "$NORM" || fail "timer melaporkan kegagalan"
grep -q "timer_target_hz = 100" "$NORM" || fail "frekuensi target tidak sesuai"
grep -q "timer_divide = 16" "$NORM" || fail "pembagi timer tidak sesuai"
grep -q "timer_vector = 0x0000000000000040" "$NORM" || fail "vektor timer bukan 0x40"
grep -q "timer_if = 1" "$NORM" || fail "interrupt global tidak aktif"
grep -q "timer_eoi_matches = 1" "$NORM" || fail "jumlah EOI tidak sama dengan interrupt"
grep -q "timer_spurious = 0" "$NORM" || fail "ada spurious interrupt"
grep -q "timer_stray = 0" "$NORM" || fail "ada interrupt tak dikenal"
grep -q "timer_bad_frames = 0" "$NORM" || fail "frame interrupt tidak wajar"
grep -q "timer_irq_ctx_seen = 1" "$NORM" || fail "depth dispatcher tidak terlihat di handler timer"
grep -q "timer_pic_masked = 1" "$NORM" || fail "PIC tidak lagi dimask"
grep -q "timer_ioapic_masked = 24" "$NORM" || fail "redirection entry tidak seluruhnya dimask"
grep -q "timer_ioapic_total = 24" "$NORM" || fail "jumlah redirection entry berubah"
grep -q "mode = interrupt (IRQ1 -> vektor 0x0000000000000031, GSI 1, redirection 1)" "$NORM" \
    || fail "IRQ1 tidak aktif pada boot normal"
grep -q "i8042_irq1 = 1" "$NORM" || fail "bit IRQ1 i8042 tidak aktif"
grep -q "i8042_irq12 = 0" "$NORM" || fail "bit IRQ12 i8042 aktif"
grep -q "input_irq_lock_ok = 1" "$NORM" || fail "critical section tidak memulihkan IF"

grep -q "irqres\[0\] owner=lapic-timer gsi=- vector=0x0000000000000040 handler=1 routed=0" "$NORM" \
    || fail "resource timer tidak terdaftar"
grep -q "irqres\[1\] owner=i8042-kbd gsi=1 vector=0x0000000000000031 handler=1 routed=1" "$NORM" \
    || fail "resource keyboard tidak terdaftar"
grep -q "irq_route_failures = 0" "$NORM" || fail "ada kegagalan routing"
ok "resource: timer 0x40 (lokal) + keyboard GSI 1 / vektor 0x31 routed"
ok "timer: IF=1, EOI per interrupt, tanpa stray/spurious, PIC dan I/O APIC tetap dimask"

# N7.5f: work queue siap sebelum produsen mana pun, dan kosong saat boot.
grep -q "kwork_capacity = 64" "$NORM" || fail "kapasitas work queue bukan 64"
grep -q "kwork_budget = 8" "$NORM" || fail "budget worker bukan 8"
grep -q "kwork_pending = 0" "$NORM" || fail "work queue tidak kosong saat boot"
grep -q "kwork_executed = 0" "$NORM" || fail "callback berjalan sebelum loop utama"
grep -q "kwork_in_interrupt = 0" "$NORM" || fail "worker berjalan di konteks interrupt"
ok "kwork: 64 entri, budget 8, kosong saat boot, tidak berjalan di konteks interrupt"

# N7.6a: syarat HLT dievaluasi saat boot; loop belum berjalan sehingga
# penghitung masih nol.
grep -q "idle_if_enabled = 1" "$NORM" || fail "IF tidak aktif saat boot"
grep -q "idle_timer_running = 1" "$NORM" || fail "timer tidak berjalan saat boot"
grep -q "idle_can_hlt = 1" "$NORM" || fail "idle menolak HLT padahal syarat terpenuhi"
grep -q "idle_hlt_count = 0" "$NORM" || fail "HLT terjadi sebelum loop utama"
grep -q "idle_if_invalid_count = 0" "$NORM" || fail "ada permintaan tidur dengan IF=0"
ok "idle: syarat HLT terpenuhi saat boot, belum ada HLT sebelum loop"

# N7.6b.1: model task siap, belum ada task yang dibuat atau dijalankan.
grep -q "task_capacity = 32" "$NORM" || fail "kapasitas task bukan 32"
grep -q "task_stack_default = 16384" "$NORM" || fail "default stack bukan 16 KiB"
grep -q "task_stack_min = 4096" "$NORM" || fail "minimum stack bukan 4 KiB"
grep -q "task_stack_max = 32768" "$NORM" || fail "maksimum stack bukan 32 KiB"
grep -q "task_used = 0" "$NORM" || fail "ada task pada boot"
grep -q "task_retired = 0" "$NORM" || fail "ada slot pensiun pada boot"
grep -q "task_running = 0" "$NORM" || fail "ada task RUNNING sebelum scheduler"
grep -q "task_stack_bytes = 0" "$NORM" || fail "stack task teralokasi pada boot"
grep -q "task_current_id = 0" "$NORM" || fail "bootstrap dilaporkan sebagai task"

# N7.6b.2: context switch nyata saat boot (dua task dijalankan lalu di-reap).
grep -q "task_created = 9" "$NORM" || fail "jumlah task dibuat bukan 9"
grep -q "task_exited = 7" "$NORM" || fail "task_exit tidak tercatat tujuh kali"
grep -q "task_reaped = 7" "$NORM" || fail "reclamation tidak berjalan tujuh kali"
grep -q "task_canary_failures = 0" "$NORM" || fail "ada canary rusak"
grep -q "task_selftest_ran = 1" "$NORM" || fail "uji runtime tidak berjalan"
grep -q "task_selftest_ok = 1" "$NORM" || fail "uji runtime gagal"
grep -q "task_selftest_runs = 2" "$NORM" || fail "task tidak berjalan dua kali"
grep -q "task_selftest_ctx_ok = 1" "$NORM" || fail "context pointer salah"
grep -q "task_selftest_in_task_stack = 1" "$NORM" || fail "task tidak memakai stack sendiri"
grep -q "task_selftest_boot_intact = 1" "$NORM" || fail "stack bootstrap rusak"
grep -q "task_selftest_canary_ok = 1" "$NORM" || fail "canary rusak sebelum reclamation"
grep -q "task_selftest_terminated = 1" "$NORM" || fail "task tidak TERMINATED"
grep -q "task_selftest_id_changed = 1" "$NORM" || fail "ID lama hidup kembali setelah reuse"
grep -q "task_selftest_reaped = 2" "$NORM" || fail "jumlah reclamation salah"
grep -q "task_selftest_callee_saved = 1" "$NORM" || fail "register callee-saved tidak selamat"
grep -q "task_selftest_yield_ok = 1" "$NORM" || fail "yield dari task yang dimulai run_once gagal"

# N7.6b.2.1: interrupt safety dan alignment runtime.
grep -q "task_selftest_task_if = 1" "$NORM" || fail "IF tidak aktif di dalam task"
grep -q "task_selftest_boot_if = 1" "$NORM" || fail "IF tidak pulih di bootstrap"
grep -q "task_switch_count = 34" "$NORM" || fail "jumlah context switch bukan 34"
grep -q "task_switch_violations = 0" "$NORM" || fail "interrupt masuk di tengah context switch"
# rsp di pintu masuk trampoline dan saat entry memanggil fungsi C harus %16==8.
grep -qE "task_switch_trampoline_rsp = 0x[0-9a-f]*8$" "$NORM" \
    || fail "alignment trampoline bukan 8 mod 16"
grep -qE "task_switch_entry_rsp = 0x[0-9a-f]*8$" "$NORM" \
    || fail "alignment panggilan entry bukan 8 mod 16"
ok "task: 2 task berjalan di stack sendiri, kembali ke bootstrap, stack di-reap"

# N7.6b.3: scheduler round-robin. Urutan eksekusi harus berasal dari task yang
# benar-benar berjalan, bukan dari log yang dicetak manual.
grep -q "task_queued = 0" "$NORM" || fail "ready queue tidak kosong setelah demo"
grep -q "task_input_capacity = 32" "$NORM" || fail "kapasitas antrean input task bukan 32"
grep -q "task_input_pending = 0" "$NORM" || fail "antrean input task tidak kosong saat boot"
grep -q "task_input_delivered = 0" "$NORM" || fail "event sudah dikonsumsi sebelum loop utama"
grep -q "task_input_dropped = 0" "$NORM" || fail "event dibuang saat boot"
grep -q "task_yields = 10" "$NORM" || fail "jumlah yield bukan 10 (9 demo + 1 self-test)"
grep -q "task_invariants = 0" "$NORM" || fail "invariant lifecycle/queue dilanggar"
grep -q "task_root_ok = 1" "$NORM" || fail "scheduler tidak memegang root address space yang sah"
grep -q "task_demo_ok = 1" "$NORM" || fail "demo scheduler gagal"
grep -q "task_demo_slices = 12" "$NORM" || fail "jumlah slice demo bukan 12"
grep -q "task_demo_ran_a = 3" "$NORM" || fail "task A tidak berjalan 3 iterasi"
grep -q "task_demo_ran_b = 3" "$NORM" || fail "task B tidak berjalan 3 iterasi"
grep -q "task_demo_ran_c = 3" "$NORM" || fail "task C tidak berjalan 3 iterasi"
grep -q "task_demo_callee_saved = 1" "$NORM" || fail "callee-saved rusak setelah banyak yield"

seq=$(grep -o '\[task\] [ABC][0-9]' "$NORM" | tr '\n' '|')
expected='[task] A1|[task] B1|[task] C1|[task] A2|[task] B2|[task] C2|[task] A3|[task] B3|[task] C3|'
[ "$seq" = "$expected" ] || fail "urutan round-robin salah: $seq"
ok "scheduler: 3 task bergantian A1 B1 C1 A2 B2 C2 A3 B3 C3, 9 yield, semua di-reap"

# N7.6c.3: deferred work -> task lewat jalur nyata (kwork_schedule -> callback
# -> task_create -> dispatch bootstrap -> yield/exit -> reap).
grep -q "def_ok = 1" "$NORM" || fail "integrasi deferred work -> task gagal"
grep -q "def_callback_ran = 1" "$NORM" || fail "callback deferred tidak dijalankan worker"
grep -q "def_callback_in_callback = 1" "$NORM" || fail "callback tidak melihat dirinya di worker"
grep -q "def_callback_after_in_callback = 0" "$NORM" || fail "konteks worker tidak dilepas setelah callback"
grep -q "def_callback_run_ret = 1" "$NORM" || fail "kwork_run tidak mengeksekusi tepat satu callback"
grep -q "def_callback_created = 1" "$NORM" || fail "task_create dari callback gagal"
grep -q "def_callback_ready_at_end = 2" "$NORM" || fail "task tidak READY saat callback selesai"
grep -q "def_callback_ran_at_end = 0" "$NORM" || fail "task dieksekusi di dalam callback"
grep -q "def_ran_before_callback_done = 0" "$NORM" || fail "dispatch berjalan sebelum callback selesai"
grep -q "def_task_ran_d = 2" "$NORM" || fail "task D tidak berjalan 2 iterasi"
grep -q "def_task_ran_e = 2" "$NORM" || fail "task E tidak berjalan 2 iterasi"
grep -q "def_task_ran_in_task_ctx = 1" "$NORM" || fail "task tidak berjalan di konteks task"
grep -q "def_slices = 6" "$NORM" || fail "jumlah slice deferred bukan 6"
grep -q "def_bootstrap_after_dispatch = 1" "$NORM" || fail "dispatch bersarang / tidak kembali ke bootstrap"
grep -q "def_reaped = 2" "$NORM" || fail "reclamation task deferred tidak berjalan dua kali"
grep -q "def_queued_after = 0" "$NORM" || fail "ready queue tidak kosong setelah task deferred"
grep -q "def_used_after = 0" "$NORM" || fail "slot task deferred tidak kembali UNUSED"
grep -q "def_stack_bytes_after = 0" "$NORM" || fail "stack task deferred tidak dibebaskan"
grep -q "def_invariants = 0" "$NORM" || fail "invariant dilanggar setelah task deferred"
grep -q "def_heap_same = 1" "$NORM" || fail "heap tidak kembali ke baseline (bocor)"
grep -q "def_heap_peak = 0x0000000000002020" "$NORM" || fail "puncak heap bukan 2 x 4112 byte"

# Urutan nyata: callback selesai dulu, baru task pertama berjalan.
l_defcb=$(line_of '\[kwork\] deferred: callback selesai' "$NORM")
l_deft=$(line_of '\[task\] D1' "$NORM")
[ -n "$l_defcb" ] && [ -n "$l_deft" ] || fail "penanda deferred tidak lengkap"
[ "$l_defcb" -lt "$l_deft" ] \
    || fail "task berjalan sebelum callback selesai (baris $l_defcb vs $l_deft)"

# N7.7.2: wait queue, BLOCKED, wake, dan HLT saat semua task tertidur.
grep -q "task_blocks = 0" "$NORM" || fail "ada blok sebelum loop utama"
grep -q "blk_waitq_init_ok = 1" "$NORM" || fail "wait queue gagal diinisialisasi"
grep -q "blk_simple_blocks = 1" "$NORM" || fail "task tidak masuk BLOCKED"
grep -q "blk_simple_wakes = 1" "$NORM" || fail "wake_all tidak membangunkan tepat satu"
grep -q "blk_simple_ran = 1" "$NORM" || fail "task tidak dilanjutkan setelah wake"
grep -q "blk_simple_if_before = 1" "$NORM" || fail "IF tidak aktif sebelum block"
grep -q "blk_simple_if_after = 1" "$NORM" || fail "IF tidak pulih setelah resume"
grep -q "blk_reblock_ran = 1" "$NORM" || fail "predikat false tidak memblokir ulang"
grep -q "blk_isr_blocks = 1" "$NORM" || fail "task ISR tidak masuk BLOCKED"
grep -q "blk_isr_wake_state = 1" "$NORM" || fail "wake dari ISR ditolak"
grep -q "blk_isr_ran = 1" "$NORM" || fail "task tidak bangun dari wake ISR"
grep -q "blk_isr_if_after = 1" "$NORM" || fail "IF tidak aktif setelah wake ISR"
grep -q "blk_blocks_total = 4" "$NORM" || fail "jumlah transisi BLOCKED bukan 4"
grep -q "blk_hlt_ok = 1" "$NORM" || fail "CPU tidak HLT saat semua task BLOCKED"
grep -q "blk_queued_after = 0" "$NORM" || fail "ready queue tidak kosong setelah block demo"
grep -q "blk_used_after = 0" "$NORM" || fail "slot task tidak kembali UNUSED"
grep -q "blk_stack_bytes_after = 0" "$NORM" || fail "stack task tidak dibebaskan"
grep -q "blk_invariants = 0" "$NORM" || fail "invariant task dilanggar setelah block demo"
grep -q "blk_wq_corruption = 0" "$NORM" || fail "wait queue melaporkan korupsi"
grep -q "blk_switch_contract_errors = 0" "$NORM" || fail "task_switch_blocked dipanggil dengan IF=1"
grep -q "blk_switch_violations = 0" "$NORM" || fail "interrupt masuk di tengah context switch"
grep -q "blk_ok = 1" "$NORM" || fail "demo block/wake gagal"
ok "block: 4 transisi BLOCKED, wake dari task dan ISR, HLT saat tertidur, invariant 0"

# N7.7.3.2: mutex dan counting semaphore.
grep -q "sync_init_ok = 1" "$NORM" || fail "mutex/semaphore gagal diinisialisasi"
grep -q "sync_mutex_total = 12" "$NORM" || fail "counter mutex tidak 12 (ada update hilang)"
grep -q "sync_mutex_locks = 12" "$NORM" || fail "jumlah lock bukan 12"
grep -q "sync_sem_consumed = 4" "$NORM" || fail "konsumen tidak mengambil 4 token"
grep -q "sync_sem_left = 0" "$NORM" || fail "token tersisa setelah konsumsi"
grep -q "sync_sem_posts = 4" "$NORM" || fail "jumlah post bukan 4"
grep -q "sync_sem_waits = 4" "$NORM" || fail "jumlah wait bukan 4"
grep -q "sync_sem_overflows = 0" "$NORM" || fail "ada overflow semaphore"
grep -q "sync_isr_post_state = 1" "$NORM" || fail "post dari ISR ditolak"
grep -q "sync_isr_ran = 1" "$NORM" || fail "waiter tidak bangun dari post ISR"
grep -q "sync_waiter_blocked = 1" "$NORM" || fail "waiter belum BLOCKED saat ISR di-arm"
grep -q "sync_hlt_ok = 1" "$NORM" || fail "CPU tidak HLT saat menunggu token"
grep -q "sync_mutex_audit = 0" "$NORM" || fail "audit mutex melaporkan temuan"
grep -q "sync_sem_audit = 0" "$NORM" || fail "audit semaphore melaporkan temuan"
grep -q "sync_invariants = 0" "$NORM" || fail "invariant dilanggar setelah demo sync"
grep -q "sync_skipped = 0" "$NORM" || fail "demo sync dilewati pada boot normal"
grep -q "sync_ok = 1" "$NORM" || fail "demo mutex/semaphore gagal"
ok "sync: 12 increment terlindungi, 4 token, post ISR, HLT, audit dan invariant 0"

# N7.7.4.2: manual-reset event.
grep -q "ev_init_ok = 1" "$NORM" || fail "event gagal diinisialisasi"
grep -q "ev_skipped = 0" "$NORM" || fail "demo event dilewati pada boot normal"
grep -q "ev_two_blocked = 1" "$NORM" || fail "dua waiter tidak masuk BLOCKED"
grep -q "ev_two_ready = 2" "$NORM" || fail "satu signal tidak membangunkan dua waiter"
grep -q "ev_two_ran = 2" "$NORM" || fail "waiter tidak dilanjutkan setelah signal"
grep -q "ev_waiter_blocked = 1" "$NORM" || fail "waiter belum BLOCKED saat ISR di-arm"
grep -q "ev_isr_signal_state = 1" "$NORM" || fail "signal dari ISR ditolak"
grep -q "ev_isr_ran = 1" "$NORM" || fail "waiter tidak bangun dari signal ISR"
grep -q "ev_reset_blocks = 2" "$NORM" || fail "reset sebelum resume tidak membuat re-block"
grep -q "ev_reset_ran = 1" "$NORM" || fail "signal ulang tidak membebaskan waiter"
grep -q "ev_hlt_ok = 1" "$NORM" || fail "CPU tidak HLT saat menunggu event"
grep -q "ev_two_signals = 1" "$NORM" || fail "jumlah signal event dua-waiter bukan 1"
grep -q "ev_two_wakes = 2" "$NORM" || fail "jumlah waiter yang dibangunkan bukan 2"
grep -q "ev_audit = 0" "$NORM" || fail "audit event melaporkan temuan"
grep -q "ev_invariants = 0" "$NORM" || fail "invariant dilanggar setelah demo event"
grep -q "ev_ok = 1" "$NORM" || fail "demo event gagal"
ok "event: 2 waiter dari satu signal, signal ISR, reset+signal ulang, HLT, invariant 0"

# N7.7.5.2: IPC non-blocking.
grep -q "ipc_init_ok = 1" "$NORM" || fail "queue IPC gagal diinisialisasi"
grep -q "ipc_skipped = 0" "$NORM" || fail "demo IPC dilewati pada boot normal"
grep -q "ipc_sent = 3" "$NORM" || fail "producer tidak mengirim 3 pesan"
grep -q "ipc_received = 3" "$NORM" || fail "consumer tidak menerima 3 pesan"
grep -q "ipc_order_ok = 3" "$NORM" || fail "urutan FIFO pesan salah"
grep -q "ipc_payload_ok = 3" "$NORM" || fail "payload pesan tidak utuh"
grep -q "ipc_count_left = 0" "$NORM" || fail "masih ada pesan tersisa di queue"
grep -q "ipc_queue_sent = 3" "$NORM" || fail "counter sent queue bukan 3"
grep -q "ipc_queue_received = 3" "$NORM" || fail "counter received queue bukan 3"
grep -q "ipc_audit = 0" "$NORM" || fail "audit IPC melaporkan temuan"
grep -q "ipc_invariants = 0" "$NORM" || fail "invariant dilanggar setelah demo IPC"
grep -q "ipc_ok = 1" "$NORM" || fail "demo IPC gagal"
ok "ipc: 3 pesan FIFO, payload utuh, counter konsisten, audit dan invariant 0"

# N7.7.5.3: IPC blocking + ISR refill race.
grep -q "ipc_blk_init_ok = 1" "$NORM" || fail "queue blocking IPC gagal diinisialisasi"
grep -q "ipc_blk_skipped = 0" "$NORM" || fail "demo IPC blocking dilewati pada boot normal"
grep -q "ipc_rcv_blocked = 1" "$NORM" || fail "receiver tidak masuk BLOCKED pada queue kosong"
grep -q "ipc_rcv_hlt = 1" "$NORM" || fail "CPU tidak HLT saat receiver menunggu"
grep -q "ipc_rcv_ran = 1" "$NORM" || fail "receiver tidak dilanjutkan setelah send"
grep -q "ipc_rcv_type_ok = 1" "$NORM" || fail "payload receiver salah"
grep -q "ipc_rcv_if_after = 1" "$NORM" || fail "IF tidak pulih setelah receiver bangun"
grep -q "ipc_snd_blocked = 1" "$NORM" || fail "sender tidak masuk BLOCKED pada queue penuh"
grep -q "ipc_isr_send_state = 1" "$NORM" || fail "ISR try_send tidak menulis ke slot"
grep -q "ipc_snd_reblocked = 1" "$NORM" || fail "sender tidak memeriksa ulang dan blokir lagi"
grep -q "ipc_snd_final = 1" "$NORM" || fail "sender tidak berhasil setelah slot bebas"
grep -q "ipc_snd_if_after = 1" "$NORM" || fail "IF tidak pulih setelah sender bangun"
grep -q "ipc_blk_fifo_ok = 1" "$NORM" || fail "urutan FIFO rusak pada skenario blocking"
grep -q "ipc_blk_invariants = 0" "$NORM" || fail "invariant dilanggar setelah demo blocking IPC"
grep -q "ipc_blk_audit = 0" "$NORM" || fail "audit IPC blocking melaporkan temuan"
grep -q "ipc_blk_ok = 1" "$NORM" || fail "demo IPC blocking gagal"
ok "ipc blocking: receiver blok+HLT, sender blok, ISR refill, re-block, FIFO, invariant 0"

# N7.7.5.6: stress 2 produsen / 2 konsumen, kapasitas 2.
grep -q "ipc_stress_init_ok = 1" "$NORM" || fail "queue stress IPC gagal diinisialisasi"
grep -q "ipc_stress_skipped = 0" "$NORM" || fail "demo stress IPC dilewati pada boot normal"
grep -q "ipc_stress_blocked = 1" "$NORM" || fail "kedua produsen tidak BLOCKED saat queue penuh"
grep -q "ipc_stress_full = 1" "$NORM" || fail "queue tidak penuh saat produsen memblokir"
grep -q "ipc_stress_sent = 8" "$NORM" || fail "jumlah pesan terkirim bukan 8"
grep -q "ipc_stress_received = 8" "$NORM" || fail "jumlah pesan diterima bukan 8"
grep -q "ipc_stress_consumers = 2" "$NORM" || fail "kedua konsumen tidak ikut menerima"
grep -q "ipc_stress_fifo_ok = 1" "$NORM" || fail "urutan FIFO per produsen rusak"
grep -q "ipc_stress_dup = 0" "$NORM" || fail "ada pesan duplikat"
grep -q "ipc_stress_bad = 0" "$NORM" || fail "ada pesan rusak/tidak dikenal"
grep -q "ipc_stress_count_left = 0" "$NORM" || fail "queue tidak kosong setelah stress"
grep -q "ipc_stress_qsent = 10" "$NORM" || fail "counter sent queue tidak sesuai (8 pesan + 2 token)"
grep -q "ipc_stress_qrecv = 10" "$NORM" || fail "counter received queue tidak sesuai"
grep -q "ipc_stress_used = 0" "$NORM" || fail "slot task tidak kembali kosong"
grep -q "ipc_stress_stack = 0" "$NORM" || fail "stack task tidak dibebaskan"
grep -q "ipc_stress_queued = 0" "$NORM" || fail "ready queue tidak kosong setelah stress"
grep -q "ipc_stress_invariants = 0" "$NORM" || fail "invariant dilanggar setelah stress IPC"
grep -q "ipc_stress_audit = 0" "$NORM" || fail "audit IPC melaporkan temuan setelah stress"
grep -q "ipc_stress_ok = 1" "$NORM" || fail "stress IPC gagal"

# N7.7.6.3 (X04-A): task_exit nyata + consumer melanjutkan.
grep -q "lc_skipped = 0" "$NORM" || fail "demo lifecycle dilewati pada boot normal"
grep -q "lc_cons_blocked = 1" "$NORM" || fail "consumer tidak BLOCKED sebelum producer berjalan"
grep -q "lc_wq_count = 1" "$NORM" || fail "waiter consumer tidak terdaftar di rx_wq"
grep -q "lc_wq_head_ok = 1" "$NORM" || fail "head rx_wq tidak menunjuk slot waiter"
grep -q "lc_prod_send_ok = 1" "$NORM" || fail "producer gagal mengirim dua pesan"
grep -q "lc_prod_state = 1" "$NORM" || fail "producer tidak TERMINATED setelah task_exit"
grep -q "lc_reaped = 1" "$NORM" || fail "reap producer dari bootstrap gagal"
grep -q "lc_stale = 1" "$NORM" || fail "ID producer lama masih valid setelah reap"
grep -q "lc_msgs = 2" "$NORM" || fail "consumer tidak menerima dua pesan setelah producer exit"
grep -q "lc_bad = 0" "$NORM" || fail "ada pesan rusak pada demo lifecycle"
grep -q "lc_qleft = 0" "$NORM" || fail "queue tidak kosong setelah demo lifecycle"
grep -q "lc_used = 0" "$NORM" || fail "slot task tidak kembali kosong setelah lifecycle"
grep -q "lc_stack = 0" "$NORM" || fail "stack task tidak dibebaskan setelah lifecycle"
grep -q "lc_queued = 0" "$NORM" || fail "ready queue tidak kosong setelah lifecycle"
grep -q "lc_invariants = 0" "$NORM" || fail "invariant dilanggar setelah lifecycle"
grep -q "lc_audit = 0" "$NORM" || fail "audit IPC melaporkan temuan setelah lifecycle"
grep -q "lc_ok = 1" "$NORM" || fail "demo lifecycle gagal"

# N8.2.3: preemption timer nyata (dua task CPU-bound tanpa yield).
grep -q "pf_skipped = 0" "$NORM" || fail "demo preemption dilewati pada boot normal"
grep -q "pf_iters_ok = 1" "$NORM" || fail "kedua task CPU-bound tidak membuat progres"
grep -q "pf_preempt_ok = 1" "$NORM" || fail "tidak ada preemption timer yang dieksekusi"
grep -q "pf_task_ok = 1" "$NORM" || fail "tidak ada switch task-to-task yang dieksekusi"
grep -q "pf_resume_ok = 1" "$NORM" || fail "tidak ada frame IRQ yang di-resume"
grep -q "pf_service_ok = 1" "$NORM" || fail "layanan bootstrap tidak pernah kembali"
grep -q "pf_interleave_ok = 1" "$NORM" || fail "task tidak saling bergantian (tidak interleaved)"
grep -q "pf_clean_ok = 1" "$NORM" || fail "task hilang/duplikat/invariant rusak setelah preemption"
grep -q "pf_used_left = 0" "$NORM" || fail "slot task tidak kembali kosong"
grep -q "pf_ok = 1" "$NORM" || fail "demo preemption gagal"
grep -q "pf_order_ok = 1" "$NORM" || fail "urutan round-robin tidak berselang-seling"
grep -q "pf_order_dups = 0" "$NORM" || fail "ada handoff task duplikat berurutan"
grep -q "pf_sentinel_ok = 1" "$NORM" || fail "preservasi register gagal"
grep -q "pf_sentinel_preempted = 1" "$NORM" || fail "sentinel tidak mengalami preemption nyata"
grep -q "pf_canary_ok = 1" "$NORM" || fail "canary stack rusak"
grep -q "pf_canary = 0" "$NORM" || fail "canary stack rusak (hitungan)"
grep -q "pf_single_ok = 1" "$NORM" || fail "layanan bootstrap satu task gagal"
grep -q "pf_bootstrap_skip_ok = 1" "$NORM" || fail "tidak ada bukti preemption dilewati di bootstrap"
grep -q "pf_yb_ok = 1" "$NORM" || fail "yield/block/wake di bawah preemption gagal"
grep -q "pf_order_ok = 1" "$NORM" || fail "urutan round-robin tidak berselang-seling"
grep -q "pf_order_dups = 0" "$NORM" || fail "ada handoff task duplikat berurutan"
grep -q "pf_sentinel_ok = 1" "$NORM" || fail "preservasi register gagal"
grep -q "pf_sentinel_preempted = 1" "$NORM" || fail "sentinel tidak mengalami preemption nyata"
grep -q "pf_canary_ok = 1" "$NORM" || fail "canary stack rusak"
grep -q "pf_canary = 0" "$NORM" || fail "canary stack rusak (hitungan)"
grep -q "pf_single_ok = 1" "$NORM" || fail "layanan bootstrap satu task gagal"
grep -q "pf_bootstrap_skip_ok = 1" "$NORM" || fail "tidak ada bukti preemption dilewati di bootstrap"
grep -q "pf_yb_ok = 1" "$NORM" || fail "yield/block/wake di bawah preemption gagal"

# N8.3.2: syscall (SYSCALL entry, frame 160 byte, dispatcher C).
grep -q "sys_enabled = 1" "$NORM" || fail "fasilitas syscall tidak aktif"
grep -q "sys_init_error = 0" "$NORM" || fail "inisialisasi MSR syscall gagal"
grep -q "^  sys_ok = 1$" "$NORM" || fail "demo syscall gagal"
grep -q "sys_nop_ret = 0" "$NORM" || fail "SYS_NOP tidak mengembalikan 0"
grep -q "sys_id_match = 1" "$NORM" || fail "SYS_GET_TASK_ID bootstrap bukan 0"
grep -q "sys_ticks_monotonic = 1" "$NORM" || fail "SYS_GET_TICKS tidak monoton"
grep -q "sys_yield_ret = 0" "$NORM" || fail "SYS_YIELD dari task tidak diterima"
grep -q "sys_boot_yield_busy = 1" "$NORM" || fail "SYS_YIELD dari bootstrap tidak ditolak"
grep -q "sys_enosys_ok = 1" "$NORM" || fail "nomor tidak dikenal tidak mengembalikan -ENOSYS"
grep -q "sys_enosys = 1" "$NORM" || fail "hitungan ENOSYS tidak tepat satu"
grep -q "sys_guard_ok = 1" "$NORM" || fail "dispatcher menulis melewati frame 176 byte"
grep -q "sys_frame_ok = 1" "$NORM" || fail "slot rsp/ss frame tidak berisi (F+176, 0x10)"
grep -q "sys_frame_ss = 16" "$NORM" || fail "slot ss frame bukan selector data kernel 0x10"
grep -q "sys_frame_rsp_delta = 176" "$NORM" || fail "slot rsp frame bukan RSP pemanggil (F+176)"
grep -q "sys_regs_ok = 1" "$NORM" || fail "register yang wajib dipertahankan berubah"
grep -q "sys_regs_changed = 0" "$NORM" || fail "ada register berubah (bitmask bukan 0)"
grep -q "sys_rsp_ok = 1" "$NORM" || fail "rsp pemanggil tidak dipulihkan tepat"
grep -q "sys_rsp_repeat_ok = 1" "$NORM" || fail "rsp drift pada return berulang"
grep -q "sys_rsp_repeat_bad = 0" "$NORM" || fail "ada iterasi return dengan rsp tidak tepat"
grep -q "sys_ret_window_ok = 1" "$NORM" || fail "regresi balapan RAX di jendela return"
grep -q "sys_if0_ok = 1" "$NORM" || fail "syscall IF=0 menyalakan interrupt"
grep -q "sys_calls_if0 = 1" "$NORM" || fail "jalur IF=0 tidak diuji"
grep -q "sys_in_dispatch = 0" "$NORM" || fail "akuntansi syscall tidak seimbang"
grep -q "sys_in_dispatch_max = 2" "$NORM" || fail "syscall tidak pernah tumpang tindih oleh preemption"
grep -q "sys_overflow = 0" "$NORM" || fail "counter syscall overflow"
grep -q "sys_underflow = 0" "$NORM" || fail "counter syscall underflow"
grep -q "sys_if_mismatch = 0" "$NORM" || fail "IF pemanggil tidak dicerminkan stub"
grep -q "sys_from_isr = 0" "$NORM" || fail "ada syscall dari konteks ISR"
grep -q "sys_from_isr_delta = 0" "$NORM" || fail "jalur ISR tidak boleh aktif di build normal"
grep -q "sys_from_isr_ok = 1" "$NORM" || fail "probe penolakan ISR tidak konsisten"
grep -q "sys_isr_ret = 0" "$NORM" || fail "build normal tidak boleh menjalankan syscall dari ISR"
grep -q "sys_bad_frame = 0" "$NORM" || fail "ada frame syscall yang gagal validasi"
grep -q "sys_bad_frame_ok = 1" "$NORM" || fail "gerbang integritas frame tidak menolak frame rusak"
grep -q "sys_bad_frame_after_ok = 1" "$NORM" || fail "dispatch tidak pulih setelah frame ditolak"
grep -q "sys_calls = 151" "$NORM" || fail "jumlah syscall tidak tepat (hilang/duplikat)"
grep -q "sys_abi6_ok = 1" "$NORM" || fail "ABI enam register argumen tidak utuh di dispatcher"
grep -q "sys_abi6_bad = 0" "$NORM" || fail "ada register argumen yang berubah (bitmask bukan 0)"
grep -q "sys_task_query_ok = 1" "$NORM" || fail "SYS_TASK_QUERY gagal (state/stack/generation/EINVAL)"
grep -q "sys_task_query_state = 2" "$NORM" || fail "SYS_TASK_QUERY state bukan RUNNING untuk task berjalan"
ok "syscall: SYSCALL/IRETQ, frame 176 B (5 nilai), 12 GPR utuh, rsp tepat berulang, regresi jendela return"

# N8.4.2.2: process model.
grep -q "proc_ok = 1" "$NORM" || fail "demo process model gagal"
grep -q "proc_status = 42" "$NORM" || fail "exit status process tidak tersimpan"
grep -q "proc_teardown_unsupported = 0" "$NORM" || fail "teardown menyentuh resource yang belum didukung"
n_pc=$(sed -n 's/^  proc_created = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
n_pd=$(sed -n 's/^  proc_dead = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
n_pt=$(sed -n 's/^  proc_teardown = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
[ -n "$n_pc" ] && [ -n "$n_pd" ] && [ -n "$n_pt" ] || fail "counter process tidak terbaca"
[ "$n_pc" -gt 0 ] || fail "tidak ada process yang dibuat"
[ "$n_pd" -eq "$n_pc" ] || fail "process DEAD ($n_pd) != dibuat ($n_pc)"
[ "$n_pt" -eq "$n_pc" ] || fail "teardown ($n_pt) != dibuat ($n_pc)"
n_rq=$(sed -n 's/^  proc_rejected_query = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
[ -n "$n_rq" ] && [ "$n_rq" -ge 1 ] || fail "PID basi tidak pernah ditolak"
grep -q "proc_default_status = 0" "$NORM" || fail "task_exit() langsung tidak memakai status default 0"
grep -q "proc_release_status = 0" "$NORM" || fail "pelepasan READY tidak memakai status 0"
grep -q "proc_rejected_create = 0" "$NORM" || fail "process_create menolak slot yang seharusnya sah"
grep -q "proc_rejected_transition = 0" "$NORM" || fail "ada transisi process yang tidak sah"
grep -q "proc_active_now = 0" "$NORM" || fail "masih ada process ACTIVE setelah seluruh demo"
grep -q "proc_exiting_now = 0" "$NORM" || fail "masih ada process EXITING setelah reap"
n_dn=$(sed -n 's/^  proc_dead_now = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
[ -n "$n_dn" ] && [ "$n_dn" -ge 1 ] || fail "tidak ada record DEAD yang dipertahankan"
n_rb=$(sed -n 's/^  proc_released_before_exit = \([0-9]*\)$/\1/p' "$NORM" | tail -1)
[ -n "$n_rb" ] && [ "$n_rb" -ge 1 ] || fail "pelepasan tanpa exit tidak tercatat"
grep -q "proc_rows = 4" "$NORM" || fail "dump process tidak mencetak baris detail"
grep -q "proc_row_state = 3" "$NORM" || fail "baris dump bukan record DEAD"
ok "process: $n_pc dibuat, $n_pd DEAD, $n_pt teardown, status 42, PID basi ditolak"

# ---------------------------------------------------------------- #
# N8.4.2.3: kontrol negatif host. Tiap varian menyuntik satu cacat dan
# harus GAGAL pada assertion yang menjadi tanggung jawabnya.
step "process: kontrol negatif status dan state (fault injection)"
for pf in NO_EXIT_HOOK CLEAR_STATUS CORRUPT_STATUS STALE_PID NO_RELEASE_STATE \
          BAD_STATE DUP_PID BAD_FLAGS BAD_TEARDOWN; do
    case "$pf" in
        NO_EXIT_HOOK)     sig="task_check_invariants() == 0" ;;
        CLEAR_STATUS)     sig="pi.exit_status == vals[i]" ;;
        CORRUPT_STATUS)   sig="0x5a5a5a70" ;;
        STALE_PID)        sig="process_get_info(stale, &pi) == 0" ;;
        NO_RELEASE_STATE) sig="WOS_PROC_DEAD" ;;
        BAD_STATE)        sig="0x1d != 0x0" ;;
        DUP_PID)          sig="0x1e != 0x0" ;;
        BAD_FLAGS)        sig="0x1f != 0x0" ;; # N8.4.3.5.3.2: flag tanpa resource kini ditangkap cek flag (31)
        BAD_TEARDOWN)     sig="st.teardown_unsupported == 0" ;;
        *)                sig="" ;;
    esac
    PLOG="$CI/proc-fault-$pf.log"
    if "$ROOT/build/test_process_fault_$pf.exe" > "$PLOG" 2>&1; then
        fail "process-fault $pf: test LULUS padahal cacat disuntikkan"
    fi
    grep -q "FAIL" "$PLOG" || fail "process-fault $pf: tidak ada assertion yang gagal"
    grep -qF "$sig" "$PLOG" || fail "process-fault $pf: gagal karena alasan yang salah"
done
ok "process-fault: 9 varian gagal pada assertion yang tepat (sensitif)"

# ---------------------------------------------------------------- #
# N8.4.3.2: root kedua dibangun dan ditelusuri tanpa berpindah CR3.
# Demo ini dipisah ke build sendiri supaya boot normal tetap identik
# dengan baseline (lihat catatan di main.c).
step "vmm: root kedua tanpa CR3 (demo build)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_DEMO_VMM_ROOT" bash "$ROOT/build.sh" \
    > "$CI/build-vmmroot.log" 2>&1 \
    || { tail -20 "$CI/build-vmmroot.log"; fail "build demo vmm-root gagal"; }
VRLOG="$CI/serial-vmmroot.log"
VRNORM="$CI/serial-vmmroot.norm"
boot "$VRLOG"
vrrc=$?
sed 's/\r$//' "$VRLOG" > "$VRNORM"
[ "$vrrc" -eq 33 ] || fail "vmm-root: exit $vrrc, bukan 33"
grep -q '^BOOTOK$' "$VRNORM" || fail "vmm-root: BOOTOK tidak muncul"
grep -q "vmm_root_demo_ok = 1" "$VRNORM" || fail "root kedua tidak dapat dipetakan/ditelusuri tanpa CR3"
grep -q "vmm_root_demo_pa_ok = 1" "$VRNORM" || fail "walk root kedua tidak mengembalikan alamat fisik yang benar"
grep -q "vmm_root_demo_tables = 3" "$VRNORM" || fail "jumlah halaman tabel root kedua tidak sesuai"
grep -q "heap_table_pages = 1" "$VRNORM" || fail "vmm-root: pemetaan heap berubah"
ok "vmm-root: root kedua dipetakan+ditelusuri, CR3 dan root aktif tidak berubah"

# ---------------------------------------------------------------- #
# N8.4.3.3: address space kedua dibuat, dipetakan, dan dihancurkan tanpa
# pernah berpindah CR3. Build terpisah agar boot normal tidak berubah.
step "aspace: create/destroy tanpa CR3 (demo build)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_DEMO_ASPACE" bash "$ROOT/build.sh" \
    > "$CI/build-aspace.log" 2>&1 \
    || { tail -20 "$CI/build-aspace.log"; fail "build demo aspace gagal"; }
ASPLOG="$CI/serial-aspace.log"
ASPNORM="$CI/serial-aspace.norm"
boot "$ASPLOG"
asprc=$?
sed 's/\r$//' "$ASPLOG" > "$ASPNORM"
[ "$asprc" -eq 33 ] || fail "aspace: exit $asprc, bukan 33"
grep -q '^BOOTOK$' "$ASPNORM" || fail "aspace: BOOTOK tidak muncul"
grep -q "aspace_demo_ok = 1" "$ASPNORM" || fail "address space kedua gagal dibuat/dihancurkan"
grep -q "aspace_demo_private_tables = 4" "$ASPNORM" || fail "jumlah tabel privat tidak sesuai"
grep -q "aspace_demo_map_tables = 3" "$ASPNORM" || fail "pemetaan privat tidak membuat 3 tabel"
grep -q "aspace_demo_pmm_ok = 1" "$ASPNORM" || fail "akuntansi PMM tidak kembali ke baseline"
grep -q "aspace_destroyed = 1" "$ASPNORM" || fail "address space tidak dihancurkan"
grep -q "aspace_tables_freed = 4" "$ASPNORM" || fail "tabel privat tidak dibebaskan seluruhnya"
ok "aspace: root kedua dibuat+dipetakan+dihancurkan, PMM kembali ke baseline"

# ---------------------------------------------------------------- #
# N8.4.3.6 F2: root privat pada PML4 high half (indeks 256..510).
step "high-half: mapping root privat di PML4[300] (demo build)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_DEMO_HIGH" bash "$ROOT/build.sh" \
    > "$CI/build-high.log" 2>&1 \
    || { tail -20 "$CI/build-high.log"; fail "build demo high-half gagal"; }
HGHLOG="$CI/serial-high.log"
HGHNORM="$CI/serial-high.norm"
boot "$HGHLOG"
hghrc=$?
sed 's/\r$//' "$HGHLOG" > "$HGHNORM"
[ "$hghrc" -eq 33 ] || fail "high-half: exit $hghrc, bukan 33"
grep -q '^BOOTOK$' "$HGHNORM" || fail "high-half: BOOTOK tidak muncul"
grep -q "high_half_demo_ok = 1" "$HGHNORM" || fail "mapping high half gagal"
grep -q "high_half_idx = 300" "$HGHNORM" || fail "indeks PML4 bukan 300"
grep -q "high_half_map_ok = 1" "$HGHNORM" || fail "walk setelah map gagal"
grep -q "high_half_unmap_ok = 1" "$HGHNORM" || fail "unmap tidak menghilangkan mapping"
grep -q "high_half_pmm_ok = 1" "$HGHNORM" || fail "PMM tidak kembali ke baseline"
ok "high-half: PML4[300] map+walk+unmap, PMM baseline"

# ---------------------------------------------------------------- #
# N8.4.4.1: verifikasi direct physical map PML4[511] PDPT[0..7].
step "physmap: PML4[511] PDPT[0..7] flags, cakupan, MMIO, root privat"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_DEMO_PHYSMAP" bash "$ROOT/build.sh" \
    > "$CI/build-physmap.log" 2>&1 \
    || { tail -20 "$CI/build-physmap.log"; fail "build demo physmap gagal"; }
PMLOG="$CI/serial-physmap.log"
PMNORM="$CI/serial-physmap.norm"
boot "$PMLOG"
pmrc=$?
sed 's/\r$//' "$PMLOG" > "$PMNORM"
[ "$pmrc" -eq 33 ] || fail "physmap: exit $pmrc, bukan 33"
grep -q '^BOOTOK$' "$PMNORM" || fail "physmap: BOOTOK tidak muncul"
for pmk in physmap_demo_ok physmap_struct_ok physmap_flags_ok physmap_count_ok \
           physmap_mmio_ok physmap_priv_ok physmap_pmm_ok; do
    grep -q "  $pmk = 1" "$PMNORM" || fail "physmap: $pmk bukan 1"
done
ok "physmap: flags P/RW/NX/supervisor, cakupan = bitmap PMM, MMIO tanpa alias, root privat via resolver"

# ---------------------------------------------------------------- #
# N8.4.4.1: jalur fallback PIC ketika APIC tidak siap.
step "fallback PIC: APIC dipaksa gagal, boot tetap selesai"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_PIC" bash "$ROOT/build.sh" \
    > "$CI/build-pic.log" 2>&1 \
    || { tail -20 "$CI/build-pic.log"; fail "build fault PIC gagal"; }
PICLOG="$CI/serial-pic.log"
PICNORM="$CI/serial-pic.norm"
boot "$PICLOG"
picrc=$?
sed 's/\r$//' "$PICLOG" > "$PICNORM"
[ "$picrc" -eq 33 ] || fail "fault PIC: exit $picrc, bukan 33"
grep -q '^BOOTOK$' "$PICNORM" || fail "fault PIC: BOOTOK tidak muncul"
grep -q "  apic_fallback_pic = 1" "$PICNORM" || fail "fault PIC: fallback_pic bukan 1"
grep -q "  apic_mmio_failed = 0" "$PICNORM" || fail "fault PIC: MMIO tetap disentuh"
ok "fault PIC: APIC gagal -> fallback PIC, tanpa akses MMIO"

# ---------------------------------------------------------------- #
# N8.4.4.1 revisi (R4-R6): seam SPCR sintetis melewati jalur nyata
# parse -> plan -> reserve -> CR3 switch -> peta UC -> verifikasi PTE.
step "SPCR: parse -> plan -> reserve -> switch -> peta UC -> verifikasi PTE"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_TEST_SPCR" bash "$ROOT/build.sh" \
    > "$CI/build-spcr.log" 2>&1 \
    || { tail -20 "$CI/build-spcr.log"; fail "build seam SPCR gagal"; }
SPCRLOG="$CI/serial-spcr.log"
SPCRNORM="$CI/serial-spcr.norm"
boot "$SPCRLOG"
spcrc=$?
sed 's/\r$//' "$SPCRLOG" > "$SPCRNORM"
[ "$spcrc" -eq 33 ] || fail "SPCR: exit $spcrc, bukan 33"
grep -q '^BOOTOK$' "$SPCRNORM" || fail "SPCR: BOOTOK tidak muncul"
grep -q "  spcr_test_offered = 1" "$SPCRNORM" || fail "SPCR: tabel sintetis ditolak"
grep -q "  spcr_present = 1" "$SPCRNORM" || fail "SPCR: kandidat tidak tersimpan"
grep -q "  spcr_mmio = 1" "$SPCRNORM" || fail "SPCR: bukan MMIO"
grep -q "  spcr_base = 0x00000000fedc0000" "$SPCRNORM" || fail "SPCR: base salah"
grep -q "  spcr_page_len = 4096" "$SPCRNORM" || fail "SPCR: page_len salah"
grep -q "  mmio_reserved_pages = 3" "$SPCRNORM" || fail "SPCR: halaman tidak masuk rencana MMIO"
grep -q "  spcr_reserved_ok = 1" "$SPCRNORM" || fail "SPCR: reservasi PMM gagal"
grep -q "  spcr_state_after_activate = 4" "$SPCRNORM" || fail "SPCR: peta UC tidak terverifikasi"
grep -q "  spcr_uc_verified = 1" "$SPCRNORM" || fail "SPCR: verifikasi PTE UC gagal"
grep -q "  spcr_active = 0" "$SPCRNORM" || fail "SPCR: UART palsu dianggap aktif"
grep -q "  spcr_fallback_com1 = 1" "$SPCRNORM" || fail "SPCR: COM1 bukan fallback"
grep -q "  task_invariants = 0" "$SPCRNORM" || fail "SPCR: invarian task rusak"
lp=$(grep -n "  spcr_present = 1" "$SPCRNORM" | head -1 | cut -d: -f1)
lr=$(grep -n "  spcr_reserved_ok = 1" "$SPCRNORM" | head -1 | cut -d: -f1)
ls=$(grep -n "  vmm_switched = 1" "$SPCRNORM" | head -1 | cut -d: -f1)
la=$(grep -n "  spcr_stage_after_switch = 1" "$SPCRNORM" | head -1 | cut -d: -f1)
lu=$(grep -n "  spcr_uc_verified = 1" "$SPCRNORM" | head -1 | cut -d: -f1)
if [ -z "$lp" ] || [ -z "$lr" ] || [ -z "$ls" ] || [ -z "$la" ] || [ -z "$lu" ]; then
    fail "SPCR: penanda urutan tidak lengkap"
fi
if [ "$lp" -lt "$lr" ] && [ "$lr" -lt "$ls" ] && [ "$ls" -lt "$la" ] && [ "$la" -lt "$lu" ]; then :; else
    fail "SPCR: urutan parse/reserve/switch/UC salah ($lp,$lr,$ls,$la,$lu)"
fi
ok "SPCR: reserved sebelum CR3 switch, UC dipetakan+terverifikasi setelah switch, UART gagal -> COM1"

# ---------------------------------------------------------------- #
# ACPI-05: SPCR System I/O siap/aktif tanpa klaim UC verified.
step "SPCR System I/O: aktif tanpa klaim UC verified"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_TEST_SPCR_IO" bash "$ROOT/build.sh" \
    > "$CI/build-spcr-io.log" 2>&1 \
    || { tail -20 "$CI/build-spcr-io.log"; fail "build seam SPCR I/O gagal"; }
SPIOLOG="$CI/serial-spcr-io.log"
SPIONORM="$CI/serial-spcr-io.norm"
boot "$SPIOLOG"
spiorc=$?
sed 's/\r$//' "$SPIOLOG" > "$SPIONORM"
[ "$spiorc" -eq 33 ] || fail "SPCR I/O: exit $spiorc, bukan 33"
grep -q '^BOOTOK$' "$SPIONORM" || fail "SPCR I/O: BOOTOK tidak muncul"
grep -q "  spcr_io_test_offered = 1" "$SPIONORM" || fail "SPCR I/O: tabel ditolak"
grep -q "  spcr_present = 1" "$SPIONORM" || fail "SPCR I/O: kandidat tidak tersimpan"
grep -q "  spcr_mmio = 0" "$SPIONORM" || fail "SPCR I/O: bukan port I/O"
grep -q "  spcr_state_after_activate = 6" "$SPIONORM" || fail "SPCR I/O: tidak ACTIVE"
grep -q "  spcr_uc_verified = 0" "$SPIONORM" || fail "SPCR I/O: mengklaim UC verified"
grep -q "  spcr_active = 1" "$SPIONORM" || fail "SPCR I/O: UART tidak aktif"
grep -q "  spcr_fallback_com1 = 0" "$SPIONORM" || fail "SPCR I/O: fallback COM1 tak terduga"
grep -q "  task_invariants = 0" "$SPIONORM" || fail "SPCR I/O: invarian task rusak"
ok "SPCR I/O: aktif di port 0x3F8, state ACTIVE, uc_verified=0 (tidak mengklaim PTE MMIO)"

# ---------------------------------------------------------------- #
# ACPI-04: MADT parsial (1 IOAPIC valid + 1 overlap RAM usable).
step "MADT parsial: IOAPIC ditolak -> topology tidak lengkap -> fallback PIC"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_TEST_MADT_PARTIAL" bash "$ROOT/build.sh" \
    > "$CI/build-madt-partial.log" 2>&1 \
    || { tail -20 "$CI/build-madt-partial.log"; fail "build seam MADT parsial gagal"; }
MPLOG="$CI/serial-madt-partial.log"
MPNORM="$CI/serial-madt-partial.norm"
boot "$MPLOG"
mprc=$?
sed 's/\r$//' "$MPLOG" > "$MPNORM"
[ "$mprc" -eq 33 ] || fail "MADT parsial: exit $mprc, bukan 33"
grep -q '^BOOTOK$' "$MPNORM" || fail "MADT parsial: BOOTOK tidak muncul"
grep -q "  madt_partial_test_injected = 1" "$MPNORM" || fail "MADT parsial: injeksi tidak jalan"
grep -q "  madt_partial_ioapic_rejected = 1" "$MPNORM" || fail "MADT parsial: kandidat tidak ditolak"
grep -q "  madt_partial_ioapic_count = 1" "$MPNORM" || fail "MADT parsial: kandidat tidak valid masih tersisa"
grep -q "  madt_topology_usable = 0" "$MPNORM" || fail "MADT parsial: topology dianggap lengkap"
grep -q "  apic_fallback_pic = 1" "$MPNORM" || fail "MADT parsial: fallback PIC tidak aktif"
grep -q "  apic_ioapic_count = 0" "$MPNORM" || fail "MADT parsial: APIC init topology parsial"
grep -q "  apic_mmio_failed = 0" "$MPNORM" || fail "MADT parsial: MMIO APIC disentuh"
grep -q "  apic_status = alamat-tidak-valid" "$MPNORM" || fail "MADT parsial: status APIC bukan BAD_ADDRESS"
grep -q "  task_invariants = 0" "$MPNORM" || fail "MADT parsial: invarian task rusak"
ok "MADT parsial: IOAPIC tidak valid dibuang, topology ditolak, APIC tidak init, fallback PIC tanpa MMIO"

# ---------------------------------------------------------------- #
# N8.4.3.6: jalur gagal high_half_demo - cleanup tetap membebaskan.
for hf in "ROOT:aspace_root_of gagal" "DATA:pmm_alloc gagal" "MAP:mapping gagal" "PREUNMAP:pemeriksaan sebelum unmap gagal" "UNMAP:unmap gagal"; do
    hfk="${hf%%:*}"
    hfd="${hf#*:}"
    step "high-half fault: $hfd (fault injection QEMU)"
    WOS_EXTRA_KERNEL_CFLAGS="-DWOS_DEMO_HIGH -DWOS_FAULT_HIGH_$hfk" bash "$ROOT/build.sh" \
        > "$CI/build-high-$hfk.log" 2>&1 \
        || { tail -20 "$CI/build-high-$hfk.log"; fail "build high-half fault $hfk gagal"; }
    HFL="$CI/serial-high-$hfk.log"
    HFN="$CI/serial-high-$hfk.norm"
    boot "$HFL"
    hfrc=$?
    sed 's/\r$//' "$HFL" > "$HFN"
    [ "$hfrc" -eq 33 ] || fail "high-half fault $hfk: exit $hfrc, bukan 33"
    grep -q "high_half_demo_ok = 0" "$HFN" || fail "high-half fault $hfk: kegagalan tidak terdeteksi"
    grep -q "high_half_cleanup_ok = 1" "$HFN" || fail "high-half fault $hfk: cleanup gagal"
    grep -q "high_half_pmm_ok = 1" "$HFN" || fail "high-half fault $hfk: PMM tidak kembali ke baseline"
    grep -q "high_half_destroy_ok = 1" "$HFN" || fail "high-half fault $hfk: destroy gagal"
    case "$hfk" in
        PREUNMAP) grep -q "high_half_unmap_ok = 1" "$HFN" || fail "PREUNMAP: unmap tidak dijalankan setelah pemeriksaan gagal" ;;
        UNMAP)    grep -q "high_half_unmap_ok = 0" "$HFN" || fail "UNMAP: kegagalan unmap tidak terdeteksi" ;;
    esac
    ok "high-half fault $hfk: kegagalan terdeteksi, cleanup bersih, PMM baseline"
done

# ---------------------------------------------------------------- #
# N8.4.3.4.3: CR3 benar-benar berpindah. Dua address space dengan mapping
# privat di VA yang sama; root kernel tidak punya VA itu, jadi bila CR3 tidak
# berpindah task akan fault saat membacanya.
step "cr3: perpindahan CR3 antar root (demo build)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_DEMO_CR3" bash "$ROOT/build.sh" \
    > "$CI/build-cr3.log" 2>&1 \
    || { tail -20 "$CI/build-cr3.log"; fail "build demo cr3 gagal"; }
C3LOG="$CI/serial-cr3.log"
C3NORM="$CI/serial-cr3.norm"
boot "$C3LOG"
c3rc=$?
sed 's/\r$//' "$C3LOG" > "$C3NORM"
[ "$c3rc" -eq 33 ] || fail "cr3: exit $c3rc, bukan 33"
grep -q '^BOOTOK$' "$C3NORM" || fail "cr3: BOOTOK tidak muncul"
grep -q "cr3_demo_ok = 1" "$C3NORM" || fail "demo perpindahan CR3 gagal"
grep -q "cr3_roots_distinct = 1" "$C3NORM" || fail "root address space tidak berbeda"
grep -q "cr3_coop_bad = 0" "$C3NORM" || fail "switch cooperative memakai root yang salah"
grep -q "cr3_coop_seen = 6" "$C3NORM" || fail "jumlah observasi cooperative tidak sesuai"
grep -q "cr3_pre_bad = 0" "$C3NORM" || fail "preemption memakai root yang salah"
grep -q "cr3_back_ok = 1" "$C3NORM" || fail "kembali ke bootstrap tidak memakai root kernel"
grep -q "cr3_guard_blocked = 1" "$C3NORM" || fail "destroy tidak ditolak saat task masih memegang root"
grep -q "cr3_guard_ok = 1" "$C3NORM" || fail "destroy tidak berhasil setelah referensi task hilang"
grep -q "cr3_pmm_ok = 1" "$C3NORM" || fail "akuntansi PMM tidak kembali ke baseline setelah guard"
n_pf=$(sed -n 's/^  cr3_preempts = \([0-9]*\)$/\1/p' "$C3NORM" | tail -1)
[ -n "$n_pf" ] && [ "$n_pf" -gt 0 ] || fail "tidak ada preemption nyata pada demo CR3"
n_ps=$(sed -n 's/^  cr3_pre_seen = \([0-9]*\)$/\1/p' "$C3NORM" | tail -1)
[ -n "$n_ps" ] && [ "$n_ps" -gt 0 ] || fail "tidak ada observasi CR3 saat preemption"
ok "cr3: $n_pf preemption, $n_ps observasi root benar, kembali ke root kernel"

# ---------------------------------------------------------------- #
# N8.4.3.5.4.2.2: siklus hidup task terikat end-to-end di QEMU.
# Berbeda dari demo CR3 (task unbound), di sini task lahir lewat
# task_create_bound() sehingga process memiliki address space.
step "bound: siklus hidup task terikat (demo build)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_DEMO_BOUND" bash "$ROOT/build.sh" \
    > "$CI/build-bound.log" 2>&1 \
    || { tail -20 "$CI/build-bound.log"; fail "build demo bound gagal"; }
BNDLOG="$CI/serial-bound.log"
BNDNORM="$CI/serial-bound.norm"
boot "$BNDLOG"
bndrc=$?
sed 's/\r$//' "$BNDLOG" > "$BNDNORM"
[ "$bndrc" -eq 33 ] || fail "bound: exit $bndrc, bukan 33"
grep -q '^BOOTOK$' "$BNDNORM" || fail "bound: BOOTOK tidak muncul"
grep -q "bound_lifecycle_ok = 1" "$BNDNORM" || fail "siklus hidup task terikat gagal"
grep -q "bound_ran = 1" "$BNDNORM" || fail "task terikat tidak menjalankan badannya"
grep -q "bound_kernel_ok = 1" "$BNDNORM" || fail "mapping kernel tidak dapat diakses dari root privat"
grep -q "bound_back_ok = 1" "$BNDNORM" || fail "CR3 tidak kembali ke root kernel setelah exit"
grep -q "bound_exit_status = 42" "$BNDNORM" || fail "exit status process_exit tidak diteruskan"
grep -q "bound_proc_dead = 1" "$BNDNORM" || fail "process tidak DEAD setelah reap"
grep -q "bound_reg_free = 1" "$BNDNORM" || fail "registry tidak kembali FREE"
grep -q "bound_owner_zero = 1" "$BNDNORM" || fail "owner PID tidak menjadi nol"
grep -q "bound_pmm_ok = 1" "$BNDNORM" || fail "PMM tidak kembali ke baseline"
b_gen_b=$(sed -n 's/^  bound_gen_before = \([0-9]*\)$/\1/p' "$BNDNORM" | tail -1)
b_gen_a=$(sed -n 's/^  bound_gen_after = \([0-9]*\)$/\1/p' "$BNDNORM" | tail -1)
[ -n "$b_gen_b" ] && [ -n "$b_gen_a" ] && [ "$b_gen_a" -eq $((b_gen_b + 1)) ] \
    || fail "generation registry tidak bertambah tepat satu"
b_ct=$(sed -n 's/^  bound_cr3_task = \([0-9]*\)$/\1/p' "$BNDNORM" | tail -1)
b_ck=$(sed -n 's/^  bound_cr3_kroot = \([0-9]*\)$/\1/p' "$BNDNORM" | tail -1)
[ -n "$b_ct" ] && [ -n "$b_ck" ] && [ "$b_ct" != "$b_ck" ] \
    || fail "task terikat tidak berjalan pada root privat"
ok "bound: lifecycle create->bind->exit->reap->free, CR3 privat -> kernel, PMM baseline"

# ---------------------------------------------------------------- #
# N8.4.2.3: hook exit atomik dilewati -> process tidak pernah EXITING.
step "process: hook exit dilewati (fault injection QEMU)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_PROC_NO_EXIT_HOOK" bash "$ROOT/build.sh" \
    > "$CI/build-procnoeh.log" 2>&1 \
    || { tail -20 "$CI/build-procnoeh.log"; fail "build proc-no-exit-hook gagal"; }
PEHLOG="$CI/serial-procnoeh.log"
PEHNORM="$CI/serial-procnoeh.norm"
boot "$PEHLOG"
pehrc=$?
sed 's/\r$//' "$PEHLOG" > "$PEHNORM"
[ "$pehrc" -eq 33 ] || fail "proc-no-exit-hook: exit $pehrc, bukan 33"
grep -q "proc_ok = 0" "$PEHNORM" || fail "proc-no-exit-hook: demo tidak mendeteksi hook yang hilang"
grep -q "proc_exiting = 0" "$PEHNORM" || fail "proc-no-exit-hook: transisi EXITING masih terjadi"
ok "proc-no-exit-hook: transisi hilang terdeteksi (proc_ok=0, proc_exiting=0)"

ok "ipc stress: 2 produsen + 2 konsumen, 8 pesan, FIFO per produsen, tanpa duplikat, invariant 0"
ok "deferred: callback membuat 2 task, bootstrap menjalankan D1 E1 D2 E2, 6 slice, di-reap"


l_valid=$(line_of "BootInfo tervalidasi" "$NORM")
l_hh=$(line_of "kernel_entry_runtime = 0xffffffff8" "$NORM")
l_map=$(line_of "^  usable_bytes" "$NORM")
l_ok=$(line_of '^BOOTOK$' "$NORM")

[ -n "$l_valid" ] && [ -n "$l_hh" ] && [ -n "$l_map" ] && [ -n "$l_ok" ] || fail "penanda tidak lengkap"
[ "$l_valid" -lt "$l_ok" ] || fail "BOOTOK dicetak sebelum validasi BootInfo (baris $l_valid vs $l_ok)"
[ "$l_hh" -lt "$l_ok" ]    || fail "BOOTOK dicetak sebelum bukti higher-half (baris $l_hh vs $l_ok)"
[ "$l_map" -lt "$l_ok" ]   || fail "BOOTOK dicetak sebelum memory map dikonsumsi (baris $l_map vs $l_ok)"
ok "urutan: validasi($l_valid), higher-half($l_hh), memmap($l_map) semuanya sebelum BOOTOK($l_ok)"

# ---------------------------------------------------------------- #
step "boot dengan CPU kaya fitur (-cpu max)"
MLOG="$CI/serial-cpumax.log"
MNORM="$CI/serial-cpumax.norm"
boot "$MLOG" -cpu max
mrc=$?
sed 's/\r$//' "$MLOG" > "$MNORM"
[ "$mrc" -eq 33 ] || fail "cpu-max: exit code $mrc, bukan 33"
grep -q '^BOOTOK$' "$MNORM" || fail "cpu-max: BOOTOK tidak muncul"
grep -q "belum aktif =.*smep" "$MNORM" || fail "cpu-max: smep tidak terdeteksi"
grep -q "belum aktif =.*smap" "$MNORM" || fail "cpu-max: smap tidak terdeteksi"
grep -q "belum aktif =.*la57" "$MNORM" || fail "cpu-max: la57 tidak terdeteksi"
ok "cpu-max: SMEP/SMAP/LA57 terdeteksi dan dilaporkan belum aktif"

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
fault_case() {
    local name="$1" macro="$2" vec="$3" extra="$4"
    step "fault injection: $name"

    WOS_EXTRA_KERNEL_CFLAGS="-D$macro" bash "$ROOT/build.sh" > "$CI/build-$name.log" 2>&1 \
        || { tail -20 "$CI/build-$name.log"; fail "$name: build gagal"; }

    local log="$CI/serial-$name.log"
    local norm="$CI/serial-$name.norm"
    boot "$log"
    local frc=$?
    sed 's/\r$//' "$log" > "$norm"

    [ "$frc" -eq 65 ] || fail "$name: exit $frc, bukan 65"
    grep -q "==== EXCEPTION ====" "$norm" || fail "$name: dump exception tidak ada"
    grep -q "vector   = $vec" "$norm" || fail "$name: vektor tidak sesuai"
    grep -q "rip = 0x" "$norm" || fail "$name: RIP tidak dicetak"
    grep -q "r15=" "$norm" || fail "$name: register umum tidak lengkap"
    grep -q "cr3 = 0x" "$norm" || fail "$name: CR3 tidak dicetak"
    if [ -n "$extra" ]; then
        grep -q "$extra" "$norm" || fail "$name: '$extra' tidak ditemukan"
    fi
    if grep -q '^BOOTOK$' "$norm"; then fail "$name: BOOTOK tetap tercetak"; fi
    ok "$name: dump lengkap, exit 65, tanpa BOOTOK"
}

fault_case "ud" "WOS_FAULT_UD" "0x06" "#UD Invalid Opcode"
fault_case "gp" "WOS_FAULT_GP" "0x0d" "error    = 0x0000000000000030"
fault_case "pf" "WOS_FAULT_PF" "0x0e" "cr2 = 0x0000010000000000"

fault_case "vmm-unmap" "WOS_FAULT_VMM_UNMAP" "0x0e" "cr2 = 0xffffffff90000000"

fault_case "nx-exec" "WOS_FAULT_NX_EXEC" "0x0e" "I=1"
fault_case "ro-write" "WOS_FAULT_RO_WRITE" "0x0e" "W=1"
grep -q "vmm_switched = 1" "$CI/serial-vmm-unmap.norm" \
    || fail "vmm-unmap: migrasi CR3 belum terjadi sebelum fault"
ok "vmm-unmap: #PF terjadi setelah migrasi CR3 dan memuat CR2"

# ---------------------------------------------------------------- #
step "keyboard tidak tersedia (platform tanpa i8042)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_NO_PS2" bash "$ROOT/build.sh" \
    > "$CI/build-nops2.log" 2>&1 \
    || { tail -20 "$CI/build-nops2.log"; fail "build tanpa-ps2 gagal"; }
KLOG="$CI/serial-nops2.log"
KNORM="$CI/serial-nops2.norm"
boot "$KLOG"
krc=$?
sed 's/\r$//' "$KLOG" > "$KNORM"
[ "$krc" -eq 33 ] || fail "tanpa-ps2: exit $krc, bukan 33"
grep -q "controller_i8042 = tidak ada" "$KNORM" || fail "tanpa-ps2: status controller salah"
grep -q "keyboard = tidak tersedia" "$KNORM" || fail "tanpa-ps2: status keyboard tidak dilaporkan"
grep -q '^BOOTOK$' "$KNORM" || fail "tanpa-ps2: BOOTOK tidak muncul"
ok "tanpa-ps2: kernel tetap boot dan melaporkan keyboard tidak tersedia"

# ---------------------------------------------------------------- #
step "timer: bukti tick dan EOI (build trace)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_TIMER_TRACE" bash "$ROOT/build.sh" \
    > "$CI/build-trace.log" 2>&1 \
    || { tail -20 "$CI/build-trace.log"; fail "build trace gagal"; }

TLOG="$CI/serial-trace.log"
TNORM="$CI/serial-trace.norm"
boot "$TLOG"
trc=$?
sed 's/\r$//' "$TLOG" > "$TNORM"
[ "$trc" -eq 33 ] || fail "trace: exit $trc, bukan 33"
grep -q "timer_if = 1" "$TNORM" || fail "trace: IF tidak aktif"
grep -q '^BOOTOK$' "$TNORM" || fail "trace: BOOTOK tidak muncul"

tr_ticks=$(sed -n 's/^  timer_ticks = \([0-9]*\)$/\1/p' "$TNORM" | head -1)
tr_irq=$(sed -n 's/^  timer_irq_count = \([0-9]*\)$/\1/p' "$TNORM" | head -1)
tr_eoi=$(sed -n 's/^  timer_eoi_count = \([0-9]*\)$/\1/p' "$TNORM" | head -1)
tr_hz=$(sed -n 's/^  timer_measured_hz = \([0-9]*\)$/\1/p' "$TNORM" | head -1)
[ -n "$tr_ticks" ] && [ -n "$tr_irq" ] && [ -n "$tr_eoi" ] && [ -n "$tr_hz" ] \
    || fail "trace: nilai timer tidak lengkap"
[ "$tr_ticks" -ge 10 ] || fail "trace: hanya $tr_ticks tick"
[ "$tr_irq" = "$tr_eoi" ] || fail "trace: irq=$tr_irq tetapi eoi=$tr_eoi"
# Ambang lebar: di bawah TCG laju terukur bergantung beban host (60-100 Hz).
[ "$tr_hz" -ge 25 ] && [ "$tr_hz" -le 400 ] || fail "trace: laju ${tr_hz} Hz menyimpang"
grep -q "timer_port61_restored = 1" "$TNORM" || fail "port 0x61 tidak dikembalikan"
grep -q "timer_clock_hz = [1-9]" "$TNORM" || fail "frekuensi bus tidak terukur"
ok "timer: $tr_ticks tick, $tr_irq interrupt, $tr_eoi EOI, laju ${tr_hz} Hz, port 0x61 dipulihkan"

# ---------------------------------------------------------------- #
step "timer: kalibrasi gagal (fallback, tanpa STI)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_TIMER_CALIB" bash "$ROOT/build.sh" \
    > "$CI/build-tcal.log" 2>&1 \
    || { tail -20 "$CI/build-tcal.log"; fail "build tcal gagal"; }
CLOG="$CI/serial-tcal.log"
CNORM="$CI/serial-tcal.norm"
boot "$CLOG"
crc=$?
sed 's/\r$//' "$CLOG" > "$CNORM"
[ "$crc" -eq 33 ] || fail "tcal: exit $crc, bukan 33"
grep -q "timer_ready = 0" "$CNORM" || fail "tcal: timer tetap berjalan"
grep -q "timer_failed = 1" "$CNORM" || fail "tcal: kegagalan tidak dilaporkan"
grep -q "timer_failure = 2" "$CNORM" || fail "tcal: alasan bukan kegagalan PIT"
grep -q "timer_irq_ctx_seen = 0" "$CNORM" || fail "tcal: handler timer berjalan tanpa timer aktif"
grep -q "timer_if = 0" "$CNORM" || fail "tcal: IF tetap dibuka"
grep -q "idle_can_hlt = 0" "$CNORM" || fail "tcal: idle mengizinkan HLT tanpa sumber wake-up"
grep -q "idle_timer_running = 0" "$CNORM" || fail "tcal: timer dilaporkan berjalan"
grep -q "task_selftest_ran = 0" "$CNORM" || fail "tcal: uji task berjalan tanpa IF=1"
grep -q "task_demo_ok = 0" "$CNORM" || fail "tcal: demo scheduler berjalan tanpa IF=1"
grep -q "def_callback_ran = 0" "$CNORM" || fail "tcal: callback deferred berjalan tanpa IF=1"
grep -q "blk_ok = 0" "$CNORM" || fail "tcal: demo block berjalan tanpa IF=1"
grep -q "blk_blocks_total = 0" "$CNORM" || fail "tcal: ada transisi BLOCKED tanpa IF=1"
grep -q "sync_ok = 0" "$CNORM" || fail "tcal: demo sync berjalan tanpa IF=1"
grep -q "sync_skipped = 1" "$CNORM" || fail "tcal: demo sync tidak ditandai dilewati"
grep -q "ev_skipped = 1" "$CNORM" || fail "tcal: demo event tidak ditandai dilewati"
grep -q "ev_ok = 0" "$CNORM" || fail "tcal: demo event berjalan tanpa IF=1"
grep -q "ipc_skipped = 1" "$CNORM" || fail "tcal: demo IPC tidak ditandai dilewati"
grep -q "ipc_ok = 0" "$CNORM" || fail "tcal: demo IPC berjalan tanpa IF=1"
grep -q "ipc_blk_skipped = 1" "$CNORM" || fail "tcal: demo IPC blocking tidak ditandai dilewati"
grep -q "ipc_blk_ok = 0" "$CNORM" || fail "tcal: demo IPC blocking berjalan tanpa IF=1"
grep -q "ipc_stress_skipped = 1" "$CNORM" || fail "tcal: demo stress IPC tidak ditandai dilewati"
grep -q "ipc_stress_ok = 0" "$CNORM" || fail "tcal: demo stress IPC berjalan tanpa IF=1"
grep -q "lc_skipped = 1" "$CNORM" || fail "tcal: demo lifecycle tidak ditandai dilewati"
grep -q "lc_ok = 0" "$CNORM" || fail "tcal: demo lifecycle berjalan tanpa IF=1"
grep -q "sys_skipped = 1" "$CNORM" || fail "tcal: demo syscall tidak ditandai dilewati"
grep -q "sys_calls_if0 = 75" "$CNORM" || fail "tcal: syscall IF=0 tidak berjalan"
grep -q "sys_abi6_ok = 1" "$CNORM" || fail "tcal: ABI enam register argumen tidak utuh"
grep -q "sys_task_query_ok = 1" "$CNORM" || fail "tcal: query task tidak dilaporkan"
grep -q "sys_calls_if1 = 0" "$CNORM" || fail "tcal: ada syscall dengan IF=1 tanpa timer"
grep -q "sys_if_mismatch = 0" "$CNORM" || fail "tcal: syscall mengubah IF"
grep -q "sys_if0_ok = 1" "$CNORM" || fail "tcal: syscall menyalakan interrupt"
grep -q "sys_bad_frame = 0" "$CNORM" || fail "tcal: ada frame syscall yang gagal validasi"
grep -q "sys_from_isr_ok = 1" "$CNORM" || fail "tcal: probe penolakan ISR tidak konsisten"
grep -q "sys_ret_window_ticks = 0" "$CNORM" || fail "tcal: interrupt masuk tanpa timer"
grep -q "sys_rsp_repeat_bad = 0" "$CNORM" || fail "tcal: rsp drift pada return berulang"
grep -q "^  sys_ok = 1$" "$CNORM" || fail "tcal: syscall bootstrap gagal"
grep -q "pf_skipped = 1" "$CNORM" || fail "tcal: demo preemption tidak ditandai dilewati"
grep -q "pf_ok = 0" "$CNORM" || fail "tcal: demo preemption berjalan tanpa timer"
grep -q "def_ok = 0" "$CNORM" || fail "tcal: demo deferred melaporkan sukses tanpa IF=1"
grep -q "task_queued = 0" "$CNORM" || fail "tcal: ada task READY yang tak terjadwal"
grep -q "timer_pic_masked = 1" "$CNORM" || fail "tcal: PIC tidak dimask"
grep -q '^BOOTOK$' "$CNORM" || fail "tcal: BOOTOK tidak muncul"
ok "tcal: timer mati, IF=0, PIC dimask, kernel tetap BOOTOK"

# ---------------------------------------------------------------- #
# N8.3.2.1: kontrol negatif regresi balapan RAX. Slot hasil dirusak
# sebelum pop, sehingga kernel tetap BOOTOK tetapi demo syscall harus
# melaporkan kegagalan. Membuktikan assertion benar-benar bergigi.
step "syscall: kontrol negatif hasil rusak (fault injection)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_SYSCALL_RET_RAX" bash "$ROOT/build.sh" \
    > "$CI/build-scrax.log" 2>&1 \
    || { tail -20 "$CI/build-scrax.log"; fail "build sc-rax gagal"; }
SXLOG="$CI/serial-scrax.log"
SXNORM="$CI/serial-scrax.norm"
boot "$SXLOG"
sxrc=$?
sed 's/\r$//' "$SXLOG" > "$SXNORM"
[ "$sxrc" -eq 33 ] || fail "sc-rax: exit $sxrc, bukan 33 (kernel harus tetap boot)"
grep -q '^BOOTOK$' "$SXNORM" || fail "sc-rax: BOOTOK tidak muncul"
grep -q "sys_ret_window_ok = 0" "$SXNORM" || fail "sc-rax: regresi jendela return tidak mendeteksi hasil rusak"
grep -q "sys_ok = 0" "$SXNORM" || fail "sc-rax: demo syscall tetap melaporkan sukses"
ok "sc-rax: hasil rusak terdeteksi (sys_ret_window_ok=0), kernel tetap BOOTOK"

# ---------------------------------------------------------------- #
# N8.3.3.2: gerbang integritas frame. Frame dirusak (rsp+ss = 0) sebelum
# validasi; dispatcher harus menolak, memulihkan, dan kernel tetap hidup.
step "syscall: frame rusak ditolak dan dipulihkan (fault injection)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_SYSCALL_BAD_FRAME" bash "$ROOT/build.sh" \
    > "$CI/build-scbf.log" 2>&1 \
    || { tail -20 "$CI/build-scbf.log"; fail "build sc-badframe gagal"; }
BFLOG="$CI/serial-scbf.log"
BFNORM="$CI/serial-scbf.norm"
boot "$BFLOG"
bfrc=$?
sed 's/\r$//' "$BFLOG" > "$BFNORM"
[ "$bfrc" -eq 33 ] || fail "sc-badframe: exit $bfrc, bukan 33 (IRETQ memakai frame rusak?)"
grep -q '^BOOTOK$' "$BFNORM" || fail "sc-badframe: BOOTOK tidak muncul"
grep -q "sys_bad_frame_ok = 1" "$BFNORM" || fail "sc-badframe: frame rusak tidak ditolak dengan -EINVAL"
grep -q "sys_bad_frame_after_ok = 1" "$BFNORM" || fail "sc-badframe: dispatch tidak pulih setelah penolakan"
grep -q "sys_bad_frame = 1" "$BFNORM" || fail "sc-badframe: hitungan bad_frame tidak tepat satu"
grep -q "sys_rsp_repeat_bad = 0" "$BFNORM" || fail "sc-badframe: rsp drift setelah frame dipulihkan"
grep -q "sys_ok = 1" "$BFNORM" || fail "sc-badframe: demo syscall gagal"
ok "sc-badframe: frame rusak ditolak -EINVAL, field dipulihkan, kernel tetap BOOTOK"

# ---------------------------------------------------------------- #
# N8.3.3.2: kelas yang tidak dapat dipulihkan (rip non-kanonik) harus
# fail closed: #GP saat IRETQ -> exception_dispatch -> panic.
step "syscall: rip non-kanonik fail closed (fault injection)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_SYSCALL_BAD_RIP" bash "$ROOT/build.sh" \
    > "$CI/build-scbr.log" 2>&1 \
    || { tail -20 "$CI/build-scbr.log"; fail "build sc-badrip gagal"; }
BRLOG="$CI/serial-scbr.log"
BRNORM="$CI/serial-scbr.norm"
boot "$BRLOG"
brrc=$?
sed 's/\r$//' "$BRLOG" > "$BRNORM"
[ "$brrc" -eq 65 ] || fail "sc-badrip: exit $brrc, bukan 65 (harus panic, bukan melanjutkan)"
if grep -q '^BOOTOK$' "$BRNORM"; then
    fail "sc-badrip: BOOTOK muncul, kernel tidak fail closed"
fi
grep -q "sys_bad_rip_armed = 1" "$BRNORM" || fail "sc-badrip: injeksi tidak berjalan"
grep -q "#GP" "$BRNORM" || fail "sc-badrip: bukan #GP yang terjadi"
ok "sc-badrip: rip non-kanonik berakhir #GP -> panic (fail closed)"

# ---------------------------------------------------------------- #
# N8.3.3.3: kontrol negatif ABI argumen. Stub mendorong %r8 ke slot r10,
# sehingga satu dari enam register tidak lagi tiba di dispatcher. Probe
# harus gagal; membuktikan uji ABI benar-benar sensitif terhadap jalur
# assembly, bukan hanya terhadap struct C.
step "syscall: ABI argumen salah dipetakan (fault injection)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_SYSCALL_ABI_SWAP" bash "$ROOT/build.sh" \
    > "$CI/build-abiswap.log" 2>&1 \
    || { tail -20 "$CI/build-abiswap.log"; fail "build abi-swap gagal"; }
ASLOG="$CI/serial-abiswap.log"
ASNORM="$CI/serial-abiswap.norm"
boot "$ASLOG"
asrc=$?
sed 's/\r$//' "$ASLOG" > "$ASNORM"
[ "$asrc" -eq 33 ] || fail "abi-swap: exit $asrc, bukan 33"
grep -q "sys_abi6_ok = 0" "$ASNORM" || fail "abi-swap: probe ABI tidak mendeteksi register yang salah"
grep -q "sys_abi6_bad = 8" "$ASNORM" || fail "abi-swap: bitmask tidak menunjuk slot r10"
ok "abi-swap: register salah terdeteksi (sys_abi6_bad=8, sys_abi6_ok=0)"

# ---------------------------------------------------------------- #
# N8.3.3.4: penolakan ISR harus terbukti di runtime, bukan hanya di host.
# Handler timer menjalankan instruksi SYSCALL sungguhan dari konteks ISR.
step "syscall: penolakan dari konteks ISR (fault injection)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_SYSCALL_FROM_ISR" bash "$ROOT/build.sh" \
    > "$CI/build-scisr.log" 2>&1 \
    || { tail -20 "$CI/build-scisr.log"; fail "build sc-isr gagal"; }
ISRLOG="$CI/serial-scisr.log"
ISRNORM="$CI/serial-scisr.norm"
boot "$ISRLOG"
isrrc=$?
sed 's/\r$//' "$ISRLOG" > "$ISRNORM"
[ "$isrrc" -eq 33 ] || fail "sc-isr: exit $isrrc, bukan 33 (ISR tidak kembali dengan aman)"
grep -q '^BOOTOK$' "$ISRNORM" || fail "sc-isr: BOOTOK tidak muncul"
grep -q "sys_from_isr = 1" "$ISRNORM" || fail "sc-isr: dispatcher tidak melihat konteks ISR"
grep -q "sys_from_isr_delta = 1" "$ISRNORM" || fail "sc-isr: hitungan dari ISR bukan tepat satu"
grep -q "sys_isr_ret = 18446744073709551612" "$ISRNORM" || fail "sc-isr: hasil bukan -EBUSY"
grep -q "sys_from_isr_ok = 1" "$ISRNORM" || fail "sc-isr: probe penolakan ISR gagal"
grep -q "sys_in_dispatch = 0" "$ISRNORM" || fail "sc-isr: akuntansi tidak seimbang setelah penolakan"
grep -q "sys_calls = 152" "$ISRNORM" || fail "sc-isr: jumlah syscall tidak memasukkan panggilan dari ISR"
grep -q "^  sys_ok = 1$" "$ISRNORM" || fail "sc-isr: demo syscall gagal"
ok "sc-isr: SYSCALL dari ISR ditolak -EBUSY, sys_from_isr=1, ISR kembali aman"

# ---------------------------------------------------------------- #
# N8.3.3.4: sensitivitas kedua kontrol negatif. Build ini melewati
# penolakan ISR DAN gerbang integritas frame; kedua assertion harus gagal,
# membuktikan keduanya bergantung pada pemeriksaan yang dihapus.
step "syscall: sensitivitas kontrol negatif (fault injection)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_SYSCALL_FROM_ISR -DWOS_FAULT_SYSCALL_ISR_BYPASS -DWOS_FAULT_SYSCALL_BAD_FRAME -DWOS_FAULT_SYSCALL_NO_FRAME_GATE" \
    bash "$ROOT/build.sh" > "$CI/build-scbyp.log" 2>&1 \
    || { tail -20 "$CI/build-scbyp.log"; fail "build sc-bypass gagal"; }
BYPLOG="$CI/serial-scbyp.log"
BYPNORM="$CI/serial-scbyp.norm"
boot "$BYPLOG"
byprc=$?
sed 's/\r$//' "$BYPLOG" > "$BYPNORM"
[ "$byprc" -eq 33 ] || fail "sc-bypass: exit $byprc, bukan 33"
grep -q "sys_from_isr_ok = 0" "$BYPNORM" || fail "sc-bypass: bypass penolakan ISR tidak terdeteksi"
grep -q "sys_isr_ret = 0" "$BYPNORM" || fail "sc-bypass: handler tetap berjalan padahal penolakan dilewati"
grep -q "sys_bad_frame_ok = 0" "$BYPNORM" || fail "sc-bypass: bypass gerbang frame tidak terdeteksi"
grep -q "sys_bad_frame = 0" "$BYPNORM" || fail "sc-bypass: frame rusak tidak lagi dihitung"
ok "sc-bypass: tanpa penolakan ISR dan tanpa gerbang frame, kedua assertion gagal (sensitif)"

# ---------------------------------------------------------------- #
step "exception setelah IF=1 (timer berjalan)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_AFTER_TIMER" bash "$ROOT/build.sh" \
    > "$CI/build-after.log" 2>&1 \
    || { tail -20 "$CI/build-after.log"; fail "build after-timer gagal"; }
ALOG="$CI/serial-after.log"
ANORM="$CI/serial-after.norm"
boot "$ALOG"
arc=$?
sed 's/\r$//' "$ALOG" > "$ANORM"
[ "$arc" -eq 65 ] || fail "after-timer: exit $arc, bukan 65"
grep -q "timer_if = 1" "$ANORM" || fail "after-timer: fault terjadi tanpa IF aktif"
grep -q "==== EXCEPTION ====" "$ANORM" || fail "after-timer: dump exception tidak ada"
grep -q "vector   = 0x06" "$ANORM" || fail "after-timer: vektor bukan #UD"
grep -q "rip = 0x" "$ANORM" || fail "after-timer: RIP tidak dicetak"
grep -q "\[PANIC\]" "$ANORM" || fail "after-timer: panic tidak tercetak"
if grep -q '^BOOTOK$' "$ANORM"; then fail "after-timer: BOOTOK tetap tercetak"; fi
ok "after-timer: #UD saat IF=1 menghasilkan dump dan panic, tanpa BOOTOK"

# ---------------------------------------------------------------- #
# N7.6b.2.1 / V01: buktikan detektor interrupt-safety benar-benar bekerja.
# Build ini sengaja membuka jendela IF=1 di tengah jalur switch; ISR harus
# melihat task_switch_guard dan menaikkan penghitung pelanggaran.
step "context switch: detektor interrupt safety (fault injection)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_SWITCH_WINDOW" bash "$ROOT/build.sh" \
    > "$CI/build-swwin.log" 2>&1 \
    || { tail -20 "$CI/build-swwin.log"; fail "build switch-window gagal"; }
SWLOG="$CI/serial-swwin.log"
SWNORM="$CI/serial-swwin.norm"
boot "$SWLOG"
swrc=$?
sed 's/\r$//' "$SWLOG" > "$SWNORM"
[ "$swrc" -eq 33 ] || fail "switch-window: exit $swrc, bukan 33"
n_viol=$(sed -n 's/^  task_switch_violations = \([0-9]*\)$/\1/p' "$SWNORM" | tail -1)
[ -n "$n_viol" ] || fail "switch-window: penghitung pelanggaran tidak terbaca"
[ "$n_viol" -gt 0 ] || fail "switch-window: detektor tidak menangkap interrupt di tengah switch"
grep -q '^BOOTOK$' "$SWNORM" || fail "switch-window: BOOTOK tidak muncul"
ok "switch-window: detektor menangkap $n_viol interrupt di tengah switch (invarian terbukti)"

# ---------------------------------------------------------------- #
# N7.6b.2.1 / V06: task_exit() dari bootstrap harus ditolak dengan panic.
step "task_exit dari bootstrap ditolak (fault injection)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_TASK_EXIT_BOOT" bash "$ROOT/build.sh" \
    > "$CI/build-exitboot.log" 2>&1 \
    || { tail -20 "$CI/build-exitboot.log"; fail "build exit-boot gagal"; }
ELOG="$CI/serial-exitboot.log"
ENORM="$CI/serial-exitboot.norm"
boot "$ELOG"
erc=$?
sed 's/\r$//' "$ELOG" > "$ENORM"
[ "$erc" -eq 65 ] || fail "exit-boot: exit $erc, bukan 65"
grep -q "task_exit dari konteks tidak valid" "$ENORM" \
    || fail "exit-boot: pesan penolakan tidak muncul"
grep -q "\[PANIC\]" "$ENORM" || fail "exit-boot: panic tidak tercetak"
if grep -q '^BOOTOK$' "$ENORM"; then fail "exit-boot: BOOTOK tetap tercetak"; fi
ok "exit-boot: task_exit() dari bootstrap ditolak dengan panic, tanpa BOOTOK"

# ---------------------------------------------------------------- #
apic_fallback_case() {
    local name="$1" macro="$2" expect="$3"
    step "APIC fallback: $name"

    WOS_EXTRA_KERNEL_CFLAGS="-D$macro" bash "$ROOT/build.sh" \
        > "$CI/build-$name.log" 2>&1 \
        || { tail -20 "$CI/build-$name.log"; fail "$name: build gagal"; }

    local log="$CI/serial-$name.log"
    local norm="$CI/serial-$name.norm"
    boot "$log"
    local rc=$?
    sed 's/\r$//' "$log" > "$norm"

    [ "$rc" -eq 33 ] || fail "$name: exit $rc, bukan 33"
    grep -q '^BOOTOK$' "$norm" || fail "$name: BOOTOK tidak muncul"
    grep -q "$expect" "$norm" || fail "$name: '$expect' tidak ditemukan"
    grep -q "apic_ready = 0" "$norm" || fail "$name: APIC dilaporkan siap"
    grep -q "apic_fallback_pic = 1" "$norm" || fail "$name: fallback PIC tidak dilaporkan"
    grep -q "irq_pic_masked = 1" "$norm" || fail "$name: PIC tidak dimask"
    grep -q "apic_irq_global_enabled = 0" "$norm" || fail "$name: IF aktif"
    grep -q "timer_ready = 0" "$norm" || fail "$name: timer tetap dinyalakan"
    grep -q "timer_if = 0" "$norm" || fail "$name: IF aktif tanpa APIC"
    ok "$name: fallback PIC, PIC tetap dimask, BOOTOK, IF=0"
}

apic_fallback_case "apic-none" "WOS_FAULT_APIC_NONE" "apic_status = cpuid-tidak-mendukung"
apic_fallback_case "apic-mmio" "WOS_FAULT_APIC_MMIO" "apic_mmio_failed = 1"
apic_fallback_case "pat-nonuc" "WOS_FAULT_PAT_NONUC" "pat_mmio_uc = 0"

# ---------------------------------------------------------------- #
step "input keyboard (QMP send-key)"
bash "$ROOT/scripts/input-test.sh" > "$CI/input.log" 2>&1 \
    || { tail -25 "$CI/input.log"; fail "uji input keyboard gagal"; }
n_ok=$(grep -c '^  ok  ' "$CI/input.log")
ok "input: $n_ok assert lulus (karakter, modifier, backspace, enter, tab, riwayat, buffer penuh)"

# ---------------------------------------------------------------- #
step "keyboard -> IPC (QMP send-key)"
bash "$ROOT/scripts/ipc-kbd-test.sh" > "$CI/ipc-kbd.log" 2>&1 \
    || { tail -30 "$CI/ipc-kbd.log"; fail "uji keyboard -> IPC gagal"; }
n_ok=$(grep -c '^  ok  ' "$CI/ipc-kbd.log")
ok "ipc-kbd: $n_ok assert lulus (attach, drop, dua receiver BLOCKED, FIFO, EOI)"

# ---------------------------------------------------------------- #
# N7.6a: timer gagal berarti IF=0 dan tidak ada sumber wake-up. Loop harus
# tetap memakai fallback polling dan TIDAK boleh mengeksekusi HLT.
step "idle: timer gagal -> tanpa HLT, keyboard tetap polling (QMP)"
WOS_INPUT_FAULT_TCAL=1 WOS_INPUT_EXPECT=poll \
    bash "$ROOT/scripts/input-test.sh" > "$CI/input-tcal.log" 2>&1 \
    || { tail -30 "$CI/input-tcal.log"; fail "sesi keyboard tanpa timer gagal"; }
ok "$(grep -E '^  ok  ' "$CI/input-tcal.log" | tail -1 | sed 's/^  ok  //')"

# ---------------------------------------------------------------- #
step "IRQ1 gagal aktif -> fallback polling"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_IRQ1" WOS_INPUT_EXPECT=polling \
    bash "$ROOT/scripts/input-test.sh" > "$CI/input-fallback.log" 2>&1 \
    || { tail -25 "$CI/input-fallback.log"; fail "fallback polling gagal"; }
ok "$(grep -c '^  ok  ' "$CI/input-fallback.log") assert lulus (fallback polling, keyboard tetap berfungsi)"

# ---------------------------------------------------------------- #
step "konflik resource ditolak (fault injection)"
WOS_EXTRA_KERNEL_CFLAGS="-DWOS_FAULT_IRQ_CONFLICT" bash "$ROOT/build.sh" \
    > "$CI/build-conflict.log" 2>&1 \
    || { tail -20 "$CI/build-conflict.log"; fail "build konflik gagal"; }
KLOG2="$CI/serial-conflict.log"
KNORM2="$CI/serial-conflict.norm"
boot "$KLOG2"
krc2=$?
sed 's/\r$//' "$KLOG2" > "$KNORM2"
[ "$krc2" -eq 33 ] || fail "konflik: exit $krc2, bukan 33"
grep -q "irq_conflict_gsi_rejected = 1" "$KNORM2" || fail "konflik GSI tidak ditolak"
grep -q "irq_conflict_vector_rejected = 1" "$KNORM2" || fail "konflik vector tidak ditolak"
grep -q "irq_reserved_rejected = 1" "$KNORM2" || fail "vector reserved tidak ditolak"
grep -q "irq_conflict_out_null = 1" "$KNORM2" || fail "out-pointer ditulis saat penolakan"
grep -q "irq_conflict_done = 1" "$KNORM2" || fail "penanda selesai injeksi tidak ada"

# Snapshot PASCA-injeksi (prefix irqres_post), bukan snapshot sebelum injeksi.
grep -q "irqres_post\[1\] owner=i8042-kbd gsi=1 vector=0x0000000000000031 handler=1 routed=1" "$KNORM2" \
    || fail "resource keyboard berubah setelah percobaan konflik"
grep -q "irqres_post\[0\] owner=lapic-timer" "$KNORM2" \
    || fail "resource timer hilang setelah percobaan konflik"

# Bukti bahwa snapshot itu memang diambil setelah injeksi selesai.
L_DONE=$(line_of "irq_conflict_done = 1" "$KNORM2")
L_POST=$(line_of "irqres_post\[1\]" "$KNORM2")
[ -n "$L_DONE" ] && [ -n "$L_POST" ] && [ "$L_POST" -gt "$L_DONE" ] \
    || fail "snapshot pasca-injeksi tidak berada setelah penanda selesai"

grep -q "mode = interrupt" "$KNORM2" || fail "keyboard ikut mati setelah percobaan konflik"
grep -q "irq_post_unhandled = 0" "$KNORM2" || fail "ada interrupt tanpa handler setelah injeksi"
grep -q "irq_post_spurious = 0" "$KNORM2" || fail "ada spurious setelah injeksi"
grep -q '^BOOTOK$' "$KNORM2" || fail "konflik: BOOTOK tidak muncul"
ok "konflik: GSI, vector, dan vector reserved ditolak; resource pasca-injeksi utuh"

# ---------------------------------------------------------------- #
# CI tidak dapat mengirim tombol pada boot di atas (tanpa QMP, keluar di
# BOOTOK). Sesi QMP terpisah di bawah membuktikan keyboard masih melayani
# interrupt SETELAH penolakan.
step "konflik resource: keyboard tetap melayani IRQ setelah penolakan (QMP)"
WOS_INPUT_FAULT_CONFLICT=1 WOS_INPUT_EXPECT=irq \
    bash "$ROOT/scripts/input-test.sh" > "$CI/input-conflict.log" 2>&1 \
    || { tail -30 "$CI/input-conflict.log"; fail "sesi keyboard setelah konflik gagal"; }
ok "$(grep -E '^  ok  ' "$CI/input-conflict.log" | tail -1 | sed 's/^  ok  //')"

# ---------------------------------------------------------------- #
step "pulihkan build normal"
bash "$ROOT/build.sh" > "$CI/build-final.log" 2>&1 || fail "rebuild normal gagal"
ok "artefak kembali normal"

printf '\n\033[32msemua assert lulus\033[0m\n'
printf 'artefak: %s\n' "$LOG"
