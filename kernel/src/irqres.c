/*
 * WowokOS Next - registry resource interrupt (N7.5e)
 *
 * Mencegah dua driver memakai GSI atau vector yang sama, dan menolak vector
 * yang disimpan untuk exception/PIC/timer/spurious. Semua validasi dilakukan
 * sebelum pemanggil menyentuh IDT atau I/O APIC, sehingga penolakan tidak
 * pernah meninggalkan konfigurasi setengah jadi.
 */
#include "wos/irqres.h"
#include "wos/irq.h"
#include "wos/madt.h"
#include "wos/string.h"

#ifndef WOS_HOST_TEST
#include "wos/io.h"
#define IRQRES_IRQ_SAVE() irq_save()
#define IRQRES_IRQ_RESTORE(f) irq_restore(f)
#else
/* Host test: cli/popfq bersifat privileged, jadi critical section menjadi
 * no-op. Perilaku IF yang sebenarnya diuji di kernel lewat
 * irqres_lock_selftest(). */
#define IRQRES_IRQ_SAVE() ((uint64_t)0)
#define IRQRES_IRQ_RESTORE(f) ((void)(f))
#endif

static irqres_t g_slots[WOS_IRQRES_MAX];
static irqres_ioapic_t g_ioapics[4];
static int g_ioapic_count;
static uint64_t g_route_failures;
static uint64_t g_last_poll;

void irqres_reset(void)
{
    memset(g_slots, 0, sizeof(g_slots));
    memset(g_ioapics, 0, sizeof(g_ioapics));
    g_ioapic_count = 0;
    g_route_failures = 0;
    g_last_poll = 0;
}

int irqres_set_ioapics(const irqres_ioapic_t *list, int count)
{
    if (list == 0 || count < 0 || count > 4)
        return 0;
    for (int i = 0; i < count; i++)
        g_ioapics[i] = list[i];
    g_ioapic_count = count;
    return 1;
}

int irq_vector_reserved(uint32_t vector)
{
    if (vector <= WOS_VEC_EXCEPTION_END) /* 0x00..0x1F exception */
        return 1;
    if (vector >= WOS_VEC_PIC_BASE && vector <= WOS_VEC_PIC_END) /* 0x20..0x2F */
        return 1;
    if (vector == WOS_VEC_TIMER) /* 0x40 LAPIC timer */
        return 1;
    if (vector == WOS_VEC_SPURIOUS) /* 0xFF */
        return 1;
    return 0;
}

int irq_vector_is_device(uint32_t vector)
{
    if (vector < WOS_VEC_DEV_BASE || vector > WOS_VEC_DEV_END)
        return 0;
    return !irq_vector_reserved(vector);
}

static int polarity_valid(int p)
{
    return p == WOS_MADT_POLARITY_DEFAULT || p == WOS_MADT_POLARITY_HIGH ||
           p == WOS_MADT_POLARITY_LOW;
}

static int trigger_valid(int t)
{
    return t == WOS_MADT_TRIGGER_DEFAULT || t == WOS_MADT_TRIGGER_EDGE ||
           t == WOS_MADT_TRIGGER_LEVEL;
}

/* Mencari I/O APIC yang menaungi GSI; -1 bila di luar semua rentang. */
static int ioapic_for_gsi(uint32_t gsi, uint32_t *redir_out)
{
    for (int i = 0; i < g_ioapic_count; i++) {
        if (g_ioapics[i].redir_count == 0)
            continue;
        uint64_t lo = g_ioapics[i].gsi_base;
        uint64_t hi = lo + g_ioapics[i].redir_count;
        if (gsi >= lo && gsi < hi) {
            if (redir_out)
                *redir_out = gsi - (uint32_t)lo;
            return g_ioapics[i].ioapic;
        }
    }
    return -1;
}

int irqres_find_vector(uint32_t vector, irqres_t **out)
{
    for (int i = 0; i < WOS_IRQRES_MAX; i++) {
        if (g_slots[i].used && g_slots[i].vector == vector) {
            if (out)
                *out = &g_slots[i];
            return 1;
        }
    }
    return 0;
}

int irqres_find_gsi(uint32_t gsi, irqres_t **out)
{
    if (gsi == WOS_IRQRES_NO_GSI)
        return 0;
    for (int i = 0; i < WOS_IRQRES_MAX; i++) {
        if (g_slots[i].used && g_slots[i].gsi == gsi) {
            if (out)
                *out = &g_slots[i];
            return 1;
        }
    }
    return 0;
}

const irqres_t *irqres_slot(int index)
{
    if (index < 0 || index >= WOS_IRQRES_MAX || !g_slots[index].used)
        return 0;
    return &g_slots[index];
}

int irqres_claim(const irqres_request_t *req, irqres_t **out)
{
    if (req == 0 || req->owner == 0 || req->owner[0] == 0)
        return 0;
    if (!irq_vector_is_device(req->vector))
        return 0;
    if (!polarity_valid(req->polarity) || !trigger_valid(req->trigger))
        return 0;
    /* Sumber tanpa GSI hanya boleh lewat irqres_claim_local(). */
    if (req->gsi == WOS_IRQRES_NO_GSI)
        return 0;
    if (irqres_find_vector(req->vector, 0))
        return 0;
    if (irqres_find_gsi(req->gsi, 0))
        return 0;

    uint32_t redir = 0;
    int ioapic = ioapic_for_gsi(req->gsi, &redir);
    if (ioapic < 0)
        return 0;
    /* Pemanggil harus menyebut I/O APIC dan redirection yang benar. */
    if (req->ioapic != ioapic || req->redir != redir)
        return 0;

    for (int i = 0; i < WOS_IRQRES_MAX; i++) {
        if (g_slots[i].used)
            continue;
        irqres_t *r = &g_slots[i];
        memset(r, 0, sizeof(*r));
        r->used = 1;
        r->owner = req->owner;
        r->gsi = req->gsi;
        r->vector = req->vector;
        r->polarity = req->polarity;
        r->trigger = req->trigger;
        r->ioapic = ioapic;
        r->redir = redir;
        if (out)
            *out = r;
        return 1;
    }
    return 0; /* tabel penuh */
}

int irqres_claim_local(const char *owner, uint32_t vector, irqres_t **out)
{
    if (owner == 0 || owner[0] == 0)
        return 0;
    /* Hanya timer LAPIC yang boleh memakai vector reserved miliknya. */
    if (vector != WOS_VEC_TIMER)
        return 0;
    if (irqres_find_vector(vector, 0))
        return 0;

    for (int i = 0; i < WOS_IRQRES_MAX; i++) {
        if (g_slots[i].used)
            continue;
        irqres_t *r = &g_slots[i];
        memset(r, 0, sizeof(*r));
        r->used = 1;
        r->owner = owner;
        r->gsi = WOS_IRQRES_NO_GSI;
        r->vector = vector;
        r->polarity = WOS_MADT_POLARITY_DEFAULT;
        r->trigger = WOS_MADT_TRIGGER_DEFAULT;
        r->ioapic = -1;
        r->redir = 0;
        if (out)
            *out = r;
        return 1;
    }
    return 0;
}

int irqres_mark_handler(irqres_t *r)
{
    if (r == 0 || !r->used)
        return 0;
    r->handler_attached = 1;
    return 1;
}

int irqres_mark_routed(irqres_t *r)
{
    if (r == 0 || !r->used || !r->handler_attached)
        return 0;
    if (r->gsi == WOS_IRQRES_NO_GSI)
        return 0; /* sumber lokal tidak punya redirection entry */
    r->routed = 1;
    return 1;
}

void irqres_release(irqres_t *r)
{
    if (r == 0 || !r->used)
        return;
    memset(r, 0, sizeof(*r));
}

void irqres_count_irq(irqres_t *r)
{
    if (r == 0 || !r->used)
        return;
    r->irqs++;
    /* Saturasi: counter yang wrap ke 0 akan menyembunyikan storm. */
    if (r->window_irqs != 0xFFFFFFFFu)
        r->window_irqs++;
}

void irqres_count_eoi(irqres_t *r)
{
    if (r == 0 || !r->used)
        return;
    r->eois++;
}

void irqres_count_route_failure(void)
{
    g_route_failures++;
}

uint64_t irqres_route_failures(void)
{
    return g_route_failures;
}

int irqres_poll(uint64_t now_ticks)
{
    if (g_last_poll == 0) {
        g_last_poll = now_ticks;
        return 0;
    }
    if (now_ticks - g_last_poll < WOS_IRQRES_STORM_WINDOW_TICKS)
        return 0;

    g_last_poll = now_ticks;
    int storms = 0;

    /*
     * Baca-lalu-nolkan harus utuh terhadap ISR: increment yang masuk di antara
     * keduanya akan hilang. Critical section hanya beberapa instruksi per
     * sumber; ISR tetap hanya melakukan increment.
     */
    uint64_t flags = IRQRES_IRQ_SAVE();
    for (int i = 0; i < WOS_IRQRES_MAX; i++) {
        irqres_t *r = &g_slots[i];
        if (!r->used)
            continue;
        uint32_t w = r->window_irqs;
        r->window_irqs = 0;
        if (w >= WOS_IRQRES_STORM_THRESHOLD) {
            r->storm_windows++;
            storms++;
        }
    }
    IRQRES_IRQ_RESTORE(flags);

    return storms;
}

#ifndef WOS_HOST_TEST
int irqres_lock_selftest(uint64_t now_ticks)
{
    int ok = 1;
    int was_enabled = irq_interrupts_enabled();

    uint64_t flags = IRQRES_IRQ_SAVE();
    if (irq_interrupts_enabled())
        ok = 0; /* irq_save wajib mematikan interrupt */
    (void)irqres_poll(now_ticks);
    if (irq_interrupts_enabled())
        ok = 0; /* poll tidak boleh membuka interrupt */
    IRQRES_IRQ_RESTORE(flags);

    /* Keadaan semula 0 tetap 0, keadaan semula 1 kembali 1. */
    if (irq_interrupts_enabled() != was_enabled)
        ok = 0;
    return ok;
}
#endif
