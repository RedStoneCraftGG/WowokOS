/*
 * WowokOS Next - perhitungan kalibrasi timer (N7.5c)
 *
 * Murni: tidak menyentuh port I/O, MMIO, maupun console, sehingga dapat
 * diuji di host (tests/test_timer.c).
 */
#include "wos/timer.h"

uint32_t timer_divide_encoding(uint32_t divide)
{
    /* Tabel divide configuration LAPIC: nilai 7 berarti bagi 1, lalu 0..6
     * berarti bagi 2,4,8,16,32,64,128. */
    switch (divide) {
    case 1: return 7;
    case 2: return 0;
    case 4: return 1;
    case 8: return 2;
    case 16: return 3;
    case 32: return 4;
    case 64: return 5;
    case 128: return 6;
    default: return 0xFF;
    }
}

uint32_t pit_count_for_us(uint32_t us)
{
    if (us == 0)
        return 1;
    /* count = us * 1.193182; pakai aritmetika 64-bit agar tidak overflow. */
    uint64_t c = ((uint64_t)us * WOS_PIT_HZ + 999999u) / 1000000u;
    if (c == 0)
        c = 1;
    if (c > WOS_PIT_MAX_COUNT)
        c = WOS_PIT_MAX_COUNT;
    return (uint32_t)c;
}

uint64_t timer_ticks_for_hz(uint64_t clock_hz, uint32_t target_hz)
{
    if (clock_hz == 0 || target_hz == 0)
        return 0;
    uint64_t n = clock_hz / target_hz;
    if (n == 0)
        return 0; /* terlalu cepat untuk frekuensi target */
    if (n > 0xFFFFFFFFULL)
        return 0; /* tidak muat di register 32-bit */
    return n;
}

uint64_t timer_hz_from_counts(uint64_t counts, uint32_t window_us)
{
    if (window_us == 0)
        return 0;
    return (counts * 1000000ULL) / window_us;
}

uint64_t timer_ticks_to_us(uint64_t ticks, uint32_t hz)
{
    if (hz == 0)
        return 0;
    return (ticks * 1000000ULL) / hz;
}

int timer_freq_within(uint64_t measured, uint64_t target, uint32_t pct)
{
    if (target == 0)
        return 0;
    uint64_t diff = measured > target ? measured - target : target - measured;
    return diff * 100ULL <= target * (uint64_t)pct;
}
