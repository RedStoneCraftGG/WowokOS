/*
 * WowokOS Next - dispatcher interrupt perangkat (N7.5d)
 *
 * Dipindahkan dari timer_hw.c supaya modul timer tidak mengetahui keyboard
 * dan sebaliknya. Tidak menyentuh port I/O secara langsung: EOI LAPIC, EOI
 * PIC, dan probe vektor in-service diberikan sebagai callback platform.
 */
#include "wos/irq.h"
#include "wos/irq_dispatch.h"

static wos_irq_handler_t g_handler[WOS_IRQ_MAX_VECTOR];

static void (*g_lapic_eoi)(void);
static void (*g_pic_eoi)(void);
static uint32_t (*g_probe)(void);

static volatile uint64_t g_spurious;
static volatile uint64_t g_stray;
static volatile uint32_t g_stray_vector;
static volatile uint32_t g_dispatch_depth;

int irq_attach(uint32_t vector, wos_irq_handler_t fn)
{
    if (vector >= WOS_IRQ_MAX_VECTOR)
        return 0;
    /* Vector yang sudah punya handler lain tidak boleh ditimpa diam-diam.
     * Re-attach fungsi yang sama (idempoten) dan pelepasan (fn == NULL)
     * tetap diizinkan. */
    if (fn != 0 && g_handler[vector] != 0 && g_handler[vector] != fn)
        return 0;
    g_handler[vector] = fn;
    return 1;
}

void irq_set_platform(void (*lapic_eoi)(void), void (*pic_eoi)(void),
                      uint32_t (*probe_in_service)(void))
{
    g_lapic_eoi = lapic_eoi;
    g_pic_eoi = pic_eoi;
    g_probe = probe_in_service;
}

void interrupt_dispatch(wos_regs_t *r)
{
    uint32_t v = (uint32_t)r->vector;

    /* Penanda konteks interrupt: naik selama dispatch berjalan. Dipakai
     * kwork_run() untuk menolak eksekusi callback dari ISR. */
    g_dispatch_depth++;

    /* Spurious tidak punya bit in-service: TIDAK di-EOI. */
    if (v == WOS_VEC_SPURIOUS) {
        g_spurious++;
        g_dispatch_depth--;
        return;
    }

    if (v < WOS_IRQ_MAX_VECTOR && g_handler[v] != 0) {
        /* Handler memegang EOI. Dispatcher tidak menambah EOI kedua. */
        g_handler[v](r);
        g_dispatch_depth--;
        return;
    }

    /* Vektor tanpa handler: kernel tidak boleh berhenti karenanya. */
    g_stray++;
    if (g_stray == 1 && g_probe != 0)
        g_stray_vector = g_probe();
    if (g_pic_eoi != 0)
        g_pic_eoi();
    if (g_lapic_eoi != 0)
        g_lapic_eoi();
    g_dispatch_depth--;
}

int irq_in_interrupt_context(void)
{
    return g_dispatch_depth != 0;
}

uint64_t irq_dispatch_spurious_count(void)
{
    return g_spurious;
}

uint64_t irq_dispatch_stray_count(void)
{
    return g_stray;
}

uint32_t irq_dispatch_stray_vector(void)
{
    return g_stray_vector;
}
