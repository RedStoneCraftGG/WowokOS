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

# WOS_KEEP_BUILD=1: jangan hapus direktori objek/ESP. Semua sumber tetap
# dikompilasi ulang dan ditautkan ulang (daftar objek eksplisit), jadi artefak
# tetap sama; ini hanya menghindari penghapusan massal berulang saat CI
# menjalankan banyak build berturut-turut. Build bersih tetap default.
if [ "${WOS_KEEP_BUILD:-0}" = "1" ]; then
    mkdir -p "$OBJK" "$OBJL" "$ESP/EFI/BOOT" "$ESP/EFI/WOWOK"
else
    rm -rf "$OBJK" "$OBJL" "$ESP"
    mkdir -p "$OBJK" "$OBJL" "$ESP/EFI/BOOT" "$ESP/EFI/WOWOK"
fi

CFLAGS_COMMON=(
    -std=c11 -O2 -g
    -ffreestanding -fno-builtin -fno-stack-protector
    # N7.6b.2: context switch tidak menyimpan FPU/SIMD. Larang compiler
    # menghasilkan instruksi x87/SSE/AVX sama sekali, sehingga tidak ada state
    # vektor yang bocor antar-task.
    -mgeneral-regs-only
    -Wall -Wextra -Wno-unused-parameter
    -I"$ROOT/include"
)

KCFLAGS=(
    "${CFLAGS_COMMON[@]}"
    --target=x86_64-unknown-none
    -mno-red-zone -mcmodel=kernel -fno-pic
    -mgeneral-regs-only -mno-mmx -mno-sse -mno-80387
    -nostdlib
)
# WOS_NO_TEST_EXIT=1 dipakai saat mengambil screenshot: kernel tidak boleh
# mematikan QEMU lewat isa-debug-exit sebelum layar sempat diambil.
if [ "${WOS_NO_TEST_EXIT:-0}" != "1" ]; then
    KCFLAGS+=(-DWOS_TEST_EXIT)
fi
# Dipakai uji fault injection CI, mis. WOS_EXTRA_KERNEL_CFLAGS=-DWOS_FAULT_UD
if [ -n "${WOS_EXTRA_KERNEL_CFLAGS:-}" ]; then
    # shellcheck disable=SC2206
    KCFLAGS+=(${WOS_EXTRA_KERNEL_CFLAGS})
fi

# Stub assembly ikut diproses preprocessor, sehingga define yang sama harus
# tersedia di sana (mis. WOS_FAULT_SYSCALL_RET_RAX). Hanya flag -D yang
# diteruskan; flag -m* dan -std= tidak berlaku untuk file .S.
ASFLAGS=()
for f in ${WOS_EXTRA_KERNEL_CFLAGS:-}; do
    case "$f" in
        -D*) ASFLAGS+=("$f") ;;
    esac
done

KSRC="main console string fb terminal font8x16 acpi serial cpu gdt idt exception log panic ps2 scancode kbqueue input linein shell pmm mem paging vmm vmm_guard mmio_plan spcr heap kmem madt irq apic irqroute apic_hw pat timer timer_hw irq_dispatch irqres kwork idle task process aspace sync ipc input_ipc syscall"

echo "== kernel (N1-N4) =="
KOBJS=()
for src in $KSRC; do
    "$CC" "${KCFLAGS[@]}" -c "$ROOT/kernel/src/$src.c" -o "$OBJK/$src.o"
    KOBJS+=("$OBJK/$src.o")
    echo "   cc  kernel/$src.c"
done
for src in entry isr irq_stubs task_switch task_sentinel syscall_entry; do
    "$CC" --target=x86_64-unknown-none "${ASFLAGS[@]}" -I"$ROOT/include" -c "$ROOT/kernel/src/$src.S" -o "$OBJK/$src.o"
    KOBJS+=("$OBJK/$src.o")
    echo "   as  kernel/$src.S"
done

"$LD" -m elf_x86_64 -T "$ROOT/kernel/linker.ld" -z max-page-size=0x1000 \
      -o "$BUILD/KERNEL.ELF" "${KOBJS[@]}"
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

if [ "${WOS_SKIP_TESTS:-0}" != "1" ]; then
    HOSTCC=("$CC" --target=x86_64-w64-mingw32 -std=c11 -O1 -g -Wall -Wextra
            -Wno-unused-parameter -I"$ROOT/include")

    echo "== unit test host (renderer + terminal) =="
    "${HOSTCC[@]}" -o "$BUILD/test_render.exe" \
          "$ROOT/tests/test_render.c" \
          "$ROOT/kernel/src/fb.c" \
          "$ROOT/kernel/src/terminal.c" \
          "$ROOT/kernel/src/font8x16.c"
    echo "   ld  test_render.exe"

    echo "== unit test host (ACPI + SPCR) =="
    "${HOSTCC[@]}" -o "$BUILD/test_acpi.exe" \
          "$ROOT/tests/test_acpi.c" \
          "$ROOT/kernel/src/acpi.c" \
          "$ROOT/kernel/src/madt.c" \
          "$ROOT/kernel/src/spcr.c" \
          "$ROOT/kernel/src/mmio_plan.c" \
          "$ROOT/kernel/src/apic.c" \
          "$ROOT/kernel/src/irqroute.c" \
          "$ROOT/kernel/src/pmm.c"
    echo "   ld  test_acpi.exe"

    echo "== unit test host (dump exception) =="
    "${HOSTCC[@]}" -o "$BUILD/test_exception.exe" \
          "$ROOT/tests/test_exception.c" \
          "$ROOT/kernel/src/exception.c"
    echo "   ld  test_exception.exe"

    echo "== unit test host (decoder scancode) =="
    "${HOSTCC[@]}" -o "$BUILD/test_scancode.exe" \
          "$ROOT/tests/test_scancode.c" \
          "$ROOT/kernel/src/scancode.c"
    echo "   ld  test_scancode.exe"

    echo "== unit test host (queue keyboard) =="
    "${HOSTCC[@]}" -o "$BUILD/test_kbqueue.exe" \
          "$ROOT/tests/test_kbqueue.c" \
          "$ROOT/kernel/src/kbqueue.c"
    echo "   ld  test_kbqueue.exe"

    echo "== unit test host (PMM) =="
    "${HOSTCC[@]}" -o "$BUILD/test_pmm.exe" \
          "$ROOT/tests/test_pmm.c" \
          "$ROOT/kernel/src/pmm.c"
    echo "   ld  test_pmm.exe"

    echo "== unit test host (page table) =="
    "${HOSTCC[@]}" -o "$BUILD/test_paging.exe" \
          "$ROOT/tests/test_paging.c" \
          "$ROOT/kernel/src/paging.c"
    echo "   ld  test_paging.exe"

    echo "== unit test host (pemetaan berakar) =="
    "${HOSTCC[@]}" -o "$BUILD/test_vmm_root.exe" \
          "$ROOT/tests/test_vmm_root.c" \
          "$ROOT/kernel/src/paging.c"
    echo "   ld  test_vmm_root.exe"

    echo "== unit test host (guard VMM) =="
    "${HOSTCC[@]}" -o "$BUILD/test_vmm_guard.exe" \
          "$ROOT/tests/test_vmm_guard.c" \
          "$ROOT/kernel/src/vmm_guard.c" \
          "$ROOT/kernel/src/paging.c"
    echo "   ld  test_vmm_guard.exe"

    echo "== unit test host (rencana MMIO) =="
    "${HOSTCC[@]}" -o "$BUILD/test_mmio_plan.exe" \
          "$ROOT/tests/test_mmio_plan.c" \
          "$ROOT/kernel/src/mmio_plan.c" \
          "$ROOT/kernel/src/madt.c" \
          "$ROOT/kernel/src/apic.c" \
          "$ROOT/kernel/src/irqroute.c"
    echo "   ld  test_mmio_plan.exe"

    echo "== unit test host (alur SPCR) =="
    "${HOSTCC[@]}" -o "$BUILD/test_spcr.exe" \
          "$ROOT/tests/test_spcr.c" \
          "$ROOT/kernel/src/spcr.c" \
          "$ROOT/kernel/src/mmio_plan.c" \
          "$ROOT/kernel/src/madt.c" \
          "$ROOT/kernel/src/apic.c" \
          "$ROOT/kernel/src/irqroute.c" \
          "$ROOT/kernel/src/pmm.c"
    echo "   ld  test_spcr.exe"

    echo "== unit test host (address space) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_aspace.exe" \
          "$ROOT/tests/test_aspace.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c"
    echo "   ld  test_aspace.exe"

    echo "== unit test host (model task) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_task.exe" \
          "$ROOT/tests/test_task.c" \
          "$ROOT/kernel/src/task.c" \
          "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_task.exe"

    echo "== unit test host (guard callback task) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_task_guard.exe" \
          "$ROOT/tests/test_task_guard.c" \
          "$ROOT/kernel/src/task.c" \
          "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_task_guard.exe"

    echo "== unit test host (integrasi deferred work -> task) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_kwork_task.exe" \
          "$ROOT/tests/test_kwork_task.c" \
          "$ROOT/kernel/src/task.c" \
          "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_kwork_task.exe"

    echo "== unit test host (antrean input task) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_task_input.exe" \
          "$ROOT/tests/test_task_input.c" \
          "$ROOT/kernel/src/task.c" \
          "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_task_input.exe"

    echo "== unit test host (input -> ipc) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_input_ipc.exe" \
          "$ROOT/tests/test_input_ipc.c" \
          "$ROOT/kernel/src/input_ipc.c" \
          "$ROOT/kernel/src/ipc.c" \
          "$ROOT/kernel/src/task.c" \
          "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_input_ipc.exe"

    echo "== unit test host (ipc) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_ipc.exe" \
          "$ROOT/tests/test_ipc.c" \
          "$ROOT/kernel/src/ipc.c" \
          "$ROOT/kernel/src/task.c" \
          "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_ipc.exe"

    echo "== unit test host (mutex + semaphore) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_sync.exe" \
          "$ROOT/tests/test_sync.c" \
          "$ROOT/kernel/src/sync.c" \
          "$ROOT/kernel/src/task.c" \
          "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_sync.exe"

    echo "== unit test host (integrasi IPC + sinkronisasi) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_integration.exe" \
          "$ROOT/tests/test_integration.c" \
          "$ROOT/kernel/src/ipc.c" \
          "$ROOT/kernel/src/sync.c" \
          "$ROOT/kernel/src/task.c" \
          "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_integration.exe"

    echo "== unit test host (lifecycle task + stress slot) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_lifecycle.exe" \
          "$ROOT/tests/test_lifecycle.c" \
          "$ROOT/kernel/src/ipc.c" \
          "$ROOT/kernel/src/sync.c" \
          "$ROOT/kernel/src/task.c" \
          "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_lifecycle.exe"

    echo "== unit test host (scheduler preemptive, bookkeeping) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_preempt.exe" \
          "$ROOT/tests/test_preempt.c" \
          "$ROOT/kernel/src/sync.c" \
          "$ROOT/kernel/src/task.c" \
          "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_preempt.exe"

    echo "== unit test host (syscall) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_syscall.exe" \
          "$ROOT/tests/test_syscall.c" \
          "$ROOT/kernel/src/syscall.c"
    echo "   ld  test_syscall.exe"

    echo "== unit test host (process) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_process.exe" \
          "$ROOT/tests/test_process.c" \
          "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
          "$ROOT/kernel/src/sync.c" \
          "$ROOT/kernel/src/task.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_process.exe"

    # N8.4.2.3: varian kontrol negatif. Build ini SENGAJA gagal pada
    # assertion tertentu; CI memeriksa tanda kegagalan yang spesifik.
    for pf in NO_EXIT_HOOK CLEAR_STATUS CORRUPT_STATUS STALE_PID NO_RELEASE_STATE \
              BAD_STATE DUP_PID BAD_FLAGS BAD_TEARDOWN; do
        "${HOSTCC[@]}" -DWOS_HOST_TEST -DWOS_FAULT_PROC_$pf \
              -o "$BUILD/test_process_fault_$pf.exe" \
              "$ROOT/tests/test_process.c" \
              "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
              "$ROOT/kernel/src/sync.c" \
              "$ROOT/kernel/src/task.c" \
              "$ROOT/kernel/src/kwork.c" \
            || { echo "   ld  test_process_fault_$pf.exe GAGAL"; exit 1; }
    done
    echo "   ld  test_process_fault_*.exe (9 varian)"

    echo "== unit test host (wait queue) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_waitq.exe" \
          "$ROOT/tests/test_waitq.c" \
          "$ROOT/kernel/src/task.c" \
          "$ROOT/kernel/src/process.c" \
          "$ROOT/kernel/src/aspace.c" \
          "$ROOT/kernel/src/paging.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_waitq.exe"

    echo "== unit test host (loop idle) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_idle.exe" \
          "$ROOT/tests/test_idle.c" \
          "$ROOT/kernel/src/idle.c"
    echo "   ld  test_idle.exe"

    echo "== unit test host (work queue kernel) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_kwork.exe" \
          "$ROOT/tests/test_kwork.c" \
          "$ROOT/kernel/src/kwork.c"
    echo "   ld  test_kwork.exe"

    echo "== unit test host (registry IRQ) =="
    "${HOSTCC[@]}" -DWOS_HOST_TEST -o "$BUILD/test_irqres.exe" \
          "$ROOT/tests/test_irqres.c" \
          "$ROOT/kernel/src/irqres.c"
    echo "   ld  test_irqres.exe"

    echo "== unit test host (dispatcher IRQ) =="
    "${HOSTCC[@]}" -o "$BUILD/test_irq.exe" \
          "$ROOT/tests/test_irq.c" \
          "$ROOT/kernel/src/irq_dispatch.c"
    echo "   ld  test_irq.exe"

    echo "== unit test host (timer) =="
    "${HOSTCC[@]}" -o "$BUILD/test_timer.exe" \
          "$ROOT/tests/test_timer.c" \
          "$ROOT/kernel/src/timer.c"
    echo "   ld  test_timer.exe"

    echo "== unit test host (PAT) =="
    "${HOSTCC[@]}" -o "$BUILD/test_pat.exe" \
          "$ROOT/tests/test_pat.c" \
          "$ROOT/kernel/src/pat.c"
    echo "   ld  test_pat.exe"

    echo "== unit test host (APIC) =="
    "${HOSTCC[@]}" -o "$BUILD/test_apic.exe" \
          "$ROOT/tests/test_apic.c" \
          "$ROOT/kernel/src/apic.c" \
          "$ROOT/kernel/src/irqroute.c"
    echo "   ld  test_apic.exe"

    echo "== unit test host (heap) =="
    "${HOSTCC[@]}" -o "$BUILD/test_heap.exe" \
          "$ROOT/tests/test_heap.c" \
          "$ROOT/kernel/src/heap.c"
    echo "   ld  test_heap.exe"
fi

echo
echo "== hasil =="
ls -l "$ESP/EFI/BOOT/BOOTX64.EFI" "$ESP/EFI/WOWOK/KERNEL.ELF"
"$TC/llvm-readobj" --file-headers --program-headers "$BUILD/KERNEL.ELF" 2>/dev/null | \
    grep -E "Type:|Machine:|Entry|VirtualAddress|PhysicalAddress|FileSize|MemSize|Align" | head -30 || true
