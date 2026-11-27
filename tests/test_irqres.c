/*
 * WowokOS Next - unit test registry resource interrupt (N7.5e)
 *
 * Menguji penolakan konflik GSI/vector, kebijakan vector reserved, validasi
 * GSI/polarity/trigger, rollback, akuntansi, saturasi counter, dan deteksi
 * storm. Tanpa I/O dan tanpa APIC.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/irq.h"
#include "wos/irqres.h"

static int g_pass;
static int g_fail;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (cond) {                                                     \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);     \
        }                                                               \
    } while (0)

#define CHECK_EQ(a, b)                                                  \
    do {                                                                \
        unsigned long long _a = (unsigned long long)(a);                \
        unsigned long long _b = (unsigned long long)(b);                \
        if (_a == _b) {                                                 \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("  FAIL %s:%d  %s == %s (0x%llx != 0x%llx)\n",        \
                   __FILE__, __LINE__, #a, #b, _a, _b);                 \
        }                                                               \
    } while (0)

static irqres_ioapic_t g_ios[1] = { { 0, 0, 24 } };

static void setup(void)
{
    irqres_reset();
    CHECK_EQ(irqres_set_ioapics(g_ios, 1), 1);
}

static irqres_request_t req(const char *owner, uint32_t gsi, uint32_t vector)
{
    irqres_request_t r;
    memset(&r, 0, sizeof(r));
    r.owner = owner;
    r.gsi = gsi;
    r.vector = vector;
    r.polarity = 0; /* default */
    r.trigger = 0;  /* default */
    r.ioapic = (gsi == WOS_IRQRES_NO_GSI) ? -1 : 0;
    r.redir = (gsi == WOS_IRQRES_NO_GSI) ? 0 : gsi;
    return r;
}

static void test_vector_policy(void)
{
    printf("[kebijakan vector]\n");

    /* reserved: exception, PIC, timer, spurious */
    CHECK_EQ(irq_vector_reserved(0x00), 1);
    CHECK_EQ(irq_vector_reserved(0x0E), 1);
    CHECK_EQ(irq_vector_reserved(0x1F), 1);
    CHECK_EQ(irq_vector_reserved(0x20), 1);
    CHECK_EQ(irq_vector_reserved(0x2F), 1);
    CHECK_EQ(irq_vector_reserved(0x40), 1);
    CHECK_EQ(irq_vector_reserved(0xFF), 1);

    /* perangkat */
    CHECK_EQ(irq_vector_reserved(0x30), 0);
    CHECK_EQ(irq_vector_reserved(0x31), 0);
    CHECK_EQ(irq_vector_reserved(0x41), 0);
    CHECK_EQ(irq_vector_reserved(0x7F), 0);

    CHECK_EQ(irq_vector_is_device(0x31), 1);
    CHECK_EQ(irq_vector_is_device(0x40), 0); /* timer */
    CHECK_EQ(irq_vector_is_device(0x2A), 0); /* PIC */
    CHECK_EQ(irq_vector_is_device(0x10), 0); /* exception */
    CHECK_EQ(irq_vector_is_device(0x80), 0); /* di luar rentang perangkat */
}

static void test_valid_claim(void)
{
    printf("[registrasi valid]\n");
    setup();

    irqres_t *r = 0;
    irqres_request_t q = req("i8042-kbd", 1, 0x31);
    CHECK_EQ(irqres_claim(&q, &r), 1);
    CHECK(r != 0);
    CHECK_EQ(r->used, 1);
    CHECK_EQ(r->gsi, 1);
    CHECK_EQ(r->vector, 0x31);
    CHECK_EQ(r->ioapic, 0);
    CHECK_EQ(r->redir, 1);
    CHECK_EQ(r->handler_attached, 0);
    CHECK_EQ(r->routed, 0);

    irqres_t *found = 0;
    CHECK_EQ(irqres_find_vector(0x31, &found), 1);
    CHECK(found == r);
    CHECK_EQ(irqres_find_gsi(1, &found), 1);
    CHECK(found == r);
    CHECK(irqres_slot(0) == r);
    CHECK(irqres_slot(1) == 0);
}

static void test_conflicts(void)
{
    printf("[konflik GSI dan vector]\n");
    setup();

    irqres_t *kbd = 0;
    irqres_request_t a = req("i8042-kbd", 1, 0x31);
    CHECK_EQ(irqres_claim(&a, &kbd), 1);

    /* GSI sama, vector berbeda */
    irqres_t *other = 0;
    irqres_request_t b = req("driver-lain", 1, 0x32);
    CHECK_EQ(irqres_claim(&b, &other), 0);
    CHECK(other == 0);

    /* vector sama, GSI berbeda */
    irqres_request_t c = req("driver-lain", 2, 0x31);
    CHECK_EQ(irqres_claim(&c, &other), 0);

    /* resource lama tidak berubah */
    irqres_t *found = 0;
    CHECK_EQ(irqres_find_vector(0x31, &found), 1);
    CHECK(found == kbd);
    CHECK_EQ(kbd->gsi, 1);
    CHECK_EQ(kbd->owner != 0, 1);
}

static void test_reserved_rejected(void)
{
    printf("[vector reserved ditolak]\n");
    setup();

    uint32_t reserved[] = { 0x00, 0x0E, 0x20, 0x2F, 0x40, 0xFF, 0x100 };
    for (unsigned i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++) {
        irqres_t *r = 0;
        irqres_request_t q = req("x", 2, reserved[i]);
        CHECK_EQ(irqres_claim(&q, &r), 0);
        CHECK(r == 0);
    }
    /* tidak ada slot terpakai */
    CHECK(irqres_slot(0) == 0);
}

static void test_gsi_validation(void)
{
    printf("[validasi GSI]\n");
    setup();

    irqres_t *r = 0;

    /* di luar rentang I/O APIC (0..23) */
    irqres_request_t a = req("x", 24, 0x32);
    CHECK_EQ(irqres_claim(&a, &r), 0);
    irqres_request_t b = req("x", 100, 0x32);
    CHECK_EQ(irqres_claim(&b, &r), 0);

    /* ioapic/redir tidak cocok dengan GSI */
    irqres_request_t c = req("x", 5, 0x32);
    c.redir = 6;
    CHECK_EQ(irqres_claim(&c, &r), 0);

    /* GSI valid tapi ioapic disebut salah */
    irqres_request_t d = req("x", 5, 0x32);
    d.ioapic = 1;
    CHECK_EQ(irqres_claim(&d, &r), 0);

    /* sumber lokal tanpa GSI tidak lagi diterima jalur ini (N7.5e.1) */
    irqres_request_t e = req("x", WOS_IRQRES_NO_GSI, 0x41);
    e.ioapic = 0;
    CHECK_EQ(irqres_claim(&e, &r), 0);
    e.ioapic = -1;
    CHECK_EQ(irqres_claim(&e, &r), 0);
    CHECK(r == 0);
    CHECK_EQ(irqres_find_gsi(WOS_IRQRES_NO_GSI, 0), 0);
}

static void test_polarity_trigger(void)
{
    printf("[polarity dan trigger]\n");
    setup();

    irqres_t *r = 0;
    irqres_request_t q = req("x", 5, 0x32);
    q.polarity = 2; /* tidak valid */
    CHECK_EQ(irqres_claim(&q, &r), 0);

    q = req("x", 5, 0x32);
    q.trigger = 2; /* tidak valid */
    CHECK_EQ(irqres_claim(&q, &r), 0);

    q = req("x", 5, 0x32);
    q.polarity = 3; /* active low */
    q.trigger = 3;  /* level */
    CHECK_EQ(irqres_claim(&q, &r), 1);
    CHECK_EQ(r->polarity, 3);
    CHECK_EQ(r->trigger, 3);
}

static void test_local_claim(void)
{
    printf("[klaim sumber lokal]\n");
    setup();

    /* vector timer hanya boleh lewat claim_local */
    irqres_t *r = 0;
    irqres_request_t q = req("x", WOS_IRQRES_NO_GSI, 0x40);
    CHECK_EQ(irqres_claim(&q, &r), 0);
    CHECK_EQ(irqres_claim_local("lapic-timer", 0x40, &r), 1);
    CHECK_EQ(r->gsi, WOS_IRQRES_NO_GSI);
    CHECK_EQ(r->vector, 0x40);

    /* vektor perangkat tidak boleh lewat claim_local */
    irqres_t *r2 = 0;
    CHECK_EQ(irqres_claim_local("x", 0x31, &r2), 0);
    /* exception juga tidak */
    CHECK_EQ(irqres_claim_local("x", 0x0E, &r2), 0);
    /* klaim kedua untuk vector timer ditolak */
    CHECK_EQ(irqres_claim_local("lain", 0x40, &r2), 0);
}

static void test_activation_order(void)
{
    printf("[urutan handler lalu routed]\n");
    setup();

    irqres_t *r = 0;
    irqres_request_t q = req("i8042-kbd", 1, 0x31);
    CHECK_EQ(irqres_claim(&q, &r), 1);

    /* routed sebelum handler terpasang harus ditolak */
    CHECK_EQ(irqres_mark_routed(r), 0);
    CHECK_EQ(r->routed, 0);

    CHECK_EQ(irqres_mark_handler(r), 1);
    CHECK_EQ(irqres_mark_routed(r), 1);
    CHECK_EQ(r->routed, 1);

    /* sumber lokal tidak punya redirection entry */
    irqres_t *loc = 0;
    CHECK_EQ(irqres_claim_local("lapic-timer", WOS_VEC_TIMER, &loc), 1);
    CHECK_EQ(irqres_mark_handler(loc), 1);
    CHECK_EQ(irqres_mark_routed(loc), 0);
}

static void test_no_gsi_rejected(void)
{
    printf("[NO_GSI hanya lewat claim_local]\n");
    setup();

    /* Vector perangkat yang sah, tetapi tanpa GSI: irqres_claim harus menolak
     * supaya hanya ada satu kebijakan untuk sumber lokal. */
    irqres_t *r = 0;
    irqres_request_t q = req("x", WOS_IRQRES_NO_GSI, 0x41);
    q.ioapic = -1;
    q.redir = 0;
    CHECK_EQ(irqres_claim(&q, &r), 0);
    CHECK(r == 0);

    /* tidak ada mutasi: tabel tetap kosong dan vektor masih bebas */
    CHECK(irqres_slot(0) == 0);
    CHECK_EQ(irqres_find_vector(0x41, 0), 0);

    /* slot masih dapat dipakai klaim yang sah */
    irqres_t *ok = 0;
    irqres_request_t v = req("x", 4, 0x41);
    CHECK_EQ(irqres_claim(&v, &ok), 1);
    CHECK(ok != 0);
}

static void test_release_and_reuse(void)
{
    printf("[release dan pemakaian ulang]\n");
    setup();

    irqres_t *r = 0;
    irqres_request_t q = req("i8042-kbd", 1, 0x31);
    CHECK_EQ(irqres_claim(&q, &r), 1);
    irqres_release(r);
    CHECK(irqres_slot(0) == 0);
    CHECK_EQ(irqres_find_vector(0x31, 0), 0);
    CHECK_EQ(irqres_find_gsi(1, 0), 0);

    /* GSI dan vector yang sama boleh diklaim lagi setelah rollback */
    irqres_t *r2 = 0;
    CHECK_EQ(irqres_claim(&q, &r2), 1);
    CHECK(r2 != 0);
}

static void test_table_full(void)
{
    printf("[tabel penuh]\n");
    setup();

    int ok = 0;
    for (int i = 0; i < WOS_IRQRES_MAX; i++) {
        irqres_t *r = 0;
        irqres_request_t q = req("x", (uint32_t)i, 0x30u + (uint32_t)i);
        if (irqres_claim(&q, &r))
            ok++;
    }
    CHECK_EQ(ok, WOS_IRQRES_MAX);

    irqres_t *r = 0;
    irqres_request_t extra = req("y", 20, 0x50);
    CHECK_EQ(irqres_claim(&extra, &r), 0);
    CHECK(r == 0);
}

static void test_accounting(void)
{
    printf("[akuntansi interrupt]\n");
    setup();

    irqres_t *r = 0;
    irqres_request_t q = req("i8042-kbd", 1, 0x31);
    CHECK_EQ(irqres_claim(&q, &r), 1);

    for (int i = 0; i < 3; i++)
        irqres_count_irq(r);
    irqres_count_eoi(r);
    irqres_count_eoi(r);

    CHECK_EQ(r->irqs, 3);
    CHECK_EQ(r->eois, 2);
    CHECK_EQ(r->window_irqs, 3);

    /* NULL aman */
    irqres_count_irq(0);
    irqres_count_eoi(0);
}

static void test_counter_saturation(void)
{
    printf("[saturasi counter jendela]\n");
    setup();

    irqres_t *r = 0;
    irqres_request_t q = req("i8042-kbd", 1, 0x31);
    CHECK_EQ(irqres_claim(&q, &r), 1);

    /* white-box: paksa counter mendekati batas */
    irqres_t *w = (irqres_t *)irqres_slot(0);
    w->window_irqs = 0xFFFFFFFFu;
    irqres_count_irq(r);
    /* saturasi, bukan wrap ke 0 yang akan menyembunyikan storm */
    CHECK_EQ(r->window_irqs, 0xFFFFFFFFu);
    CHECK_EQ(r->irqs, 1);
}

static void test_route_failures(void)
{
    printf("[penghitung kegagalan routing]\n");
    setup();

    CHECK_EQ(irqres_route_failures(), 0);
    irqres_count_route_failure();
    irqres_count_route_failure();
    CHECK_EQ(irqres_route_failures(), 2);

    /* reset mengembalikan ke nol */
    irqres_reset();
    CHECK_EQ(irqres_route_failures(), 0);
}

static void test_poll_window_counter(void)
{
    printf("[critical section hanya saat jendela terpenuhi]\n");
    setup();

    irqres_t *r = 0;
    irqres_request_t q = req("i8042-kbd", 1, 0x31);
    CHECK_EQ(irqres_claim(&q, &r), 1);

    uint64_t w0 = irqres_poll_windows();

    /* Baseline: hanya menetapkan jangkar waktu, belum masuk critical section. */
    CHECK_EQ(irqres_poll(1000), 0);
    CHECK_EQ(irqres_poll_windows(), w0);

    /* Di bawah satu jendela: early return, critical section TIDAK dieksekusi. */
    CHECK_EQ(irqres_poll(1099), 0);
    CHECK_EQ(irqres_poll_windows(), w0);

    /* Tepat satu jendela: critical section dieksekusi, window dikosongkan. */
    r->window_irqs = 7;
    CHECK_EQ(irqres_poll(1100), 0);
    CHECK_EQ(irqres_poll_windows(), w0 + 1);
    CHECK_EQ(r->window_irqs, 0);

    /* Jendela berikutnya menambah tepat satu. */
    CHECK_EQ(irqres_poll(1200), 0);
    CHECK_EQ(irqres_poll_windows(), w0 + 2);
}

static void test_storm_poll(void)
{
    printf("[deteksi storm]\n");
    setup();

    irqres_t *kbd = 0;
    irqres_request_t q = req("i8042-kbd", 1, 0x31);
    CHECK_EQ(irqres_claim(&q, &kbd), 1);

    /* baseline */
    CHECK_EQ(irqres_poll(1000), 0);

    /* aktivitas normal: jauh di bawah ambang */
    for (uint32_t i = 0; i < 60; i++)
        irqres_count_irq(kbd);
    CHECK_EQ(irqres_poll(1100), 0);
    CHECK_EQ(kbd->storm_windows, 0);

    /* storm: di atas ambang dalam satu jendela */
    irqres_t *w = (irqres_t *)irqres_slot(0);
    w->window_irqs = WOS_IRQRES_STORM_THRESHOLD;
    CHECK_EQ(irqres_poll(1200), 1);
    CHECK_EQ(kbd->storm_windows, 1);
    CHECK_EQ(kbd->window_irqs, 0);

    /* jendela berikutnya normal lagi: tidak menambah storm */
    irqres_count_irq(kbd);
    CHECK_EQ(irqres_poll(1300), 0);
    CHECK_EQ(kbd->storm_windows, 1);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test registry IRQ\n\n");

    test_vector_policy();
    test_valid_claim();
    test_conflicts();
    test_reserved_rejected();
    test_gsi_validation();
    test_polarity_trigger();
    test_local_claim();
    test_no_gsi_rejected();
    test_activation_order();
    test_release_and_reuse();
    test_table_full();
    test_accounting();
    test_counter_saturation();
    test_route_failures();
    test_poll_window_counter();
    test_storm_poll();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
