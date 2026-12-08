/*
 * WowokOS Next - LAPIC timer xAPIC (N7.5c)
 *
 * Referensi waktu: PIT 8254 channel 2, mode 0 (one-shot), gate aktif.
 * Frekuensi PIT 1.193182 MHz adalah properti perangkat 8254 (osilator
 * 14.31818 MHz / 12), bukan asumsi tentang QEMU.
 *
 * Frekuensi bus APIC tidak diasumsikan: diukur pada dua jendela (20 ms dan
 * 40 ms) dan kedua hasil harus sepakat dalam 10%. Setelah timer berjalan,
 * laju tick diukur lagi pada jendela 50 ms.
 *
 * ISR hanya menambah penghitung dan menulis EOI: tanpa heap, tanpa console,
 * tanpa alokasi, tanpa loop panjang.
 */
#include "wos/apic_hw.h"
#include "wos/console.h"
#include "wos/idt.h"
#include "wos/io.h"
#include "wos/irq.h"
#include "wos/irq_dispatch.h"
#include "wos/irqres.h"
#include "wos/kwork.h"
#include "wos/log.h"
#include "wos/ipc.h"
#include "wos/sync.h"
#include "wos/syscall.h"
#include "wos/task.h"
#include "wos/string.h"
#include "wos/timer.h"

#define PIT_CH2 0x42
#define PIT_CMD 0x43
/* channel 2, lobyte/hibyte, mode 0, biner */
#define PIT_MODE_CH2 0xB0

#define PIT_GATE_PORT 0x61
#define PIT_GATE_BIT 0x01
#define PIT_SPEAKER_BIT 0x02
#define PIT_OUT_BIT 0x20

/* Batas spin sebagai jaring pengaman bila perangkat tidak menanggapi. */
#define PIT_SPIN_LIMIT 4000000ULL
/* Jeda antar-poll: polling port I/O serapat mungkin membuat QEMU sibuk
 * melayani exit I/O dan menunda pemrosesan timer, sehingga tick terlihat
 * lebih sedikit dari seharusnya. */
#define PIT_POLL_DELAY 16
#define TICK_SPIN_LIMIT 400000000ULL

extern void isr_stub_timer(void);
extern void isr_stub_spurious(void);
extern void isr_stub_stray(void);

static timer_state_t g_t;
static apic_state_t *g_apic;
static irqres_t *g_res;
static uint64_t g_text_lo;
static uint64_t g_text_hi;

/* Ditulis hanya oleh ISR, dibaca oleh kernel. 64-bit aligned load/store
 * atomik pada x86_64, dan ISR hanya menambah. */
/* N8.2.4.3: diekspor agar task sentinel dapat menunggu tick tanpa
 * memanggil fungsi (panggilan akan mengacaukan register uji). */
volatile uint64_t timer_tick_count;
static volatile uint64_t g_irqs;
static volatile uint64_t g_eois;
static volatile uint64_t g_bad_frames;
/* Diagnostik N7.7.6.4.3.2: pernah melihat depth dispatcher != 0 di handler. */
static volatile int g_irq_ctx_seen;

/* --- N7.5f: demonstrasi produsen ISR -> work queue --- */

/* Tick saat ISR menjadwalkan pekerjaan demo. Boot mencapai BOOTOK pada
 * ~30-60 tick, jadi 300 tick memberi margin ~10x: pekerjaan tidak pernah
 * dijadwalkan sebelum loop utama berjalan, bahkan pada host yang lambat. */
#define WOS_KWORK_DEMO_TICK 300u

static int g_demo_state; /* 0 = belum dijadwalkan, 1 = sudah dicoba sekali */
static int g_demo_scheduled_ok;
static uint64_t g_demo_scheduled_tick;
static uint32_t g_demo_runs;
static int g_demo_ran_in_isr;
static int g_demo_ran_if;
static uint64_t g_demo_ran_tick;

/* Dijalankan worker di konteks kernel normal, bukan di ISR. */
static void kwork_demo_callback(void *context)
{
    (void)context;
    g_demo_runs++;
    g_demo_ran_in_isr = irq_in_interrupt_context();
    g_demo_ran_if = irq_interrupts_enabled();
    g_demo_ran_tick = timer_ticks();
}

void timer_kwork_demo_get(timer_kwork_demo_t *out)
{
    if (out == 0)
        return;
    out->scheduled_ok = g_demo_scheduled_ok;
    out->scheduled_tick = g_demo_scheduled_tick;
    out->runs = g_demo_runs;
    out->ran_in_interrupt = g_demo_ran_in_isr;
    out->ran_if_enabled = g_demo_ran_if;
    out->ran_tick = g_demo_ran_tick;
}

/*
 * Satu kali tunggu PIT channel 2. Port 0x61 sudah dibuka pemanggil
 * (pit_wait_total): gate aktif dan speaker mati selama jendela pengukuran.
 */
static int pit_wait_us(uint32_t us)
{
    uint32_t count = pit_count_for_us(us);

    outb(PIT_CMD, PIT_MODE_CH2);
    outb(PIT_CH2, (uint8_t)(count & 0xFF));
    outb(PIT_CH2, (uint8_t)(count >> 8));
    io_wait();

    /* Mode 0 menurunkan OUT saat counter dimuat. Kalau OUT masih tinggi dari
     * pengukuran sebelumnya, penantian akan selesai seketika dan jendela
     * menjadi jauh lebih pendek dari yang diminta — ini pernah terjadi dan
     * membuat laju tick terbaca jauh di bawah target. */
    int out_low = 0;
    uint64_t spin = 0;
    while (spin++ < PIT_SPIN_LIMIT) {
        if ((inb(PIT_GATE_PORT) & PIT_OUT_BIT) == 0) {
            out_low = 1;
            break;
        }
        for (int i = 0; i < PIT_POLL_DELAY; i++)
            __asm__ volatile("pause");
    }
    if (!out_low)
        return 0;

    for (spin = 0; spin < PIT_SPIN_LIMIT; spin++) {
        if (inb(PIT_GATE_PORT) & PIT_OUT_BIT)
            return 1;
        for (int i = 0; i < PIT_POLL_DELAY; i++)
            __asm__ volatile("pause");
    }
    return 0;
}

/* PIT hanya sanggup satu kali tunggu <= 65535 count (~54.9 ms). Jendela yang
 * lebih panjang dipecah; tanpa ini count dijepit dan durasi sebenarnya jauh
 * lebih pendek dari yang diasumsikan. */
#define PIT_MAX_WAIT_US 50000u

/*
 * Satu jendela pengukuran.
 *
 * Port 0x61 disimpan di awal dan DIKEMBALIKAN pada semua jalur, termasuk
 * timeout: hanya bit gate (0) dan speaker (1) yang diubah, bit 2..3
 * dipertahankan apa adanya, dan bit 4/5 yang read-only tidak ditulis balik.
 * Pemulihan dilakukan per jendela (bukan per potongan) karena menutup gate di
 * tengah jendela mengubah perilaku counter.
 */
static int pit_wait_total(uint32_t us)
{
    uint8_t saved = inb(PIT_GATE_PORT);
    int ok = 1;

    outb(PIT_GATE_PORT, (uint8_t)((saved & (uint8_t)~PIT_SPEAKER_BIT) | PIT_GATE_BIT));

    while (us > 0) {
        uint32_t chunk = us > PIT_MAX_WAIT_US ? PIT_MAX_WAIT_US : us;
        if (!pit_wait_us(chunk)) {
            ok = 0;
            break;
        }
        us -= chunk;
    }

    /* Pada timeout counter bisa masih berjalan; mengembalikan gate ke nilai
     * semula menghentikannya bila semula tertutup, sehingga tidak ada
     * hitungan yang tertinggal. */
    outb(PIT_GATE_PORT, (uint8_t)(saved & 0x0Fu));
    return ok;
}

/* Menjalankan counter LAPIC selama `us` dan mengembalikan jumlah tick yang
 * terlewat. Counter yang mencapai 0 berarti jendela terlalu panjang. */
static int measure_window(apic_state_t *apic, uint32_t us, uint64_t *counts)
{
    apic_lapic_write(apic, WOS_LAPIC_TIMER_INITIAL, 0xFFFFFFFFu);
    if (!pit_wait_total(us))
        return 0;

    uint32_t now = apic_lapic_read(apic, WOS_LAPIC_TIMER_CURRENT);
    if (now == 0 || now == 0xFFFFFFFFu)
        return 0;
    *counts = 0xFFFFFFFFu - (uint64_t)now;
    return 1;
}

static int calibrate(apic_state_t *apic, uint64_t *clock_out, timer_state_t *st)
{
    uint32_t enc = timer_divide_encoding(WOS_TIMER_DIVIDE);
    if (enc == 0xFF)
        return WOS_TIMER_FAIL_INITIAL;
    apic_lapic_write(apic, WOS_LAPIC_TIMER_DIVIDE, enc);

    uint64_t c1 = 0, c2 = 0;
    if (!measure_window(apic, 20000, &c1))
        return WOS_TIMER_FAIL_PIT;
    if (!measure_window(apic, 40000, &c2))
        return WOS_TIMER_FAIL_PIT;

    st->cal_counts[0] = c1;
    st->cal_counts[1] = c2;
    uint64_t hz1 = timer_hz_from_counts(c1, 20000);
    uint64_t hz2 = timer_hz_from_counts(c2, 40000);

    if (hz2 < WOS_TIMER_CLOCK_MIN || hz2 > WOS_TIMER_CLOCK_MAX)
        return WOS_TIMER_FAIL_RANGE;
    /* Dua jendela independen harus sepakat; kalau tidak, referensinya cacat. */
    if (!timer_freq_within(hz1, hz2, 10))
        return WOS_TIMER_FAIL_INCONSISTENT;

    *clock_out = hz2;
    return WOS_TIMER_FAIL_NONE;
}

static void timer_platform_lapic_eoi(void);
static void timer_platform_pic_eoi(void);
static uint32_t timer_platform_probe(void);

/* Handler timer: satu-satunya pemilik EOI untuk vektor 0x40. */
static void timer_irq_handler(const wos_regs_t *r)
{
    /* N7.6b.2.1 / V01: bila interrupt masuk ketika context switch belum
     * selesai, guard masih 1 dan pelanggaran tercatat. */
    task_switch_guard_observe();

    /* N7.7.6.4.3.2: bukti runtime bahwa dispatcher menaikkan depth sebelum
     * memanggil handler. Sticky selama boot; hanya diagnostik. */
    if (irq_in_interrupt_context())
        g_irq_ctx_seen = 1;

    timer_tick_count++;
    g_irqs++;
    irqres_count_irq(g_res);
    /* Frame yang tidak masuk akal dihitung, bukan diabaikan diam-diam. */
    if ((r->cs & 3u) != 0 || g_text_lo == 0 || r->rip < g_text_lo || r->rip >= g_text_hi)
        g_bad_frames++;
    apic_lapic_eoi(g_apic);
    g_eois++;
    irqres_count_eoi(g_res);

#ifdef WOS_FAULT_SYSCALL_FROM_ISR
    /*
     * N8.3.3.4 kontrol negatif: jalankan instruksi SYSCALL sungguhan dari
     * konteks ISR, sekali saja, setelah EOI.
     *
     * Aman karena: IF=0 di sini (interrupt gate), sehingga stub TIDAK
     * mengeksekusi `sti` (ia memulihkan IF dari RFLAGS pemanggil, yaitu 0);
     * tidak ada nesting, tidak ada context switch, tidak ada alokasi. Frame
     * syscall dibangun di stack yang sedang dipakai dan IRETQ mengembalikan
     * rsp tepat ke nilai semula. Dispatcher melihat
     * irq_in_interrupt_context() == true (g_dispatch_depth sudah dinaikkan
     * interrupt_dispatch) lalu menolak dengan -EBUSY sebelum handler apa pun.
     *
     * Hanya ada di build fault injection; build produksi tidak memuatnya.
     */
    if (syscall_test_isr_arm != 0) {
        syscall_test_isr_arm = 0;
        int64_t isr_ret;
        __asm__ volatile("syscall"
                         : "=a"(isr_ret)
                         : "a"((uint64_t)WOS_SYS_NOP)
                         : "rcx", "r11", "memory");
        syscall_isr_ret = isr_ret;
    }
#endif

    /* N8.2.2: akuntansi quantum + deadline layanan bootstrap. Hanya counter
     * dan flag; tidak mengubah state task, ready queue, atau context switch. */
    task_tick();

    /*
     * N7.5f: demonstrasi produsen ISR. Satu pekerjaan, satu kali, pada tick
     * tetap. Tidak ada log maupun alokasi di sini; kwork_schedule() hanya
     * memasukkan entri ke ring buffer di bawah critical section singkat.
     * Dijalankan setelah EOI supaya urutan EOI tidak berubah.
     */
    if (g_demo_state == 0 && timer_tick_count >= WOS_KWORK_DEMO_TICK) {
        g_demo_state = 1;
        g_demo_scheduled_tick = timer_tick_count;
        g_demo_scheduled_ok = kwork_schedule(kwork_demo_callback, 0);
    }

    /*
     * N7.7.2: wake task dari ISR. Hanya transisi state (tanpa context
     * switch, tanpa alokasi); no-op bila tidak ada yang diarm. Dijalankan
     * setelah EOI supaya urutan EOI tidak berubah.
     */
    task_demo_isr_tick();
    wos_sem_demo_isr_tick();
    wos_event_demo_isr_tick();
    wos_ipc_demo_isr_tick();
}

static void fail(timer_state_t *st, int reason)
{
    st->failure = reason;
    st->failed = 1;
}

void timer_shutdown(void)
{
    __asm__ volatile("cli" ::: "memory");
    if (g_apic != 0 && g_apic->lapic.mmio_mapped) {
        apic_lapic_write(g_apic, WOS_LAPIC_LVT_TIMER,
                         WOS_LAPIC_LVT_MASK | WOS_VEC_SPURIOUS);
        apic_lapic_write(g_apic, WOS_LAPIC_TIMER_INITIAL, 0);
    }
    g_t.ready = 0;
}

/*
 * Rollback aktivasi timer (N7.5e.1). Dipakai SEMUA jalur gagal setelah klaim
 * resource dan pemasangan handler berhasil, supaya tidak ada kombinasi
 * "timer masih aktif tetapi handler sudah/akan dilepas".
 *
 * Urutan: matikan sumber (cli + mask LVT + initial 0), lepas handler,
 * kembalikan IDT ke stub stray, lepas resource.
 */
static void timer_rollback(void)
{
    timer_shutdown();
    irq_attach(WOS_VEC_TIMER, 0);
    idt_set_handler(WOS_VEC_TIMER, isr_stub_stray);
    if (g_res != 0) {
        irqres_release(g_res);
        g_res = 0;
    }
}

int timer_init(const wos_bootinfo_t *bi, apic_state_t *apic)
{
    memset(&g_t, 0, sizeof(g_t));
    /* Dicatat sebelum PIT disentuh, untuk membuktikan port 0x61 dikembalikan. */
    g_t.port61_before = inb(PIT_GATE_PORT);
    g_t.attempted = 1;
    g_t.target_hz = WOS_TIMER_TARGET_HZ;
    g_t.divide = WOS_TIMER_DIVIDE;
    g_apic = apic;

    if (bi != 0) {
        g_text_lo = bi->kernel_virt_base;
        g_text_hi = bi->kernel_virt_base + bi->kernel_size;
    }

    if (apic == 0 || !apic->apic_ready || !apic->lapic.ready) {
        fail(&g_t, WOS_TIMER_FAIL_NO_APIC);
        return 0;
    }

#ifdef WOS_FAULT_TIMER_CALIB
    fail(&g_t, WOS_TIMER_FAIL_PIT);
    return 0;
#endif

    uint64_t clock_hz = 0;
    int rc = calibrate(apic, &clock_hz, &g_t);
    if (rc != WOS_TIMER_FAIL_NONE) {
        fail(&g_t, rc);
        return 0;
    }
    g_t.calibrated = 1;
    g_t.clock_hz = clock_hz;

    uint64_t initial = timer_ticks_for_hz(clock_hz, WOS_TIMER_TARGET_HZ);
    if (initial == 0) {
        fail(&g_t, WOS_TIMER_FAIL_INITIAL);
        return 0;
    }
    g_t.initial = initial;

    /* Handler dipasang SEBELUM timer di-unmask dan sebelum IF dibuka. */
    idt_set_handler(WOS_VEC_TIMER, isr_stub_timer);
    idt_set_handler(WOS_VEC_SPURIOUS, isr_stub_spurious);
    for (uint32_t v = WOS_VEC_PIC_BASE; v <= WOS_VEC_DEV_END; v++) {
        if (v != WOS_VEC_TIMER && v != WOS_VEC_SPURIOUS)
            idt_set_handler(v, isr_stub_stray);
    }

    if (!irqres_claim_local("lapic-timer", WOS_VEC_TIMER, &g_res)) {
        /* Entri IDT sudah dipasang di atas; kembalikan ke stub stray supaya
         * tidak ada vektor yang menunjuk jalur timer tanpa pemilik. */
        idt_set_handler(WOS_VEC_TIMER, isr_stub_stray);
        fail(&g_t, WOS_TIMER_FAIL_RESOURCE);
        return 0;
    }
    if (!irq_attach(WOS_VEC_TIMER, timer_irq_handler)) {
        timer_rollback();
        fail(&g_t, WOS_TIMER_FAIL_RESOURCE);
        return 0;
    }
    if (!irqres_mark_handler(g_res)) {
        timer_rollback();
        fail(&g_t, WOS_TIMER_FAIL_RESOURCE);
        return 0;
    }

    irq_set_platform(timer_platform_lapic_eoi, timer_platform_pic_eoi,
                     timer_platform_probe);

    apic_lapic_write(apic, WOS_LAPIC_LVT_TIMER,
                     (uint32_t)WOS_VEC_TIMER | WOS_LAPIC_LVT_PERIODIC);
    apic_lapic_write(apic, WOS_LAPIC_TIMER_INITIAL, (uint32_t)initial);

    /* APIC baru diaktifkan software setelah seluruh sumber lain dimask:
     * PIC IMR = 0xFF (N7.5a), redirection I/O APIC dimask (N7.5b), LVT lain
     * dimask (N7.5b). TPR dibuka paling akhir. */
    if (!apic_lapic_enable(apic)) {
        timer_rollback();
        fail(&g_t, WOS_TIMER_FAIL_NO_APIC);
        return 0;
    }
    if (!apic_set_tpr(apic, 0)) {
        timer_rollback();
        fail(&g_t, WOS_TIMER_FAIL_NO_APIC);
        return 0;
    }

    /* Titik aktivasi interrupt global — satu-satunya `sti` di kernel. */
    __asm__ volatile("sti" ::: "memory");
    g_t.ready = 1;

    /* Bukti pertama: minimal satu tick benar-benar datang. */
    uint64_t start = timer_tick_count;
    for (uint64_t spin = 0; spin < TICK_SPIN_LIMIT; spin++) {
        if (timer_tick_count != start)
            break;
        __asm__ volatile("pause");
    }
    if (timer_tick_count == start) {
        timer_rollback();
        fail(&g_t, WOS_TIMER_FAIL_NO_TICK);
        return 0;
    }

    /* Bukti kedua: laju tick sesuai target, diukur dengan referensi PIT. */
    uint64_t t0 = timer_tick_count;
    if (!pit_wait_total(500000)) {
        timer_rollback();
        fail(&g_t, WOS_TIMER_FAIL_PIT);
        return 0;
    }
    uint64_t t1 = timer_tick_count;
    g_t.verify_delta = t1 - t0;
    uint64_t measured = (t1 - t0) * 2; /* jendela 500 ms -> resolusi 2 Hz */
    g_t.measured_hz = measured;

    /* Laju terukur bergantung beban host: di bawah TCG, QEMU dapat menunda
     * pengiriman timer periodik sehingga 100 Hz terukur 60-100 Hz. Ambang di
     * sini hanya menangkap kesalahan orde besaran; kecocokan ketat dihitung
     * terpisah sebagai `timer_rate_ok` dan hanya dicetak di build trace. */
    g_t.rate_ok = timer_freq_within(measured, WOS_TIMER_TARGET_HZ, 15) ? 1 : 0;
    if (measured < 25 || measured > 400) {
        timer_rollback();
        fail(&g_t, WOS_TIMER_FAIL_RATE);
        return 0;
    }

    g_t.verified = 1;
    return 1;
}

uint64_t timer_ticks(void)
{
    return timer_tick_count;
}

int timer_running(void)
{
    return g_t.ready ? 1 : 0;
}

uint64_t timer_uptime_us(void)
{
    return timer_ticks_to_us(timer_tick_count, WOS_TIMER_TARGET_HZ);
}

/* Callback platform untuk dispatcher: hanya dipakai jalur stray. */
static void timer_platform_lapic_eoi(void)
{
    apic_lapic_eoi(g_apic);
}

static void timer_platform_pic_eoi(void)
{
    outb(0x20, 0x20); /* PIC master */
    outb(0xA0, 0x20); /* PIC slave */
}

static uint32_t timer_platform_probe(void)
{
    return apic_lapic_in_service(g_apic);
}

void timer_dump(void)
{
    g_t.ticks = timer_tick_count;
    g_t.irqs = g_irqs;
    g_t.eois = g_eois;
    g_t.spurious = irq_dispatch_spurious_count();
    g_t.stray = irq_dispatch_stray_count();
    g_t.bad_frames = g_bad_frames;
    g_t.stray_vector = irq_dispatch_stray_vector();

    g_t.port61_after = inb(PIT_GATE_PORT);

    uint32_t ioapic_masked = 0, ioapic_total = 0;
    apic_ioapic_recheck(g_apic, &ioapic_masked, &ioapic_total);

    kputs("\n-- timer --\n");
    kprintf_kv("timer_attempted", g_t.attempted ? 1 : 0);
    kprintf_kv("timer_calibrated", g_t.calibrated ? 1 : 0);
    kprintf_kv("timer_ready", g_t.ready ? 1 : 0);
    kprintf_kv("timer_verified", g_t.verified ? 1 : 0);
    kprintf_kv("timer_failed", g_t.failed ? 1 : 0);
    kprintf_kv("timer_failure", (uint64_t)g_t.failure);
    kprintf_kv("timer_target_hz", g_t.target_hz);
    kprintf_kv("timer_divide", g_t.divide);
    kprintf_kh("timer_vector", WOS_VEC_TIMER);
    kprintf_kv("timer_if", irq_interrupts_enabled() ? 1 : 0);
    kprintf_kv("timer_eoi_matches", (g_irqs == g_eois) ? 1 : 0);
    kprintf_kv("timer_spurious", g_t.spurious);
    kprintf_kv("timer_stray", g_t.stray);
    kprintf_kv("timer_bad_frames", g_t.bad_frames);
    kprintf_kv("timer_irq_ctx_seen", g_irq_ctx_seen ? 1 : 0);
    kprintf_kv("timer_pic_masked", (inb(0x21) == 0xFF && inb(0xA1) == 0xFF) ? 1 : 0);
    kprintf_kv("timer_ioapic_masked", ioapic_masked);
    kprintf_kv("timer_ioapic_total", ioapic_total);

#ifdef WOS_TIMER_TRACE
    kprintf_kv("timer_clock_hz", g_t.clock_hz);
    kprintf_kv("timer_initial", g_t.initial);
    kprintf_kv("timer_measured_hz", g_t.measured_hz);
    kprintf_kv("timer_cal_counts_20ms", g_t.cal_counts[0]);
    kprintf_kv("timer_cal_counts_40ms", g_t.cal_counts[1]);
    kprintf_kv("timer_verify_delta", g_t.verify_delta);
    kprintf_kv("timer_ticks", g_t.ticks);
    kprintf_kv("timer_irq_count", g_t.irqs);
    kprintf_kv("timer_eoi_count", g_t.eois);
    kprintf_kh("timer_stray_vector", g_t.stray_vector);
    kprintf_kh("timer_port61_before", g_t.port61_before);
    kprintf_kh("timer_port61_after", g_t.port61_after);
    /* Bit 4 (refresh toggle) dan 5 (OUT) bersifat read-only dan berubah
     * sendiri; yang dibandingkan hanya bit yang boleh ditulis. */
    kprintf_kv("timer_rate_ok", g_t.rate_ok);
    kprintf_kv("timer_port61_restored",
               ((g_t.port61_before ^ g_t.port61_after) & 0x0F) == 0 ? 1 : 0);
#endif
}
