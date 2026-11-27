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
/* Sentinel terpisah dari nilai waktu: tick 0 adalah waktu yang sah (timer
 * yang tidak pernah berjalan), jadi g_last_poll == 0 tidak boleh dipakai
 * sebagai penanda "belum pernah sampling". */
static int g_poll_started;
/* Jumlah critical section sampling yang benar-benar dieksekusi. Dipakai
 * self-test untuk membuktikan bahwa poll() tidak keluar lewat early return.
 * Satu increment per jendela (maksimal sekali per detik), bukan di ISR. */
static uint64_t g_poll_windows;

void irqres_reset(void)
{
    memset(g_slots, 0, sizeof(g_slots));
    memset(g_ioapics, 0, sizeof(g_ioapics));
    g_ioapic_count = 0;
    g_route_failures = 0;
    g_last_poll = 0;
    g_poll_started = 0;
    g_poll_windows = 0;
}

uint64_t irqres_poll_windows(void)
{
    return g_poll_windows;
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
    if (!g_poll_started) {
        g_poll_started = 1;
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
    g_poll_windows++; /* bukti bahwa bagian ini benar-benar dieksekusi */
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
int irqres_lock_selftest(uint64_t now_ticks, irqres_lock_report_t *out)
{
    irqres_lock_report_t rep;
    memset(&rep, 0, sizeof(rep));

    const int was_enabled = irq_interrupts_enabled();

    /* Sumber pertama yang terdaftar dipakai untuk memeriksa efek samping
     * baca-lalu-nolkan. Registry boleh kosong (mis. setelah rollback timer);
     * dalam hal itu eksekusi critical section dibuktikan penghitung jendela. */
    irqres_t *probe = 0;
    for (int i = 0; i < WOS_IRQRES_MAX; i++) {
        if (g_slots[i].used) {
            probe = &g_slots[i];
            break;
        }
    }

    /*
     * Baseline: setelah panggilan ini g_last_poll == now_ticks, apa pun nilai
     * sebelumnya. Panggilan berikutnya dengan selisih tepat satu jendela
     * karena itu PASTI melewati pemeriksaan interval — tidak ada early return
     * yang bisa membuat hasil uji menjadi sukses palsu.
     */
    (void)irqres_poll(now_ticks);
    uint64_t t = now_ticks;

    /* --- Kasus 1: IF=1 sebelum pemanggilan --- */
    if (was_enabled) {
        rep.if1_tested = 1;
        uint64_t w0 = g_poll_windows;
        (void)irqres_poll(t + WOS_IRQRES_STORM_WINDOW_TICKS);
        uint64_t ran = g_poll_windows - w0;
        rep.cs_runs += (int)ran;
        /* Tepat satu critical section, dan IF tetap 1 setelahnya. */
        rep.if1_ok = (ran == 1) && irq_interrupts_enabled();
        t += WOS_IRQRES_STORM_WINDOW_TICKS;
    }

    /* --- Kasus 2: IF=0 sebelum pemanggilan --- */
    {
        rep.if0_tested = 1;
        uint64_t flags = IRQRES_IRQ_SAVE(); /* IF=0, simpan keadaan semula */
        if (probe != 0)
            probe->window_irqs = 1; /* nilai yang harus dikosongkan poll */
        uint64_t w0 = g_poll_windows;
        (void)irqres_poll(t + WOS_IRQRES_STORM_WINDOW_TICKS);
        uint64_t ran = g_poll_windows - w0;

        int cs_ok = (ran == 1);
        int clear_ok = (probe == 0) || (probe->window_irqs == 0);
        int if_ok = !irq_interrupts_enabled();
        IRQRES_IRQ_RESTORE(flags);

        rep.cs_runs += (int)ran;
        rep.if0_ok = cs_ok && clear_ok && if_ok &&
                     (irq_interrupts_enabled() == was_enabled);
    }

    /* Kembalikan jangkar waktu sampling ke waktu sebenarnya, supaya poll
     * berikutnya tidak melihat selisih yang dibuat oleh uji ini. */
    g_last_poll = now_ticks;

    rep.ok = rep.if0_ok && (rep.if1_tested ? rep.if1_ok : 1);
    if (out != 0)
        *out = rep;
    return rep.ok;
}
#endif
