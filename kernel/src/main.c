/*
 * WowokOS Next - kernel main (N1/N3 verification + N4 terminal)
 *
 * Tujuan tahap ini: membuktikan bahwa kernel berjalan di higher-half
 * setelah ExitBootServices dengan BootInfo yang valid, lalu mengaktifkan
 * terminal teks di atas GOP.
 */
#include <stddef.h>
#include <stdint.h>

#include "wos/acpi.h"
#include "wos/apic_hw.h"
#include "wos/bootinfo.h"
#include "wos/console.h"
#include "wos/cpu.h"
#include "wos/gdt.h"
#include "wos/heap.h"
#include "wos/idt.h"
#include "wos/kmem.h"
#include "wos/input.h"
#include "wos/idle.h"
#include "wos/io.h"
#include "wos/irq.h"
#include "wos/irq_dispatch.h"
#include "wos/irqres.h"
#include "wos/kwork.h"
#include "wos/log.h"
#include "wos/madt.h"
#include "wos/aspace.h"
#include "wos/mem.h"
#include "wos/paging.h"
#include "mmio_plan.h"
#include "spcr.h"
#include "console_spcr.h"
#include "wos/pmm.h"
#include "wos/vmm.h"
#include "wos/panic.h"
#include "wos/ps2.h"
#include "wos/shell.h"
#include "wos/string.h"
#include "wos/ipc.h"
#include "wos/sync.h"
#include "wos/syscall.h"
#include "wos/process.h"
#include "wos/task.h"
#include "wos/terminal.h"
#include "wos/timer.h"

extern uint8_t __kernel_start[];
extern uint8_t __kernel_end[];
extern uint8_t __kernel_text_start[];
extern uint8_t __kernel_rodata_start[];

static wos_cpu_t g_cpu;
static vmm_state_t g_vmm;
static apic_state_t g_apic;

#if defined(WOS_FAULT_UD) || defined(WOS_FAULT_GP) || defined(WOS_FAULT_PF)
/* Fault injection untuk CI. Dijalankan SEBELUM milestone boot ditandai,
 * sehingga panic di sini tidak mungkin diikuti BOOTOK. */
static __attribute__((noinline)) void fault_selftest(void)
{
#ifdef WOS_FAULT_UD
    klog(WOS_LOG_WARN, "fault injection: memicu #UD (ud2)");
    __asm__ volatile("ud2" ::: "memory");
#endif
#ifdef WOS_FAULT_GP
    /* Selector 0x30 berada di luar limit GDT (5 entri = 40 byte),
     * sehingga pemuatan DS dijamin memicu #GP. Memuat SS dengan selector
     * nol ternyata tidak selalu memicu #GP di QEMU. */
    klog(WOS_LOG_WARN, "fault injection: memicu #GP (muat DS dengan selector 0x30)");
    __asm__ volatile("movw $0x30, %%ax\n\tmovw %%ax, %%ds" ::: "rax", "memory");
#endif
#ifdef WOS_FAULT_PF
    klog(WOS_LOG_WARN, "fault injection: memicu #PF (tulis ke 0x0000010000000000)");
    volatile uint64_t *p = (volatile uint64_t *)(uintptr_t)0x0000010000000000ULL;
    *p = 0xDEADBEEFCAFEBABEULL;
#endif
    klog(WOS_LOG_ERROR, "fault injection tidak memicu exception (bug uji)");
}
#endif

static const char *mem_type_name(uint32_t t)
{
    switch (t) {
    case WOS_MEM_USABLE: return "usable";
    case WOS_MEM_RESERVED: return "reserved";
    case WOS_MEM_ACPI_RECLAIM: return "acpi-reclaim";
    case WOS_MEM_ACPI_NVS: return "acpi-nvs";
    case WOS_MEM_BAD: return "bad";
    case WOS_MEM_LOADER: return "loader";
    case WOS_MEM_KERNEL: return "kernel";
    case WOS_MEM_BOOTINFO: return "bootinfo";
    case WOS_MEM_FRAMEBUFFER: return "framebuffer";
    default: return "other";
    }
}

static const char *pixel_format_name(uint32_t f)
{
    switch (f) {
    case WOS_PIXEL_RGB_RESERVED_8BIT: return "rgb-reserved-8bit";
    case WOS_PIXEL_BGR_RESERVED_8BIT: return "bgr-reserved-8bit";
    case WOS_PIXEL_BIT_MASK: return "bit-mask";
    case WOS_PIXEL_BLT_ONLY: return "blt-only";
    default: return "unknown";
    }
}

static void dump_memmap(const wos_bootinfo_t *bi)
{
    const wos_memdesc_t *e = (const wos_memdesc_t *)(uintptr_t)bi->memmap_ptr;
    uint64_t usable = 0;
    uint64_t shown = 0;

    for (uint64_t i = 0; i < bi->memmap_count; i++) {
        if (e[i].type == WOS_MEM_USABLE)
            usable += e[i].length;
        if (shown < 8 && e[i].length != 0) {
            kputs("  [");
            kputdec(i);
            kputs("] base=");
            kputhex(e[i].base);
            kputs(" len=");
            kputdec(e[i].length);
            kputs(" type=");
            kputs(mem_type_name(e[i].type));
            kputs("\n");
            shown++;
        }
    }
    kputs("  (entri ditampilkan: ");
    kputdec(shown);
    kputs(" dari ");
    kputdec(bi->memmap_count);
    kputs(")\n");
    kprintf_kv("usable_bytes", usable);
}

static uint32_t rd32u(const void *p)
{
    const uint8_t *b = (const uint8_t *)p;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) |
           ((uint32_t)b[3] << 24);
}

static void dump_madt(const madt_info_t *m)
{
    kputs("\n-- madt --\n");
    kprintf_kh("madt_lapic_address", m->local_apic_address);
    kprintf_kh("madt_flags", m->flags);
    kprintf_kv("madt_lapic_count", (uint64_t)m->lapic_count);
    kprintf_kv("madt_ioapic_count", (uint64_t)m->ioapic_count);
    kprintf_kv("madt_iso_count", (uint64_t)m->iso_count);
    kprintf_kv("madt_unknown_entries", m->unknown_entries);
    kprintf_kv("madt_address_overridden", m->address_overridden ? 1 : 0);

    for (int i = 0; i < m->lapic_count; i++) {
        kputs("  lapic[");
        kputdec((uint64_t)i);
        kputs("] processor=");
        kputdec(m->lapic[i].processor_id);
        kputs(" apic_id=");
        kputdec(m->lapic[i].apic_id);
        kputs(" flags=");
        kputhex(m->lapic[i].flags);
        kputs("\n");
    }
    for (int i = 0; i < m->ioapic_count; i++) {
        kputs("  ioapic[");
        kputdec((uint64_t)i);
        kputs("] id=");
        kputdec(m->ioapic[i].id);
        kputs(" addr=");
        kputhex(m->ioapic[i].address);
        kputs(" gsi_base=");
        kputdec(m->ioapic[i].gsi_base);
        kputs("\n");
    }
    for (int i = 0; i < m->iso_count; i++) {
        const madt_iso_t *s = &m->iso[i];
        kputs("  iso[");
        kputdec((uint64_t)i);
        kputs("] irq=");
        kputdec(s->source);
        kputs(" gsi=");
        kputdec(s->gsi);
        kputs(" polarity=");
        kputs(madt_polarity_name(s->polarity));
        kputs(" trigger=");
        kputs(madt_trigger_name(s->trigger));
        kputs("\n");
    }
}

static void dump_input(int ready, int timer_running)
{
    kputs("\n-- input --\n");
    kputs("  controller_i8042 = ");
    kputs(input_controller_present() ? "ada" : "tidak ada");
    kputs("\n  keyboard = ");
    kputs(ready ? "siap" : "tidak tersedia");
    kputs("\n  scancode_set = ");
    if (ready)
        kputdec(input_scancode_set());
    else
        kputs("-");
    kputs("\n  mode = ");
    if (input_mode() == WOS_INPUT_MODE_IRQ) {
        kputs("interrupt (IRQ1 -> vektor ");
        kputhex(input_irq_vector());
        kputs(", GSI 1, redirection 1)");
    } else {
        kputs("polling (IRQ1 nonaktif, ");
        if (timer_running)
            kputs("LAPIC timer aktif, IF=1)");
        else
            kputs("IF=0)");
    }
    kputs("\n");

    int irq1 = 0, irq12 = 0;
    if (input_irq_bits(&irq1, &irq12)) {
        kprintf_kv("i8042_irq1", irq1 ? 1 : 0);
        kprintf_kv("i8042_irq12", irq12 ? 1 : 0);
    }
    kprintf_kv("input_irq_lock_ok", input_lock_ok() ? 1 : 0);
}

static void dump_irqres_named(const char *suffix)
{
    kputs("\n-- irq resources --\n");
    for (int i = 0; i < WOS_IRQRES_MAX; i++) {
        const irqres_t *r = irqres_slot(i);
        if (r == 0)
            continue;
        kputs("  irqres");
        kputs(suffix);
        kputs("[");
        kputdec((uint64_t)i);
        kputs("] owner=");
        kputs(r->owner);
        kputs(" gsi=");
        if (r->gsi == WOS_IRQRES_NO_GSI)
            kputs("-");
        else
            kputdec(r->gsi);
        kputs(" vector=");
        kputhex(r->vector);
        kputs(" handler=");
        kputdec(r->handler_attached ? 1 : 0);
        kputs(" routed=");
        kputdec(r->routed ? 1 : 0);
        kputs("\n");
    }
    kprintf_kv("irq_route_failures", irqres_route_failures());
}

static void dump_irqres(void)
{
    dump_irqres_named("");
}

static void dump_kwork(void)
{
    kwork_stats_t st;
    kwork_get_stats(&st);

    kputs("\n-- kwork --\n");
    kprintf_kv("kwork_capacity", KWORK_QUEUE_CAPACITY);
    kprintf_kv("kwork_budget", KWORK_DEFAULT_BUDGET);
    kprintf_kv("kwork_scheduled", st.scheduled);
    kprintf_kv("kwork_executed", st.executed);
    kprintf_kv("kwork_pending", st.pending);
    kprintf_kv("kwork_high_watermark", st.high_watermark);
    kprintf_kv("kwork_rejected_full", st.rejected_full);
    kprintf_kv("kwork_rejected_invalid", st.rejected_invalid);
    kprintf_kv("kwork_in_interrupt", irq_in_interrupt_context() ? 1 : 0);
}

static void dump_idle(void)
{
    idle_stats_t st;
    idle_get_stats(&st);

    int if_on = irq_interrupts_enabled() ? 1 : 0;
    int timer_on = timer_running() ? 1 : 0;
    int pending = kwork_pending() ? 1 : 0;
    int in_isr = irq_in_interrupt_context() ? 1 : 0;

    kputs("\n-- idle --\n");
    kprintf_kv("idle_if_enabled", if_on);
    kprintf_kv("idle_timer_running", timer_on);
    kprintf_kv("idle_work_pending", pending);
    kprintf_kv("idle_in_interrupt", in_isr);
    kprintf_kv("idle_can_hlt", idle_decide(if_on, timer_on, pending, in_isr));
    kprintf_kv("idle_hlt_count", st.hlt_count);
    kprintf_kv("idle_wakeup_count", st.wakeup_count);
    kprintf_kv("idle_poll_fallback_count", st.poll_fallback_count);
    kprintf_kv("idle_if_invalid_count", st.if_invalid_count);
}

/* --- N7.6b.3: demo round-robin tiga task --- */

typedef struct {
    char label;
    int iterations;
    int ran;
} task_demo_ctx_t;

static void task_demo_entry(void *arg)
{
    task_demo_ctx_t *c = (task_demo_ctx_t *)arg;

    for (int i = 0; i < c->iterations; i++) {
        kputs("[task] ");
        kputc(c->label);
        kputdec((uint64_t)(i + 1));
        kputs("\n");
        c->ran++;
        (void)task_yield();
    }
}

static int g_demo_ok;
static int g_demo_callee_ok;
static int g_demo_slices;
static int g_demo_ran_a;
static int g_demo_ran_b;
static int g_demo_ran_c;

static void task_demo(void)
{
    /* Tanpa IF=1 tidak ada context switch yang sah; jangan tinggalkan task
     * READY yang tak akan pernah dijadwalkan (mis. build tcal). */
    if (!irq_interrupts_enabled() || irq_in_interrupt_context()) {
        g_demo_ok = 0;
        return;
    }

    task_demo_ctx_t a = { 'A', 3, 0 };
    task_demo_ctx_t b = { 'B', 3, 0 };
    task_demo_ctx_t c = { 'C', 3, 0 };

    wos_task_id_t ia = task_create("demo-a", task_demo_entry, &a, WOS_TASK_STACK_MIN);
    wos_task_id_t ib = task_create("demo-b", task_demo_entry, &b, WOS_TASK_STACK_MIN);
    wos_task_id_t ic = task_create("demo-c", task_demo_entry, &c, WOS_TASK_STACK_MIN);
    if (ia == 0 || ib == 0 || ic == 0) {
        g_demo_ok = 0;
        return;
    }

    /* S13: nilai callee-saved bootstrap harus selamat melewati banyak yield. */
    register uint64_t d12 __asm__("r12") = 0x1212121212121212ull;
    register uint64_t d13 __asm__("r13") = 0x1313131313131313ull;
    register uint64_t d14 __asm__("r14") = 0x1414141414141414ull;
    register uint64_t d15 __asm__("r15") = 0x1515151515151515ull;
    __asm__ volatile("" : "+r"(d12), "+r"(d13), "+r"(d14), "+r"(d15));

    /* Bootstrap menjalankan satu slice per panggilan sampai queue kosong. */
    int slices = 0;
    while (task_dispatch() && slices < 64)
        slices++;

    __asm__ volatile("" : "+r"(d12), "+r"(d13), "+r"(d14), "+r"(d15));
    g_demo_callee_ok = (d12 == 0x1212121212121212ull &&
                        d13 == 0x1313131313131313ull &&
                        d14 == 0x1414141414141414ull &&
                        d15 == 0x1515151515151515ull)
                           ? 1
                           : 0;

    g_demo_slices = slices;
    g_demo_ran_a = a.ran;
    g_demo_ran_b = b.ran;
    g_demo_ran_c = c.ran;
    g_demo_ok = (a.ran == 3 && b.ran == 3 && c.ran == 3 &&
                 ia != ib && ib != ic && ia != ic &&
                 g_demo_callee_ok == 1 && task_ready_count() == 0)
                    ? 1
                    : 0;
}

/* --- N7.6c.3: deferred work -> task --- */

typedef struct {
    char label;
    int iterations;
    int ran;
} def_task_ctx_t;

static def_task_ctx_t g_def_d = { 'D', 2, 0 };
static def_task_ctx_t g_def_e = { 'E', 2, 0 };

static int g_def_cb_ran;
static int g_def_cb_in_callback;
static int g_def_cb_after_in_callback;
static int g_def_cb_run_ret;
static int g_def_cb_created;
static int g_def_cb_ready_at_end;
static int g_def_cb_ran_at_end;
static int g_def_cb_finished;
static int g_def_ran_before_cb_done;
static int g_def_slices;
static int g_def_bootstrap_after;
static int g_def_ran_in_task_ctx;
static int g_def_reaped;
static uint32_t g_def_queued_after;
static uint32_t g_def_used_after;
static uint64_t g_def_stack_after;
static int g_def_invariants;
static uint64_t g_def_heap_before;
static uint64_t g_def_heap_peak;
static uint64_t g_def_heap_after;
static int g_def_heap_same;
static int g_def_ok;

static void def_task_entry(void *arg)
{
    def_task_ctx_t *c = (def_task_ctx_t *)arg;

    /* Task benar-benar berjalan di konteks task, bukan di callback. */
    if (task_current_id() != 0)
        g_def_ran_in_task_ctx = 1;

    for (int i = 0; i < c->iterations; i++) {
        kputs("[task] ");
        kputc(c->label);
        kputdec((uint64_t)(i + 1));
        kputs("\n");
        c->ran++;
        (void)task_yield();
    }
}

/*
 * Callback deferred: satu-satunya operasi scheduler yang diizinkan adalah
 * task_create(). Tidak ada dispatch/run_once/yield/exit/reap di sini — task
 * yang dibuat tetap READY sampai bootstrap mengambilnya.
 */
static void def_work_callback(void *ctx)
{
    (void)ctx;

    g_def_cb_ran = 1;
    g_def_cb_in_callback = kwork_in_callback();
    kputs("[kwork] deferred: callback mulai\n");

    wos_task_id_t d = task_create("def-d", def_task_entry, &g_def_d,
                                  WOS_TASK_STACK_MIN);
    wos_task_id_t e = task_create("def-e", def_task_entry, &g_def_e,
                                  WOS_TASK_STACK_MIN);
    g_def_cb_created = (d != 0 && e != 0) ? 1 : 0;

    /* Bukti stack task benar-benar teralokasi saat callback berjalan; nilai
     * ini dibandingkan dengan heap setelah reclamation. */
    {
        uint64_t free_bytes = 0;
        uint64_t blocks = 0;
        if (kheap_ready())
            (void)heap_check(kheap(), &g_def_heap_peak, &free_bytes, &blocks);
    }

    /* Bukti tidak ada eksekusi di dalam callback: keduanya masih READY dan
     * belum satu slice pun berjalan. */
    g_def_cb_ready_at_end = (int)task_ready_count();
    g_def_cb_ran_at_end = g_def_d.ran + g_def_e.ran;

    kputs("[kwork] deferred: callback selesai, 2 task READY\n");
    g_def_cb_finished = 1;
}

static void dump_deferred(void)
{
    kputs("\n-- deferred work -> task --\n");
    kprintf_kv("def_callback_ran", g_def_cb_ran);
    kprintf_kv("def_callback_in_callback", g_def_cb_in_callback);
    kprintf_kv("def_callback_after_in_callback", g_def_cb_after_in_callback);
    kprintf_kv("def_callback_run_ret", g_def_cb_run_ret);
    kprintf_kv("def_callback_created", g_def_cb_created);
    kprintf_kv("def_callback_ready_at_end", g_def_cb_ready_at_end);
    kprintf_kv("def_callback_ran_at_end", g_def_cb_ran_at_end);
    kprintf_kv("def_callback_finished", g_def_cb_finished);
    kprintf_kv("def_ran_before_callback_done", g_def_ran_before_cb_done);
    kprintf_kv("def_task_ran_d", g_def_d.ran);
    kprintf_kv("def_task_ran_e", g_def_e.ran);
    kprintf_kv("def_task_ran_in_task_ctx", g_def_ran_in_task_ctx);
    kprintf_kv("def_slices", g_def_slices);
    kprintf_kv("def_bootstrap_after_dispatch", g_def_bootstrap_after);
    kprintf_kv("def_reaped", g_def_reaped);
    kprintf_kv("def_queued_after", g_def_queued_after);
    kprintf_kv("def_used_after", g_def_used_after);
    kprintf_kv("def_stack_bytes_after", g_def_stack_after);
    kprintf_kv("def_invariants", g_def_invariants);
    kprintf_kh("def_heap_before", g_def_heap_before);
    kprintf_kh("def_heap_peak", g_def_heap_peak);
    kprintf_kh("def_heap_after", g_def_heap_after);
    kprintf_kv("def_heap_same", g_def_heap_same);
    kprintf_kv("def_ok", g_def_ok);
}

/*
 * Demonstrasi jalur nyata: kwork_schedule() -> callback -> task_create() ->
 * bootstrap task_dispatch() -> yield/exit -> reap. Dijalankan setelah dump
 * boot supaya snapshot N7.5f ("belum ada callback sebelum loop utama") tetap
 * sah pada titik cetaknya.
 */
static void task_demo_deferred(void)
{
    if (!irq_interrupts_enabled() || irq_in_interrupt_context()) {
        g_def_ok = 0;
        return;
    }

    uint64_t free_bytes = 0;
    uint64_t blocks = 0;
    if (kheap_ready())
        (void)heap_check(kheap(), &g_def_heap_before, &free_bytes, &blocks);

    wos_task_stats_t before;
    task_get_stats(&before);

    if (!kwork_schedule(def_work_callback, 0)) {
        g_def_ok = 0;
        return;
    }

    /* Worker menjalankan callback di konteks normal; tidak ada task yang
     * dijalankan di dalamnya. */
    g_def_cb_run_ret = (int)kwork_run(1);
    g_def_cb_after_in_callback = kwork_in_callback();

    /* Bootstrap pemilik dispatch: satu slice per panggilan. Bila dispatch
     * kembali dengan task aktif, berarti ada dispatch bersarang. */
    int slices = 0;
    int boot_ok = 1;
    while (task_dispatch() && slices < 64) {
        slices++;
        if (task_current_id() != 0)
            boot_ok = 0;
        if (!g_def_cb_finished)
            g_def_ran_before_cb_done = 1;
    }

    wos_task_stats_t after;
    task_get_stats(&after);
    g_def_slices = slices;
    g_def_bootstrap_after = boot_ok;
    g_def_reaped = (int)(after.reaped - before.reaped);
    g_def_queued_after = after.queued;
    g_def_used_after = after.used;
    g_def_stack_after = after.stack_bytes;
    g_def_invariants = task_check_invariants();

    if (kheap_ready())
        (void)heap_check(kheap(), &g_def_heap_after, &free_bytes, &blocks);
    g_def_heap_same = (g_def_heap_before == g_def_heap_after) ? 1 : 0;

    g_def_ok = (g_def_cb_ran == 1 && g_def_cb_in_callback == 1 &&
                g_def_cb_after_in_callback == 0 && g_def_cb_run_ret == 1 &&
                g_def_cb_created == 1 && g_def_cb_ready_at_end == 2 &&
                g_def_cb_ran_at_end == 0 && g_def_cb_finished == 1 &&
                g_def_ran_before_cb_done == 0 && g_def_d.ran == 2 &&
                g_def_e.ran == 2 && g_def_ran_in_task_ctx == 1 &&
                g_def_slices == 6 && g_def_bootstrap_after == 1 &&
                g_def_reaped == 2 && g_def_queued_after == 0 &&
                g_def_used_after == 0 && g_def_stack_after == 0 &&
                g_def_invariants == 0 && g_def_heap_same == 1 &&
                (g_def_heap_peak - g_def_heap_before >=
                 2ull * (uint64_t)WOS_TASK_STACK_MIN))
                   ? 1
                   : 0;
}

/* --- N7.7.2: block/wake demo --- */

static wos_waitq_t g_blk_wq_simple;
static wos_waitq_t g_blk_wq_reblock;
static wos_waitq_t g_blk_wq_isr;

static volatile int g_blk_flag_simple;
static volatile int g_blk_count_reblock;
static volatile int g_blk_flag_isr;

static int g_blk_init_ok;
static int g_blk_simple_blocks;
static int g_blk_simple_wakes;
static int g_blk_simple_ran;
static int g_blk_simple_if_before;
static int g_blk_simple_if_after;
static int g_blk_reblock_ran;
static int g_blk_isr_blocks;
static int g_blk_isr_ran;
static int g_blk_isr_if_after;
static int g_blk_isr_state;
static int g_blk_slices;
static int g_blk_invariants;
static uint32_t g_blk_queued_after;
static uint32_t g_blk_used_after;
static uint64_t g_blk_stack_after;
static uint64_t g_blk_blocks_total;
static uint64_t g_blk_switch_violations;
static uint64_t g_blk_hlt_before;
static uint64_t g_blk_hlt_after;
static int g_blk_hlt_ok;
static int g_blk_ok;

static wos_task_id_t g_blk_isr_id;

static int blk_pred_simple(void *arg)
{
    (void)arg;
    return g_blk_flag_simple != 0;
}

static int blk_pred_reblock(void *arg)
{
    (void)arg;
    return g_blk_count_reblock >= 2;
}

static int blk_pred_isr(void *arg)
{
    (void)arg;
    return g_blk_flag_isr != 0;
}

static void blk_wait_simple(void *arg)
{
    (void)arg;
    g_blk_simple_if_before = irq_interrupts_enabled();
    g_blk_simple_blocks++;
    (void)task_wait_on(&g_blk_wq_simple, blk_pred_simple, 0);
    g_blk_simple_if_after = irq_interrupts_enabled();
    g_blk_simple_ran++;
}

static void blk_wake_simple(void *arg)
{
    (void)arg;
    g_blk_flag_simple = 1;
    g_blk_simple_wakes = task_wake_all(&g_blk_wq_simple);
}

static void blk_wait_reblock(void *arg)
{
    (void)arg;
    (void)task_wait_on(&g_blk_wq_reblock, blk_pred_reblock, 0);
    g_blk_reblock_ran++;
}

static void blk_wake_reblock(void *arg)
{
    (void)arg;
    /* Wake pertama: predikat masih false -> waiter harus block lagi. */
    g_blk_count_reblock = 1;
    (void)task_wake_all(&g_blk_wq_reblock);
    (void)task_yield();
    /* Wake kedua: predikat benar. */
    g_blk_count_reblock = 2;
    (void)task_wake_all(&g_blk_wq_reblock);
}

static void blk_wait_isr(void *arg)
{
    (void)arg;
    g_blk_isr_blocks++;
    g_blk_isr_id = task_current_id();
    (void)task_wait_on(&g_blk_wq_isr, blk_pred_isr, 0);
    g_blk_isr_if_after = irq_interrupts_enabled();
    g_blk_isr_ran++;
}

static void blk_arm_isr(void *arg)
{
    (void)arg;
    g_blk_flag_isr = 1;
    task_demo_arm_isr_wake(g_blk_isr_id, 0);
}

static int blk_run_pair(const char *n1, wos_task_entry_t e1, const char *n2,
                        wos_task_entry_t e2, int max_slices)
{
    wos_task_id_t a = task_create(n1, e1, 0, WOS_TASK_STACK_MIN);
    wos_task_id_t b = task_create(n2, e2, 0, WOS_TASK_STACK_MIN);
    if (a == 0 || b == 0)
        return -1;

    int slices = 0;
    while (slices < max_slices && task_dispatch())
        slices++;
    return slices;
}

static void dump_block(void)
{
    kputs("\n-- block/wake --\n");
    kprintf_kv("blk_waitq_init_ok", g_blk_init_ok);
    kprintf_kv("blk_simple_blocks", g_blk_simple_blocks);
    kprintf_kv("blk_simple_wakes", g_blk_simple_wakes);
    kprintf_kv("blk_simple_ran", g_blk_simple_ran);
    kprintf_kv("blk_simple_if_before", g_blk_simple_if_before);
    kprintf_kv("blk_simple_if_after", g_blk_simple_if_after);
    kprintf_kv("blk_reblock_ran", g_blk_reblock_ran);
    kprintf_kv("blk_isr_blocks", g_blk_isr_blocks);
    kprintf_kv("blk_isr_ran", g_blk_isr_ran);
    kprintf_kv("blk_isr_if_after", g_blk_isr_if_after);
    kprintf_kv("blk_isr_wake_state", g_blk_isr_state);
    kprintf_kv("blk_slices", g_blk_slices);
    kprintf_kv("blk_blocks_total", g_blk_blocks_total);
    kprintf_kv("blk_hlt_during_block", g_blk_hlt_after - g_blk_hlt_before);
    kprintf_kv("blk_hlt_ok", g_blk_hlt_ok);
    kprintf_kv("blk_queued_after", g_blk_queued_after);
    kprintf_kv("blk_used_after", g_blk_used_after);
    kprintf_kv("blk_stack_bytes_after", g_blk_stack_after);
    kprintf_kv("blk_invariants", g_blk_invariants);
    kprintf_kv("blk_wq_corruption", task_waitq_corruption());
    kprintf_kv("blk_switch_contract_errors", task_switch_contract_errors());
    kprintf_kv("blk_switch_violations", g_blk_switch_violations);
    kprintf_kv("blk_ok", g_blk_ok);
}

static void task_demo_block(void)
{
    if (!irq_interrupts_enabled() || irq_in_interrupt_context()) {
        g_blk_ok = 0;
        return;
    }

    wos_task_stats_t before;
    task_get_stats(&before);

    g_blk_init_ok = (wos_waitq_init(&g_blk_wq_simple) &&
                     wos_waitq_init(&g_blk_wq_reblock) &&
                     wos_waitq_init(&g_blk_wq_isr))
                        ? 1
                        : 0;

    /* Pasangan 1: block sederhana, wake_all dari task lain. */
    int s1 = blk_run_pair("blk-w1", blk_wait_simple, "blk-k1", blk_wake_simple,
                          16);
    /* Pasangan 2: wake pertama spurious, waiter harus block lagi. */
    int s2 = blk_run_pair("blk-w2", blk_wait_reblock, "blk-k2",
                          blk_wake_reblock, 24);
    /* Pasangan 3: waiter block, task lain meng-arm ISR timer lalu keluar. */
    int s3 = blk_run_pair("blk-w3", blk_wait_isr, "blk-k3", blk_arm_isr, 16);

    g_blk_slices = s1 + s2 + s3;

    /* Semua task lain sudah selesai; hanya blk-w3 yang BLOCKED. HLT harus
     * dapat berjalan, dan wake dari ISR timer yang membangunkan task. */
    idle_stats_t is0;
    idle_get_stats(&is0);
    g_blk_hlt_before = is0.hlt_count;

    /*
     * N8.4.3.3: idle_step() dijalankan LEBIH DULU, bukan sebagai syarat loop.
     * Bila wake ISR kebetulan sudah terjadi sebelum jendela pengukuran dibuka
     * (bergantung fase tick), versi lama tidak pernah memanggil idle_step()
     * sama sekali sehingga CPU tidak pernah diberi kesempatan HLT dan
     * assertion gagal karena alasan yang salah. Urutan ini tidak melemahkan
     * apa pun: hlt_count tetap harus naik.
     */
    int spins = 0;
    for (;;) {
        (void)idle_step();
        if (g_blk_isr_ran != 0 || spins >= 20000)
            break;
        (void)task_dispatch();
        spins++;
    }

    idle_stats_t is1;
    idle_get_stats(&is1);
    g_blk_hlt_after = is1.hlt_count;
    g_blk_hlt_ok = (g_blk_hlt_after > g_blk_hlt_before) ? 1 : 0;
    g_blk_isr_state = task_demo_isr_wake_state();

    wos_task_stats_t after;
    task_get_stats(&after);
    g_blk_blocks_total = after.blocks - before.blocks;
    g_blk_switch_violations = after.switch_violations;
    g_blk_queued_after = after.queued;
    g_blk_used_after = after.used;
    g_blk_stack_after = after.stack_bytes;
    g_blk_invariants = task_check_invariants();

    g_blk_ok = (g_blk_init_ok == 1 && g_blk_simple_blocks == 1 &&
                g_blk_simple_wakes == 1 && g_blk_simple_ran == 1 &&
                g_blk_simple_if_before == 1 && g_blk_simple_if_after == 1 &&
                g_blk_reblock_ran == 1 && g_blk_isr_blocks == 1 &&
                g_blk_isr_ran == 1 && g_blk_isr_if_after == 1 &&
                g_blk_isr_state == 1 && g_blk_blocks_total == 4 &&
                g_blk_hlt_ok == 1 && g_blk_queued_after == 0 &&
                g_blk_used_after == 0 && g_blk_stack_after == 0 &&
                g_blk_invariants == 0 && g_blk_switch_violations == 0 &&
                task_waitq_corruption() == 0 &&
                task_switch_contract_errors() == 0)
                   ? 1
                   : 0;
}

/* --- N7.7.3.2: mutex + semaphore demo --- */

static wos_mutex_t g_sync_mutex;
static wos_sem_t g_sync_sem;
static wos_sem_t g_sync_isr_sem;

static volatile uint32_t g_sync_counter;
static volatile uint32_t g_sync_locks;
static volatile uint32_t g_sync_consumed;
static volatile int g_sync_isr_ran;

static int g_sync_init_ok;
static int g_sync_skipped;
static int g_sync_waiter_blocked;
static int g_sync_hlt_ok;
static int g_sync_isr_state;
static int g_sync_mutex_audit;
static int g_sync_sem_audit;
static int g_sync_invariants;
static int g_sync_ok;
static uint64_t g_sync_hlt_before;
static uint64_t g_sync_hlt_after;
static uint32_t g_sync_sem_left;

/* Mutex melindungi counter; yield di dalam CS memaksa kontensi nyata. */
static void sync_mutex_task(void *arg)
{
    (void)arg;
    for (int i = 0; i < 4; i++) {
        (void)wos_mutex_lock(&g_sync_mutex);
        g_sync_counter++;
        g_sync_locks++;
        (void)task_yield();
        (void)wos_mutex_unlock(&g_sync_mutex);
    }
}

static void sync_producer(void *arg)
{
    (void)arg;
    for (int i = 0; i < 4; i++) {
        (void)wos_sem_post(&g_sync_sem);
        (void)task_yield();
    }
}

static void sync_consumer(void *arg)
{
    (void)arg;
    for (int i = 0; i < 4; i++) {
        (void)wos_sem_wait(&g_sync_sem);
        g_sync_consumed++;
        (void)task_yield();
    }
}

static void sync_isr_waiter(void *arg)
{
    (void)arg;
    if (wos_sem_wait(&g_sync_isr_sem))
        g_sync_isr_ran = 1;
}

static void sync_isr_arm(void *arg)
{
    (void)arg;
    /* Target dua tick ke depan: menjamin minimal satu HLT terjadi setelah
     * arm dan sebelum post, sehingga pengukuran HLT deterministik. */
    wos_sem_demo_arm_isr_post(&g_sync_isr_sem, timer_ticks() + 2);
}

static int sync_run_until_idle(int max_slices)
{
    int n = 0;
    while (n < max_slices && task_dispatch())
        n++;
    return n;
}

static void dump_sync(void)
{
    kputs("\n-- sync (mutex + semaphore) --\n");
    kprintf_kv("sync_init_ok", g_sync_init_ok);
    kprintf_kv("sync_skipped", g_sync_skipped);
    kprintf_kv("sync_mutex_total", g_sync_counter);
    kprintf_kv("sync_mutex_locks", g_sync_locks);
    kprintf_kv("sync_mutex_contention", g_sync_mutex.contentions);
    kprintf_kv("sync_sem_consumed", g_sync_consumed);
    kprintf_kv("sync_sem_left", g_sync_sem_left);
    kprintf_kv("sync_sem_posts", g_sync_sem.posts);
    kprintf_kv("sync_sem_waits", g_sync_sem.waits);
    kprintf_kv("sync_sem_overflows", g_sync_sem.overflows);
    kprintf_kv("sync_isr_post_state", g_sync_isr_state);
    kprintf_kv("sync_isr_ran", g_sync_isr_ran);
    kprintf_kv("sync_waiter_blocked", g_sync_waiter_blocked);
    kprintf_kv("sync_hlt_during_wait", g_sync_hlt_after - g_sync_hlt_before);
    kprintf_kv("sync_hlt_ok", g_sync_hlt_ok);
    kprintf_kv("sync_mutex_audit", g_sync_mutex_audit);
    kprintf_kv("sync_sem_audit", g_sync_sem_audit);
    kprintf_kv("sync_invariants", g_sync_invariants);
    kprintf_kv("sync_ok", g_sync_ok);
}

static void task_demo_sync(void)
{
    if (!irq_interrupts_enabled() || irq_in_interrupt_context()) {
        /* Demo sengaja dilewati: lingkungan tidak menyediakan IF/timer.
         * Dibedakan dari kegagalan init lewat sync_skipped. */
        g_sync_skipped = 1;
        g_sync_ok = 0;
        return;
    }
    g_sync_skipped = 0;

    g_sync_init_ok = (wos_mutex_init(&g_sync_mutex) &&
                      wos_sem_init(&g_sync_sem, 0, 8) &&
                      wos_sem_init(&g_sync_isr_sem, 0, 4))
                         ? 1
                         : 0;
    if (!g_sync_init_ok) {
        g_sync_ok = 0;
        return;
    }

    /* 1: mutex melindungi counter, 3 task x 4 increment. */
    wos_task_id_t t1 = task_create("sync-m1", sync_mutex_task, 0, WOS_TASK_STACK_MIN);
    wos_task_id_t t2 = task_create("sync-m2", sync_mutex_task, 0, WOS_TASK_STACK_MIN);
    wos_task_id_t t3 = task_create("sync-m3", sync_mutex_task, 0, WOS_TASK_STACK_MIN);
    if (t1 == 0 || t2 == 0 || t3 == 0) {
        g_sync_ok = 0;
        return;
    }
    (void)sync_run_until_idle(512);

    /* 2: producer/consumer counting semaphore. */
    wos_task_id_t p1 = task_create("sync-p", sync_producer, 0, WOS_TASK_STACK_MIN);
    wos_task_id_t c1 = task_create("sync-c", sync_consumer, 0, WOS_TASK_STACK_MIN);
    if (p1 == 0 || c1 == 0) {
        g_sync_ok = 0;
        return;
    }
    (void)sync_run_until_idle(512);
    g_sync_sem_left = g_sync_sem.count;

    /* 3: post dari ISR timer. Waiter HARUS sudah BLOCKED sebelum ISR
     * di-arm, supaya wake-up dan HLT diukur pada kondisi yang pasti. */
    wos_task_id_t w = task_create("sync-w", sync_isr_waiter, 0, WOS_TASK_STACK_MIN);
    if (w == 0) {
        g_sync_ok = 0;
        return;
    }
    (void)sync_run_until_idle(8); /* W memblokir; tidak ada task READY */

    wos_task_info_t wi;
    g_sync_waiter_blocked =
        (task_get_info(w, &wi) && wi.state == WOS_TASK_BLOCKED &&
         g_sync_isr_sem.wq.count == 1)
            ? 1
            : 0;

    idle_stats_t is0;
    idle_get_stats(&is0);
    g_sync_hlt_before = is0.hlt_count;

    wos_task_id_t a = task_create("sync-a", sync_isr_arm, 0, WOS_TASK_STACK_MIN);
    if (a == 0) {
        g_sync_ok = 0;
        return;
    }
    (void)sync_run_until_idle(8); /* A meng-arm ISR lalu keluar */

    int spins = 0;
    while (!g_sync_isr_ran && spins < 20000) {
        (void)idle_step();
        (void)task_dispatch();
        spins++;
    }

    idle_stats_t is1;
    idle_get_stats(&is1);
    g_sync_hlt_after = is1.hlt_count;
    g_sync_hlt_ok = (g_sync_hlt_after > g_sync_hlt_before) ? 1 : 0;
    g_sync_isr_state = wos_sem_demo_isr_state();

    g_sync_mutex_audit = wos_mutex_audit(&g_sync_mutex);
    g_sync_sem_audit = wos_sem_audit(&g_sync_sem);
    g_sync_invariants = task_check_invariants();

    g_sync_ok = (g_sync_counter == 12 && g_sync_locks == 12 &&
                 g_sync_mutex.owner == 0 && g_sync_mutex.wq.count == 0 &&
                 g_sync_consumed == 4 && g_sync_sem_left == 0 &&
                 g_sync_sem.count == 0 && g_sync_sem.overflows == 0 &&
                 g_sync_isr_state == 1 && g_sync_isr_ran == 1 &&
                 g_sync_skipped == 0 && g_sync_waiter_blocked == 1 &&
                 g_sync_hlt_ok == 1 &&
                 g_sync_mutex_audit == 0 && g_sync_sem_audit == 0 &&
                 g_sync_invariants == 0)
                    ? 1
                    : 0;
}

/* --- N7.7.4.2: manual-reset event demo --- */

static wos_event_t g_ev_two;
static wos_event_t g_ev_isr;
static wos_event_t g_ev_reset;

static volatile int g_ev_ran_a;
static volatile int g_ev_ran_b;
static volatile int g_ev_ran_isr;
static volatile int g_ev_ran_reset;

static int g_ev_init_ok;
static int g_ev_skipped;
static int g_ev_two_blocked;
static int g_ev_two_ready;
static int g_ev_waiter_blocked;
static int g_ev_isr_state;
static int g_ev_reset_blocks;
static int g_ev_reset_ok;
static int g_ev_hlt_ok;
static int g_ev_audit;
static int g_ev_invariants;
static int g_ev_ok;
static uint64_t g_ev_hlt_before;
static uint64_t g_ev_hlt_after;

static void ev_waiter_a(void *arg)
{
    (void)arg;
    if (wos_event_wait(&g_ev_two))
        g_ev_ran_a = 1;
}

static void ev_waiter_b(void *arg)
{
    (void)arg;
    if (wos_event_wait(&g_ev_two))
        g_ev_ran_b = 1;
}

static void ev_signaler(void *arg)
{
    (void)arg;
    (void)wos_event_signal(&g_ev_two);
}

static void ev_waiter_isr(void *arg)
{
    (void)arg;
    if (wos_event_wait(&g_ev_isr))
        g_ev_ran_isr = 1;
}

static void ev_arm_isr(void *arg)
{
    (void)arg;
    /* Dua tick ke depan: menjamin minimal satu HLT sebelum signal. */
    wos_event_demo_arm_isr_signal(&g_ev_isr, timer_ticks() + 2);
}

static void ev_waiter_reset(void *arg)
{
    (void)arg;
    if (wos_event_wait(&g_ev_reset))
        g_ev_ran_reset = 1;
}

static void ev_reset_cycle(void *arg)
{
    (void)arg;
    /* Signal lalu reset sebelum waiter sempat berjalan: waiter harus
     * kembali BLOCKED (level-triggered), lalu signal kedua membebaskannya. */
    (void)wos_event_signal(&g_ev_reset);
    (void)wos_event_reset(&g_ev_reset);
    (void)task_yield();
    (void)wos_event_signal(&g_ev_reset);
}

static void dump_event(void)
{
    kputs("\n-- event (manual-reset) --\n");
    kprintf_kv("ev_init_ok", g_ev_init_ok);
    kprintf_kv("ev_skipped", g_ev_skipped);
    kprintf_kv("ev_two_blocked", g_ev_two_blocked);
    kprintf_kv("ev_two_ready", g_ev_two_ready);
    kprintf_kv("ev_two_ran", g_ev_ran_a + g_ev_ran_b);
    kprintf_kv("ev_waiter_blocked", g_ev_waiter_blocked);
    kprintf_kv("ev_isr_signal_state", g_ev_isr_state);
    kprintf_kv("ev_isr_ran", g_ev_ran_isr);
    kprintf_kv("ev_reset_blocks", g_ev_reset_blocks);
    kprintf_kv("ev_reset_ran", g_ev_ran_reset);
    kprintf_kv("ev_hlt_ok", g_ev_hlt_ok);
    kprintf_kv("ev_two_signals", g_ev_two.signals);
    kprintf_kv("ev_two_wakes", g_ev_two.wakes);
    kprintf_kv("ev_audit", g_ev_audit);
    kprintf_kv("ev_invariants", g_ev_invariants);
    kprintf_kv("ev_ok", g_ev_ok);
}

static void task_demo_event(void)
{
    if (!irq_interrupts_enabled() || irq_in_interrupt_context()) {
        g_ev_skipped = 1;
        g_ev_ok = 0;
        return;
    }
    g_ev_skipped = 0;

    g_ev_init_ok = (wos_event_init(&g_ev_two) &&
                    wos_event_init(&g_ev_isr) &&
                    wos_event_init(&g_ev_reset))
                       ? 1
                       : 0;
    if (!g_ev_init_ok) {
        g_ev_ok = 0;
        return;
    }

    /* 1: dua waiter, satu signal membangunkan keduanya. */
    wos_task_id_t a = task_create("ev-a", ev_waiter_a, 0, WOS_TASK_STACK_MIN);
    wos_task_id_t b = task_create("ev-b", ev_waiter_b, 0, WOS_TASK_STACK_MIN);
    if (a == 0 || b == 0) {
        g_ev_ok = 0;
        return;
    }
    (void)sync_run_until_idle(8);
    g_ev_two_blocked = (g_ev_two.wq.count == 2) ? 1 : 0;

    wos_task_id_t sg = task_create("ev-s", ev_signaler, 0, WOS_TASK_STACK_MIN);
    if (sg == 0) {
        g_ev_ok = 0;
        return;
    }
    (void)task_dispatch(); /* S: signal, lalu keluar */
    g_ev_two_ready = (int)task_ready_count();
    (void)sync_run_until_idle(16); /* A dan B lanjut */

    /* 2: signal dari ISR timer. */
    wos_task_id_t w = task_create("ev-w", ev_waiter_isr, 0, WOS_TASK_STACK_MIN);
    if (w == 0) {
        g_ev_ok = 0;
        return;
    }
    (void)sync_run_until_idle(8);

    wos_task_info_t wi;
    g_ev_waiter_blocked =
        (task_get_info(w, &wi) && wi.state == WOS_TASK_BLOCKED &&
         g_ev_isr.wq.count == 1)
            ? 1
            : 0;

    idle_stats_t is0;
    idle_get_stats(&is0);
    g_ev_hlt_before = is0.hlt_count;

    wos_task_id_t arm = task_create("ev-arm", ev_arm_isr, 0, WOS_TASK_STACK_MIN);
    if (arm == 0) {
        g_ev_ok = 0;
        return;
    }
    (void)sync_run_until_idle(8); /* arm signal, lalu keluar */

    int spins = 0;
    while (!g_ev_ran_isr && spins < 20000) {
        (void)idle_step();
        (void)task_dispatch();
        spins++;
    }

    idle_stats_t is1;
    idle_get_stats(&is1);
    g_ev_hlt_after = is1.hlt_count;
    g_ev_hlt_ok = (g_ev_hlt_after > g_ev_hlt_before) ? 1 : 0;
    g_ev_isr_state = wos_event_demo_isr_state();

    /* 3: reset sebelum waiter berjalan -> re-block, lalu signal ulang. */
    wos_task_stats_t st0;
    task_get_stats(&st0);

    wos_task_id_t r = task_create("ev-r", ev_waiter_reset, 0, WOS_TASK_STACK_MIN);
    if (r == 0) {
        g_ev_ok = 0;
        return;
    }
    (void)sync_run_until_idle(8);

    wos_task_id_t t = task_create("ev-t", ev_reset_cycle, 0, WOS_TASK_STACK_MIN);
    if (t == 0) {
        g_ev_ok = 0;
        return;
    }
    (void)sync_run_until_idle(16);

    wos_task_stats_t st1;
    task_get_stats(&st1);
    g_ev_reset_blocks = (int)(st1.blocks - st0.blocks);
    g_ev_reset_ok = (g_ev_ran_reset == 1 && g_ev_reset_blocks == 2) ? 1 : 0;

    g_ev_audit = wos_event_audit(&g_ev_two);
    if (wos_event_audit(&g_ev_isr) != 0 || wos_event_audit(&g_ev_reset) != 0)
        g_ev_audit = 1;
    g_ev_invariants = task_check_invariants();

    g_ev_ok = (g_ev_two_blocked == 1 && g_ev_two_ready == 2 &&
               g_ev_ran_a == 1 && g_ev_ran_b == 1 &&
               g_ev_waiter_blocked == 1 && g_ev_isr_state == 1 &&
               g_ev_ran_isr == 1 && g_ev_hlt_ok == 1 && g_ev_reset_ok == 1 &&
               g_ev_two.wq.count == 0 && g_ev_isr.wq.count == 0 &&
               g_ev_reset.wq.count == 0 && g_ev_audit == 0 &&
               g_ev_invariants == 0)
                  ? 1
                  : 0;
}

/* --- N7.7.5.2: IPC non-blocking demo --- */

static wos_ipc_t g_ipc_q;
static wos_msg_t g_ipc_slots[8];

static volatile uint32_t g_ipc_sent;
static volatile uint32_t g_ipc_received;
static volatile uint32_t g_ipc_order_ok;
static volatile uint32_t g_ipc_payload_ok;

static int g_ipc_init_ok;
static int g_ipc_skipped;
static uint32_t g_ipc_count_left;
static int g_ipc_audit;
static int g_ipc_invariants;
static int g_ipc_ok;

static void ipc_producer(void *arg)
{
    (void)arg;
    for (uint32_t i = 1; i <= 3; i++) {
        wos_msg_t m;
        memset(&m, 0, sizeof(m));
        m.type = 100 + i;
        m.len = 4;
        m.data[0] = (uint8_t)i;
        m.data[1] = (uint8_t)(i + 1);
        m.data[2] = (uint8_t)(i + 2);
        m.data[3] = (uint8_t)(i + 3);
        if (wos_ipc_try_send(&g_ipc_q, &m))
            g_ipc_sent++;
        (void)task_yield();
    }
}

static void ipc_consumer(void *arg)
{
    (void)arg;
    uint32_t expect = 1;
    int spins = 0;

    while (g_ipc_received < 3 && spins < 32) {
        wos_msg_t out;
        if (wos_ipc_try_receive(&g_ipc_q, &out)) {
            if (out.type == 100 + expect)
                g_ipc_order_ok++;
            if (out.len == 4 && out.data[0] == expect &&
                out.data[3] == (uint8_t)(expect + 3))
                g_ipc_payload_ok++;
            expect++;
            g_ipc_received++;
        } else {
            (void)task_yield();
        }
        spins++;
    }
}

static void dump_ipc(void)
{
    kputs("\n-- ipc (non-blocking) --\n");
    kprintf_kv("ipc_init_ok", g_ipc_init_ok);
    kprintf_kv("ipc_skipped", g_ipc_skipped);
    kprintf_kv("ipc_sent", g_ipc_sent);
    kprintf_kv("ipc_received", g_ipc_received);
    kprintf_kv("ipc_order_ok", g_ipc_order_ok);
    kprintf_kv("ipc_payload_ok", g_ipc_payload_ok);
    kprintf_kv("ipc_count_left", g_ipc_count_left);
    kprintf_kv("ipc_queue_sent", g_ipc_q.sent);
    kprintf_kv("ipc_queue_received", g_ipc_q.received);
    kprintf_kv("ipc_audit", g_ipc_audit);
    kprintf_kv("ipc_invariants", g_ipc_invariants);
    kprintf_kv("ipc_ok", g_ipc_ok);
}

static void task_demo_ipc(void)
{
    if (!irq_interrupts_enabled() || irq_in_interrupt_context()) {
        g_ipc_skipped = 1;
        g_ipc_ok = 0;
        return;
    }
    g_ipc_skipped = 0;

    g_ipc_init_ok = wos_ipc_init(&g_ipc_q, g_ipc_slots, 8);
    if (!g_ipc_init_ok) {
        g_ipc_ok = 0;
        return;
    }

    wos_task_id_t p = task_create("ipc-p", ipc_producer, 0, WOS_TASK_STACK_MIN);
    wos_task_id_t c = task_create("ipc-c", ipc_consumer, 0, WOS_TASK_STACK_MIN);
    if (p == 0 || c == 0) {
        g_ipc_ok = 0;
        return;
    }
    (void)sync_run_until_idle(128);

    g_ipc_count_left = g_ipc_q.count;
    g_ipc_audit = wos_ipc_audit(&g_ipc_q);
    g_ipc_invariants = task_check_invariants();

    g_ipc_ok = (g_ipc_sent == 3 && g_ipc_received == 3 &&
                g_ipc_order_ok == 3 && g_ipc_payload_ok == 3 &&
                g_ipc_count_left == 0 && g_ipc_q.sent == 3 &&
                g_ipc_q.received == 3 && g_ipc_audit == 0 &&
                g_ipc_invariants == 0)
                   ? 1
                   : 0;
}

/* --- N7.7.5.3: blocking IPC + ISR refill race --- */

static wos_ipc_t g_brx;                 /* receiver menunggu */
static wos_msg_t g_brx_slots[2];
static wos_ipc_t g_btx;                 /* ISR refill race, kapasitas 1 */
static wos_msg_t g_btx_slots[1];

static volatile int g_brx_ran;
static volatile int g_brx_type_ok;
static volatile int g_brx_if;

static volatile int g_btx_done;
static volatile int g_btx_if;
static volatile int g_btx_r1_ok;
static volatile int g_btx_r2_ok;
static volatile int g_btx_r3_ok;

static int g_blk_init_ok;
static int g_blk_skipped;
static int g_brx_blocked;
static int g_brx_hlt;
static int g_bisr_state;
static int g_bsnd_blocked;
static int g_breblocked;
static int g_bfinal;
static int g_bfifo;
static int g_blk_invariants;
static int g_blk_audit;
static int g_blk_ok;

static void blk_mk(wos_msg_t *m, uint32_t type, uint8_t fill)
{
    memset(m, 0, sizeof(*m));
    m->type = type;
    m->len = 2;
    m->data[0] = fill;
    m->data[1] = (uint8_t)(fill + 1u);
}

/* Receiver yang harus menunggu karena queue kosong. */
static void blk_rx_task(void *arg)
{
    (void)arg;
    wos_msg_t out;
    if (wos_ipc_receive(&g_brx, &out)) {
        g_brx_ran = 1;
        g_brx_type_ok = (out.type == 41 && out.len == 2 && out.data[0] == 0xA0)
                            ? 1
                            : 0;
        g_brx_if = irq_interrupts_enabled() ? 1 : 0;
    }
}

/* Sender yang harus menunggu karena queue penuh. */
static void blk_tx_sender(void *arg)
{
    (void)arg;
    wos_msg_t m;
    blk_mk(&m, 52, 0xC0);
    if (wos_ipc_send(&g_btx, &m)) {
        g_btx_done = 1;
        g_btx_if = irq_interrupts_enabled() ? 1 : 0;
    }
}

/*
 * Receiver pertama pada skenario race:
 *   1. menerima pesan pertama -> satu slot bebas -> sender menjadi READY
 *   2. meng-arm ISR untuk mengisi slot itu
 *   3. berputar TANPA yield sampai ISR benar-benar menulis
 * Karena task ini tetap RUNNING, sender tidak dapat men-commit lebih dulu:
 * urutannya deterministik, bukan bergantung timing.
 */
static void blk_tx_r1(void *arg)
{
    (void)arg;
    wos_msg_t out;
    if (!wos_ipc_receive(&g_btx, &out))
        return;
    g_btx_r1_ok = (out.type == 51) ? 1 : 0;

    wos_msg_t m;
    blk_mk(&m, 53, 0xE0);
    wos_ipc_demo_arm_isr_send(&g_btx, &m, timer_ticks() + 2u);

    int spins = 0;
    while (wos_ipc_demo_isr_state() == 0 && spins < 4000000)
        spins++;
}

static void blk_tx_r2(void *arg)
{
    (void)arg;
    wos_msg_t out;
    if (wos_ipc_receive(&g_btx, &out))
        g_btx_r2_ok = (out.type == 53) ? 1 : 0;
}

static void blk_tx_r3(void *arg)
{
    (void)arg;
    wos_msg_t out;
    if (wos_ipc_receive(&g_btx, &out))
        g_btx_r3_ok = (out.type == 52) ? 1 : 0;
}

static void dump_ipc_block(void)
{
    kputs("\n-- ipc blocking --\n");
    kprintf_kv("ipc_blk_init_ok", g_blk_init_ok);
    kprintf_kv("ipc_blk_skipped", g_blk_skipped);
    kprintf_kv("ipc_rcv_blocked", g_brx_blocked);
    kprintf_kv("ipc_rcv_hlt", g_brx_hlt);
    kprintf_kv("ipc_rcv_ran", g_brx_ran);
    kprintf_kv("ipc_rcv_type_ok", g_brx_type_ok);
    kprintf_kv("ipc_rcv_if_after", g_brx_if);
    kprintf_kv("ipc_snd_blocked", g_bsnd_blocked);
    kprintf_kv("ipc_isr_send_state", g_bisr_state);
    kprintf_kv("ipc_snd_reblocked", g_breblocked);
    kprintf_kv("ipc_snd_final", g_bfinal);
    kprintf_kv("ipc_snd_if_after", g_btx_if);
    kprintf_kv("ipc_blk_fifo_ok", g_bfifo);
    kprintf_kv("ipc_blk_invariants", g_blk_invariants);
    kprintf_kv("ipc_blk_audit", g_blk_audit);
    kprintf_kv("ipc_blk_ok", g_blk_ok);
}

static void task_demo_ipc_block(void)
{
    if (!irq_interrupts_enabled() || irq_in_interrupt_context()) {
        g_blk_skipped = 1;
        g_blk_ok = 0;
        return;
    }
    g_blk_skipped = 0;

    g_blk_init_ok = (wos_ipc_init(&g_brx, g_brx_slots, 2) &&
                     wos_ipc_init(&g_btx, g_btx_slots, 1))
                        ? 1
                        : 0;
    if (!g_blk_init_ok) {
        g_blk_ok = 0;
        return;
    }

    wos_task_info_t info;
    wos_task_stats_t st0, st1, st2;

    /* ---------- 1: receiver menunggu pada queue kosong ---------- */
    wos_task_id_t r = task_create("brx", blk_rx_task, 0, WOS_TASK_STACK_MIN);
    if (r == 0) {
        g_blk_ok = 0;
        return;
    }
    (void)sync_run_until_idle(8); /* receiver memblokir */

    g_brx_blocked = (task_get_info(r, &info) &&
                     info.state == WOS_TASK_BLOCKED && g_brx.rx_wq.count == 1)
                        ? 1
                        : 0;

    idle_stats_t is0, is1;
    idle_get_stats(&is0);
    (void)idle_step(); /* tidak ada task READY -> HLT */
    idle_get_stats(&is1);
    g_brx_hlt = (is1.hlt_count > is0.hlt_count) ? 1 : 0;

    wos_msg_t m1;
    blk_mk(&m1, 41, 0xA0);
    (void)wos_ipc_try_send(&g_brx, &m1);
    (void)sync_run_until_idle(8); /* receiver bangun dan menerima */

    /* ---------- 2: sender menunggu, ISR mengisi slot ---------- */
    wos_msg_t m51;
    blk_mk(&m51, 51, 0xB0);
    (void)wos_ipc_try_send(&g_btx, &m51); /* queue penuh (kapasitas 1) */

    wos_task_id_t s = task_create("btx", blk_tx_sender, 0, WOS_TASK_STACK_MIN);
    if (s == 0) {
        g_blk_ok = 0;
        return;
    }
    task_get_stats(&st0);
    (void)sync_run_until_idle(8); /* sender memblokir */

    g_bsnd_blocked = (task_get_info(s, &info) &&
                      info.state == WOS_TASK_BLOCKED && g_btx.tx_wq.count == 1)
                         ? 1
                         : 0;

    wos_task_id_t r1 = task_create("br1", blk_tx_r1, 0, WOS_TASK_STACK_MIN);
    if (r1 == 0) {
        g_blk_ok = 0;
        return;
    }
    (void)sync_run_until_idle(8); /* receive + arm ISR + tunggu ISR menulis */

    g_bisr_state = wos_ipc_demo_isr_state();
    task_get_stats(&st1);

    /* Sender di-dispatch: slot sudah diisi ISR -> harus blokir ulang. */
    (void)sync_run_until_idle(8);
    task_get_stats(&st2);
    g_breblocked = (task_get_info(s, &info) &&
                    info.state == WOS_TASK_BLOCKED && g_btx.tx_wq.count == 1 &&
                    (st2.blocks - st0.blocks) == 2)
                       ? 1
                       : 0;

    wos_task_id_t r2 = task_create("br2", blk_tx_r2, 0, WOS_TASK_STACK_MIN);
    if (r2 == 0) {
        g_blk_ok = 0;
        return;
    }
    (void)sync_run_until_idle(8); /* bebaskan slot lagi -> sender commit */

    g_bfinal = (g_btx_done == 1 && g_btx.tx_wq.count == 0) ? 1 : 0;

    wos_task_id_t r3 = task_create("br3", blk_tx_r3, 0, WOS_TASK_STACK_MIN);
    if (r3 == 0) {
        g_blk_ok = 0;
        return;
    }
    (void)sync_run_until_idle(8);

    g_bfifo = (g_btx_r1_ok == 1 && g_btx_r2_ok == 1 && g_btx_r3_ok == 1) ? 1 : 0;
    g_blk_invariants = task_check_invariants();
    g_blk_audit = wos_ipc_audit(&g_btx);
    if (wos_ipc_audit(&g_brx) != 0)
        g_blk_audit = 1;

    g_blk_ok = (g_brx_blocked == 1 && g_brx_hlt == 1 && g_brx_ran == 1 &&
                g_brx_type_ok == 1 && g_brx_if == 1 && g_bsnd_blocked == 1 &&
                g_bisr_state == 1 && g_breblocked == 1 && g_bfinal == 1 &&
                g_btx_if == 1 && g_bfifo == 1 && g_blk_invariants == 0 &&
                g_blk_audit == 0)
                   ? 1
                   : 0;
}

/* --- N7.7.5.6: stress IPC multi-producer / multi-consumer --- */

#define STRESS_PROD 2
#define STRESS_CONS 2
#define STRESS_PER_PROD 4
#define STRESS_TOTAL (STRESS_PROD * STRESS_PER_PROD)
#define STRESS_TYPE_BASE 0x5000u
#define STRESS_TYPE_TOKEN 0x5FFFu

static wos_ipc_t g_stress_q;
static wos_msg_t g_stress_slots[2]; /* kapasitas 2: cepat penuh */

static volatile uint32_t g_stress_sent[STRESS_PROD];
static volatile uint32_t g_stress_recv[STRESS_PROD];
static volatile uint32_t g_stress_cons[STRESS_CONS];
static volatile uint32_t g_stress_next[STRESS_PROD];
static volatile uint32_t g_stress_seen[STRESS_PROD];
static volatile uint32_t g_stress_bad;
static volatile uint32_t g_stress_fifo_bad;
static volatile uint32_t g_stress_dup;

static int g_stress_init_ok;
static int g_stress_skipped;
static int g_stress_blocked;
static int g_stress_full;
static int g_stress_fifo_ok;
static int g_stress_ok;
static int g_stress_invariants;
static int g_stress_audit;
static uint32_t g_stress_tokens;
static uint32_t g_stress_count_left;
static uint32_t g_stress_qsent;
static uint32_t g_stress_qrecv;
static uint64_t g_stress_used;
static uint64_t g_stress_stack;
static uint64_t g_stress_queued;

/* Produsen: 4 pesan, identitas (prod, seq) di type dan payload. */
static void stress_producer(void *arg)
{
    uint32_t id = (uint32_t)(uintptr_t)arg;

    for (uint32_t seq = 1; seq <= STRESS_PER_PROD; seq++) {
        wos_msg_t m;
        memset(&m, 0, sizeof(m));
        m.type = STRESS_TYPE_BASE + id * 16u + seq;
        m.len = 2;
        m.data[0] = (uint8_t)id;
        m.data[1] = (uint8_t)seq;

        if (wos_ipc_send(&g_stress_q, &m))
            g_stress_sent[id]++;
        else
            g_stress_bad++;
    }
}

/* Konsumen: verifikasi identitas, FIFO per produsen, dan tanpa duplikat. */
static void stress_consumer(void *arg)
{
    uint32_t cid = (uint32_t)(uintptr_t)arg;

    for (;;) {
        wos_msg_t m;
        if (!wos_ipc_receive(&g_stress_q, &m))
            return; /* queue pensiun */

        if (m.type == STRESS_TYPE_TOKEN)
            return; /* token berhenti */

        uint32_t prod = m.data[0];
        uint32_t seq = m.data[1];

        if (m.len != 2 || prod >= STRESS_PROD || seq < 1 ||
            seq > STRESS_PER_PROD ||
            m.type != STRESS_TYPE_BASE + prod * 16u + seq) {
            g_stress_bad++;
            continue;
        }

        if (seq != g_stress_next[prod] + 1u)
            g_stress_fifo_bad++;
        g_stress_next[prod] = seq;

        uint32_t bit = 1u << seq;
        if (g_stress_seen[prod] & bit)
            g_stress_dup++;
        g_stress_seen[prod] |= bit;

        g_stress_recv[prod]++;
        g_stress_cons[cid]++;

        /* Beri konsumen lain giliran: tanpa ini satu konsumen dapat menguras
         * kedua slot sekaligus dan konsumen lain tidak pernah kebagian. */
        (void)task_yield();
    }
}

static void dump_ipc_stress(void)
{
    uint32_t sent = g_stress_sent[0] + g_stress_sent[1];
    uint32_t recv = g_stress_recv[0] + g_stress_recv[1];

    kputs("\n-- ipc stress (2 produsen / 2 konsumen) --\n");
    kprintf_kv("ipc_stress_init_ok", g_stress_init_ok);
    kprintf_kv("ipc_stress_skipped", g_stress_skipped);
    kprintf_kv("ipc_stress_blocked", g_stress_blocked);
    kprintf_kv("ipc_stress_full", g_stress_full);
    kprintf_kv("ipc_stress_sent", sent);
    kprintf_kv("ipc_stress_received", recv);
    kprintf_kv("ipc_stress_consumers",
               (g_stress_cons[0] > 0) + (g_stress_cons[1] > 0));
    kprintf_kv("ipc_stress_c0", g_stress_cons[0]);
    kprintf_kv("ipc_stress_c1", g_stress_cons[1]);
    kprintf_kv("ipc_stress_fifo_ok", g_stress_fifo_ok);
    kprintf_kv("ipc_stress_dup", g_stress_dup);
    kprintf_kv("ipc_stress_bad", g_stress_bad);
    kprintf_kv("ipc_stress_tokens", g_stress_tokens);
    kprintf_kv("ipc_stress_count_left", g_stress_count_left);
    kprintf_kv("ipc_stress_qsent", g_stress_qsent);
    kprintf_kv("ipc_stress_qrecv", g_stress_qrecv);
    kprintf_kv("ipc_stress_used", g_stress_used);
    kprintf_kv("ipc_stress_stack", g_stress_stack);
    kprintf_kv("ipc_stress_queued", g_stress_queued);
    kprintf_kv("ipc_stress_invariants", g_stress_invariants);
    kprintf_kv("ipc_stress_audit", g_stress_audit);
    kprintf_kv("ipc_stress_ok", g_stress_ok);
}

static void task_demo_ipc_stress(void)
{
    if (!irq_interrupts_enabled() || irq_in_interrupt_context()) {
        g_stress_skipped = 1;
        g_stress_ok = 0;
        return;
    }
    g_stress_skipped = 0;

    g_stress_init_ok = wos_ipc_init(&g_stress_q, g_stress_slots, 2);
    if (!g_stress_init_ok) {
        g_stress_ok = 0;
        return;
    }

    /* Fase 1: dua produsen mengisi queue kapasitas 2 sampai keduanya penuh. */
    wos_task_id_t p0 = task_create("st-p0", stress_producer,
                                   (void *)(uintptr_t)0, WOS_TASK_STACK_MIN);
    wos_task_id_t p1 = task_create("st-p1", stress_producer,
                                   (void *)(uintptr_t)1, WOS_TASK_STACK_MIN);
    if (p0 == 0 || p1 == 0) {
        g_stress_ok = 0;
        return;
    }
    (void)sync_run_until_idle(256);

    wos_task_info_t i0, i1;
    g_stress_blocked = (task_get_info(p0, &i0) && i0.state == WOS_TASK_BLOCKED &&
                        task_get_info(p1, &i1) && i1.state == WOS_TASK_BLOCKED)
                           ? 1
                           : 0;
    g_stress_full = (g_stress_q.count == 2 && g_stress_q.tx_wq.count == 2) ? 1 : 0;

    /* Fase 2: dua konsumen bergabung; sisa pesan mengalir lewat wake_one. */
    wos_task_id_t c0 = task_create("st-c0", stress_consumer,
                                   (void *)(uintptr_t)0, WOS_TASK_STACK_MIN);
    wos_task_id_t c1 = task_create("st-c1", stress_consumer,
                                   (void *)(uintptr_t)1, WOS_TASK_STACK_MIN);
    if (c0 == 0 || c1 == 0) {
        g_stress_ok = 0;
        return;
    }
    (void)sync_run_until_idle(512);

    /*
     * Fase 3: konsumen yang masih menunggu pada queue kosong dibangunkan
     * dengan satu token berhenti per waiter, supaya seluruh task berakhir
     * (tidak ada task BLOCKED permanen) dan dapat direap.
     */
    g_stress_tokens = g_stress_q.rx_wq.count;
    for (uint32_t i = 0; i < g_stress_tokens; i++) {
        wos_msg_t t;
        memset(&t, 0, sizeof(t));
        t.type = STRESS_TYPE_TOKEN;
        t.len = 0;
        (void)wos_ipc_try_send(&g_stress_q, &t);
    }
    (void)sync_run_until_idle(64);

    g_stress_count_left = g_stress_q.count;
    g_stress_qsent = g_stress_q.sent;
    g_stress_qrecv = g_stress_q.received;

    wos_task_stats_t st;
    task_get_stats(&st);
    g_stress_used = st.used;
    g_stress_stack = st.stack_bytes;
    g_stress_queued = st.queued;

    g_stress_invariants = task_check_invariants();
    g_stress_audit = wos_ipc_audit(&g_stress_q);

    g_stress_fifo_ok =
        (g_stress_fifo_bad == 0 && g_stress_bad == 0 && g_stress_dup == 0) ? 1 : 0;

    uint32_t sent = g_stress_sent[0] + g_stress_sent[1];
    uint32_t recv = g_stress_recv[0] + g_stress_recv[1];
    int both_received = (g_stress_cons[0] > 0 && g_stress_cons[1] > 0) ? 1 : 0;
    int seen_ok = (g_stress_seen[0] == 0x1Eu && g_stress_seen[1] == 0x1Eu) ? 1 : 0;

    g_stress_ok = (g_stress_blocked == 1 && g_stress_full == 1 &&
                   sent == STRESS_TOTAL && recv == STRESS_TOTAL &&
                   both_received == 1 && seen_ok == 1 && g_stress_fifo_ok == 1 &&
                   g_stress_dup == 0 && g_stress_bad == 0 &&
                   g_stress_count_left == 0 && g_stress_q.count == 0 &&
                   g_stress_q.rx_wq.count == 0 && g_stress_q.tx_wq.count == 0 &&
                   g_stress_qsent == STRESS_TOTAL + g_stress_tokens &&
                   g_stress_qrecv == STRESS_TOTAL + g_stress_tokens &&
                   g_stress_used == 0 && g_stress_stack == 0 &&
                   g_stress_queued == 0 && g_stress_invariants == 0 &&
                   g_stress_audit == 0)
                      ? 1
                      : 0;
}

/* --- N7.7.6.3 (X04-A): producer task_exit, consumer melanjutkan --- */

/*
 * Bukti runtime untuk lifecycle: producer benar-benar memanggil task_exit()
 * setelah mengirim dua pesan, kontrol kembali ke bootstrap, producer terlihat
 * TERMINATED sebelum di-reap, dan consumer yang sempat BLOCKED tetap menerima
 * kedua pesan lalu berhenti sendiri. Reap dilakukan dari bootstrap, bukan
 * dari stack task yang dihentikan.
 */

static wos_msg_t g_lc_slots[2];
static wos_ipc_t g_lc_q;
static volatile int g_lc_prod_send_ok;
static volatile int g_lc_cons_msgs;
static volatile int g_lc_cons_bad;
static int g_lc_ok;
static int g_lc_skipped;
static int g_lc_cons_blocked;
static int g_lc_wq_count;
static int g_lc_wq_head_ok;
static int g_lc_prod_state;
static int g_lc_reaped;
static int g_lc_stale;
static int g_lc_msgs;
static int g_lc_qleft;
static uint64_t g_lc_used;
static uint64_t g_lc_stack;
static uint64_t g_lc_queued;
static int g_lc_invariants;
static int g_lc_audit;

static void lc_producer(void *arg)
{
    (void)arg;
    int ok = 1;
    for (uint32_t i = 0; i < 2; i++) {
        wos_msg_t m;
        memset(&m, 0, sizeof(m));
        m.type = 0x7600u + i + 1u;
        m.len = 2;
        m.data[0] = 0x6Cu;
        m.data[1] = (uint8_t)(i + 1u);
        if (!wos_ipc_send(&g_lc_q, &m))
            ok = 0;
    }
    g_lc_prod_send_ok = ok;
    task_exit(); /* tidak kembali */
}

static void lc_consumer(void *arg)
{
    (void)arg;
    for (uint32_t i = 0; i < 2; i++) {
        wos_msg_t out;
        if (!wos_ipc_receive(&g_lc_q, &out)) {
            g_lc_cons_bad++;
            return;
        }
        if (out.type != 0x7600u + i + 1u || out.len != 2 ||
            out.data[0] != 0x6Cu || out.data[1] != (uint8_t)(i + 1u))
            g_lc_cons_bad++;
        g_lc_cons_msgs++;
    }
    task_exit();
}

static void task_demo_lifecycle(void)
{
    if (!irq_interrupts_enabled() || irq_in_interrupt_context()) {
        g_lc_skipped = 1;
        g_lc_ok = 0;
        return;
    }
    g_lc_skipped = 0;
    g_lc_prod_send_ok = 0;
    g_lc_cons_msgs = 0;
    g_lc_cons_bad = 0;
    g_lc_cons_blocked = 0;
    g_lc_wq_count = 0;
    g_lc_wq_head_ok = 0;
    g_lc_prod_state = 0;
    g_lc_reaped = 0;
    g_lc_stale = 0;
    g_lc_msgs = 0;
    g_lc_qleft = 0;

    if (!wos_ipc_init(&g_lc_q, g_lc_slots, 2)) {
        g_lc_ok = 0;
        return;
    }

    wos_task_id_t cons = task_create("lc-c", lc_consumer, 0, WOS_TASK_STACK_MIN);
    wos_task_id_t prod = task_create("lc-p", lc_producer, 0, WOS_TASK_STACK_MIN);
    if (cons == 0 || prod == 0) {
        g_lc_ok = 0;
        return;
    }

    /* Consumer lebih dulu: harus BLOCKED pada queue kosong. */
    (void)task_run_once(cons);
    wos_task_info_t ci;
    g_lc_cons_blocked =
        (task_get_info(cons, &ci) && ci.state == WOS_TASK_BLOCKED) ? 1 : 0;

    /* Registrasi wait queue: state BLOCKED saja belum membuktikan penautan.
     * Baca segera setelah run_once kembali; tidak ada aktor lain yang
     * menyentuh g_lc_q (queue demo, bukan queue input). Bentuk ID
     * (generation << 8) | slot didokumentasikan di task.h, sehingga head
     * dapat dicocokkan dengan slot waiter. */
    g_lc_wq_count = (int)g_lc_q.rx_wq.count;
    g_lc_wq_head_ok =
        (g_lc_q.rx_wq.count == 1 &&
         g_lc_q.rx_wq.head == (uint8_t)((cons & 0xFFu) + 1u))
            ? 1
            : 0;

    /* Producer: kirim dua pesan lalu task_exit -> kembali ke bootstrap. */
    (void)task_run_once(prod);

    wos_task_info_t pi;
    g_lc_prod_state =
        (task_get_info(prod, &pi) && pi.state == WOS_TASK_TERMINATED) ? 1 : 0;

    /* Reap dari bootstrap, bukan dari stack task yang dihentikan. */
    g_lc_reaped = task_reap();
    g_lc_stale = (task_get_info(prod, &pi) == 0) ? 1 : 0;

    /* Consumer sudah READY oleh send pertama; jalankan sampai exit. */
    while (task_dispatch()) {
    }

    g_lc_msgs = g_lc_cons_msgs;
    g_lc_qleft = (int)g_lc_q.count;

    wos_task_stats_t st;
    task_get_stats(&st);
    g_lc_used = st.used;
    g_lc_stack = st.stack_bytes;
    g_lc_queued = st.queued;

    g_lc_invariants = task_check_invariants();
    g_lc_audit = wos_ipc_audit(&g_lc_q);

    g_lc_ok = (g_lc_cons_blocked == 1 && g_lc_wq_count == 1 &&
               g_lc_wq_head_ok == 1 && g_lc_prod_send_ok == 1 &&
               g_lc_prod_state == 1 && g_lc_reaped == 1 && g_lc_stale == 1 &&
               g_lc_msgs == 2 && g_lc_cons_bad == 0 && g_lc_qleft == 0 &&
               g_lc_q.sent == 2 && g_lc_q.received == 2 && g_lc_used == 0 &&
               g_lc_stack == 0 && g_lc_queued == 0 && g_lc_invariants == 0 &&
               g_lc_audit == 0)
                  ? 1
                  : 0;
}

static void dump_lifecycle(void)
{
    kputs("\n-- lifecycle (X04-A: producer exit) --\n");
    kprintf_kv("lc_skipped", g_lc_skipped);
    kprintf_kv("lc_cons_blocked", g_lc_cons_blocked);
    kprintf_kv("lc_wq_count", g_lc_wq_count);
    kprintf_kv("lc_wq_head_ok", g_lc_wq_head_ok);
    kprintf_kv("lc_prod_send_ok", g_lc_prod_send_ok);
    kprintf_kv("lc_prod_state", g_lc_prod_state);
    kprintf_kv("lc_reaped", g_lc_reaped);
    kprintf_kv("lc_stale", g_lc_stale);
    kprintf_kv("lc_msgs", g_lc_msgs);
    kprintf_kv("lc_bad", g_lc_cons_bad);
    kprintf_kv("lc_qleft", g_lc_qleft);
    kprintf_kv("lc_used", g_lc_used);
    kprintf_kv("lc_stack", g_lc_stack);
    kprintf_kv("lc_queued", g_lc_queued);
    kprintf_kv("lc_invariants", g_lc_invariants);
    kprintf_kv("lc_audit", g_lc_audit);
    kprintf_kv("lc_ok", g_lc_ok);
}

/* ======================================================================
 * N8.2.3/N8.2.4.3: demonstrasi preemption timer dan hardening runtime
 * ==================================================================== */

#define PF_RUN_TICKS 25u
#define PF_LOOP_GUARD 200000u

/* Hasil uji sentinel (dibaca/ditulis assembly). */
volatile uint64_t g_sent_fail;
volatile uint64_t g_sent_fail_reg;
volatile uint64_t g_sent_preempted;
volatile uint64_t g_sent_rsp;
volatile uint64_t g_sent_target;
volatile uint64_t g_sent_sw_before;
volatile uint64_t g_sent_loops;
volatile uint64_t g_sent_r10;

extern void task_sentinel_entry(void *context);

static volatile uint64_t g_pf_a_iters;
static volatile uint64_t g_pf_b_iters;
static volatile uint64_t g_pf_h_iters;
static volatile uint64_t g_pf_long_iters;
static volatile uint32_t g_pf_owner;
static uint64_t g_pf_handoffs;
static uint32_t g_pf_boot_runs;
static uint32_t g_pf_switches;
static uint32_t g_pf_resumes;
static uint32_t g_pf_service;
static uint32_t g_pf_used_left;
static wos_task_id_t g_pf_order_a;
static wos_task_id_t g_pf_order_b;
static uint32_t g_pf_order_len;
static wos_task_id_t g_pf_ord[6];
static uint32_t g_pf_order_dups;
static int g_pf_skipped;
static int g_pf_ok;
static int g_pf_order_ok;
static int g_pf_sentinel_ok;
static uint32_t g_pf_sent_switches;

static int g_pf_single_ok;
static uint32_t g_pf_single_service;
static uint32_t g_pf_bootstrap_skips;
static int g_pf_bootstrap_ok;
static int g_pf_yb_ok;
static volatile uint32_t g_yb_blocked;
static volatile uint32_t g_yb_woken;
static volatile uint32_t g_yb_yields;
static volatile uint64_t g_yb_iters;
static wos_task_id_t g_yb_waiter_id;
static wos_waitq_t g_yb_wq;

static void pf_spin(uint32_t who, volatile uint64_t *iters)
{
    uint64_t start = timer_ticks();
    uint64_t n = 0;

    /* CPU-bound: tidak pernah memanggil task_yield(). Berhenti berdasarkan
     * waktu (tick) supaya demo selalu selesai, bahkan bila preemption rusak. */
    while ((timer_ticks() - start) < PF_RUN_TICKS) {
        n++;
        *iters = n;
        if (g_pf_owner != who) {
            g_pf_owner = who;
            __atomic_fetch_add(&g_pf_handoffs, 1, __ATOMIC_RELAXED);
        }
    }
}

static void pf_task_a(void *ctx)
{
    (void)ctx;
    pf_spin(1u, &g_pf_a_iters);
}

static void pf_task_b(void *ctx)
{
    (void)ctx;
    pf_spin(2u, &g_pf_b_iters);
}

/* Helper CPU-bound untuk fase sentinel: menjaga CPU tetap sibuk agar task
 * sentinel benar-benar di-preempt. */
static void pf_task_h(void *ctx)
{
    (void)ctx;
    uint64_t start = timer_ticks();
    uint64_t n = 0;
    while ((timer_ticks() - start) < 12u) {
        n++;
        g_pf_h_iters = n;
    }
}

/* Satu task CPU-bound untuk fase layanan bootstrap satu task. */
static void pf_task_long(void *ctx)
{
    (void)ctx;
    uint64_t start = timer_ticks();
    uint64_t n = 0;
    while ((timer_ticks() - start) < 15u) {
        n++;
        g_pf_long_iters = n;
    }
}

static void yb_waiter(void *ctx)
{
    (void)ctx;
    g_yb_blocked = 1;
    (void)task_block_on(&g_yb_wq);
    g_yb_woken = 1;
}

static void yb_spinner(void *ctx)
{
    (void)ctx;
    uint64_t start = timer_ticks();
    uint64_t n = 0;
    while ((timer_ticks() - start) < 8u) {
        n++;
        g_yb_iters = n;
    }
    (void)task_wake(g_yb_waiter_id);
    while ((timer_ticks() - start) < 14u) {
        n++;
        g_yb_iters = n;
    }
}

static void yb_yielder(void *ctx)
{
    (void)ctx;
    for (int i = 0; i < 3; i++) {
        for (volatile int k = 0; k < 2000; k++) {
        }
        (void)task_yield();
        g_yb_yields++;
    }
}

/* Bootstrap melayani work queue setiap kali kontrol kembali. */
static void pf_drain(uint32_t guard)
{
    for (uint32_t i = 0; i < guard; i++) {
        wos_task_stats_t st;
        task_get_stats(&st);
        if (st.used == 0)
            break;
        if (!task_dispatch()) {
            if (task_ready_count() == 0)
                break;
            continue;
        }
        g_pf_boot_runs++;
        (void)kwork_run(KWORK_DEFAULT_BUDGET);
    }
}

/* Urutan harus berselang-seling antara a dan b, tanpa duplikat berurutan. */
static int pf_check_order(wos_task_id_t a, wos_task_id_t b, uint32_t *len,
                          uint32_t *dups)
{
    uint32_t n = task_handoff_count();
    *len = n;
    *dups = 0;
    if (n < 4)
        return 0;

    wos_task_id_t prev = 0;
    int seen_a = 0, seen_b = 0;
    for (uint32_t i = 0; i < n; i++) {
        wos_task_id_t id = task_handoff_at(i);
        if (id != a && id != b)
            return 0;
        if (id == prev)
            (*dups)++;
        if (id == a)
            seen_a = 1;
        if (id == b)
            seen_b = 1;
        prev = id;
    }
    return (seen_a && seen_b && *dups == 0) ? 1 : 0;
}

static void pf_phase_two_cpu(void)
{
    wos_task_stats_t s0, s1;
    task_get_stats(&s0);

    task_handoff_record_start();
    wos_task_id_t a = task_create("pf-a", pf_task_a, 0, WOS_TASK_STACK_MIN);
    wos_task_id_t b = task_create("pf-b", pf_task_b, 0, WOS_TASK_STACK_MIN);
    if (a != 0 && b != 0)
        pf_drain(PF_LOOP_GUARD);
    task_handoff_record_stop();

    task_get_stats(&s1);
    g_pf_switches = (uint32_t)(s1.preemptions - s0.preemptions);
    g_pf_service = (uint32_t)(s1.service_returns - s0.service_returns);
    g_pf_resumes = (uint32_t)(s1.irq_frame_resumes - s0.irq_frame_resumes);
    g_pf_used_left = s1.used;

    g_pf_order_a = a;
    g_pf_order_b = b;
    g_pf_order_ok = pf_check_order(a, b, &g_pf_order_len, &g_pf_order_dups);
    for (uint32_t i = 0; i < 6; i++)
        g_pf_ord[i] = task_handoff_at(i);
}

static void pf_phase_sentinel(void)
{
    g_sent_fail = 0;
    g_sent_fail_reg = 0;
    g_sent_preempted = 0;
    g_sent_rsp = 0;
    g_sent_target = 0;
    g_sent_sw_before = 0;
    g_pf_h_iters = 0;

    wos_task_stats_t s0, s1;
    task_get_stats(&s0);
    wos_task_id_t s = task_create("pf-s", task_sentinel_entry, 0,
                                  WOS_TASK_STACK_MIN);
    wos_task_id_t h = task_create("pf-h", pf_task_h, 0, WOS_TASK_STACK_MIN);
    if (s == 0 || h == 0) {
        g_pf_sentinel_ok = 0;
        return;
    }
    task_handoff_record_start();
    pf_drain(PF_LOOP_GUARD);
    task_handoff_record_stop();
    task_get_stats(&s1);
    g_pf_sent_switches = (uint32_t)(s1.preemptions - s0.preemptions);


    g_pf_sentinel_ok = (g_sent_fail == 0 && g_sent_preempted == 1 &&
                        g_sent_rsp != 0)
                           ? 1
                           : 0;
}

static void pf_phase_single(void)
{
    wos_task_stats_t s0, s1;
    task_get_stats(&s0);
    g_pf_long_iters = 0;

    wos_task_id_t t = task_create("pf-1", pf_task_long, 0, WOS_TASK_STACK_MIN);
    if (t != 0)
        pf_drain(PF_LOOP_GUARD);

    task_get_stats(&s1);
    g_pf_single_service = (uint32_t)(s1.service_returns - s0.service_returns);
    g_pf_single_ok = (t != 0 && g_pf_single_service > 0 &&
                      g_pf_long_iters > 0 && s1.used == 0)
                         ? 1
                         : 0;
}

static void pf_phase_yield_block(void)
{
    g_yb_blocked = 0;
    g_yb_woken = 0;
    g_yb_yields = 0;
    g_yb_iters = 0;
    memset(&g_yb_wq, 0, sizeof(g_yb_wq));
    if (!wos_waitq_init(&g_yb_wq)) {
        g_pf_yb_ok = 0;
        return;
    }

    g_yb_waiter_id = task_create("pf-w", yb_waiter, 0, WOS_TASK_STACK_MIN);
    wos_task_id_t y = task_create("pf-y", yb_yielder, 0, WOS_TASK_STACK_MIN);
    wos_task_id_t z = task_create("pf-z", yb_spinner, 0, WOS_TASK_STACK_MIN);
    if (g_yb_waiter_id == 0 || y == 0 || z == 0) {
        g_pf_yb_ok = 0;
        return;
    }
    pf_drain(PF_LOOP_GUARD);

    wos_task_stats_t st;
    task_get_stats(&st);
    g_pf_yb_ok = (g_yb_blocked == 1 && g_yb_woken == 1 && g_yb_yields == 3 &&
                  st.used == 0 && st.queued == 0 &&
                  task_check_invariants() == 0)
                     ? 1
                     : 0;
}

/* Jendela bootstrap yang disengaja: timer harus memanggil prepare dan
 * menolak preemption karena g_current == 0. */
static void pf_bootstrap_window(void)
{
    wos_task_stats_t s0, s1;
    task_get_stats(&s0);
    uint64_t t0 = timer_ticks();
    while ((timer_ticks() - t0) < 2u)
        __asm__ volatile("pause");
    task_get_stats(&s1);
    g_pf_bootstrap_skips = (uint32_t)(s1.preempt_skipped_bootstrap -
                                      s0.preempt_skipped_bootstrap);
    g_pf_bootstrap_ok = (g_pf_bootstrap_skips > 0) ? 1 : 0;
}

static void task_demo_preempt(void)
{
    wos_task_stats_t st;

    g_pf_a_iters = 0;
    g_pf_b_iters = 0;
    g_pf_h_iters = 0;
    g_pf_long_iters = 0;
    g_pf_owner = 0;
    g_pf_handoffs = 0;
    g_pf_boot_runs = 0;
    g_pf_switches = 0;
    g_pf_resumes = 0;
    g_pf_service = 0;
    g_pf_used_left = 0;
    g_pf_order_len = 0;
    g_pf_order_dups = 0;
    g_pf_order_ok = 0;
    g_pf_sentinel_ok = 0;
    g_pf_single_ok = 0;
    g_pf_single_service = 0;
    g_pf_bootstrap_skips = 0;
    g_pf_bootstrap_ok = 0;
    g_pf_yb_ok = 0;

    if (!timer_running() || !irq_interrupts_enabled() ||
        irq_in_interrupt_context()) {
        g_pf_skipped = 1;
        kprintf_kv("pf_skipped", 1);
        kprintf_kv("pf_ok", 0);
        return;
    }
    g_pf_skipped = 0;

    /* Demo lama berjalan dengan preemption mati; mulai di sini. */
    task_preempt_enable();

    pf_phase_two_cpu();
    pf_phase_sentinel();
    pf_phase_single();
    pf_phase_yield_block();
    pf_bootstrap_window();

    task_get_stats(&st);

    int iters_ok = (g_pf_a_iters > 0 && g_pf_b_iters > 0) ? 1 : 0;
    int preempt_ok = (g_pf_switches > 0) ? 1 : 0;
    int task_ok = (g_pf_switches > g_pf_service) ? 1 : 0;
    int resume_ok = (g_pf_resumes > 0) ? 1 : 0;
    int service_ok = (g_pf_service > 0) ? 1 : 0;
    int interleave_ok = (g_pf_handoffs > 1) ? 1 : 0;
    int canary_ok = (st.canary_failures == 0) ? 1 : 0;

#ifdef WOS_FAULT_SWITCH_WINDOW
    int violations_ok = 1; /* build fault-injection menyuntikkan pelanggaran */
#else
    int violations_ok = (st.switch_violations == 0) ? 1 : 0;
#endif

    int clean_ok = (g_pf_used_left == 0 && st.used == 0 && st.queued == 0 &&
                    st.stack_bytes == 0 && violations_ok && canary_ok &&
                    task_check_invariants() == 0 &&
                    task_waitq_corruption() == 0)
                       ? 1
                       : 0;

    g_pf_ok = (iters_ok && preempt_ok && task_ok && resume_ok &&
               service_ok && interleave_ok && g_pf_order_ok &&
               g_pf_sentinel_ok && g_pf_single_ok && g_pf_bootstrap_ok &&
               g_pf_yb_ok && clean_ok)
                  ? 1
                  : 0;

    kprintf_kv("pf_a_iters", g_pf_a_iters);
    kprintf_kv("pf_b_iters", g_pf_b_iters);
    kprintf_kv("pf_handoffs", g_pf_handoffs);
    kprintf_kv("pf_boot_runs", g_pf_boot_runs);
    kprintf_kv("pf_switches", g_pf_switches);
    kprintf_kv("pf_task_switches",
               (g_pf_switches > g_pf_service) ? (g_pf_switches - g_pf_service)
                                              : 0);
    kprintf_kv("pf_resumes", g_pf_resumes);
    kprintf_kv("pf_service", g_pf_service);
    kprintf_kv("pf_used_left", g_pf_used_left);
    kprintf_kv("pf_iters_ok", iters_ok);
    kprintf_kv("pf_preempt_ok", preempt_ok);
    kprintf_kv("pf_task_ok", task_ok);
    kprintf_kv("pf_resume_ok", resume_ok);
    kprintf_kv("pf_service_ok", service_ok);
    kprintf_kv("pf_interleave_ok", interleave_ok);
    kprintf_kv("pf_order_len", g_pf_order_len);
    kprintf_kv("pf_order_dups", g_pf_order_dups);
    kprintf_kv("pf_order_ok", g_pf_order_ok);
    kprintf_kv("pf_order_a", g_pf_order_a);
    kprintf_kv("pf_order_b", g_pf_order_b);
    kprintf_kv("pf_ord0", g_pf_ord[0]);
    kprintf_kv("pf_ord1", g_pf_ord[1]);
    kprintf_kv("pf_ord2", g_pf_ord[2]);
    kprintf_kv("pf_ord3", g_pf_ord[3]);
    kprintf_kv("pf_ord4", g_pf_ord[4]);
    kprintf_kv("pf_ord5", g_pf_ord[5]);
    kprintf_kv("pf_h_iters", g_pf_h_iters);
    kprintf_kv("pf_sent_switches", g_pf_sent_switches);
    kprintf_kv("pf_sent_loops", g_sent_loops);
    kprintf_kv("pf_sentinel_ok", g_pf_sentinel_ok);
    kprintf_kv("pf_sentinel_fail_reg", g_sent_fail_reg);
    kprintf_kv("pf_sentinel_preempted", g_sent_preempted);
    kprintf_kv("pf_canary", st.canary_failures);
    kprintf_kv("pf_canary_ok", canary_ok);
    kprintf_kv("pf_single_service", g_pf_single_service);
    kprintf_kv("pf_single_ok", g_pf_single_ok);
    kprintf_kv("pf_bootstrap_skips", g_pf_bootstrap_skips);
    kprintf_kv("pf_bootstrap_skip_ok", g_pf_bootstrap_ok);
    kprintf_kv("pf_yb_ok", g_pf_yb_ok);
    kprintf_kv("pf_yb_blocked", g_yb_blocked);
    kprintf_kv("pf_yb_woken", g_yb_woken);
    kprintf_kv("pf_yb_yields", g_yb_yields);
    kprintf_kv("pf_clean_ok", clean_ok);
    kprintf_kv("pf_skipped", 0);
    kprintf_kv("pf_ok", g_pf_ok);
}

#ifdef WOS_DEMO_CR3
/* --- N8.4.3.4.3: bukti runtime perpindahan CR3 ------------------------ */

/*
 * Dua address space dengan mapping privat di VA yang SAMA tetapi isi
 * berbeda. Root kernel tidak memiliki VA itu sama sekali, sehingga bila CR3
 * tidak benar-benar berpindah, task akan fault saat membacanya - kegagalan
 * fail-closed, bukan lolos diam-diam.
 */
#define CR3_DEMO_VA 0x0000010000000000ULL /* PML4[2], privat */
#define CR3_MARK_A 0xA11CE00000000001ULL
#define CR3_MARK_B 0xB0B0000000000002ULL
#define CR3_COOP_ROUNDS 3u
#define CR3_PRE_TICKS 6u

static uint64_t g_cr3_kroot;
static uint64_t g_cr3_ra;
static uint64_t g_cr3_rb;
static volatile uint64_t g_cr3_coop_seen;
static volatile uint64_t g_cr3_coop_bad;
static volatile uint64_t g_cr3_pre_seen;
static volatile uint64_t g_cr3_pre_bad;
static volatile uint64_t g_cr3_preempts;
static volatile int g_cr3_back_ok;
static volatile int g_cr3_demo_ok;
static volatile int g_cr3_guard_blocked;
static volatile int g_cr3_guard_ok;
static volatile int g_cr3_pmm_ok;

static uint64_t cr3_read(void)
{
    uint64_t v;
    __asm__ volatile("mov %%cr3, %0" : "=r"(v));
    return v & PTE_ADDR_MASK;
}

static void cr3_check(uint64_t root, uint64_t marker, int pre)
{
    uint64_t m = *(volatile uint64_t *)(uintptr_t)CR3_DEMO_VA;
    if (cr3_read() == root && m == marker) {
        if (pre)
            g_cr3_pre_seen++;
        else
            g_cr3_coop_seen++;
    } else {
        if (pre)
            g_cr3_pre_bad++;
        else
            g_cr3_coop_bad++;
    }
}

static void cr3_coop_body(uint64_t root, uint64_t marker)
{
    for (uint32_t i = 0; i < CR3_COOP_ROUNDS; i++) {
        cr3_check(root, marker, 0);
        task_yield();
    }
}

static void cr3_coop_a(void *ctx) { (void)ctx; cr3_coop_body(g_cr3_ra, CR3_MARK_A); }
static void cr3_coop_b(void *ctx) { (void)ctx; cr3_coop_body(g_cr3_rb, CR3_MARK_B); }

static void cr3_pre_body(uint64_t root, uint64_t marker)
{
    uint64_t start = timer_ticks();
    uint64_t n = 0;
    while ((timer_ticks() - start) < CR3_PRE_TICKS) {
        n++;
        if ((n & 0xFFu) == 0)
            cr3_check(root, marker, 1);
    }
}

static void cr3_exit_task(void *ctx) { (void)ctx; }

static void cr3_pre_a(void *ctx) { (void)ctx; cr3_pre_body(g_cr3_ra, CR3_MARK_A); }
static void cr3_pre_b(void *ctx) { (void)ctx; cr3_pre_body(g_cr3_rb, CR3_MARK_B); }

static uint64_t cr3_fill_page(uint64_t pa, uint64_t marker)
{
    volatile uint8_t *z = (volatile uint8_t *)(uintptr_t)pa;
    for (uint64_t i = 0; i < WOS_PAGE_SIZE; i++)
        z[i] = 0;
    *(uint64_t *)(uintptr_t)pa = marker;
    return pa;
}

static void cr3_demo(void)
{
    pmm_t *pmm = (pmm_t *)mem_pmm();
    int ok = 1;

    g_cr3_demo_ok = 0;
    g_cr3_back_ok = 0;
    g_cr3_coop_seen = 0;
    g_cr3_coop_bad = 0;
    g_cr3_pre_seen = 0;
    g_cr3_pre_bad = 0;
    g_cr3_preempts = 0;
    g_cr3_guard_blocked = 0;
    g_cr3_guard_ok = 0;
    g_cr3_pmm_ok = 0;

    g_cr3_kroot = vmm_active_root();

    /* --- Fase 1: cooperative (bootstrap -> task -> task -> bootstrap) --- */
    aspace_t aa, ab;
    if (!aspace_create(&aa) || !aspace_create(&ab))
        return;
    ok = ok && aspace_root_of(&aa, &g_cr3_ra) == 1;
    ok = ok && aspace_root_of(&ab, &g_cr3_rb) == 1;
    if (!ok)
        return;
    ok = ok && g_cr3_ra != g_cr3_kroot;
    ok = ok && g_cr3_rb != g_cr3_kroot;
    ok = ok && g_cr3_ra != g_cr3_rb;

    uint64_t da = pmm_alloc(pmm);
    uint64_t db = pmm_alloc(pmm);
    if (da == 0 || db == 0)
        return;
    cr3_fill_page(da, CR3_MARK_A);
    cr3_fill_page(db, CR3_MARK_B);

    ok = ok && vmm_map_phys_into(pmm, g_cr3_ra, CR3_DEMO_VA, da, WOS_PAGE_SIZE,
                                 PTE_P | PTE_RW | PTE_NX, 0, 0) == 1;
    ok = ok && vmm_map_phys_into(pmm, g_cr3_rb, CR3_DEMO_VA, db, WOS_PAGE_SIZE,
                                 PTE_P | PTE_RW | PTE_NX, 0, 0) == 1;
    /* Root kernel TIDAK punya VA ini: perpindahan CR3 wajib terjadi. */
    ok = ok && vmm_walk_root(g_cr3_kroot, CR3_DEMO_VA, 0, 0) == 0;

    /*
     * N8.4.3.5.4.3.2: task lahir terikat (task_create_bound), sehingga
     * address space dimiliki process dan direklamasi teardown saat reap.
     */
    wos_task_id_t a = task_create_bound("cr3-a", cr3_coop_a, 0,
                                        WOS_TASK_STACK_DEFAULT, &aa);
    wos_task_id_t b = task_create_bound("cr3-b", cr3_coop_b, 0,
                                        WOS_TASK_STACK_DEFAULT, &ab);
    ok = ok && a != 0 && b != 0;

    pf_drain(PF_LOOP_GUARD);
    (void)task_reap();

    ok = ok && g_cr3_coop_bad == 0;
    ok = ok && g_cr3_coop_seen >= (uint64_t)CR3_COOP_ROUNDS * 2u;

    /* Kembali ke bootstrap: CR3 harus root kernel lagi. */
    g_cr3_back_ok = (cr3_read() == g_cr3_kroot) ? 1 : 0;
    ok = ok && g_cr3_back_ok;

    /* Fase 1 selesai: address space sudah direklamasi teardown. */
    ok = ok && aspace_is_valid(&aa) == 0;
    ok = ok && aspace_is_valid(&ab) == 0;
    (void)pmm_free(pmm, da, 1);
    (void)pmm_free(pmm, db, 1);

    /* --- Fase 2: preemption timer antara dua root berbeda -------------- */
    /*
     * Address space baru: aa/ab sudah direklamasi pada reap fase 1.
     * N8.4.3.5.4.3.3: setiap resource divalidasi sebelum dipakai; kegagalan
     * parsial dibersihkan tanpa destroy pada address space yang sudah
     * direklamasi teardown.
     */
    aspace_t aa2, ab2;
    uint64_t ra2 = 0, rb2 = 0;
    uint64_t da2 = 0, db2 = 0;
    wos_task_id_t pa2 = 0, pb2 = 0;
    int have_aa2 = 0, have_ab2 = 0;
    int p2 = 1;

    if (aspace_create(&aa2) == 1)
        have_aa2 = 1;
    if (have_aa2 && aspace_create(&ab2) == 1)
        have_ab2 = 1;
    if (!have_aa2 || !have_ab2)
        p2 = 0;

    if (p2 && (aspace_root_of(&aa2, &ra2) != 1 ||
               aspace_root_of(&ab2, &rb2) != 1))
        p2 = 0;
    if (p2 && (ra2 == 0 || rb2 == 0 || ra2 == g_cr3_kroot ||
               rb2 == g_cr3_kroot || ra2 == rb2))
        p2 = 0;

    if (p2) {
        da2 = pmm_alloc(pmm);
        db2 = pmm_alloc(pmm);
        if (da2 == 0 || db2 == 0)
            p2 = 0;
    }
    if (p2) {
        /* cr3_fill_page hanya dipanggil setelah kedua halaman ada. */
        cr3_fill_page(da2, CR3_MARK_A);
        cr3_fill_page(db2, CR3_MARK_B);
        if (vmm_map_phys_into(pmm, ra2, CR3_DEMO_VA, da2, WOS_PAGE_SIZE,
                              PTE_P | PTE_RW | PTE_NX, 0, 0) != 1 ||
            vmm_map_phys_into(pmm, rb2, CR3_DEMO_VA, db2, WOS_PAGE_SIZE,
                              PTE_P | PTE_RW | PTE_NX, 0, 0) != 1)
            p2 = 0;
    }

    wos_task_stats_t s0, s1;
    if (p2) {
        g_cr3_ra = ra2;
        g_cr3_rb = rb2;
        task_get_stats(&s0);
        pa2 = task_create_bound("cr3-pa", cr3_pre_a, 0, WOS_TASK_STACK_MIN, &aa2);
        pb2 = task_create_bound("cr3-pb", cr3_pre_b, 0, WOS_TASK_STACK_MIN, &ab2);
        if (pa2 == 0 || pb2 == 0)
            p2 = 0;
    }

    if (p2) {
        task_preempt_enable();
        pf_drain(PF_LOOP_GUARD);
        task_get_stats(&s1);

        g_cr3_preempts = s1.preemptions - s0.preemptions;
        ok = ok && g_cr3_preempts > 0;
        ok = ok && g_cr3_pre_bad == 0;
        ok = ok && g_cr3_pre_seen > 0;
        ok = ok && cr3_read() == g_cr3_kroot;
        (void)task_reap();

        ok = ok && aspace_is_valid(&aa2) == 0;
        ok = ok && aspace_is_valid(&ab2) == 0;
        (void)pmm_free(pmm, da2, 1);
        (void)pmm_free(pmm, db2, 1);
    } else {
        /*
         * Kegagalan parsial: task yang sempat dibuat dilepas lebih dulu agar
         * teardown mereklamasi address space miliknya; address space yang
         * belum dimiliki dihancurkan lewat API publik. Halaman data hanya
         * dibebaskan bila benar-benar teralokasi.
         */
        ok = 0;
        if (pa2 != 0)
            (void)task_release(pa2);
        if (pb2 != 0)
            (void)task_release(pb2);
        if (have_aa2 && pa2 == 0 && aspace_is_valid(&aa2))
            (void)aspace_destroy(&aa2);
        if (have_ab2 && pb2 == 0 && aspace_is_valid(&ab2))
            (void)aspace_destroy(&ab2);
        if (da2 != 0)
            (void)pmm_free(pmm, da2, 1);
        if (db2 != 0)
            (void)pmm_free(pmm, db2, 1);
    }

    /* --- Fase 3: lifecycle guard -------------------------------------- */
    aspace_t gc;
    uint64_t free_before = pmm->free_pages;
    ok = ok && aspace_create(&gc) == 1;
    wos_task_id_t g = task_create_bound("cr3-g", cr3_exit_task, 0,
                                        WOS_TASK_STACK_MIN, &gc);
    ok = ok && g != 0;

    /* Task READY masih memegang root: destroy harus DITOLAK. */
    int blocked = (aspace_destroy(&gc) == 0) ? 1 : 0;
    g_cr3_guard_blocked = blocked;
    ok = ok && blocked;
    ok = ok && aspace_is_valid(&gc);

    /* Jalankan sampai exit lalu reap: teardown mengklaim dan membebaskan. */
    pf_drain(PF_LOOP_GUARD);
    (void)task_reap();

    /*
     * N8.4.3.5.4.3.2: address space sudah direklamasi teardown, jadi tidak
     * boleh di-destroy lagi (handle sudah tidak valid). Yang diperiksa:
     * registry FREE dan akuntansi PMM kembali ke baseline.
     */
    int freed_ok = (aspace_is_valid(&gc) == 0) ? 1 : 0;
    g_cr3_guard_ok = freed_ok;
    ok = ok && freed_ok;
    g_cr3_pmm_ok = (pmm->free_pages == free_before) ? 1 : 0;
    ok = ok && g_cr3_pmm_ok;

    ok = ok && task_check_invariants() == 0;
    g_cr3_demo_ok = ok;
}

static void cr3_demo_dump(void)
{
    kprintf_kv("cr3_demo_ok", (uint64_t)g_cr3_demo_ok);
    kprintf_kv("cr3_roots_distinct", (g_cr3_ra != g_cr3_rb && g_cr3_ra != g_cr3_kroot) ? 1 : 0);
    kprintf_kv("cr3_coop_seen", g_cr3_coop_seen);
    kprintf_kv("cr3_coop_bad", g_cr3_coop_bad);
    kprintf_kv("cr3_pre_seen", g_cr3_pre_seen);
    kprintf_kv("cr3_pre_bad", g_cr3_pre_bad);
    kprintf_kv("cr3_preempts", g_cr3_preempts);
    kprintf_kv("cr3_back_ok", (uint64_t)g_cr3_back_ok);
    kprintf_kv("cr3_guard_blocked", (uint64_t)g_cr3_guard_blocked);
    kprintf_kv("cr3_guard_ok", (uint64_t)g_cr3_guard_ok);
    kprintf_kv("cr3_pmm_ok", (uint64_t)g_cr3_pmm_ok);
}
#endif /* WOS_DEMO_CR3 */

#ifdef WOS_DEMO_BOUND
/*
 * N8.4.3.5.4.2.2: siklus hidup task terikat pada QEMU.
 *
 * Berbeda dari cr3_demo (task unbound + aspace_bind_task), di sini task
 * lahir dengan task_create_bound() sehingga process memiliki address space.
 * Jalur yang dibuktikan: CR3 task -> process_exit() -> bootstrap -> reap ->
 * klaim LIVE->RETIRED -> reklamasi -> registry FREE, generation naik.
 */
static volatile int g_bnd_ok;
static volatile int g_bnd_ran;
static volatile int g_bnd_kernel_ok;
static volatile uint64_t g_bnd_cr3_task;
static volatile uint64_t g_bnd_cr3_expect;
static volatile uint64_t g_bnd_kroot;
static volatile int g_bnd_back_ok;
static volatile int g_bnd_exit_status;
static volatile int g_bnd_proc_dead;
static volatile int g_bnd_reg_ok;
static volatile int g_bnd_gen_ok;
static volatile int g_bnd_owner_ok;
static volatile int g_bnd_pmm_ok;
static volatile uint64_t g_bnd_gen_before;
static volatile uint64_t g_bnd_gen_after;
static volatile uint64_t g_bnd_kprobe = 0x5A5AC0DEULL;

#define BND_MARK 0xB0DD5A5AULL
#define BND_VA 0x0000010000000000ULL /* PML4[2], privat untuk demo ini */

static uint64_t bnd_fill_page(uint64_t pa, uint64_t marker)
{
    uint64_t *p = (uint64_t *)(uintptr_t)pa;
    for (uint32_t i = 0; i < 512u; i++)
        p[i] = marker;
    return marker;
}

static void bound_task_entry(void *ctx)
{
    uint64_t expect = (uint64_t)(uintptr_t)ctx;
    g_bnd_cr3_expect = expect;
    g_bnd_cr3_task = vmm_active_root();
    /* Mapping kernel (PML4[511]) harus tetap dapat dibaca dari root privat. */
    g_bnd_kernel_ok = (g_bnd_kprobe == 0x5A5AC0DEULL) ? 1 : 0;
    /* Baca penanda milik address space ini; fault bila CR3 tidak berpindah. */
    if (*(const volatile uint64_t *)(uintptr_t)BND_VA == BND_MARK)
        g_bnd_ran = 1;
    process_exit(42);
    for (;;) {
    }
}

static void bound_demo(void)
{
    pmm_t *pmm = (pmm_t *)mem_pmm();
    int ok = 1;

    g_bnd_ok = 0;
    g_bnd_ran = 0;
    g_bnd_kernel_ok = 0;
    g_bnd_cr3_task = 0;
    g_bnd_back_ok = 0;
    g_bnd_exit_status = -1;
    g_bnd_proc_dead = 0;
    g_bnd_reg_ok = 0;
    g_bnd_gen_ok = 0;
    g_bnd_owner_ok = 0;
    g_bnd_pmm_ok = 0;

    g_bnd_kroot = vmm_active_root();
    uint64_t free_before = pmm->free_pages;

    aspace_t a;
    if (!aspace_create(&a))
        return;
    uint64_t ra = 0;
    ok = ok && aspace_root_of(&a, &ra) == 1;
    ok = ok && ra != g_bnd_kroot;
    if (!ok)
        return;

    uint64_t d = pmm_alloc(pmm);
    if (d == 0)
        return;
    bnd_fill_page(d, BND_MARK);
    ok = ok && vmm_map_phys_into(pmm, ra, BND_VA, d, WOS_PAGE_SIZE,
                                 PTE_P | PTE_RW | PTE_NX, 0, 0) == 1;

    uint32_t aslot = a.slot;
    uint32_t agen = a.gen;
    g_bnd_gen_before = agen;

    wos_task_id_t t = task_create_bound("bnd", bound_task_entry,
                                        (void *)(uintptr_t)ra,
                                        WOS_TASK_STACK_DEFAULT, &a);
    ok = ok && t != 0;
    uint32_t tslot = (uint32_t)(t & 0xFFu);

    /* Jalankan sampai process_exit(); bootstrap melanjutkan. */
    pf_drain(PF_LOOP_GUARD);

    /* Kembali di bootstrap: CR3 harus root kernel lagi. */
    g_bnd_back_ok = (vmm_active_root() == g_bnd_kroot) ? 1 : 0;
    ok = ok && g_bnd_back_ok;

    ok = ok && g_bnd_ran == 1;
    ok = ok && g_bnd_kernel_ok == 1;
    ok = ok && g_bnd_cr3_task == ra;
    ok = ok && g_bnd_cr3_task != g_bnd_kroot;

    /* Bootstrap melakukan reap: klaim RETIRED -> reklamasi. */
    (void)task_reap();

    g_bnd_exit_status = process_peek(tslot)->exit_status;
    g_bnd_proc_dead = (process_peek(tslot)->state == WOS_PROC_DEAD) ? 1 : 0;
    ok = ok && g_bnd_proc_dead;
    ok = ok && g_bnd_exit_status == 42;

    uint64_t r = 0;
    uint32_t gen = 0;
    uint8_t st = 0;
    wos_task_id_t ow = 0xFFFF;
    (void)aspace_peek(aslot, &r, &gen, &st, &ow);
    g_bnd_gen_after = gen;
    g_bnd_reg_ok = (st == WOS_ASPACE_FREE && r == 0) ? 1 : 0;
    g_bnd_gen_ok = (gen == agen + 1u) ? 1 : 0;
    g_bnd_owner_ok = (ow == 0) ? 1 : 0;
    ok = ok && g_bnd_reg_ok && g_bnd_gen_ok && g_bnd_owner_ok;

    /* Halaman data milik demo dibebaskan manual; tabel privat sudah oleh
     * teardown. PMM harus kembali ke baseline. */
    (void)pmm_free(pmm, d, 1);
    g_bnd_pmm_ok = (pmm->free_pages == free_before) ? 1 : 0;
    ok = ok && g_bnd_pmm_ok;

    ok = ok && task_check_invariants() == 0;
    g_bnd_ok = ok;
}

static void bound_demo_dump(void)
{
    kprintf_kv("bound_lifecycle_ok", (uint64_t)g_bnd_ok);
    kprintf_kv("bound_ran", (uint64_t)g_bnd_ran);
    kprintf_kv("bound_kernel_ok", (uint64_t)g_bnd_kernel_ok);
    kprintf_kv("bound_cr3_task", g_bnd_cr3_task);
    kprintf_kv("bound_cr3_expect", g_bnd_cr3_expect);
    kprintf_kv("bound_cr3_kroot", g_bnd_kroot);
    kprintf_kv("bound_back_ok", (uint64_t)g_bnd_back_ok);
    kprintf_kv("bound_exit_status", (uint64_t)g_bnd_exit_status);
    kprintf_kv("bound_proc_dead", (uint64_t)g_bnd_proc_dead);
    kprintf_kv("bound_reg_free", (uint64_t)g_bnd_reg_ok);
    kprintf_kv("bound_gen_before", g_bnd_gen_before);
    kprintf_kv("bound_gen_after", g_bnd_gen_after);
    kprintf_kv("bound_owner_zero", (uint64_t)g_bnd_owner_ok);
    kprintf_kv("bound_pmm_ok", (uint64_t)g_bnd_pmm_ok);
}
#endif /* WOS_DEMO_BOUND */


#ifdef WOS_DEMO_ASPACE
/* --- N8.4.3.3: bukti runtime address space ---------------------------- */

#define ASPACE_DEMO_VA 0x0000010000000000ULL /* PML4[2] */

static volatile int g_asp_demo_ok;
static volatile uint64_t g_asp_demo_tables;
static volatile uint64_t g_asp_demo_freed;
static volatile int g_asp_demo_pmm_ok;

static void aspace_demo(void)
{
    pmm_t *pmm = (pmm_t *)mem_pmm();
    int ok = 1;
    g_asp_demo_ok = 0;
    g_asp_demo_pmm_ok = 0;

    uint64_t kr = aspace_kernel_root();
    uint64_t cr3_before = vmm_active_root();
    uint64_t free_before = pmm->free_pages;

    aspace_t a;
    uint64_t a_root = 0;
    ok = ok && aspace_create(&a) == 1;
    ok = ok && aspace_root_of(&a, &a_root) == 1;
    if (ok) {
        ok = ok && a_root != kr;
        ok = ok && (a_root & 0xFFFULL) == 0;

        const uint64_t *kl4 = (const uint64_t *)(uintptr_t)kr;
        const uint64_t *al4 = (const uint64_t *)(uintptr_t)a_root;
        ok = ok && al4[0] == kl4[0];
        ok = ok && al4[511] == kl4[511];
        ok = ok && (al4[1] & PTE_P) == 0;
        for (uint32_t i = 2; i < 511; i++)
            if ((al4[i] & PTE_P) != 0)
                ok = 0;
        ok = ok && (al4[0] & PTE_US) == 0;
        ok = ok && (al4[511] & PTE_US) == 0;
    }

    /* Petakan satu halaman privat ke root kedua, tanpa berpindah CR3. */
    uint64_t data = 0;
    uint64_t tables = 0;
    if (ok) {
        data = pmm_alloc(pmm);
        ok = ok && data != 0;
    }
    if (ok) {
        volatile uint8_t *z = (volatile uint8_t *)(uintptr_t)data;
        for (uint64_t i = 0; i < WOS_PAGE_SIZE; i++)
            z[i] = 0;
        ok = ok && vmm_map_phys_into(pmm, a_root, ASPACE_DEMO_VA, data,
                                     WOS_PAGE_SIZE, PTE_P | PTE_RW | PTE_NX,
                                     0, &tables) == 1;
        g_asp_demo_tables = tables;

        uint64_t pa = 0;
        ok = ok && vmm_walk_root(a_root, ASPACE_DEMO_VA, &pa, 0) == 1;
        ok = ok && pa == data;
        uint64_t dummy = 0;
        ok = ok && vmm_walk_root(kr, ASPACE_DEMO_VA, &dummy, 0) == 0;
    }

    /* Root aktif tidak boleh berubah. */
    ok = ok && vmm_active_root() == cr3_before;

    uint32_t priv = ok ? aspace_private_tables(a_root) : 0;

    if (ok) {
        ok = ok && aspace_destroy(&a) == 1;
        ok = ok && a.slot == WOS_ASPACE_SLOT_NONE;
        g_asp_demo_freed = priv;
    }
    if (data != 0)
        (void)pmm_free(pmm, data, 1);

    /* Akuntansi PMM kembali ke baseline. */
    g_asp_demo_pmm_ok = (pmm->free_pages == free_before) ? 1 : 0;
    ok = ok && g_asp_demo_pmm_ok;
    g_asp_demo_ok = ok;
}

static void aspace_demo_dump(void)
{
    aspace_stats_t st;
    aspace_get_stats(&st);
    kprintf_kv("aspace_demo_ok", (uint64_t)g_asp_demo_ok);
    kprintf_kv("aspace_demo_private_tables", g_asp_demo_freed);
    kprintf_kv("aspace_demo_map_tables", g_asp_demo_tables);
    kprintf_kv("aspace_demo_pmm_ok", (uint64_t)g_asp_demo_pmm_ok);
    kprintf_kv("aspace_created", st.created);
    kprintf_kv("aspace_destroyed", st.destroyed);
    kprintf_kv("aspace_tables_freed", st.tables_freed);
    kprintf_kv("aspace_rejected", st.rejected);
}
#endif /* WOS_DEMO_ASPACE */

#ifdef WOS_DEMO_HIGH
/* --- N8.4.3.6 F2: root privat pada PML4 high half (256..510) ---------- */

#define HIGH_DEMO_VA 0xFFFF960000000000ULL /* PML4[300], high half kanonik */

static volatile int g_high_demo_ok;
static volatile int g_high_demo_map_ok;
static volatile int g_high_demo_unmap_ok;
static volatile int g_high_demo_pmm_ok;
static volatile int g_high_demo_cleanup_ok;
static volatile int g_high_demo_destroy_ok;
static volatile uint64_t g_high_demo_idx;

static void high_half_demo(void)
{
    pmm_t *pmm = (pmm_t *)mem_pmm();
    int ok = 1;
    int cleanup_ok = 1;
    g_high_demo_ok = 0;
    g_high_demo_map_ok = 0;
    g_high_demo_unmap_ok = 0;
    g_high_demo_pmm_ok = 0;
    g_high_demo_cleanup_ok = 0;
    g_high_demo_destroy_ok = 0;
    g_high_demo_idx = (HIGH_DEMO_VA >> 39) & 0x1FFULL;

    uint64_t kr = aspace_kernel_root();
    uint64_t free_before = pmm->free_pages;

    aspace_t a;
    int have_a = 0;
    uint64_t a_root = 0;
    uint64_t data = 0;

    if (aspace_create(&a) == 1)
        have_a = 1;
    else
        ok = 0;

    if (ok) {
#ifdef WOS_FAULT_HIGH_ROOT
        ok = 0; /* simulasi aspace_root_of() gagal setelah create */
#else
        if (aspace_root_of(&a, &a_root) != 1)
            ok = 0;
#endif
    }

    if (ok) {
        ok = ok && a_root != kr;
        ok = ok && g_high_demo_idx >= 256ULL && g_high_demo_idx <= 510ULL;
    }

    if (ok) {
        const uint64_t *kl4 = (const uint64_t *)(uintptr_t)kr;
        const uint64_t *al4 = (const uint64_t *)(uintptr_t)a_root;
        uint64_t sh511 = al4[511];
        uint64_t sh0 = al4[0];

        data = pmm_alloc(pmm);
#ifdef WOS_FAULT_HIGH_DATA
        /* simulasi kegagalan alokasi halaman data */
        if (data != 0) {
            (void)pmm_free(pmm, data, 1);
            data = 0;
        }
#endif
        if (data == 0) {
            ok = 0;
        } else {
            uint64_t tables = 0;
            int mapped = 1;
#ifdef WOS_FAULT_HIGH_MAP
            mapped = 0; /* simulasi kegagalan mapping */
#else
            if (vmm_map_phys_into(pmm, a_root, HIGH_DEMO_VA, data,
                                  WOS_PAGE_SIZE, PTE_P | PTE_RW | PTE_NX,
                                  0, &tables) != 1)
                mapped = 0;
#endif
            if (mapped) {
                uint64_t pa = 0;
                int map_ok = 1;
                map_ok = map_ok && vmm_walk_root(a_root, HIGH_DEMO_VA, &pa, 0) == 1;
                map_ok = map_ok && pa == data;
                map_ok = map_ok && (al4[g_high_demo_idx] & PTE_P) != 0;
#ifdef WOS_FAULT_HIGH_PREUNMAP
                map_ok = 0; /* simulasi pemeriksaan sebelum unmap gagal */
#endif
                g_high_demo_map_ok = map_ok ? 1 : 0;
                if (!map_ok)
                    ok = 0;

                /*
                 * N8.4.3.6: unmap adalah operasi cleanup, jadi TIDAK boleh
                 * bergantung pada nilai ok. Selama mapping berhasil, unmap
                 * selalu dijalankan; hasilnya dicatat terpisah.
                 */
                int unmap_res = 1;
#ifdef WOS_FAULT_HIGH_UNMAP
                unmap_res = 0; /* simulasi vmm_unmap_into() gagal */
#else
                if (vmm_unmap_into(a_root, HIGH_DEMO_VA, 1) != 1)
                    unmap_res = 0;
#endif
                if (unmap_res) {
                    uint64_t gone = 0;
                    int gone_ok = (vmm_walk_root(a_root, HIGH_DEMO_VA, &gone, 0) == 0);
                    g_high_demo_unmap_ok = gone_ok ? 1 : 0;
                    if (!gone_ok)
                        ok = 0;
                } else {
                    g_high_demo_unmap_ok = 0;
                    ok = 0;
                }

                /* Subtree bersama tidak tersentuh. */
                ok = ok && al4[511] == sh511;
                ok = ok && al4[0] == sh0;
                ok = ok && kl4[511] == sh511;
            } else {
                ok = 0;
            }
        }
    }

    /*
     * --- cleanup terpusat: tidak bergantung pada short-circuit ok ---
     * Urutan aman: address space dihancurkan LEBIH DULU. Bila unmap gagal,
     * PTE bisa masih aktif; aspace_destroy membebaskan tabel privat (termasuk
     * PTE itu) sehingga halaman data tidak pernah dibebaskan selagi masih
     * dapat dijangkau oleh address space tersebut.
     */
    int destroy_ok = 1;
    if (have_a) {
        if (aspace_destroy(&a) != 1)
            destroy_ok = 0;
        else if (aspace_is_valid(&a) != 0)
            destroy_ok = 0; /* tidak boleh tertinggal LIVE */
    }
    g_high_demo_destroy_ok = destroy_ok;
    if (!destroy_ok)
        cleanup_ok = 0;
    if (data != 0)
        (void)pmm_free(pmm, data, 1);
    g_high_demo_cleanup_ok = cleanup_ok ? 1 : 0;
    if (!cleanup_ok)
        ok = 0;

    g_high_demo_pmm_ok = (pmm->free_pages == free_before) ? 1 : 0;
    ok = ok && g_high_demo_pmm_ok;
    g_high_demo_ok = ok;
}

static void high_half_demo_dump(void)
{
    kprintf_kv("high_half_demo_ok", (uint64_t)g_high_demo_ok);
    kprintf_kv("high_half_idx", g_high_demo_idx);
    kprintf_kv("high_half_map_ok", (uint64_t)g_high_demo_map_ok);
    kprintf_kv("high_half_unmap_ok", (uint64_t)g_high_demo_unmap_ok);
    kprintf_kv("high_half_pmm_ok", (uint64_t)g_high_demo_pmm_ok);
    kprintf_kv("high_half_cleanup_ok", (uint64_t)g_high_demo_cleanup_ok);
    kprintf_kv("high_half_destroy_ok", (uint64_t)g_high_demo_destroy_ok);
}
#endif /* WOS_DEMO_HIGH */

#ifdef WOS_DEMO_PHYSMAP
/* --- N8.4.4.1: verifikasi direct physical map PML4[511] PDPT[0..7] ---- */

#define PHYSMAP_DEMO_VA 0xFFFF900000000000ULL /* PML4[288], high half */

static volatile int g_pm_demo_ok;
static volatile int g_pm_demo_struct_ok;
static volatile int g_pm_demo_flags_ok;
static volatile int g_pm_demo_count_ok;
static volatile int g_pm_demo_mmio_ok;
static volatile int g_pm_demo_priv_ok;
static volatile int g_pm_demo_pmm_ok;
static volatile uint64_t g_pm_demo_pages;
static volatile uint64_t g_pm_demo_4k;
static volatile uint64_t g_pm_demo_2m;

static void physmap_demo(void)
{
    pmm_t *pmm = (pmm_t *)mem_pmm();
    int ok = 1;
    g_pm_demo_ok = 0;
    g_pm_demo_struct_ok = 0;
    g_pm_demo_flags_ok = 0;
    g_pm_demo_count_ok = 0;
    g_pm_demo_mmio_ok = 0;
    g_pm_demo_priv_ok = 0;
    g_pm_demo_pmm_ok = 0;
    g_pm_demo_pages = 0;
    g_pm_demo_4k = 0;
    g_pm_demo_2m = 0;

    uint64_t kr = aspace_kernel_root();
    uint64_t free_before = pmm->free_pages;

    const uint64_t *kl4 = (const uint64_t *)paging_phys_to_ptr(kr);
    if (kl4 == 0)
        return;

    /* 1. struktur: PML4[0] dan PML4[511] ada, kernel image & identity utuh */
    int struct_ok = 1;
    struct_ok = struct_ok && (kl4[0] & PTE_P) != 0;
    struct_ok = struct_ok && (kl4[511] & PTE_P) != 0;
    struct_ok = struct_ok && (kl4[511] & PTE_US) == 0;
    struct_ok = struct_ok && paging_walk(kr, (uint64_t)(uintptr_t)__kernel_text_start) != 0;
    struct_ok = struct_ok && paging_walk(kr, 0x100000ULL) == 0x100000ULL;
    g_pm_demo_struct_ok = struct_ok;

    /* 2. seluruh entri physmap: flag, PA, state PMM, cakupan lengkap */
    int flags_ok = 1;
    uint64_t mapped = 0;
    uint64_t first4k = 0, first2m = 0;
    const uint64_t *pdpt_hi = (const uint64_t *)paging_phys_to_ptr(kl4[511] & PTE_ADDR_MASK);
    if (pdpt_hi == 0)
        return;
    for (uint64_t pi = 0; pi < 8; pi++) {
        uint64_t pe = pdpt_hi[pi];
        if ((pe & PTE_P) == 0)
            continue;
        if ((pe & PTE_PS) != 0) {
            flags_ok = 0;
            continue;
        }
        const uint64_t *pd = (const uint64_t *)paging_phys_to_ptr(pe & PTE_ADDR_MASK);
        if (pd == 0) {
            flags_ok = 0;
            continue;
        }
        for (uint64_t di = 0; di < 512; di++) {
            uint64_t de = pd[di];
            if ((de & PTE_P) == 0)
                continue;
            uint64_t base_phys = (pi << 30) | (di << 21);
            if ((de & PTE_PS) != 0) {
                if ((de & (PTE_P | PTE_RW | PTE_NX)) != (PTE_P | PTE_RW | PTE_NX))
                    flags_ok = 0;
                if ((de & (PTE_US | PTE_PCD | PTE_PWT)) != 0)
                    flags_ok = 0;
                if ((de & PTE_2M_MASK) != base_phys)
                    flags_ok = 0;
                for (uint64_t j = 0; j < 512; j++) {
                    uint64_t pfn = (base_phys >> 12) + j;
                    if (pfn >= pmm->pages || pmm_state(pmm, pfn) == WOS_PMM_RESERVED)
                        flags_ok = 0;
                }
                mapped += 512;
                if (first2m == 0)
                    first2m = base_phys;
            } else {
                const uint64_t *pt = (const uint64_t *)paging_phys_to_ptr(de & PTE_ADDR_MASK);
                if (pt == 0) {
                    flags_ok = 0;
                    continue;
                }
                for (uint64_t ti = 0; ti < 512; ti++) {
                    uint64_t te = pt[ti];
                    if ((te & PTE_P) == 0)
                        continue;
                    uint64_t pa = base_phys + (ti << 12);
                    if ((te & (PTE_P | PTE_RW | PTE_NX)) != (PTE_P | PTE_RW | PTE_NX))
                        flags_ok = 0;
                    if ((te & (PTE_US | PTE_PCD | PTE_PWT)) != 0)
                        flags_ok = 0;
                    if ((te & PTE_ADDR_MASK) != pa)
                        flags_ok = 0;
                    uint64_t pfn = pa >> 12;
                    if (pfn >= pmm->pages || pmm_state(pmm, pfn) == WOS_PMM_RESERVED)
                        flags_ok = 0;
                    mapped++;
                    if (first4k == 0)
                        first4k = pa;
                }
            }
        }
    }
    g_pm_demo_pages = mapped;
    g_pm_demo_4k = first4k;
    g_pm_demo_2m = first2m;
    g_pm_demo_flags_ok = flags_ok;

    /* 3. cakupan: jumlah halaman terpetakan == halaman non-RESERVED PMM */
    int count_ok = (mapped > 0 && mapped == pmm->usable_pages) ? 1 : 0;
    count_ok = count_ok && first4k != 0 && first2m != 0;
    g_pm_demo_count_ok = count_ok;

    /* 4. MMIO / low reserve tidak punya alias WB di physmap */
    int mmio_ok = 1;
    mmio_ok = mmio_ok && paging_walk(kr, WOS_PHYS_MAP_BASE + 0x1000ULL) == 0;
    mmio_ok = mmio_ok && paging_walk(kr, WOS_PHYS_MAP_BASE + 0xFEC00000ULL) == 0;
    if (g_apic.lapic_phys != 0)
        mmio_ok = mmio_ok && paging_walk(kr, WOS_PHYS_MAP_BASE + g_apic.lapic_phys) == 0;
    g_pm_demo_mmio_ok = mmio_ok;

    /* 5. root privat nonaktif diakses lewat resolver physmap */
    int priv_ok = 1;
    aspace_t a;
    int have_a = 0;
    uint64_t a_root = 0;
    uint64_t data = 0;
    if (aspace_create(&a) == 1)
        have_a = 1;
    else
        priv_ok = 0;
    if (priv_ok) {
        if (aspace_root_of(&a, &a_root) != 1 || a_root == kr)
            priv_ok = 0;
    }
    if (priv_ok) {
        const uint64_t *al4 = (const uint64_t *)paging_phys_to_ptr(a_root);
        if (al4 == 0)
            priv_ok = 0;
    }
    if (priv_ok) {
        data = pmm_alloc(pmm);
        if (data == 0)
            priv_ok = 0;
    }
    if (priv_ok) {
        uint64_t tables = 0;
        if (vmm_map_phys_into(pmm, a_root, PHYSMAP_DEMO_VA, data, WOS_PAGE_SIZE,
                              PTE_P | PTE_RW | PTE_NX, 0, &tables) != 1)
            priv_ok = 0;
        uint64_t pa = 0;
        if (priv_ok) {
            if (vmm_walk_root(a_root, PHYSMAP_DEMO_VA, &pa, 0) != 1 || pa != data)
                priv_ok = 0;
        }
        uint64_t tbl[16];
        uint64_t n = paging_collect_tables(a_root, tbl, 16);
        if (n == 0 || tbl[0] != a_root)
            priv_ok = 0;
        for (uint64_t i = 0; i < n && i < 16; i++) {
            if (tbl[i] == 0 || (tbl[i] & 0xFFFULL) != 0 || tbl[i] >= WOS_PHYS_MAP_BYTES)
                priv_ok = 0;
        }
        if (vmm_unmap_into(a_root, PHYSMAP_DEMO_VA, 1) != 1)
            priv_ok = 0;
        uint64_t gone = 0;
        if (vmm_walk_root(a_root, PHYSMAP_DEMO_VA, &gone, 0) != 0)
            priv_ok = 0;
    }
    if (data != 0)
        (void)pmm_free(pmm, data, 1);
    if (have_a) {
        if (aspace_destroy(&a) != 1)
            priv_ok = 0;
        else if (aspace_is_valid(&a) != 0)
            priv_ok = 0;
    }
    g_pm_demo_priv_ok = priv_ok;

    g_pm_demo_pmm_ok = (pmm->free_pages == free_before) ? 1 : 0;
    ok = struct_ok && flags_ok && count_ok && mmio_ok && priv_ok && g_pm_demo_pmm_ok;
    g_pm_demo_ok = ok;
}

static void physmap_demo_dump(void)
{
    kprintf_kv("physmap_demo_ok", (uint64_t)g_pm_demo_ok);
    kprintf_kv("physmap_struct_ok", (uint64_t)g_pm_demo_struct_ok);
    kprintf_kv("physmap_flags_ok", (uint64_t)g_pm_demo_flags_ok);
    kprintf_kv("physmap_count_ok", (uint64_t)g_pm_demo_count_ok);
    kprintf_kv("physmap_mmio_ok", (uint64_t)g_pm_demo_mmio_ok);
    kprintf_kv("physmap_priv_ok", (uint64_t)g_pm_demo_priv_ok);
    kprintf_kv("physmap_pmm_ok", (uint64_t)g_pm_demo_pmm_ok);
    kprintf_kv("physmap_pages", g_pm_demo_pages);
    kprintf_kv("physmap_4k_pa", g_pm_demo_4k);
    kprintf_kv("physmap_2m_pa", g_pm_demo_2m);
}
#endif /* WOS_DEMO_PHYSMAP */

#ifdef WOS_DEMO_VMM_ROOT
/* --- N8.4.3.2: bukti runtime pemetaan berakar ------------------------- */

/*
 * VA contoh di PML4[2] (wilayah yang disediakan untuk user space nanti).
 * Tidak dipakai pemetaan lain, jadi root aktif tidak boleh memilikinya.
 */
#define VMM_DEMO_VA 0x0000010000000000ULL

static volatile int g_vmm_demo_ok;
static volatile uint64_t g_vmm_demo_pa;
static volatile uint64_t g_vmm_demo_tables;

static void vmm_demo_root(void)
{
    pmm_t *pmm = (pmm_t *)mem_pmm();
    int ok = 1;
    g_vmm_demo_ok = 0;
    g_vmm_demo_pa = 0;
    g_vmm_demo_tables = 0;

    uint64_t root = pmm_alloc(pmm);
    uint64_t data = pmm_alloc(pmm);
    if (root == 0 || data == 0)
        return;

    volatile uint8_t *z = (volatile uint8_t *)(uintptr_t)root;
    for (uint64_t i = 0; i < WOS_PAGE_SIZE; i++)
        z[i] = 0;
    z = (volatile uint8_t *)(uintptr_t)data;
    for (uint64_t i = 0; i < WOS_PAGE_SIZE; i++)
        z[i] = 0;
    ((uint64_t *)(uintptr_t)data)[0] = 0x524F4F5444454D4FULL; /* "ROOTDEMO" */

    uint64_t cr3_before = vmm_active_root();
    uint64_t *al4 = (uint64_t *)(uintptr_t)cr3_before;
    uint64_t active_entry_before = al4[PML4_INDEX(VMM_DEMO_VA)];

    uint64_t tables = 0;
    ok = ok && vmm_map_phys_into(pmm, root, VMM_DEMO_VA, data, WOS_PAGE_SIZE,
                                 PTE_P | PTE_RW | PTE_NX, 0, &tables) == 1;
    g_vmm_demo_tables = tables;
    ok = ok && tables == 3; /* PDPT + PD + PT */

    uint64_t pa = 0;
    uint64_t fl = 0;
    ok = ok && vmm_walk_root(root, VMM_DEMO_VA, &pa, &fl) == 1;
    ok = ok && pa == data;
    ok = ok && (fl & PTE_RW) != 0;
    ok = ok && (fl & PTE_US) == 0;
    ok = ok && (fl & PTE_P) != 0;
    g_vmm_demo_pa = pa;

    /* Root aktif tidak boleh tersentuh: CR3 sama, entri PML4[2] sama, dan VA
     * itu tetap tidak terpetakan pada root aktif. */
    ok = ok && vmm_active_root() == cr3_before;
    ok = ok && al4[PML4_INDEX(VMM_DEMO_VA)] == active_entry_before;
    uint64_t dummy = 0;
    ok = ok && vmm_walk_root(cr3_before, VMM_DEMO_VA, &dummy, 0) == 0;

    /* Reklamasi: root ini murni milik demo, jadi seluruh tabel di bawahnya
     * boleh dibebaskan (paging_collect_tables menyertakan PML4-nya). */
    uint64_t tbl[8];
    uint64_t n = paging_collect_tables(root, tbl, 8);
    for (uint64_t i = 0; i < n; i++)
        (void)pmm_free(pmm, tbl[i], 1);
    (void)pmm_free(pmm, data, 1);

    g_vmm_demo_ok = ok;
}

static void vmm_demo_root_dump(void)
{
    kprintf_kv("vmm_root_demo_ok", (uint64_t)g_vmm_demo_ok);
    kprintf_kv("vmm_root_demo_pa_ok", (g_vmm_demo_pa != 0) ? 1 : 0);
    kprintf_kv("vmm_root_demo_tables", g_vmm_demo_tables);
}
#endif /* WOS_DEMO_VMM_ROOT */

/* --- N8.4.2.2: bukti runtime process model ----------------------------- */

static volatile int g_proc_ok;
static volatile int32_t g_proc_status_seen;
static volatile int32_t g_proc_default_status;
static volatile int32_t g_proc_release_status;

static void proc_demo_entry(void *ctx)
{
    (void)ctx;
    process_exit(42); /* noreturn: simpan status lalu task_exit() */
}

/* Entry yang kembali normal: trampoline memanggil task_exit() tanpa
 * process_exit(), sehingga status harus default 0. */
static void proc_demo_entry_default(void *ctx)
{
    (void)ctx;
}

/*
 * Membuktikan di QEMU tiga jalur keluar yang berbeda:
 *   1. process_exit(42)  -> EXITING 42 -> DEAD 42
 *   2. release saat READY -> DEAD 0 (tanpa pernah menjalani task_exit)
 *   3. task_exit() langsung -> EXITING 0 -> DEAD 0
 * Ditambah: slot dipakai ulang menghasilkan PID baru sehingga PID lama basi.
 */
static void task_demo_process(void)
{
    int ok = 1;
    g_proc_status_seen = -1;
    g_proc_default_status = -1;
    g_proc_release_status = -1;

    wos_task_id_t a = task_create("proc-a", proc_demo_entry, 0,
                                  WOS_TASK_STACK_DEFAULT);
    if (a == 0) {
        g_proc_ok = 0;
        return;
    }

    wos_process_info_t pi;
    ok = ok && process_get_info(a, &pi) == 1 && pi.pid == a &&
         pi.state == WOS_PROC_ACTIVE && pi.exit_status == 0;

    /* Entry memanggil process_exit(42) lalu berpindah kembali ke bootstrap. */
    ok = ok && task_run_once(a) == 1;

    wos_task_info_t ti;
    ok = ok && task_get_info(a, &ti) == 1 && ti.state == WOS_TASK_TERMINATED;
    ok = ok && process_get_info(a, &pi) == 1 && pi.state == WOS_PROC_EXITING &&
         pi.exit_status == 42;
    g_proc_status_seen = pi.exit_status;

    ok = ok && task_reap() == 1;
    ok = ok && process_get_info(a, &pi) == 1 && pi.state == WOS_PROC_DEAD &&
         pi.pid == a && pi.exit_status == 42;

    /* Slot dipakai ulang: PID lama harus basi. Pelepasan saat READY tidak
     * pernah menjalani task_exit(), jadi status tetap 0. */
    wos_task_id_t b = task_create("proc-b", proc_demo_entry, 0,
                                  WOS_TASK_STACK_DEFAULT);
    ok = ok && b != 0 && b != a;
    ok = ok && process_get_info(a, &pi) == 0;
    ok = ok && process_get_info(b, &pi) == 1 && pi.state == WOS_PROC_ACTIVE;
    ok = ok && task_release(b) == 1;
    ok = ok && process_get_info(b, &pi) == 1 && pi.state == WOS_PROC_DEAD &&
         pi.exit_status == 0;
    g_proc_release_status = pi.exit_status;

    /* Jalur task_exit() langsung: status default 0, hook tetap berjalan. */
    wos_task_id_t d = task_create("proc-d", proc_demo_entry_default, 0,
                                  WOS_TASK_STACK_DEFAULT);
    ok = ok && d != 0;
    ok = ok && task_run_once(d) == 1;
    ok = ok && process_get_info(d, &pi) == 1 && pi.state == WOS_PROC_EXITING &&
         pi.exit_status == 0;
    g_proc_default_status = pi.exit_status;
    ok = ok && task_reap() == 1;
    ok = ok && process_get_info(d, &pi) == 1 && pi.state == WOS_PROC_DEAD &&
         pi.exit_status == 0;

    ok = ok && task_check_invariants() == 0;
    g_proc_ok = ok;
}

/* Baris detail yang dicetak. DEAD dipertahankan sampai slot dipakai ulang,
 * jadi tabel bisa penuh; 4 baris sudah cukup untuk membuktikan PID/state/
 * status tanpa membanjiri serial. Agregat per-state tetap lengkap. */
#define PROC_DUMP_ROWS 4u
static wos_process_slot_t g_proc_rows[PROC_DUMP_ROWS];

static void dump_process(void)
{
    wos_process_stats_t st;
    process_get_stats(&st);

    /* Snapshot singkat di dalam critical section; format dan cetak setelah
     * interrupt dipulihkan, sehingga tidak ada formatting di bawah IF=0. */
    wos_process_counts_t cnt;
    process_snapshot(g_proc_rows, PROC_DUMP_ROWS, &cnt);

    kputs("\n-- process --\n");
    kprintf_kv("proc_created", st.created);
    kprintf_kv("proc_exiting", st.exiting);
    kprintf_kv("proc_dead", st.dead);
    kprintf_kv("proc_released_before_exit", st.released_before_exit);
    kprintf_kv("proc_teardown", st.teardown_records);
    kprintf_kv("proc_teardown_unsupported", st.teardown_unsupported);
    kprintf_kv("proc_rejected_query", st.rejected_query);
    kprintf_kv("proc_rejected_create", st.rejected_create);
    kprintf_kv("proc_rejected_transition", st.rejected_transition);
    kprintf_kv("proc_active_now", cnt.active);
    kprintf_kv("proc_exiting_now", cnt.exiting);
    kprintf_kv("proc_dead_now", cnt.dead);
    kprintf_kv("proc_rows", cnt.rows);
    for (uint32_t i = 0; i < cnt.rows; i++) {
        kprintf_kv("proc_row_slot", g_proc_rows[i].slot);
        kprintf_kv("proc_row_pid", g_proc_rows[i].pid);
        kprintf_kv("proc_row_state", (uint64_t)g_proc_rows[i].state);
        /* exit_status hanya final pada EXITING/DEAD; ACTIVE tercetak 0. */
        kprintf_kv("proc_row_status", (uint64_t)g_proc_rows[i].exit_status);
        kprintf_kv("proc_row_flags", g_proc_rows[i].flags);
    }
    kprintf_kv("proc_ok", (uint64_t)g_proc_ok);
    kprintf_kv("proc_status", (uint64_t)g_proc_status_seen);
    kprintf_kv("proc_default_status", (uint64_t)g_proc_default_status);
    kprintf_kv("proc_release_status", (uint64_t)g_proc_release_status);
}

/* --- N8.3.2: bukti runtime system call --------------------------------- */

#define SC_TASK_CALLS 32u
#define SC_RSP_REPEAT 64u
/* GET_TASK_ID + 6 query (state, stack, generation, field salah, id 0, id asing). */
#define SC_QUERY_CALLS 7u

static volatile uint32_t g_sc_done_a;
static volatile uint32_t g_sc_done_b;
static volatile int g_sc_ticks_ok;
static volatile int32_t g_sc_yield_ret;
static volatile int g_sc_query_ok;
static volatile int32_t g_sc_query_state;

/*
 * N8.3.3.3: SYS_TASK_QUERY lewat jalur assembly dengan RDI/RSI nyata.
 * Membuktikan handler menafsirkan argumen yang benar-benar tiba, bukan
 * hanya nilai yang dipasang langsung di struct oleh test host.
 */
static int sc_task_query_self(void)
{
    int64_t id = wos_syscall0(WOS_SYS_GET_TASK_ID);
    if (id <= 0)
        return 0;

    int64_t st = wos_syscall2(WOS_SYS_TASK_QUERY, (uint64_t)id, WOS_TASKQ_STATE);
    int64_t sz = wos_syscall2(WOS_SYS_TASK_QUERY, (uint64_t)id, WOS_TASKQ_STACK_BYTES);
    int64_t gen = wos_syscall2(WOS_SYS_TASK_QUERY, (uint64_t)id, WOS_TASKQ_GENERATION);
    int64_t badf = wos_syscall2(WOS_SYS_TASK_QUERY, (uint64_t)id, 99u);
    int64_t badid = wos_syscall2(WOS_SYS_TASK_QUERY, 0u, WOS_TASKQ_STATE);
    int64_t unk = wos_syscall2(WOS_SYS_TASK_QUERY, 0xDEADBEEFull, WOS_TASKQ_STATE);

    g_sc_query_state = (int32_t)st;
    return (st == (int64_t)WOS_TASK_RUNNING &&
            sz == (int64_t)WOS_TASK_STACK_DEFAULT &&
            gen == (int64_t)((uint64_t)id >> 8) &&
            badf == -(int64_t)WOS_SYS_EINVAL &&
            badid == -(int64_t)WOS_SYS_EINVAL &&
            unk == -(int64_t)WOS_SYS_EINVAL)
               ? 1
               : 0;
}

/*
 * Task A: satu SYS_NOP yang diperpanjang (memaksa timer masuk di tengah
 * syscall), satu SYS_YIELD dari context task, lalu SYS_GET_TICKS berulang.
 */
static void sc_task_a(void *ctx)
{
    (void)ctx;
    g_sc_query_ok = sc_task_query_self();

    (void)wos_syscall0(WOS_SYS_NOP);
    g_sc_yield_ret = (int32_t)wos_syscall0(WOS_SYS_YIELD);

    uint64_t prev = (uint64_t)wos_syscall0(WOS_SYS_GET_TICKS);
    for (uint32_t i = 0; i < SC_TASK_CALLS; i++) {
        uint64_t now = (uint64_t)wos_syscall0(WOS_SYS_GET_TICKS);
        if (now < prev)
            g_sc_ticks_ok = 0;
        prev = now;
        g_sc_done_a++;
    }
}

static void sc_task_b(void *ctx)
{
    (void)ctx;
    uint64_t prev = (uint64_t)wos_syscall0(WOS_SYS_GET_TICKS);
    for (uint32_t i = 0; i < SC_TASK_CALLS; i++) {
        uint64_t now = (uint64_t)wos_syscall0(WOS_SYS_GET_TICKS);
        if (now < prev)
            g_sc_ticks_ok = 0;
        prev = now;
        g_sc_done_b++;
    }
}

static void syscall_demo(void)
{
    if (!syscall_enabled()) {
        kprintf_kv("sys_skipped", 1);
        kprintf_kv("sys_ok", 0);
        return;
    }

    int ok = 1;

    /* --- IF=0: syscall tidak boleh menyalakan interrupt --- */
    uint64_t flags = irq_save();
    int64_t if0_ret = wos_syscall0(WOS_SYS_NOP);
    int if0_after = irq_interrupts_enabled();
    irq_restore(flags);
    int if0_ok = (if0_ret == 0 && if0_after == 0) ? 1 : 0;
    if (!if0_ok)
        ok = 0;

    /* --- bootstrap, non-blocking --- */
    int64_t nop = wos_syscall0(WOS_SYS_NOP);
    int64_t id = wos_syscall0(WOS_SYS_GET_TASK_ID);
    int64_t t0 = wos_syscall0(WOS_SYS_GET_TICKS);
    int64_t t1 = wos_syscall0(WOS_SYS_GET_TICKS);
    int64_t boot_yield = wos_syscall0(WOS_SYS_YIELD);
    int64_t bad = wos_syscall0(999);

    int nop_ok = (nop == 0) ? 1 : 0;
    int id_ok = (id == 0) ? 1 : 0;
    int ticks_ok = (t1 >= t0) ? 1 : 0;
    int boot_yield_busy = (boot_yield == -(int64_t)WOS_SYS_EBUSY) ? 1 : 0;
    int enosys_ok = (bad == -(int64_t)WOS_SYS_ENOSYS) ? 1 : 0;
    ok = ok && nop_ok && id_ok && ticks_ok && boot_yield_busy && enosys_ok;

    /*
     * Guard: push nilai, syscall, pop. Nilai berada tepat di frame+176 —
     * slot pertama di atas frame 176 byte — sehingga membuktikan dua hal:
     * stub tidak menulis melewati frame, dan IRETQ memulihkan rsp tepat ke
     * nilai pemanggil (kalau tidak, popq membaca alamat lain).
     */
    uint64_t guard = 0xA5A5A5A5A5A5A5A5ull;
    uint64_t guard_out;
    __asm__ volatile("pushq %[g]\n\t"
                     "xorl %%eax, %%eax\n\t"
                     "syscall\n\t"
                     "popq %%rax\n\t"
                     : "=a"(guard_out)
                     : [g] "r"(guard)
                     : "rcx", "r11", "memory");
    int guard_ok = (guard_out == guard) ? 1 : 0;
    ok = ok && guard_ok;

    /*
     * N8.3.2.1: isi slot rsp/ss frame harus (F+176, 0x10). Probe merekam
     * sekali dari dalam dispatcher; hanya membaca, tidak menulis frame.
     */
    syscall_test_frame_probe = 1;
    (void)wos_syscall0(WOS_SYS_NOP);
    uint64_t probe_ss = syscall_frame_probe_ss;
    uint64_t probe_delta = syscall_frame_probe_rsp_delta;
    int frame_ok = (probe_ss == 0x10 &&
                    probe_delta == (uint64_t)WOS_SYSCALL_FRAME_BYTES) ? 1 : 0;
    ok = ok && frame_ok;

    /*
     * N8.3.3.3: ABI enam register argumen. Probe menyemai RDI/RSI/RDX/R10/R8/R9
     * dengan sentinel berbeda lalu menjalankan SYSCALL sungguhan; dispatcher
     * merekam keenam nilai yang TIBA di frame. Ini membuktikan pemetaan
     * register -> slot frame di jalur entry, yang tidak dapat dibuktikan oleh
     * uji preservasi (swap push/pop akan tetap lolos di sana).
     * RCX/R11 tidak dipakai: keduanya ditimpa arsitektur oleh SYSCALL.
     */
    static const uint64_t abi6_exp[6] = {
        (uint64_t)WOS_ABI6_SENTINEL_RDI, (uint64_t)WOS_ABI6_SENTINEL_RSI,
        (uint64_t)WOS_ABI6_SENTINEL_RDX, (uint64_t)WOS_ABI6_SENTINEL_R10,
        (uint64_t)WOS_ABI6_SENTINEL_R8,  (uint64_t)WOS_ABI6_SENTINEL_R9,
    };
    syscall_test_abi_capture = 1;
    syscall_probe_abi6();
    uint64_t abi6_bad = 0;
    for (uint32_t i = 0; i < 6u; i++) {
        if (syscall_abi_captured[i] != abi6_exp[i])
            abi6_bad |= (1ull << i);
    }
    int abi6_ok = (abi6_bad == 0) ? 1 : 0;
    ok = ok && abi6_ok;

    /*
     * N8.3.2.1: regresi balapan RAX. Stub memutar di jendela return dengan
     * rsp = F dan IF = 1 sampai timer bergerak 2 tick, sehingga interrupt
     * nyata masuk tepat di jendela yang dulu membuat rax berisi RIP frame
     * IRQ. Hasil harus tetap nilai tick yang sah (bukan alamat kode).
     */
    uint64_t ret_t0 = timer_tick_count;
    int64_t ret_spin = -1;
    int ret_armed = 0;
    if (timer_running() && irq_interrupts_enabled() && !irq_in_interrupt_context()) {
        syscall_test_ret_spin = 2;
        ret_armed = 1;
        ret_spin = wos_syscall0(WOS_SYS_GET_TICKS);
    }
    uint64_t ret_t1 = timer_tick_count;
    uint64_t ret_ticks = ret_t1 - ret_t0;
    int ret_window_ok =
        (!ret_armed || (ret_spin >= 0 && (uint64_t)ret_spin >= ret_t0 &&
                        (uint64_t)ret_spin <= ret_t1 && ret_ticks >= 2))
            ? 1
            : 0;
    ok = ok && ret_window_ok;

    /*
     * N8.3.2.1: return berulang di bawah interrupt. Setiap iterasi
     * membandingkan RSP sebelum/sesudah syscall; drift satu byte pun
     * terhitung. Interrupt timer tetap aktif.
     */
    uint64_t rsp_bad = syscall_probe_rsp_repeat(SC_RSP_REPEAT);
    int rsp_repeat_ok = (rsp_bad == 0) ? 1 : 0;
    ok = ok && rsp_repeat_ok;

    uint64_t extra_calls = 0;

    /*
     * N8.3.3.4: kontrol negatif penolakan ISR (hanya build
     * WOS_FAULT_SYSCALL_FROM_ISR). Handler timer menjalankan instruksi SYSCALL
     * sungguhan dari konteks ISR; dispatcher harus menolak dengan -EBUSY
     * SEBELUM handler apa pun, dan ISR harus kembali dengan aman.
     * sys_from_isr saja tidak cukup sebagai bukti: counter itu juga naik bila
     * penolakan dilewati, jadi hasilnya (sys_isr_ret) ikut diperiksa.
     */
    int from_isr_ok = 1;
    uint64_t from_isr_delta = 0;
#ifdef WOS_FAULT_SYSCALL_FROM_ISR
    if (timer_running() && irq_interrupts_enabled() && !irq_in_interrupt_context()) {
        wos_syscall_stats_t i0, i1;
        syscall_get_stats(&i0);
        syscall_isr_ret = 0x7FFFFFFF; /* sentinel: handler tidak boleh berjalan */
        syscall_test_isr_arm = 1;
        uint64_t until = timer_tick_count + 3u;
        while (timer_tick_count < until)
            __asm__ volatile("pause");
        syscall_get_stats(&i1);
        from_isr_delta = i1.from_isr - i0.from_isr;
        from_isr_ok = (from_isr_delta >= 1 &&
                       syscall_isr_ret == -(int64_t)WOS_SYS_EBUSY &&
                       i1.in_dispatch == 0)
                          ? 1
                          : 0;
        extra_calls += from_isr_delta;
    }
#endif
    ok = ok && from_isr_ok;

    /*
     * N8.3.3.2: fault injection frame rusak (hanya build WOS_FAULT_*).
     * Merusak rsp+ss sebelum validasi: dispatcher harus menolak dengan
     * -EINVAL, menaikkan bad_frame tepat satu, memulihkan field
     * return-critical, dan panggilan berikutnya harus normal lagi.
     */
    int bad_frame_ok = 1;
    int bad_frame_after_ok = 1;
#ifdef WOS_FAULT_SYSCALL_BAD_FRAME
    {
        wos_syscall_stats_t b0, b1;
        syscall_get_stats(&b0);
        syscall_test_corrupt_frame = 1; /* rsp dan ss menjadi 0 */
        int64_t cr = wos_syscall0(WOS_SYS_NOP);
        syscall_get_stats(&b1);
        bad_frame_ok = (cr == -(int64_t)WOS_SYS_EINVAL &&
                        b1.bad_frame == b0.bad_frame + 1)
                           ? 1
                           : 0;
        bad_frame_after_ok = (wos_syscall0(WOS_SYS_NOP) == 0) ? 1 : 0;
        extra_calls = 2;
    }
#endif
    ok = ok && bad_frame_ok && bad_frame_after_ok;

    /* Sentinel seluruh GPR yang wajib dipertahankan + restorasi rsp. */
    uint64_t regs_changed = syscall_probe_preserved();
    int regs_ok = (regs_changed == 0) ? 1 : 0;
    int rsp_ok = (syscall_probe_rsp_before == syscall_probe_rsp_after) ? 1 : 0;
    ok = ok && regs_ok && rsp_ok;

    /* --- dua task: preemption di tengah syscall --- */
    uint32_t done_a = 0;
    uint32_t done_b = 0;
    int tasks_ran = 0;
    if (timer_running() && irq_interrupts_enabled() && !irq_in_interrupt_context()) {
        g_sc_done_a = 0;
        g_sc_done_b = 0;
        g_sc_ticks_ok = 1;
        g_sc_yield_ret = -1;
        g_sc_query_ok = 0;
        g_sc_query_state = -1;
        syscall_demo_delay_ticks = 2;

        wos_task_id_t a = task_create("sc-a", sc_task_a, 0, WOS_TASK_STACK_DEFAULT);
        wos_task_id_t b = task_create("sc-b", sc_task_b, 0, WOS_TASK_STACK_DEFAULT);
        if (a != 0 && b != 0) {
            tasks_ran = 1;
            for (uint32_t i = 0; i < 400; i++) {
                wos_task_stats_t ts;
                task_get_stats(&ts);
                if (ts.used == 0)
                    break;
                if (!task_dispatch()) {
                    if (task_ready_count() == 0)
                        break;
                    continue;
                }
                (void)kwork_run(KWORK_DEFAULT_BUDGET);
            }
        }
        syscall_demo_delay_ticks = 0;
        done_a = g_sc_done_a;
        done_b = g_sc_done_b;
    }

    wos_syscall_stats_t st;
    syscall_get_stats(&st);

    int tasks_ok = tasks_ran ? ((done_a == SC_TASK_CALLS && done_b == SC_TASK_CALLS &&
                                 g_sc_ticks_ok && g_sc_yield_ret == 0)
                                    ? 1
                                    : 0)
                             : 1;
    int preempt_ok = tasks_ran ? ((st.in_dispatch_max >= 2) ? 1 : 0) : 1;
    int query_ok = tasks_ran ? (g_sc_query_ok ? 1 : 0) : 1;
    int balanced = (st.in_dispatch == 0) ? 1 : 0;
    int counters_ok = (st.overflow == 0 && st.underflow == 0 &&
                       st.if_mismatch == 0) ? 1 : 0;
#ifndef WOS_FAULT_SYSCALL_FROM_ISR
    /* Build produksi: tidak boleh ada syscall dari konteks ISR sama sekali.
     * Build injeksi sengaja memicunya, dan justru memeriksa hasilnya lewat
     * sys_from_isr_ok; kewajiban "from_isr == 0" tidak berlaku di sana. */
    if (st.from_isr != 0)
        counters_ok = 0;
#endif

    /* Jumlah pasti: 8 panggilan demo bootstrap + probe_preserved + probe
     * frame + regresi jendela return (bila timer aktif) + SC_RSP_REPEAT;
     * task A = NOP + YIELD + ticks awal + SC_TASK_CALLS;
     * task B = ticks awal + SC_TASK_CALLS. */
    uint64_t expected = 10u + (uint64_t)SC_RSP_REPEAT + extra_calls + 1u;
    if (ret_armed)
        expected += 1u;
    if (tasks_ran)
        expected += 3u + (uint64_t)SC_QUERY_CALLS + (uint64_t)SC_TASK_CALLS +
                    1u + (uint64_t)SC_TASK_CALLS;
    int calls_ok = (st.calls == expected) ? 1 : 0;

    ok = ok && tasks_ok && preempt_ok && balanced && counters_ok && calls_ok &&
         query_ok;

    kprintf_kv("sys_nop_ret", (uint64_t)nop);
    kprintf_kv("sys_id_match", (uint64_t)id_ok);
    kprintf_kv("sys_ticks_monotonic", (uint64_t)ticks_ok);
    kprintf_kv("sys_yield_ret", (uint64_t)(int64_t)g_sc_yield_ret);
    kprintf_kv("sys_boot_yield_busy", (uint64_t)boot_yield_busy);
    kprintf_kv("sys_enosys_ok", (uint64_t)enosys_ok);
    kprintf_kv("sys_guard_ok", (uint64_t)guard_ok);
    kprintf_kv("sys_frame_ok", (uint64_t)frame_ok);
    kprintf_kv("sys_frame_ss", probe_ss);
    kprintf_kv("sys_frame_rsp_delta", probe_delta);
    kprintf_kv("sys_ret_window_ok", (uint64_t)ret_window_ok);
    kprintf_kv("sys_ret_window_ticks", ret_ticks);
    kprintf_kv("sys_ret_window_ret", (uint64_t)ret_spin);
    kprintf_kv("sys_rsp_repeat_ok", (uint64_t)rsp_repeat_ok);
    kprintf_kv("sys_rsp_repeat_bad", rsp_bad);
    kprintf_kv("sys_bad_frame_ok", (uint64_t)bad_frame_ok);
    kprintf_kv("sys_bad_frame_after_ok", (uint64_t)bad_frame_after_ok);
    kprintf_kv("sys_abi6_ok", (uint64_t)abi6_ok);
    kprintf_kv("sys_abi6_bad", abi6_bad);
    kprintf_kv("sys_from_isr_ok", (uint64_t)from_isr_ok);
    kprintf_kv("sys_from_isr_delta", from_isr_delta);
    kprintf_kv("sys_isr_ret", (uint64_t)syscall_isr_ret);
    kprintf_kv("sys_task_query_ok", (uint64_t)query_ok);
    kprintf_kv("sys_task_query_state", (uint64_t)g_sc_query_state);
    kprintf_kv("sys_regs_ok", (uint64_t)regs_ok);
    kprintf_kv("sys_regs_changed", regs_changed);
    kprintf_kv("sys_rsp_ok", (uint64_t)rsp_ok);
    kprintf_kv("sys_if0_ok", (uint64_t)if0_ok);
    kprintf_kv("sys_tasks_a", (uint64_t)done_a);
    kprintf_kv("sys_tasks_b", (uint64_t)done_b);
    kprintf_kv("sys_calls_ok", (uint64_t)calls_ok);
    kprintf_kv("sys_skipped", tasks_ran ? 0 : 1);
    kprintf_kv("sys_ok", (uint64_t)ok);

#ifdef WOS_FAULT_SYSCALL_BAD_RIP
    /*
     * N8.3.3.2, kelas yang TIDAK dapat dipulihkan: rip adalah state pemanggil
     * yang sah dan tidak boleh dinormalkan. rip non-kanonik harus berakhir
     * #GP saat IRETQ -> exception_dispatch() -> kpanic (fail closed), bukan
     * diam-diam diperbaiki. Dijalankan paling akhir agar seluruh diagnostik
     * di atas sudah tercetak.
     */
    kprintf_kv("sys_bad_rip_armed", 1);
    syscall_test_corrupt_frame = 2;
    (void)wos_syscall0(WOS_SYS_NOP);
    kprintf_kv("sys_bad_rip_survived", 1); /* tidak boleh tercapai */
#endif
}

static void dump_task(void)
{
    wos_task_stats_t st;
    task_get_stats(&st);

    kputs("\n-- task --\n");
    kprintf_kv("task_capacity", st.capacity);
    kprintf_kv("task_used", st.used);
    kprintf_kv("task_ready", st.ready);
    kprintf_kv("task_running", st.running);
    kprintf_kv("task_stack_default", WOS_TASK_STACK_DEFAULT);
    kprintf_kv("task_stack_min", WOS_TASK_STACK_MIN);
    kprintf_kv("task_stack_max", WOS_TASK_STACK_MAX);
    kprintf_kv("task_retired", st.retired);
    /* N8.4.3.4.2: root address space yang dipakai scheduler harus sah. */
    kprintf_kv("task_root_ok", (task_kernel_root() != 0) ? 1 : 0);
    kprintf_kv("task_created", st.created);
    kprintf_kv("task_rejected_invalid", st.rejected_invalid);
    kprintf_kv("task_rejected_no_slot", st.rejected_no_slot);
    kprintf_kv("task_rejected_alloc", st.rejected_alloc);
    kprintf_kv("task_stack_bytes", st.stack_bytes);
    kprintf_kv("task_exited", st.exited);
    kprintf_kv("task_reaped", st.reaped);
    kprintf_kv("task_canary_failures", st.canary_failures);
    kprintf_kv("task_queued", st.queued);
    kprintf_kv("task_blocks", st.blocks);
    kprintf_kv("task_input_capacity", WOS_TASK_INPUT_CAPACITY);
    kprintf_kv("task_input_pending", task_input_pending());
    kprintf_kv("task_input_delivered", task_input_delivered());
    kprintf_kv("task_input_dropped", task_input_dropped());
    kprintf_kv("task_yields", st.yields);
    kprintf_kv("task_current_id", task_current_id());
    kprintf_kv("task_invariants", task_check_invariants());
    kprintf_kv("task_demo_ok", g_demo_ok);
    kprintf_kv("task_demo_slices", (uint64_t)g_demo_slices);
    kprintf_kv("task_demo_callee_saved", g_demo_callee_ok);
    kprintf_kv("task_demo_ran_a", (uint64_t)g_demo_ran_a);
    kprintf_kv("task_demo_ran_b", (uint64_t)g_demo_ran_b);
    kprintf_kv("task_demo_ran_c", (uint64_t)g_demo_ran_c);

    wos_task_runtime_t rt;
    task_get_runtime(&rt);
    kprintf_kv("task_selftest_ran", rt.ran ? 1 : 0);
    kprintf_kv("task_selftest_ok", rt.ok ? 1 : 0);
    kprintf_kv("task_selftest_runs", rt.runs);
    kprintf_kv("task_selftest_ctx_ok", rt.ctx_ok ? 1 : 0);
    kprintf_kv("task_selftest_in_task_stack", rt.in_task_stack ? 1 : 0);
    kprintf_kv("task_selftest_boot_intact", rt.boot_intact ? 1 : 0);
    kprintf_kv("task_selftest_canary_ok", rt.canary_ok ? 1 : 0);
    kprintf_kv("task_selftest_terminated", rt.state_terminated ? 1 : 0);
    kprintf_kv("task_selftest_stack_at_exit", rt.stack_bytes_at_exit);
    kprintf_kv("task_selftest_reaped", rt.reaped);
    kprintf_kv("task_selftest_id_changed", rt.id_changed ? 1 : 0);
    kprintf_kv("task_selftest_callee_saved", rt.callee_saved_ok ? 1 : 0);
    kprintf_kv("task_selftest_yield_ok", rt.yield_test_ok ? 1 : 0);
    kprintf_kv("task_selftest_task_if", rt.task_if_enabled ? 1 : 0);
    kprintf_kv("task_selftest_boot_if", rt.bootstrap_if_after ? 1 : 0);
    kprintf_kv("task_switch_count", st.switches);
    kprintf_kv("task_switch_violations", st.switch_violations);
    kprintf_kh("task_switch_trampoline_rsp", rt.trampoline_rsp);
    kprintf_kh("task_switch_entry_rsp", rt.entry_call_rsp);
    kprintf_kh("task_selftest_stack_addr", rt.task_stack_addr);
    kprintf_kh("task_selftest_boot_addr", rt.boot_stack_addr);
}

static void dump_console(void)
{
    const wos_term_t *t = console_terminal();

    kputs("\n-- console --\n");
    kputs("  serial = ");
    kputs(console_has_serial() ? "aktif" : "tidak tersedia");
    if (console_has_serial()) {
        kputs(" base=");
        kputhex(console_serial_base());
        kputs(" spcr=");
        kputs(console_serial_from_spcr() ? "ya" : "tidak");
    }
    kputs("\n");

    kputs("  framebuffer = ");
    kputs(console_has_framebuffer() ? "aktif" : "tidak tersedia");
    kputs("\n");
    if (console_has_framebuffer()) {
        kprintf_kv("term_cols", t->cols);
        kprintf_kv("term_rows", t->rows);
        kprintf_kv("term_cells", (uint64_t)t->cols * t->rows);
    }
}

void kernel_main(const wos_bootinfo_t *bi)
{
    console_early_init();

    /* Validasi kontrak sebelum BootInfo dipakai untuk apa pun. */
    if (bi == NULL)
        kpanic("loader memberikan BootInfo NULL");
    if (bi->magic != WOS_BOOTINFO_MAGIC)
        kpanic("magic BootInfo tidak cocok");
    if ((bi->version >> 16) != WOS_BOOTINFO_VERSION_MAJOR)
        kpanic("major version BootInfo tidak didukung");
    if (bi->size < (uint32_t)sizeof(wos_bootinfo_t))
        kpanic("BootInfo lebih kecil dari yang diharapkan");
    if (wos_bootinfo_checksum(bi) != bi->checksum)
        kpanic("checksum BootInfo tidak valid");
    if (bi->memmap_desc_size != WOS_MEMDESC_SIZE)
        kpanic("ukuran descriptor memory map tidak dikenal");

    /* --- N8.4.4.1: CPU + resolver bootstrap + ACPI/MADT sebelum PMM --- */
    cpu_detect(&g_cpu);
    klog(WOS_LOG_INFO, "CPUID selesai");
    klog_hex(WOS_LOG_DEBUG, "cpuid_max_leaf", g_cpu.max_leaf);
    klog_hex(WOS_LOG_DEBUG, "cpuid_max_ext_leaf", g_cpu.max_ext_leaf);
    kprintf_kv("cpuid_max_phyaddr", g_cpu.max_phyaddr);
    kprintf_kv("cpuid_max_phyaddr_valid", (uint64_t)g_cpu.max_phyaddr_valid);

    vmm_resolver_bootstrap();

    wos_acpi_t acpi = {0};
    madt_info_t madt = {0};
    int have_acpi = 0;
    int have_madt = 0;
    if ((bi->flags & WOS_BI_FLAG_ACPI) != 0)
        have_acpi = acpi_init(&acpi, bi->rsdp_phys);

    const wos_memdesc_t *mm_desc = (const wos_memdesc_t *)(uintptr_t)bi->memmap_ptr;
    uint64_t mm_count = bi->memmap_count;

    /* Baru setelah kontrak valid: parse kandidat SPCR + terminal. UART SPCR
     * belum diakses di sini (R4). */
    console_platform_init(bi, have_acpi ? &acpi : 0);
#ifdef WOS_TEST_SPCR
    {
        /* Test seam QEMU: tabel SPCR sintetis melewati jalur validasi/flow
         * yang sama (spcr_parse_table + mmio_range_valid). Alamat MMIO
         * 0xFEDC0000 tidak berada di RAM usable dan tidak punya UART nyata:
         * loopback gagal -> fallback COM1; peta UC + verifikasi PTE tetap
         * diuji nyata. */
        uint8_t t[68];
        memset(t, 0, sizeof(t));
        t[0] = 'S'; t[1] = 'P'; t[2] = 'C'; t[3] = 'R';
        t[4] = 68; t[8] = 2;
        t[36] = 0x00; /* 16550 compatible */
        t[40] = 0x00; /* System Memory */
        t[41] = 8; t[42] = 0; t[43] = 1;
        t[44] = 0x00; t[45] = 0x00; t[46] = 0xDC; t[47] = 0xFE; /* 0xFEDC0000 */
        t[58] = 3; /* 115200 */
        int offered = console_spcr_offer_table(t, sizeof(t), mm_desc, mm_count);
        kprintf_kv("spcr_test_offered", (uint64_t)offered);
    }
#endif
#ifdef WOS_TEST_SPCR_IO
    {
        /* Seam uji ACPI-05: SPCR System I/O 0x3F8 (COM1). Tidak ada PTE MMIO;
         * status siap/aktif tidak boleh mengklaim UC verified. */
        uint8_t t[68];
        memset(t, 0, sizeof(t));
        t[0] = 'S'; t[1] = 'P'; t[2] = 'C'; t[3] = 'R';
        t[4] = 68; t[8] = 2;
        t[36] = 0x00; /* 16550 compatible */
        t[40] = 0x01; /* System I/O */
        t[41] = 8; t[42] = 0; t[43] = 1;
        t[44] = 0xF8; t[45] = 0x03; /* 0x3F8 */
        t[58] = 3; /* 115200 */
        int offered = console_spcr_offer_table(t, sizeof(t), mm_desc, mm_count);
        kprintf_kv("spcr_io_test_offered", (uint64_t)offered);
    }
#endif
    kprintf_kv("spcr_present", (uint64_t)console_spcr_candidate());
    if (console_spcr_candidate()) {
        const wos_spcr_t *sp = console_spcr_info();
        kprintf_kv("spcr_mmio", (uint64_t)sp->mmio);
        kprintf_kh("spcr_base", sp->base);
        kprintf_kv("spcr_page_len", sp->page_len);
        kprintf_kv("spcr_baud", (uint64_t)sp->baud);
    }

    console_set_color(WOS_COLOR_LIGHT_CYAN, WOS_COLOR_BLACK);
    kputs("\n");
    kputs("=================================================\n");
    kputs("  WowokOS Next  -  kernel N4 (TerminalWork)\n");
    kputs("=================================================\n");
    console_set_color(WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK);

    console_set_color(WOS_COLOR_LIGHT_GREEN, WOS_COLOR_BLACK);
    kputs("[ok] BootInfo tervalidasi (magic, version, size, checksum)\n");
    console_set_color(WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK);

    /* --- N8.4.4.1: MADT + kandidat halaman MMIO (sebelum alokasi PMM) --- */
    if (have_acpi) {
        const void *apic_tbl = acpi_find(&acpi, "APIC");
        if (apic_tbl != 0) {
            uint32_t len = rd32u((const uint8_t *)apic_tbl + 4);
            have_madt = madt_parse(&madt, apic_tbl, len);
            if (have_madt) {
                /* R3: kandidat perangkat tidak boleh menunjuk RAM usable. */
                madt_filter_devices(&madt, mm_desc, mm_count);
#ifdef WOS_TEST_MADT_PARTIAL
                /* Seam uji ACPI-04: satu IOAPIC valid + satu overlap RAM
                 * usable (0x100000 ada di descriptor usable QEMU). */
                madt.ioapic_count = 2;
                madt.ioapic[0].address = 0xFEC00000u;
                madt.ioapic[1].address = 0x100000u;
                madt.ioapic_rejected = 0;
                madt_filter_devices(&madt, mm_desc, mm_count);
                kprintf_kv("madt_partial_test_injected", 1);
                kprintf_kv("madt_partial_ioapic_rejected", (uint64_t)madt.ioapic_rejected);
                kprintf_kv("madt_partial_ioapic_count", (uint64_t)madt.ioapic_count);
                kprintf_kv("madt_topology_usable", (uint64_t)madt_topology_usable(&madt));
#endif
            }
        }
    }

    uint64_t apic_msr = 0;
    int apic_msr_valid = 0;
    (void)cpu_read_apic_base(&g_cpu, &apic_msr, &apic_msr_valid);
    apic_platform_result_t apic_pr = {0};
    apic_platform_check(cpu_has(&g_cpu, WOS_FEAT_APIC), apic_msr_valid, apic_msr,
                        g_cpu.max_phyaddr, g_cpu.max_phyaddr_valid,
                        have_madt ? madt.local_apic_address : 0,
                        have_madt ? madt.address_overridden : 0, &apic_pr);
#ifdef WOS_FAULT_PIC
    /* fault injection: paksa APIC tidak siap -> fallback PIC */
    apic_pr.status = WOS_APIC_BAD_ADDRESS;
    apic_pr.phys = 0;
#endif
    if (apic_pr.status == WOS_APIC_OK &&
        !madt_device_addr_ok(apic_pr.phys, 4096ULL, mm_desc, mm_count)) {
        klog(WOS_LOG_WARN, "APIC: alamat LAPIC tidak valid terhadap memory map; fallback PIC");
        apic_pr.status = WOS_APIC_BAD_ADDRESS;
        apic_pr.phys = 0;
    }
    if (have_madt) {
        /* ACPI-04: kandidat IOAPIC yang ditolak = topology tidak lengkap;
         * jangan inisialisasi APIC dengan daftar parsial. */
        int topo_ok = madt_topology_usable(&madt);
        if (!topo_ok)
            klog(WOS_LOG_WARN, "MADT: kandidat IOAPIC ditolak; topology tidak lengkap -> fallback PIC");
        apic_platform_require_complete_topology(&apic_pr, topo_ok);
    }

    mmio_page_t mmio[WOS_MMIO_PAGE_CAP];
    int mmio_n = 0;
    int mmio_ok = 1;
    uint64_t lapic_mask = 0;
    if (g_cpu.max_phyaddr_valid && g_cpu.max_phyaddr >= 36u && g_cpu.max_phyaddr <= 52u)
        lapic_mask = ((1ULL << g_cpu.max_phyaddr) - 1ULL) & ~0xFFFULL;
    mmio_ok = mmio_ok && mmio_collect_lapic(mmio, &mmio_n, WOS_MMIO_PAGE_CAP, apic_msr,
                                            lapic_mask, &apic_pr, have_madt ? &madt : 0,
                                            mm_desc, mm_count);
    mmio_ok = mmio_ok && mmio_collect_ioapic(mmio, &mmio_n, WOS_MMIO_PAGE_CAP,
                                             have_madt ? &madt : 0, mm_desc, mm_count);
    mmio_ok = mmio_ok && console_spcr_plan_mmio(mmio, &mmio_n, WOS_MMIO_PAGE_CAP);
    if (!mmio_ok)
        kpanic("daftar halaman MMIO penuh");

    /* --- N5: fondasi CPU dan interrupt --- */
    gdt_init();
    klog(WOS_LOG_INFO, "GDT 64-bit + TSS terpasang (CS=0x08, DS=0x10, TR=0x18)");

    idt_init();
    klog(WOS_LOG_INFO, "IDT 256 entri terpasang; interrupt global tetap nonaktif (IF=0)");

    /* N8.3.2: syscall memerlukan GDT (0x08/0x10) dan IDT (exception) siap.
     * Kegagalan tidak fatal: kernel tetap berjalan tanpa fasilitas syscall. */
    if (syscall_init(&g_cpu))
        klog(WOS_LOG_INFO, "syscall aktif: SYSCALL/IRETQ, STAR/LSTAR/FMASK, EFER.SCE");
    else
        klog(WOS_LOG_WARN, "syscall tidak aktif (CPU tidak mendukung atau verifikasi MSR gagal)");

    cpu_dump(&g_cpu);

    /* --- N7.1: physical memory manager --- */
    if (!mem_init(bi))
        kpanic("PMM gagal diinisialisasi");
    /* N8.4.4.1: seluruh halaman MMIO direservasi sebelum alokasi pertama. */
    for (int i = 0; i < mmio_n; i++) {
        if (!pmm_reserve((pmm_t *)mem_pmm(), mmio[i].page, WOS_PAGE_SIZE))
            kpanic("reservasi halaman MMIO gagal");
    }
    kprintf_kv("mmio_reserved_pages", (uint64_t)mmio_n);
    int spcr_reserved = console_spcr_reserve((pmm_t *)mem_pmm());
    kprintf_kv("spcr_reserved_ok", (uint64_t)spcr_reserved);
    if (!mem_selftest())
        kpanic("pmm self-test gagal");
    klog(WOS_LOG_INFO, "PMM siap; self-test alokasi/free/double-free lulus");
    mem_dump();

    /* --- N7.2: kernel-owned paging --- */
    if (!vmm_build(&g_vmm, (pmm_t *)mem_pmm(), bi, cpu_has(&g_cpu, WOS_FEAT_NX)))
        kpanic("VMM gagal membangun page table");
    if (!vmm_enable_protection(&g_vmm))
        kpanic("gagal mengaktifkan proteksi (NXE/CR0.WP)");
    if (!vmm_validate(&g_vmm, (pmm_t *)mem_pmm(), bi))
        kpanic("page table baru tidak valid sebelum CR3 switch");
    klog(WOS_LOG_INFO, "page table kernel tervalidasi; memindahkan CR3");
    vmm_switch(&g_vmm);
    /* N8.4.3.3: catat root kernel (CR3 saat ini) untuk address space. */
    aspace_init((pmm_t *)mem_pmm());
    /* N8.4.3.4.2: serahkan root kernel ke scheduler. Sumber otoritatifnya
     * tetap aspace_kernel_root(); task tidak pernah menebak nilainya. */
    task_set_kernel_root(aspace_kernel_root());
    /* N8.4.3.4.4: registry butuh pemindai referensi untuk membuktikan bahwa
     * sebuah root tidak dipakai task/process sebelum dibebaskan. */
    aspace_set_ref_scanners(task_root_in_use, process_root_in_use);
    if (!vmm_post_check(&g_vmm, bi))
        kpanic("akses gagal setelah CR3 switch");
    if (!vmm_read_check())
        kpanic("baca sah dari .text/.rodata gagal");
    klog(WOS_LOG_INFO, "CR3 berpindah; proteksi NX/WP aktif dan akses terverifikasi");
    vmm_dump(&g_vmm);

    /* R4/R5: setelah CR3 final aktif -> peta UC SPCR, verifikasi PTE, baru
     * aktivasi UART. Gagal di tahap mana pun = COM1 tetap dipakai. */
    kprintf_kv("spcr_stage_after_switch", 1);
    {
        int spcr_active = console_spcr_activate((pmm_t *)mem_pmm());
        int spcr_state = console_spcr_state();
        kprintf_kv("spcr_state_after_activate", (uint64_t)spcr_state);
        kprintf_kv("spcr_uc_verified", (uint64_t)console_spcr_uc_verified());
        kprintf_kv("spcr_active", (uint64_t)spcr_active);
        kprintf_kv("spcr_fallback_com1", (uint64_t)(spcr_active ? 0 : 1));
        if (spcr_active)
            klog(WOS_LOG_INFO, "SPCR UART aktif setelah peta UC terverifikasi");
        else if (console_spcr_candidate())
            klog(WOS_LOG_WARN, "SPCR tidak diaktifkan; COM1 tetap dipakai");
    }

    /* --- N7.4: kernel heap --- */
    uint64_t heap_pages = 0;
    uint64_t heap_tables = 0;
    if (!vmm_map_range((pmm_t *)mem_pmm(), WOS_HEAP_VMA, WOS_HEAP_SIZE, &heap_pages,
                       &heap_tables))
        kpanic("gagal memetakan rentang virtual heap");
    if (!kheap_init((void *)(uintptr_t)WOS_HEAP_VMA, WOS_HEAP_SIZE))
        kpanic("gagal inisialisasi heap");
    if (!kheap_selftest())
        kpanic("heap self-test gagal");
    klog(WOS_LOG_INFO, "heap siap; self-test alignment/split/coalesce/exhaustion lulus");
    kprintf_kv("heap_pmm_pages", heap_pages);
    kprintf_kv("heap_table_pages", heap_tables);
    kheap_dump();

    /* DIAGNOSTIC: demo dimatikan sementara. */

    /* --- N7.5b review: audit tipe cache dari IA32_PAT ---
     * Memastikan PCD=1 PWT=1 PAT=0 memang UC, dan bahwa pemetaan lain tidak
     * berubah tipe cache tanpa sengaja. Tidak mengubah konfigurasi apa pun. */
    vmm_cache_audit_t cache;
    if (!vmm_cache_audit(&cache, bi))
        klog(WOS_LOG_ERROR, "audit cache: ada pemetaan dengan tipe tidak diharapkan");
    else
        klog(WOS_LOG_INFO,
             "audit cache (PAT): MMIO memilih UC, kernel/heap/RAM WB, framebuffer UC-; "
             "MTRR belum diaudit");
    vmm_cache_dump(&cache);

    /* --- N7.5a: fondasi interrupt controller --- */
    if (have_madt) {
        klog(WOS_LOG_INFO, "MADT tervalidasi (signature, panjang, checksum, sub-entri)");
        dump_madt(&madt);
    } else {
        klog(WOS_LOG_WARN, "MADT tidak tersedia/tidak valid; APIC belum dapat dikonfigurasi");
    }

    irqres_reset();
    irq_init();
    if (!irq_selftest())
        kpanic("self-test jalur IRQ gagal");
    klog(WOS_LOG_INFO, "PIC di-remap ke 0x20; seluruh IRQ dimask; IF tetap 0");
    irq_dump();

    /* --- N7.5b: Local APIC dan I/O APIC ---
     * Tidak ada sti, tidak ada unmask, tidak ada timer. Kalau APIC tidak
     * tersedia, PIC tetap dipakai dan tetap dimask. */
    int apic_ok = apic_platform_init(&g_apic, &g_cpu, have_madt ? &madt : 0,
                                     (pmm_t *)mem_pmm(), &apic_pr);
    if (apic_ok)
        klog(WOS_LOG_INFO,
             "Local APIC + I/O APIC siap; LVT dan redirection entry dimask, IF tetap 0");
    else
        klog(WOS_LOG_WARN, "APIC tidak siap; fallback PIC (tetap dimask, tanpa interrupt)");
    apic_dump(&g_apic);

#ifdef WOS_FAULT_NX_EXEC
    klog(WOS_LOG_WARN, "fault injection: eksekusi halaman NX (.rodata)");
    {
        void (*fn)(void) = (void (*)(void))(uintptr_t)__kernel_rodata_start;
        fn();
    }
#endif
#ifdef WOS_FAULT_RO_WRITE
    klog(WOS_LOG_WARN, "fault injection: tulis ke halaman read-only (.text)");
    *(volatile uint64_t *)(uintptr_t)__kernel_text_start = 0;
#endif

#ifdef WOS_FAULT_VMM_UNMAP
    /* Uji negatif: VA di jendela higher-half yang sengaja tidak dipetakan.
     * Membuktikan #PF setelah migrasi tetap menghasilkan dump diagnostik. */
    klog(WOS_LOG_WARN, "fault injection: akses VA yang sengaja tidak dipetakan");
    *(volatile uint64_t *)(uintptr_t)0xFFFFFFFF90000000ULL = 1;
#endif

    /* --- N7.5f: work queue ---
     * Diinisialisasi SEBELUM produsen mana pun diaktifkan (timer di bawah). */
    if (!kwork_init())
        kpanic("inisialisasi work queue gagal");
    /* N7.6b.1: model task siap, tetapi belum ada task yang dibuat maupun
     * dijalankan pada milestone ini. */
    if (!task_init())
        kpanic("inisialisasi model task gagal");
    klog(WOS_LOG_INFO, "work queue siap: 64 entri, budget 8 per iterasi");

    /* --- N7.5c: LAPIC timer ---
     * Ditempatkan setelah seluruh fault injection lama supaya uji N5-N7.3
     * tetap berjalan dengan IF=0 seperti sebelumnya. */
    int timer_ok = timer_init(bi, &g_apic);
    if (timer_ok)
        klog(WOS_LOG_INFO, "timer LAPIC berjalan; interrupt global aktif (hanya vektor timer)");
    else
        klog(WOS_LOG_WARN, "timer LAPIC tidak siap; interrupt global tetap nonaktif");
    timer_dump();

    /* N7.5e.2: buktikan critical section sampling storm benar-benar dieksekusi
     * pada IF=1 dan IF=0, bukan sekadar "poll bisa dipanggil". */
    {
        irqres_lock_report_t lk;
        irqres_lock_selftest(timer_ticks(), &lk);
        kprintf_kv("irqres_lock_if1_tested", lk.if1_tested ? 1 : 0);
        kprintf_kv("irqres_lock_if1_ok", lk.if1_ok ? 1 : 0);
        kprintf_kv("irqres_lock_if0_tested", lk.if0_tested ? 1 : 0);
        kprintf_kv("irqres_lock_if0_ok", lk.if0_ok ? 1 : 0);
        kprintf_kv("irqres_lock_cs_runs", (uint64_t)lk.cs_runs);
        kprintf_kv("irqres_lock_ok", lk.ok ? 1 : 0);
        if (!lk.ok)
            kpanic("critical section irqres tidak terbukti atau mengubah IF");
    }

#ifdef WOS_FAULT_AFTER_TIMER
    /* Exception setelah IF=1: membuktikan jalur exception/panic tetap benar
     * saat timer berjalan. */
    klog(WOS_LOG_WARN, "fault injection: #UD setelah timer aktif (IF=1)");
    __asm__ volatile("ud2" ::: "memory");
#endif

    /* --- N6 / N7.5d: keyboard, IRQ1 bila seluruh jalur siap --- */
    int kb_ok = input_init();
    if (kb_ok) {
        if (input_irq1_activate(&g_apic, &g_apic.routing))
            klog(WOS_LOG_INFO, "keyboard IRQ1 aktif; polling dihentikan");
        else
            klog(WOS_LOG_WARN, "IRQ1 tidak dapat diaktifkan; input tetap polling");
    } else {
        klog(WOS_LOG_WARN, "keyboard tidak tersedia; input dinonaktifkan");
    }
    /* N7.6b.2: bukti runtime context switch — dua task benar-benar berjalan di
     * stack-nya sendiri lalu kembali ke bootstrap. Dilewati bila IF=0. */
    (void)task_selftest();
    task_demo();

    dump_input(kb_ok, timer_ok);
    dump_irqres();
    dump_kwork();
    dump_idle();
    dump_task();

    /* N7.6c.3: deferred work -> task, setelah snapshot boot tercetak. */
    task_demo_deferred();
    dump_deferred();

    /* N7.7.2: block/wake + wait queue, setelah snapshot boot tercetak. */
    task_demo_block();
    dump_block();

    /* N7.7.3.2: mutex + counting semaphore. */
    task_demo_sync();
    dump_sync();

    /* N7.7.4.2: manual-reset event. */
    task_demo_event();
    dump_event();

    /* N7.7.5.2: IPC non-blocking. */
    task_demo_ipc();
    dump_ipc();

    /* N7.7.5.3: IPC blocking + ISR refill race. */
    task_demo_ipc_block();
    dump_ipc_block();

    /* N7.7.5.6: stress 2 produsen / 2 konsumen, kapasitas 2. */
    task_demo_ipc_stress();
    dump_ipc_stress();

    /* N7.7.6.3: X04-A producer task_exit, consumer melanjutkan. */
    task_demo_lifecycle();
    dump_lifecycle();

    /* N8.4.2.2: tabel process, exit atomik, dan reklamasi berbasis snapshot. */
    task_demo_process();
    dump_process();

    /* N8.2.3: preemption timer nyata (dua task CPU-bound). */
    task_demo_preempt();

    /* N8.3.2: syscall dari bootstrap dan dari task yang di-preempt. */
    syscall_demo();
    syscall_dump();

    /* N8.4.3.2: root kedua dibangun dan ditelusuri tanpa berpindah CR3.
     * Sengaja dijalankan setelah seluruh demo scheduler/IPC: pekerjaan
     * tambahan sebelum demo task menggeser fase tick timer dan membuat
     * jendela HLT pada demo BLOCKED menjadi tidak deterministik. */
    /* DIAG: demo dimatikan sementara. */

#ifdef WOS_DEMO_CR3
    cr3_demo();
    cr3_demo_dump();
#endif

#ifdef WOS_DEMO_BOUND
    bound_demo();
    bound_demo_dump();
#endif

#ifdef WOS_DEMO_PHYSMAP
    physmap_demo();
    physmap_demo_dump();
#endif

#ifdef WOS_DEMO_HIGH
    high_half_demo();
    high_half_demo_dump();
#endif

#ifdef WOS_DEMO_ASPACE
    aspace_demo();
    aspace_demo_dump();
#endif

#ifdef WOS_DEMO_VMM_ROOT
    /* N8.4.3.2: root kedua dibangun dan ditelusuri tanpa berpindah CR3.
     *
     * Hanya pada build demo khusus. Boot normal sengaja tidak memuatnya:
     * pekerjaan tambahan (alokasi/bebas halaman PMM + tiga baris output)
     * menggeser waktu boot, dan sesi keyboard QMP mengirim tombol dengan
     * jeda tetap sehingga tombol dapat terantre sebelum shell siap. Itu
     * membuat hitungan event task input melenceng dari rentang 19..21.
     * Memisahkan demo menjaga boot normal identik dengan baseline. */
    vmm_demo_root();
    vmm_demo_root_dump();
#endif

#ifdef WOS_FAULT_IRQ_CONFLICT
    /*
     * Uji negatif pada registry HIDUP (berisi timer + keyboard nyata):
     *   A. konflik GSI saja   - GSI 1 milik keyboard, vector 0x32 bebas
     *   B. konflik vector saja - vector 0x31 milik keyboard, GSI 3 bebas
     *   C. vector reserved     - 0x0E dengan GSI bebas
     * Ketiganya harus ditolak tanpa mengubah resource yang ada, dan `out`
     * tidak boleh ditulis. Snapshot pasca-injeksi dicetak terpisah supaya CI
     * tidak memeriksa snapshot sebelum injeksi.
     */
    {
        int out_ok = 1;
        irqres_t *dup = 0;
        irqres_request_t q;

        memset(&q, 0, sizeof(q));
        q.owner = "fault-gsi";
        q.gsi = 1;
        q.vector = 0x32;
        q.ioapic = 0;
        q.redir = 1;
        int gsi_rej = !irqres_claim(&q, &dup);
        if (dup != 0)
            out_ok = 0;
        if (!gsi_rej)
            irqres_release(dup);
        kprintf_kv("irq_conflict_gsi_rejected", gsi_rej ? 1 : 0);

        dup = 0;
        memset(&q, 0, sizeof(q));
        q.owner = "fault-vector";
        q.gsi = 3;
        q.vector = 0x31;
        q.ioapic = 0;
        q.redir = 3;
        int vec_rej = !irqres_claim(&q, &dup);
        if (dup != 0)
            out_ok = 0;
        if (!vec_rej)
            irqres_release(dup);
        kprintf_kv("irq_conflict_vector_rejected", vec_rej ? 1 : 0);

        dup = 0;
        memset(&q, 0, sizeof(q));
        q.owner = "fault-reserved";
        q.gsi = 2;
        q.vector = 0x0E; /* exception */
        q.ioapic = 0;
        q.redir = 2;
        int res_rej = !irqres_claim(&q, &dup);
        if (dup != 0)
            out_ok = 0;
        if (!res_rej)
            irqres_release(dup);
        kprintf_kv("irq_reserved_rejected", res_rej ? 1 : 0);

        kprintf_kv("irq_conflict_out_null", out_ok ? 1 : 0);
        kprintf_kv("irq_conflict_done", 1);
    }
    /* Snapshot SETELAH injeksi: inilah yang harus diperiksa CI. */
    dump_irqres_named("_post");
    kprintf_kv("irq_post_unhandled", irq_dispatch_stray_count());
    kprintf_kv("irq_post_spurious", irq_dispatch_spurious_count());
#endif
    shell_init(bi, &g_cpu);

    kputs("\n-- handoff --\n");
    kprintf_kh("bootinfo_ptr", (uint64_t)(uintptr_t)bi);
    kprintf_kh("kernel_entry_runtime", (uint64_t)(uintptr_t)&kernel_main);
    kprintf_kh("kernel_virt_base", bi->kernel_virt_base);
    kprintf_kh("kernel_phys_base", bi->kernel_phys_base);
    kprintf_kv("kernel_size", bi->kernel_size);
    kprintf_kh("page_table_root", bi->page_table_root);
    kprintf_kh("stack_phys", bi->stack_phys);
    kprintf_kv("stack_size", bi->stack_size);
    kprintf_kh("image_start", (uint64_t)(uintptr_t)__kernel_start);
    kprintf_kh("image_end", (uint64_t)(uintptr_t)__kernel_end);

    kputs("\n-- bootinfo --\n");
    kprintf_kh("version", bi->version);
    kprintf_kh("size", bi->size);
    kprintf_kh("flags", bi->flags);
    kputs("  loader_name = ");
    {
        char name[33];
        for (int i = 0; i < 32; i++)
            name[i] = bi->loader_name[i];
        name[32] = 0;
        kputs(name);
        kputs("\n");
    }
    kprintf_kh("loader_version", bi->loader_version);
    kprintf_kh("protocol_version", bi->protocol_version);

    kputs("\n-- memory map --\n");
    kprintf_kh("memmap_ptr", bi->memmap_ptr);
    kprintf_kv("memmap_count", bi->memmap_count);
    kprintf_kv("memmap_desc_size", bi->memmap_desc_size);
    kprintf_kv("src_desc_size", bi->memmap_src_desc_size);
    kprintf_kv("src_desc_version", bi->memmap_src_desc_version);
    dump_memmap(bi);

    kputs("\n-- acpi --\n");
    kprintf_kh("rsdp_phys", bi->rsdp_phys);

    kputs("\n-- framebuffer --\n");
    if (bi->flags & WOS_BI_FLAG_FRAMEBUFFER) {
        kprintf_kh("fb_phys", bi->fb.phys_base);
        kprintf_kh("fb_virt", bi->fb.virt_base);
        kprintf_kv("fb_size", bi->fb.size);
        kprintf_kv("width", bi->fb.width);
        kprintf_kv("height", bi->fb.height);
        kprintf_kv("pitch", bi->fb.pitch);
        kputs("  pixel_format = ");
        kputs(pixel_format_name(bi->fb.pixel_format));
        kputs("\n");
        if (bi->fb.pixel_format == WOS_PIXEL_BIT_MASK) {
            kprintf_kh("red_mask", bi->fb.red_mask);
            kprintf_kh("green_mask", bi->fb.green_mask);
            kprintf_kh("blue_mask", bi->fb.blue_mask);
        }
    } else {
        kputs("  tidak tersedia (headless)\n");
    }

    kputs("\n-- initrd --\n");
    if (bi->flags & WOS_BI_FLAG_INITRD) {
        kprintf_kh("initrd_phys", bi->initrd_phys);
        kprintf_kv("initrd_size", bi->initrd_size);
    } else {
        kputs("  tidak ada\n");
    }

    dump_console();

    kputs("\n-- warna terminal --\n");
    for (int c = 0; c < 16; c++) {
        console_set_color((uint8_t)c, WOS_COLOR_BLACK);
        kputs("##");
    }
    console_set_color(WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK);
    kputs("  palet 16 warna\n");

#if defined(WOS_FAULT_UD) || defined(WOS_FAULT_GP) || defined(WOS_FAULT_PF)
    fault_selftest();
#endif

#ifdef WOS_FAULT_TASK_EXIT_BOOT
    /* V06: task_exit() dari bootstrap harus ditolak dengan panic yang jelas,
     * bukan crash. Hanya ada di build fault injection. */
    task_exit();
#endif

    /* Milestone boot baru ditandai setelah semua inisialisasi selesai.
     * Bila panic sudah terjadi, BOOTOK tidak akan pernah diumumkan. */
    boot_mark_ready();

    if (boot_can_announce()) {
        console_set_color(WOS_COLOR_LIGHT_GREEN, WOS_COLOR_BLACK);
        kputs("\nBOOTOK\n");
        console_set_color(WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK);
        kputs("[wos] kernel mencapai titik henti; sistem idle.\n");
    } else {
        console_set_color(WOS_COLOR_YELLOW, WOS_COLOR_BLACK);
        kputs("\n[wos] BOOTOK ditahan: milestone boot tidak selesai\n");
        console_set_color(WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK);
    }

#ifdef WOS_TEST_EXIT
    /* Hook CI: isa-debug-exit QEMU. Exit code host = (0x10 << 1) | 1 = 33.
     * Pada perangkat keras asli port ini tidak dipakai sehingga aman. */
    __asm__ volatile("outb %0, %1" ::"a"((uint8_t)0x10), "Nd"((uint16_t)0x501));
#endif

    /* Mode interaktif.
     *
     * Urutan per iterasi: input (polling bila IRQ1 tidak aktif) -> work queue
     * -> idle. HLT hanya dieksekusi idle_step() bila IF aktif, timer berjalan,
     * dan tidak ada pekerjaan tertunda; kalau tidak, loop tetap berputar
     * dengan `pause`. */
    idle_init();
    shell_start();
    for (;;) {
        shell_task();
        /* Worker: hanya konteks kernel normal, budget tetap 8 per iterasi.
         * Callback berjalan tanpa memegang lock queue dan tanpa interrupt
         * dimatikan. */
        (void)kwork_run(KWORK_DEFAULT_BUDGET);
        /* Scheduler satu langkah: bila ada task READY, jalankan satu slice dan
         * jangan tidur. Idle/HLT hanya ketika tidak ada task yang siap. */
        if (!task_dispatch()) {
            if (!idle_step())
                __asm__ volatile("pause");
        }
    }
}
