/*
 * WowokOS Next - unit test perhitungan kalibrasi timer (N7.5c)
 *
 * Menguji aritmetika murni: encoding divide, count PIT, konversi count ke
 * frekuensi, initial count, dan toleransi. Tidak menyentuh port I/O.
 */
#include <stdint.h>
#include <stdio.h>

#include "wos/timer.h"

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

static void test_divide(void)
{
    printf("[encoding divide]\n");
    CHECK_EQ(timer_divide_encoding(1), 7);
    CHECK_EQ(timer_divide_encoding(2), 0);
    CHECK_EQ(timer_divide_encoding(4), 1);
    CHECK_EQ(timer_divide_encoding(8), 2);
    CHECK_EQ(timer_divide_encoding(16), 3); /* dipakai kernel */
    CHECK_EQ(timer_divide_encoding(32), 4);
    CHECK_EQ(timer_divide_encoding(64), 5);
    CHECK_EQ(timer_divide_encoding(128), 6);

    CHECK_EQ(timer_divide_encoding(0), 0xFF);
    CHECK_EQ(timer_divide_encoding(3), 0xFF);
    CHECK_EQ(timer_divide_encoding(256), 0xFF);

    /* setiap pembagi yang didukung menghasilkan encoding berbeda */
    uint32_t seen = 0;
    for (uint32_t d = 1; d <= 128; d <<= 1) {
        uint32_t e = timer_divide_encoding(d);
        CHECK(e != 0xFF);
        CHECK((seen & (1u << e)) == 0);
        seen |= (1u << e);
    }
    CHECK_EQ(seen, 0xFF); /* 8 nilai unik, 0..7 */
}

static void test_pit_count(void)
{
    printf("[count PIT]\n");
    CHECK_EQ(pit_count_for_us(0), 1);
    CHECK_EQ(pit_count_for_us(1), 2);      /* 1.19 dibulatkan ke atas */
    CHECK_EQ(pit_count_for_us(1000), 1194); /* 1193.182 */
    CHECK_EQ(pit_count_for_us(20000), 23864);
    CHECK_EQ(pit_count_for_us(50000), 59660); /* 59659.1 dibulatkan ke atas */
    /* di atas kapasitas 16-bit: dijepit, bukan overflow */
    CHECK_EQ(pit_count_for_us(60000), WOS_PIT_MAX_COUNT);
    CHECK_EQ(pit_count_for_us(1000000), WOS_PIT_MAX_COUNT);

    /* count tidak pernah 0 untuk us > 0 */
    for (uint32_t us = 1; us <= 1000; us *= 10)
        CHECK(pit_count_for_us(us) > 0);
}

static void test_hz_from_counts(void)
{
    printf("[count -> frekuensi]\n");
    /* 125000 count dalam 20 ms = 6.25 MHz */
    CHECK_EQ(timer_hz_from_counts(125000, 20000), 6250000ULL);
    CHECK_EQ(timer_hz_from_counts(250000, 40000), 6250000ULL);
    /* dua jendela berbeda harus memberi frekuensi yang sama */
    CHECK_EQ(timer_hz_from_counts(62500, 10000), timer_hz_from_counts(250000, 40000));

    CHECK_EQ(timer_hz_from_counts(0, 1000), 0);
    CHECK_EQ(timer_hz_from_counts(1000, 0), 0);

    /* nilai besar tidak overflow: 4e9 count pada 40 ms = 100 GHz */
    CHECK_EQ(timer_hz_from_counts(4000000000ULL, 40000), 100000000000ULL);
}

static void test_initial_count(void)
{
    printf("[initial count]\n");
    CHECK_EQ(timer_ticks_for_hz(6250000, 100), 62500);
    CHECK_EQ(timer_ticks_for_hz(100000000, 100), 1000000);
    CHECK_EQ(timer_ticks_for_hz(1000000000, 100), 10000000);
    CHECK_EQ(timer_ticks_for_hz(6250000, 1000), 6250);

    /* pembagi yang membuat tick lebih cepat dari target: tidak mungkin */
    CHECK_EQ(timer_ticks_for_hz(50, 100), 0);
    /* clock 0 atau target 0 */
    CHECK_EQ(timer_ticks_for_hz(0, 100), 0);
    CHECK_EQ(timer_ticks_for_hz(6250000, 0), 0);
    /* hasil melebihi 32-bit: ditolak, bukan dipotong diam-diam */
    CHECK_EQ(timer_ticks_for_hz(0x100000000ULL * 100ULL, 100), 0);

    /* seluruh hasil yang diterima harus muat di register 32-bit */
    uint64_t clocks[] = { 1000000ULL, 6250000ULL, 100000000ULL, 2000000000ULL };
    for (unsigned i = 0; i < sizeof(clocks) / sizeof(clocks[0]); i++) {
        uint64_t n = timer_ticks_for_hz(clocks[i], WOS_TIMER_TARGET_HZ);
        CHECK(n > 0);
        CHECK(n <= 0xFFFFFFFFULL);
    }
}

static void test_conversion(void)
{
    printf("[konversi tick]\n");
    CHECK_EQ(timer_ticks_to_us(100, 100), 1000000ULL);
    CHECK_EQ(timer_ticks_to_us(1, 100), 10000ULL);
    CHECK_EQ(timer_ticks_to_us(0, 100), 0);
    CHECK_EQ(timer_ticks_to_us(100, 0), 0);

    /* 1 detik pada 100 Hz = 1e6 us */
    for (uint64_t t = 0; t <= 1000; t += 250)
        CHECK_EQ(timer_ticks_to_us(t, 100), t * 10000ULL);
}

static void test_tolerance(void)
{
    printf("[toleransi frekuensi]\n");
    CHECK_EQ(timer_freq_within(100, 100, 10), 1);
    CHECK_EQ(timer_freq_within(109, 100, 10), 1);
    CHECK_EQ(timer_freq_within(91, 100, 10), 1);
    CHECK_EQ(timer_freq_within(111, 100, 10), 0);
    CHECK_EQ(timer_freq_within(89, 100, 10), 0);
    CHECK_EQ(timer_freq_within(150, 100, 50), 1);
    CHECK_EQ(timer_freq_within(49, 100, 50), 0);
    CHECK_EQ(timer_freq_within(100, 0, 10), 0);
}

static void test_calibration_roundtrip(void)
{
    printf("[kalibrasi bolak-balik]\n");
    /* Simulasi: clock 6.25 MHz, target 100 Hz.
     * Jendela 20 ms seharusnya menghasilkan ~125000 count. */
    uint64_t clock = 6250000ULL;
    uint64_t counts_20ms = clock * 20000ULL / 1000000ULL;
    uint64_t hz = timer_hz_from_counts(counts_20ms, 20000);
    CHECK_EQ(hz, clock);

    uint64_t initial = timer_ticks_for_hz(hz, 100);
    CHECK_EQ(initial, 62500);

    /* Interval yang diharapkan dari initial count itu = 10 ms. */
    CHECK_EQ(initial * 1000000ULL / hz, 10000ULL);

    /* Jendela 40 ms harus memberi hasil yang sama (konsisten). */
    uint64_t counts_40ms = clock * 40000ULL / 1000000ULL;
    CHECK_EQ(timer_hz_from_counts(counts_40ms, 40000), clock);
    CHECK_EQ(timer_freq_within(timer_hz_from_counts(counts_20ms, 20000),
                               timer_hz_from_counts(counts_40ms, 40000), 10),
             1);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test timer\n\n");

    test_divide();
    test_pit_count();
    test_hz_from_counts();
    test_initial_count();
    test_conversion();
    test_tolerance();
    test_calibration_roundtrip();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
