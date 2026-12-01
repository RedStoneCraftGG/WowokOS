/*
 * WowokOS Next - input glue (N6 + N7.5d)
 *
 * Urutan: controller i8042 -> byte -> decoder scancode -> event queue.
 *
 * Dua mode yang tidak pernah aktif bersamaan:
 *   polling    - kernel menguras output buffer sendiri (fallback N6)
 *   interrupt  - IRQ1 menguras buffer; kernel hanya membaca queue
 *
 * Produsen event hanya satu pada satu waktu. Dalam mode interrupt, decoder
 * dan port 0x60 hanya disentuh ISR; kernel masuk critical section singkat
 * (simpan/pulihkan IF) saat mengambil event dari queue.
 */
#include "wos/apic_hw.h"
#include "wos/idt.h"
#include "wos/input.h"
#include "wos/input_ipc.h"
#include "wos/io.h"
#include "wos/irq.h"
#include "wos/irq_dispatch.h"
#include "wos/irqres.h"
#include "wos/kbqueue.h"
#include "wos/ps2.h"
#include "wos/string.h"
#include "wos/task.h"

#define INPUT_QUEUE_CAPACITY 64
#define INPUT_POLL_BUDGET 64
/* Buffer output i8042 hanya menampung satu byte; 16 adalah jaring pengaman. */
#define INPUT_IRQ_BUDGET 16

#define PS2_STATUS 0x64
#define PS2_DATA 0x60
#define ST_OBF 0x01
#define ST_AUX 0x20

extern void isr_stub_irq1(void);
extern void isr_stub_stray(void);

static kb_state_t g_state;
static kb_event_t g_storage[INPUT_QUEUE_CAPACITY];
static kbq_t g_queue;

static int g_controller;
static int g_ready;
static uint8_t g_scancode_set;

static int g_mode;
static uint32_t g_irq_vector;
static apic_state_t *g_apic;
static irqres_t *g_res;

static volatile uint32_t g_irq_count;
static volatile uint32_t g_irq_eoi;
static volatile uint32_t g_irq_overrun;
static volatile uint32_t g_irq_mouse_dropped;
static int g_lock_ok;
static int g_irq1_bit;
static int g_irq12_bit;

int input_controller_present(void)
{
    return g_controller;
}

int input_ready(void)
{
    return g_ready;
}

int input_mode(void)
{
    return g_mode;
}

uint32_t input_irq_vector(void)
{
    return g_irq_vector;
}

uint32_t input_irq_count(void)
{
    return g_irq_count;
}

uint32_t input_irq_eoi_count(void)
{
    return g_irq_eoi;
}

uint32_t input_irq_overrun(void)
{
    return g_irq_overrun;
}

uint32_t input_irq_mouse_dropped(void)
{
    return g_irq_mouse_dropped;
}

int input_lock_ok(void)
{
    return g_lock_ok;
}

int input_irq_bits(int *irq1, int *irq12)
{
    if (g_mode != WOS_INPUT_MODE_IRQ)
        return 0;
    if (irq1)
        *irq1 = g_irq1_bit;
    if (irq12)
        *irq12 = g_irq12_bit;
    return 1;
}

uint8_t input_scancode_set(void)
{
    return g_scancode_set;
}

int input_init(void)
{
    g_controller = 0;
    g_ready = 0;
    g_scancode_set = 0;
    g_mode = WOS_INPUT_MODE_POLL;
    g_irq_vector = 0;

    kbq_init(&g_queue, g_storage, INPUT_QUEUE_CAPACITY);
    kb_reset(&g_state);

    if (!ps2_init()) {
        /* Tidak ada i8042: bukan kondisi fatal (WOS-N6). */
        return 0;
    }
    g_controller = 1;

    ps2_flush();

    /*
     * Minta keyboard memakai scancode set 1. Bila gagal, aktifkan
     * translation pada controller sehingga keyboard boleh tetap di set 2
     * dan decoder tetap menerima kode set 1.
     */
    int set1 = ps2_kbd_set_scancode(1);
    if (!set1)
        ps2_set_translation(1);
    g_scancode_set = set1 ? 1 : 2;

    if (!ps2_kbd_enable())
        return 0;

    ps2_flush();
    g_ready = 1;
    return 1;
}

/*
 * Memastikan irq_save/irq_restore mengembalikan IF ke keadaan semula, baik
 * semula 1 maupun semula 0. Dijalankan sekali saat aktivasi IRQ1.
 */
static int input_lock_selftest(void)
{
    int ok = 1;

    if (!irq_interrupts_enabled())
        return 0;

    /* Kasus IF=1: harus mati di dalam, hidup lagi sesudahnya. */
    uint64_t f1 = irq_save();
    if (irq_interrupts_enabled())
        ok = 0;
    irq_restore(f1);
    if (!irq_interrupts_enabled())
        ok = 0;

    /* Kasus IF=0: restore tidak boleh menyalakan interrupt. */
    uint64_t outer = irq_save();
    uint64_t inner = irq_save();
    irq_restore(inner);
    if (irq_interrupts_enabled())
        ok = 0;
    irq_restore(outer);
    if (!irq_interrupts_enabled())
        ok = 0;

    return ok;
}

/*
 * Fan-out ke task (N7.6c.4). Shell tetap mengonsumsi g_queue seperti biasa;
 * fungsi ini hanya menyalin event ke antrean tap milik subsistem task.
 * Tanpa alokasi, jadi aman dipanggil dari ISR. Bila antrean tap penuh,
 * task_input_push() membuang event baru dan menghitungnya.
 */
static void input_task_fanout(const kb_event_t *ev)
{
    wos_task_input_t te;

    te.key = ev->key;
    te.ch = ev->ch;
    te.mods = ev->mods;
    te.pressed = ev->pressed;
    task_input_push(&te);
}

/* Satu-satunya pemilik EOI untuk vektor IRQ1. */
static void input_irq1_handler(const wos_regs_t *r)
{
    (void)r;

    int drained = 0;
    for (int i = 0; i < INPUT_IRQ_BUDGET; i++) {
        uint8_t st = inb(PS2_STATUS);
        if ((st & ST_OBF) == 0) {
            drained = 1;
            break;
        }
        uint8_t b = inb(PS2_DATA);
        if (st & ST_AUX) {
            /* Data aux dibuang supaya tidak menyumbat output buffer; IRQ12
             * tetap tidak diaktifkan. */
            g_irq_mouse_dropped++;
            continue;
        }
        kb_event_t ev;
        if (kb_decode(&g_state, b, &ev)) {
            kbq_push(&g_queue, &ev);
            input_task_fanout(&ev);
            input_ipc_publish(&ev);
        }
    }

    /*
     * Buffer i8042 menampung satu byte, jadi budget praktis tidak pernah
     * habis. Kalau terjadi juga, dicatat dan TIDAK di-loop terus: interrupt
     * edge tidak dijamin datang lagi untuk byte yang tertinggal.
     */
    if (!drained && (inb(PS2_STATUS) & ST_OBF))
        g_irq_overrun++;

    g_irq_count++;
    irqres_count_irq(g_res);
    apic_lapic_eoi(g_apic);
    g_irq_eoi++;
    irqres_count_eoi(g_res);
}

int input_irq1_activate(apic_state_t *apic, const irq_routing_t *rt)
{
    g_mode = WOS_INPUT_MODE_POLL;
    g_irq_vector = 0;

    if (!g_ready || apic == 0 || !apic->apic_ready || rt == 0)
        return 0;

    const irq_route_t *r1 = &rt->route[1];
    if (r1->status != WOS_IRQ_ROUTE_OK || r1->ioapic < 0)
        return 0;
    if (r1->vector < WOS_VEC_DEV_BASE || r1->vector > WOS_VEC_DEV_END)
        return 0;

    g_lock_ok = input_lock_selftest();
    if (!g_lock_ok)
        return 0;

    /*
     * Kepemilikan diklaim SEBELUM IDT/dispatcher disentuh. Penolakan di sini
     * tidak mengubah apa pun, dan resource tetap "belum routed" sampai
     * redirection entry benar-benar di-unmask dan readback-nya cocok.
     */
    irqres_request_t req;
    memset(&req, 0, sizeof(req));
    req.owner = "i8042-kbd";
    req.gsi = r1->gsi;
    req.vector = r1->vector;
    req.polarity = r1->polarity;
    req.trigger = r1->trigger;
    req.ioapic = r1->ioapic;
    req.redir = r1->redir;
    if (!irqres_claim(&req, &g_res))
        return 0;

    g_apic = apic;
    idt_set_handler(r1->vector, isr_stub_irq1);
    if (!irq_attach(r1->vector, input_irq1_handler))
        goto fail;
    if (!irqres_mark_handler(g_res))
        goto fail;

    /* 1. Entry diprogram dalam keadaan masked. */
    if (!apic_ioapic_route(apic, r1->ioapic, r1->redir, r1->vector, r1->polarity,
                           r1->trigger, 0)) {
        irqres_count_route_failure();
        goto fail;
    }

    /* 2. Controller: IRQ1 aktif, IRQ12 tetap mati, readback diverifikasi. */
    if (!ps2_set_irq1(1))
        goto fail;

    /*
     * Readback configuration byte HARUS dilakukan sekarang, selagi entry
     * masih dimask. Setelah unmask, respons perintah i8042 menempati output
     * buffer yang sama dengan scancode, memicu IRQ1, dan akan direbut ISR
     * sehingga pembacaan di kernel gagal.
     */
    g_irq1_bit = 0;
    g_irq12_bit = 0;
    if (!ps2_get_irq_bits(&g_irq1_bit, &g_irq12_bit) || !g_irq1_bit || g_irq12_bit)
        goto fail;

    /* 3. Buang byte sisa sebelum interrupt pertama. */
    ps2_flush();

    /* 4. Polling berhenti SEBELUM unmask: satu sumber, satu produsen. */
    g_mode = WOS_INPUT_MODE_IRQ;
    g_irq_vector = r1->vector;

    /* 5. Unmask paling akhir. */
    if (!apic_ioapic_route(apic, r1->ioapic, r1->redir, r1->vector, r1->polarity,
                           r1->trigger, 1)) {
        irqres_count_route_failure();
        goto fail;
    }

    /* Baru sekarang resource dianggap benar-benar routed. Kalau transisi
     * registry gagal, hardware tidak boleh tetap terbuka. */
    if (!irqres_mark_routed(g_res))
        goto fail;
    return 1;

fail:
    /*
     * Urutan rollback: tutup sumber lebih dulu (mask redirection + matikan
     * IRQ1), baru lepas handler. Dengan begitu tidak ada interrupt yang bisa
     * masuk ke handler yang sudah dilepas.
     */
    if (apic->apic_ready)
        apic_ioapic_route(apic, r1->ioapic, r1->redir, r1->vector, r1->polarity,
                          r1->trigger, 0);
    ps2_set_irq1(0);
    irq_attach(r1->vector, 0);
    /* Kembalikan entri IDT ke stub stray: vektor tanpa pemilik bukan lagi
     * jalur IRQ1. */
    idt_set_handler(r1->vector, isr_stub_stray);
    irqres_release(g_res);
    g_res = 0;
    g_mode = WOS_INPUT_MODE_POLL;
    g_irq_vector = 0;
    return 0;
}

void input_poll(void)
{
    if (!g_ready || g_mode != WOS_INPUT_MODE_POLL)
        return;

    for (int i = 0; i < INPUT_POLL_BUDGET; i++) {
        uint8_t byte;
        if (!ps2_read(&byte))
            break;
        kb_event_t ev;
        if (kb_decode(&g_state, byte, &ev)) {
            kbq_push(&g_queue, &ev);
            input_task_fanout(&ev);
            input_ipc_publish(&ev);
        }
    }
}

int input_get(kb_event_t *e)
{
    /* Critical section singkat: ISR dapat mendorong event kapan saja dan
     * kbq_pop mengubah `count` yang juga ditulis produsen. */
    uint64_t flags = irq_save();
    int ok = kbq_pop(&g_queue, e);
    irq_restore(flags);
    return ok;
}

uint32_t input_received(void)
{
    return kbq_pushed(&g_queue);
}

uint32_t input_dropped(void)
{
    return kbq_dropped(&g_queue);
}
