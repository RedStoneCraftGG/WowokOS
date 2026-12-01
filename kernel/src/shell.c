/*
 * WowokOS Next - shell minimal (N6-B)
 *
 * Bukan scheduler: shell_task() dipanggil dari loop idle kernel dan
 * mengambil input lewat polling. Tidak ada `sti` di sini.
 */
#include "wos/console.h"
#include "wos/cpu.h"
#include "wos/input.h"
#include "wos/input_ipc.h"
#include "wos/ipc.h"
#include "wos/idle.h"
#include "wos/io.h"
#include "wos/irq.h"
#include "wos/irq_dispatch.h"
#include "wos/irqres.h"
#include "wos/kwork.h"
#include "wos/linein.h"
#include "wos/mem.h"
#include "wos/shell.h"
#include "wos/string.h"
#include "wos/task.h"
#include "wos/timer.h"

static const char *const g_cmds[] = { "help", "echo",   "clear", "cpu", "mem",
                                      "hist", "irq",    "work",  "idle",
                                      "inputtask", "ipckbd", "version", 0 };

static linein_t g_li;
static const wos_bootinfo_t *g_bi;
static const wos_cpu_t *g_cpu;
static uint32_t g_seen_dropped;

static void cmd_input_task(void);

static int eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static const char *complete(const char *prefix)
{
    uint32_t n = (uint32_t)strlen(prefix);
    const char *match = 0;
    int hits = 0;

    for (int i = 0; g_cmds[i]; i++) {
        if (n == 0 || strncmp(g_cmds[i], prefix, n) == 0) {
            match = g_cmds[i];
            hits++;
        }
    }
    return hits == 1 ? match : 0;
}

static void cmd_mem(void)
{
    if (g_bi == 0) {
        kputs("  BootInfo tidak tersedia\n");
        return;
    }
    const wos_memdesc_t *e = (const wos_memdesc_t *)(uintptr_t)g_bi->memmap_ptr;
    uint64_t usable = 0;
    uint64_t total = 0;

    for (uint64_t i = 0; i < g_bi->memmap_count; i++) {
        total += e[i].length;
        if (e[i].type == WOS_MEM_USABLE)
            usable += e[i].length;
    }
    kputs("  entri  = ");
    kputdec(g_bi->memmap_count);
    kputs("\n  usable = ");
    kputdec(usable);
    kputs(" byte\n  total  = ");
    kputdec(total);
    kputs(" byte\n");

    const pmm_t *p = mem_pmm();
    kputs("  pmm total/usable/reserved = ");
    kputdec(p->pages);
    kputs("/");
    kputdec(p->usable_pages);
    kputs("/");
    kputdec(p->reserved_pages);
    kputs("\n  pmm allocated/free = ");
    kputdec(p->allocated_pages);
    kputs("/");
    kputdec(p->free_pages);
    kputs("\n");
}

static void cmd_hist(void)
{
    uint32_t n = linein_history_count(&g_li);
    if (n == 0) {
        kputs("  (riwayat kosong)\n");
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        kputs("  ");
        kputdec(i + 1);
        kputs("  ");
        kputs(linein_history(&g_li, i));
        kputs("\n");
    }
}

/* N7.6a: status idle loop dan keputusan HLT. */
static void cmd_idle(void)
{
    idle_stats_t st;
    idle_get_stats(&st);

    int if_on = irq_interrupts_enabled() ? 1 : 0;
    int timer_on = timer_running() ? 1 : 0;
    int pending = kwork_pending() ? 1 : 0;
    int in_isr = irq_in_interrupt_context() ? 1 : 0;

    kprintf_kv("idle_hlt_count", st.hlt_count);
    kprintf_kv("idle_wakeup_count", st.wakeup_count);
    kprintf_kv("idle_poll_fallback_count", st.poll_fallback_count);
    kprintf_kv("idle_if_invalid_count", st.if_invalid_count);
    kprintf_kv("idle_tick", timer_ticks());
    kprintf_kv("idle_if_enabled", if_on);
    kprintf_kv("idle_timer_running", timer_on);
    kprintf_kv("idle_work_pending", pending);
    kprintf_kv("idle_in_interrupt", in_isr);
    kprintf_kv("idle_can_hlt", idle_decide(if_on, timer_on, pending, in_isr));
}

/* N7.5f: status work queue + bukti handoff ISR -> worker. */
static void cmd_work(void)
{
    kwork_stats_t st;
    kwork_get_stats(&st);

    kprintf_kv("kwork_capacity", KWORK_QUEUE_CAPACITY);
    kprintf_kv("kwork_budget", KWORK_DEFAULT_BUDGET);
    kprintf_kv("kwork_scheduled", st.scheduled);
    kprintf_kv("kwork_executed", st.executed);
    kprintf_kv("kwork_pending", st.pending);
    kprintf_kv("kwork_high_watermark", st.high_watermark);
    kprintf_kv("kwork_rejected_full", st.rejected_full);
    kprintf_kv("kwork_rejected_invalid", st.rejected_invalid);
    kprintf_kv("kwork_run_calls", st.run_calls);
    kprintf_kv("kwork_context_rejected", st.context_rejected);
    kprintf_kv("kwork_in_interrupt", irq_in_interrupt_context() ? 1 : 0);

    timer_kwork_demo_t d;
    timer_kwork_demo_get(&d);
    kprintf_kv("kwork_demo_scheduled", d.scheduled_ok ? 1 : 0);
    kprintf_kv("kwork_demo_sched_tick", d.scheduled_tick);
    kprintf_kv("kwork_demo_runs", d.runs);
    kprintf_kv("kwork_demo_in_interrupt", d.ran_in_interrupt ? 1 : 0);
    kprintf_kv("kwork_demo_if", d.ran_if_enabled ? 1 : 0);
    kprintf_kv("kwork_demo_run_tick", d.ran_tick);
}

static void cmd_irq(void)
{
    int irq1 = 0, irq12 = 0;
    int have_bits = input_irq_bits(&irq1, &irq12);

    kputs("  input_mode = ");
    kputs(input_mode() == WOS_INPUT_MODE_IRQ ? "interrupt" : "polling");
    kputs("\n");
    kprintf_kh("input_irq_vector", (uint64_t)input_irq_vector());

    /*
     * Snapshot konsisten: tanpa ini, satu IRQ1 yang masuk di antara dua
     * pembacaan membuat count dan eoi berbeda satu dan laporan tampak
     * seperti kehilangan EOI. Yang dijaga hanya pembacaan diagnostik;
     * handler dan urutan EOI tidak berubah.
     */
    uint64_t snap_flags = irq_save();
    uint64_t n_irq = input_irq_count();
    uint64_t n_eoi = input_irq_eoi_count();
    irq_restore(snap_flags);

    kprintf_kv("input_irq_count", n_irq);
    kprintf_kv("input_irq_eoi", n_eoi);
    kprintf_kv("input_irq_matches", (n_irq == n_eoi) ? 1 : 0);
    kprintf_kv("input_mouse_dropped", input_irq_mouse_dropped());
    kprintf_kv("input_overrun", input_irq_overrun());
    kprintf_kv("input_queue_pushed", input_received());
    kprintf_kv("input_queue_dropped", input_dropped());
    kprintf_kv("i8042_irq1", have_bits ? (uint64_t)irq1 : 0);
    kprintf_kv("i8042_irq12", have_bits ? (uint64_t)irq12 : 0);
    kprintf_kv("timer_ticks", timer_ticks());

    kprintf_kv("irq_route_failures", irqres_route_failures());
    kprintf_kv("irq_unhandled", irq_dispatch_stray_count());
    kprintf_kv("irq_spurious", irq_dispatch_spurious_count());

    for (int i = 0; i < WOS_IRQRES_MAX; i++) {
        const irqres_t *r = irqres_slot(i);
        if (r == 0)
            continue;
        kputs("  irqres[");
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
        kputs(" redir=");
        if (r->gsi == WOS_IRQRES_NO_GSI)
            kputs("-");
        else
            kputdec(r->redir);
        kputs(" handler=");
        kputdec(r->handler_attached ? 1 : 0);
        kputs(" routed=");
        kputdec(r->routed ? 1 : 0);
        kputs(" irq=");
        kputdec(r->irqs);
        kputs(" eoi=");
        kputdec(r->eois);
        kputs(" storm=");
        kputdec(r->storm_windows);
        kputs("\n");
    }
}

/* --- N7.7.5.4: keyboard -> IPC demo --- */

static wos_ipc_t g_kbd_q;
static wos_msg_t g_kbd_slots[1]; /* kapasitas 1: drop mudah dipicu */
#define IPCKBD_MAX_CONSUMERS 2
static wos_task_id_t g_kbd_task[IPCKBD_MAX_CONSUMERS];

/* Konsumen: menerima lewat blocking receive dan mencetak tiap event. */
static void ipckbd_consumer(void *arg)
{
    uint32_t idx = (uint32_t)(uintptr_t)arg;

    for (;;) {
        wos_msg_t m;
        if (!wos_ipc_receive(&g_kbd_q, &m)) {
            kputs("[ipckbd] consumer berhenti\n");
            return;
        }

        wos_ipc_kbd_t k;
        memcpy(&k, m.data, sizeof(k));

        kputs("[ipckbd#");
        kputdec(idx);
        kputs("] ev key=");
        kputdec(k.key);
        kputs(" ch=");
        if (k.ch != 0)
            kputc(k.ch);
        else
            kputc('.');
        kputs(" mods=");
        kputdec(k.mods);
        kputs(" down=");
        kputdec(k.pressed);
        kputs("\n");
    }
}

static void cmd_ipckbd(const char *args)
{
    if (eq(args, "stat")) {
        kputs("[ipckbd] stat q=");
        kputdec(g_kbd_q.count);
        kputs(" pub=");
        kputdec(input_ipc_published());
        kputs(" drop=");
        kputdec(input_ipc_dropped());
        kputs("\n");
        return;
    }

    if (eq(args, "run")) {
        if (!input_ipc_attached()) {
            kputs("[ipckbd] belum terpasang\n");
            return;
        }
        /*
         * Slot dipilih dari task yang masih HIDUP, bukan dari penghitung yang
         * bisa basi: konsumen yang sudah TERMINATED/direap tidak lagi
         * dihitung, dan slotnya dipakai ulang. Identitas tetap generation-safe
         * lewat task_get_info().
         */
        int slot = -1;
        for (uint32_t i = 0; i < IPCKBD_MAX_CONSUMERS; i++) {
            if (!input_ipc_task_alive(g_kbd_task[i])) {
                slot = (int)i;
                break;
            }
        }
        if (slot < 0) {
            kputs("[ipckbd] consumer sudah maksimum\n");
            return;
        }

        uint32_t idx = (uint32_t)slot + 1u;
        wos_task_id_t id = task_create("ipckbd", ipckbd_consumer,
                                       (void *)(uintptr_t)idx,
                                       WOS_TASK_STACK_MIN);
        if (id == 0) {
            kputs("[ipckbd] gagal membuat task\n");
            return;
        }
        g_kbd_task[slot] = id;

        /* Tunggu sampai seluruh konsumen HIDUP benar-benar BLOCKED, supaya
         * pembuktian "IRQ membangunkan receiver yang tertidur" deterministik.
         * Shell berjalan di konteks bootstrap, jadi konsumen dijalankan lewat
         * task_dispatch() (bukan task_yield yang hanya berlaku di task). */
        int blocked = 0;
        for (int i = 0; i < 16; i++) {
            int live = 0;
            blocked = 0;
            for (uint32_t k = 0; k < IPCKBD_MAX_CONSUMERS; k++) {
                if (!input_ipc_task_alive(g_kbd_task[k]))
                    continue;
                live++;
                wos_task_info_t info;
                if (task_get_info(g_kbd_task[k], &info) &&
                    info.state == WOS_TASK_BLOCKED)
                    blocked++;
            }
            if (live > 0 && blocked == live)
                break;
            if (!task_dispatch())
                break;
        }

        kputs("[ipckbd] ready blocked=");
        kputdec(blocked);
        kputs(" q=");
        kputdec(g_kbd_q.count);
        kputs("\n");
        return;
    }

    /* Tanpa argumen: inisialisasi + attach, tanpa konsumen. */
    if (input_ipc_attached()) {
        kputs("[ipckbd] sudah terpasang\n");
        return;
    }
    memset(&g_kbd_q, 0, sizeof(g_kbd_q));
    if (!wos_ipc_init(&g_kbd_q, g_kbd_slots, 1)) {
        kputs("[ipckbd] init gagal\n");
        return;
    }
    if (!input_ipc_attach(&g_kbd_q)) {
        kputs("[ipckbd] attach gagal\n");
        return;
    }
    kputs("[ipckbd] attached cap=1\n");
}

static void exec_line(const char *line)
{
    char cmd[16];
    uint32_t i = 0;

    while (line[i] && line[i] != ' ' && i < sizeof(cmd) - 1) {
        cmd[i] = line[i];
        i++;
    }
    cmd[i] = 0;

    const char *args = line[i] ? line + i + 1 : "";
    while (*args == ' ')
        args++;

    if (cmd[0] == 0)
        return;

    if (eq(cmd, "help")) {
        kputs("perintah: help echo clear cpu mem hist irq work idle inputtask ipckbd version\n");
    } else if (eq(cmd, "echo")) {
        kputs(args);
        kputs("\n");
    } else if (eq(cmd, "clear")) {
        console_clear();
    } else if (eq(cmd, "cpu")) {
        if (g_cpu)
            cpu_dump(g_cpu);
    } else if (eq(cmd, "mem")) {
        cmd_mem();
    } else if (eq(cmd, "hist")) {
        cmd_hist();
    } else if (eq(cmd, "irq")) {
        cmd_irq();
    } else if (eq(cmd, "work")) {
        cmd_work();
    } else if (eq(cmd, "idle")) {
        cmd_idle();
    } else if (eq(cmd, "inputtask")) {
        cmd_input_task();
    } else if (eq(cmd, "ipckbd")) {
        cmd_ipckbd(args);
    } else if (eq(cmd, "version")) {
        kputs("WowokOS Next - N7.5d keyboard IRQ1\n");
    } else {
        kputs("perintah tidak dikenal: ");
        kputs(cmd);
        kputs("\n");
    }
}

/* --- N7.6c.4: task pembaca input (demo/diagnostik) --- */

/*
 * Task contoh yang mengambil event dari antrean tap milik subsistem task.
 * Shell sudah mengonsumsi event aslinya; task hanya membaca salinan, jadi
 * tidak ada event yang dicuri dan shell tidak terpengaruh.
 */
static void input_reader_entry(void *arg)
{
    (void)arg;

    wos_task_input_t ev;
    uint32_t got = 0;
    uint32_t shown = 0;

    kputs("[input-task] jalan\n");
    while (got < WOS_TASK_INPUT_CAPACITY && task_poll_input(&ev)) {
        got++;
        if (shown < 8) {
            kputs("[input-task] #");
            kputdec(got);
            kputs(" key=");
            kputdec(ev.key);
            kputs(" ch=");
            kputc((ev.ch >= 32 && ev.ch < 127) ? ev.ch : '.');
            kputs(" mods=");
            kputdec(ev.mods);
            kputs(" down=");
            kputdec(ev.pressed);
            kputs("\n");
            shown++;
        }
        /* Satu slice per event: shell dan loop utama tetap berjalan. */
        (void)task_yield();
    }
    kputs("[input-task] selesai: ");
    kputdec(got);
    kputs(" event\n");
}

static void cmd_input_task(void)
{
    /* Task hanya dapat berjalan bila context switch sah (IF=1). */
    if (!irq_interrupts_enabled()) {
        kputs("input-task butuh IF=1\n");
        return;
    }

    /* Snapshot sebelum pembuatan: pemanggilan kedua membuktikan task
     * sebelumnya sudah direap (used=0, stack_bytes=0, reaped bertambah). */
    wos_task_stats_t st;
    task_get_stats(&st);
    kputs("[input-task] stat used=");
    kputdec(st.used);
    kputs(" stack_bytes=");
    kputdec(st.stack_bytes);
    kputs(" reaped=");
    kputdec(st.reaped);
    kputs(" pending=");
    kputdec(task_input_pending());
    kputs(" dropped=");
    kputdec(task_input_dropped());
    kputs("\n");

    wos_task_id_t id =
        task_create("in-tap", input_reader_entry, 0, WOS_TASK_STACK_MIN);
    if (id == 0) {
        kputs("input-task: gagal membuat task\n");
        return;
    }
    kputs("[input-task] dibuat\n");
}

void shell_init(const wos_bootinfo_t *bi, const wos_cpu_t *cpu)
{
    g_bi = bi;
    g_cpu = cpu;
    g_seen_dropped = 0;
    linein_init(&g_li, complete);
}

void shell_start(void)
{
    kputs("\n[wos] shell N6 aktif. Ketik 'help'.\n");
    linein_prompt(&g_li);
}

void shell_task(void)
{
    input_poll();

    /* Deteksi storm di konteks kernel, bukan di ISR. Hanya mencatat. */
    int storms = irqres_poll(timer_ticks());
    if (storms > 0) {
        kputs("\n[irq] storm terdeteksi pada ");
        kputdec((uint64_t)storms);
        kputs(" sumber; lihat perintah 'irq'\n");
        linein_prompt(&g_li);
        kputs(g_li.buf);
    }

    /* Diagnostik overflow queue: dilaporkan sekali per kejadian. */
    uint32_t dropped = input_dropped();
    if (dropped != g_seen_dropped) {
        uint32_t lost = dropped - g_seen_dropped;
        g_seen_dropped = dropped;
        kputs("\n[input] queue penuh: ");
        kputdec(lost);
        kputs(" event dibuang\n");
        linein_prompt(&g_li);
        kputs(g_li.buf);
    }

    kb_event_t ev;
    char line[WOS_LINE_MAX];
    while (input_get(&ev)) {
        if (linein_feed(&g_li, &ev, line, sizeof(line))) {
            exec_line(line);
            linein_prompt(&g_li);
        }
    }
}
