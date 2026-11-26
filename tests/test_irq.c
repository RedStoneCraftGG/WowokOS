/*
 * WowokOS Next - unit test dispatcher interrupt (N7.5d)
 *
 * Memverifikasi kebijakan EOI: handler pemilik EOI, spurious tanpa EOI,
 * stray di-EOI sekali, dan exception tidak melewati jalur ini.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/irq.h"
#include "wos/irq_dispatch.h"

/* Vektor timer LAPIC (TEST_VEC_TIMER); didefinisikan lokal agar test tidak
 * menarik header APIC/timer hanya untuk satu konstanta. */
#define TEST_VEC_TIMER 0x40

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

static int g_handler_calls;
static uint32_t g_handler_vector;
static int g_lapic_eoi_calls;
static int g_pic_eoi_calls;
static int g_probe_calls;
static uint32_t g_probe_value;

static void fake_handler(const wos_regs_t *r)
{
    g_handler_calls++;
    g_handler_vector = (uint32_t)r->vector;
    /* Handler sengaja TIDAK memanggil EOI di sini: test memastikan
     * dispatcher juga tidak memanggilnya. */
}

static int g_other_calls;

static void other_handler(const wos_regs_t *r)
{
    (void)r;
    g_other_calls++;
}

static void fake_lapic_eoi(void)
{
    g_lapic_eoi_calls++;
}

static void fake_pic_eoi(void)
{
    g_pic_eoi_calls++;
}

static uint32_t fake_probe(void)
{
    g_probe_calls++;
    return g_probe_value;
}

static void reset_fakes(void)
{
    g_handler_calls = 0;
    g_handler_vector = 0;
    g_lapic_eoi_calls = 0;
    g_pic_eoi_calls = 0;
    g_probe_calls = 0;
    g_probe_value = 0;
}

static void dispatch(uint64_t vector)
{
    wos_regs_t r;
    memset(&r, 0, sizeof(r));
    r.vector = vector;
    r.cs = 0x08;
    r.rip = 0xFFFFFFFF80000000ULL;
    interrupt_dispatch(&r);
}

static void test_handler_owns_eoi(void)
{
    printf("[handler pemilik EOI]\n");
    reset_fakes();

    CHECK_EQ(irq_attach(TEST_VEC_TIMER, fake_handler), 1);
    dispatch(TEST_VEC_TIMER);

    CHECK_EQ(g_handler_calls, 1);
    CHECK_EQ(g_handler_vector, TEST_VEC_TIMER);
    /* Dispatcher tidak boleh menambah EOI kedua. */
    CHECK_EQ(g_lapic_eoi_calls, 0);
    CHECK_EQ(g_pic_eoi_calls, 0);

    /* Detach: vektor kembali menjadi stray. */
    CHECK_EQ(irq_attach(TEST_VEC_TIMER, 0), 1);
    reset_fakes();
    dispatch(TEST_VEC_TIMER);
    CHECK_EQ(g_handler_calls, 0);
    CHECK_EQ(g_lapic_eoi_calls, 1);
    CHECK_EQ(g_pic_eoi_calls, 1);
}

static void test_attach_conflict(void)
{
    printf("[konflik handler pada satu vector]\n");
    reset_fakes();
    g_other_calls = 0;

    CHECK_EQ(irq_attach(0x60, fake_handler), 1);
    CHECK_EQ(irq_attach(0x60, fake_handler), 1); /* idempoten */
    CHECK_EQ(irq_attach(0x60, other_handler), 0); /* ditolak, tidak menimpa */

    dispatch(0x60);
    CHECK_EQ(g_handler_calls, 1);
    CHECK_EQ(g_other_calls, 0);

    /* lepas lalu pasang handler lain: sekarang diizinkan */
    CHECK_EQ(irq_attach(0x60, 0), 1);
    CHECK_EQ(irq_attach(0x60, other_handler), 1);
    reset_fakes();
    dispatch(0x60);
    CHECK_EQ(g_other_calls, 1);
    CHECK_EQ(g_handler_calls, 0);
    irq_attach(0x60, 0);
}

static void test_spurious(void)
{
    printf("[spurious tanpa EOI]\n");
    reset_fakes();

    uint64_t before = irq_dispatch_spurious_count();
    dispatch(WOS_VEC_SPURIOUS);
    CHECK_EQ(irq_dispatch_spurious_count(), before + 1);
    CHECK_EQ(g_handler_calls, 0);
    CHECK_EQ(g_lapic_eoi_calls, 0);
    CHECK_EQ(g_pic_eoi_calls, 0);
}

static void test_stray(void)
{
    printf("[stray: dihitung dan di-EOI sekali]\n");
    reset_fakes();

    g_probe_value = 0x31;
    uint64_t before = irq_dispatch_stray_count();
    dispatch(0x55);

    CHECK_EQ(irq_dispatch_stray_count(), before + 1);
    CHECK_EQ(g_lapic_eoi_calls, 1);
    CHECK_EQ(g_pic_eoi_calls, 1);
    CHECK_EQ(g_probe_calls, 1);
    CHECK_EQ(irq_dispatch_stray_vector(), 0x31);

    /* Stray kedua: probe tidak dipanggil lagi. */
    dispatch(0x56);
    CHECK_EQ(g_probe_calls, 1);
    CHECK_EQ(g_lapic_eoi_calls, 2);
}

static void test_attach_bounds(void)
{
    printf("[batas vektor]\n");
    CHECK_EQ(irq_attach(0, fake_handler), 1);
    CHECK_EQ(irq_attach(255, fake_handler), 1);
    CHECK_EQ(irq_attach(256, fake_handler), 0);
    CHECK_EQ(irq_attach(0xFFFFFFFFu, fake_handler), 0);
    irq_attach(0, 0);
    irq_attach(255, 0);
}

static void test_exception_range(void)
{
    printf("[exception tidak lewat dispatcher]\n");
    reset_fakes();
    /* Dispatcher tidak punya handler untuk 0..31 kecuali didaftarkan; vektor
     * exception tidak pernah sampai ke sini karena IDT memakai stub sendiri.
     * Kalau sampai, perlakuannya stray — bukan EOI ganda. */
    uint64_t before = irq_dispatch_stray_count();
    dispatch(0x0E);
    CHECK_EQ(irq_dispatch_stray_count(), before + 1);
    CHECK_EQ(g_lapic_eoi_calls, 1);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test dispatcher IRQ\n\n");

    irq_set_platform(fake_lapic_eoi, fake_pic_eoi, fake_probe);

    /* test_stray harus pertama: probe hanya dipanggil pada stray pertama. */
    test_attach_conflict();
    test_spurious();
    test_stray();
    test_handler_owns_eoi();
    test_attach_bounds();
    test_exception_range();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
