#ifndef WOS_TIMER_H
#define WOS_TIMER_H

#include <stdint.h>

#include "wos/apic_hw.h"
#include "wos/bootinfo.h"
#include "wos/exception.h"
#include "wos/irq.h"

/*
 * LAPIC timer xAPIC — N7.5c.
 *
 * Kalibrasi memakai PIT 8254 channel 2 sebagai referensi waktu. Frekuensi
 * 1.193182 MHz berasal dari osilator 14.31818 MHz pada perangkat 8254 itu
 * sendiri, bukan dari konfigurasi QEMU. Frekuensi bus APIC TIDAK diasumsikan:
 * diukur pada dua jendela waktu dan hasilnya harus konsisten.
 *
 * Timer dijalankan dalam mode periodic supaya ISR tidak perlu memprogram ulang
 * initial count setiap interrupt.
 */

#define WOS_TIMER_TARGET_HZ 100
#define WOS_TIMER_DIVIDE 16
#define WOS_PIT_HZ 1193182u
#define WOS_PIT_MAX_COUNT 65535u

/* Batas kewajaran frekuensi bus APIC; di luar ini kalibrasi dianggap gagal. */
#define WOS_TIMER_CLOCK_MIN 1000000ULL
#define WOS_TIMER_CLOCK_MAX 2000000000ULL

/* Alasan kegagalan, dipakai di log agar tidak perlu menebak. */
#define WOS_TIMER_FAIL_NONE 0
#define WOS_TIMER_FAIL_NO_APIC 1
#define WOS_TIMER_FAIL_PIT 2
#define WOS_TIMER_FAIL_INCONSISTENT 3
#define WOS_TIMER_FAIL_RANGE 4
#define WOS_TIMER_FAIL_INITIAL 5
#define WOS_TIMER_FAIL_NO_TICK 6
#define WOS_TIMER_FAIL_RATE 7
#define WOS_TIMER_FAIL_RESOURCE 8

typedef struct {
    int attempted;
    int calibrated;
    int ready;
    int verified;
    int rate_ok; /* laju terukur dalam +-15% target; diagnostik, bukan gerbang */
    int failed;
    int failure;

    uint32_t target_hz;
    uint32_t divide;
    uint64_t clock_hz; /* frekuensi timer setelah divide */
    uint64_t initial;
    uint64_t measured_hz;
    uint64_t cal_counts[2];  /* diagnostik: count pada jendela 20/40 ms */
    uint64_t verify_delta;   /* diagnostik: tick selama jendela verifikasi */
    uint8_t port61_before;   /* audit: keadaan port 0x61 sebelum kalibrasi */
    uint8_t port61_after;    /* audit: keadaan port 0x61 sesudahnya */

    uint64_t ticks;
    uint64_t irqs;
    uint64_t eois;
    uint64_t spurious;
    uint64_t stray;
    uint64_t bad_frames;
    uint32_t stray_vector;
} timer_state_t;

/* --- fungsi murni (diuji host, tests/test_timer.c) --- */

/* Nilai register divide configuration; 0xFF bila pembagi tidak didukung. */
uint32_t timer_divide_encoding(uint32_t divide);

/* Jumlah count PIT untuk `us` mikrodetik (1..65535). */
uint32_t pit_count_for_us(uint32_t us);

/* Initial count LAPIC untuk frekuensi `target_hz`; 0 bila tidak mungkin. */
uint64_t timer_ticks_for_hz(uint64_t clock_hz, uint32_t target_hz);

/* Frekuensi dari jumlah count pada jendela `window_us` mikrodetik. */
uint64_t timer_hz_from_counts(uint64_t counts, uint32_t window_us);

uint64_t timer_ticks_to_us(uint64_t ticks, uint32_t hz);

/* 1 bila `measured` berada dalam `pct` persen dari `target`. */
int timer_freq_within(uint64_t measured, uint64_t target, uint32_t pct);

/* --- kernel (timer_hw.c) --- */

/*
 * 1 bila timer berjalan dan interrupt global sudah aktif. 0 berarti tidak ada
 * `sti`: kernel tetap boot dengan polling seperti sebelumnya.
 */
int timer_init(const wos_bootinfo_t *bi, apic_state_t *apic);

/* Mematikan timer dan menutup interrupt global (dipakai saat verifikasi gagal). */
void timer_shutdown(void);

/* Pembacaan aman: 64-bit aligned load bersifat atomik pada x86_64, dan ISR
 * hanya menambah (bukan menulis ulang), jadi tidak perlu seqlock. */
uint64_t timer_ticks(void);

/*
 * N8.2.4.3: counter tick mentah, diekspor untuk pembaca assembly yang tidak
 * boleh memanggil fungsi (uji preservasi register). Tidak untuk pemakaian
 * umum; gunakan timer_ticks().
 */
extern volatile uint64_t timer_tick_count;
uint64_t timer_uptime_us(void);

/* 1 bila timer LAPIC berjalan dan karenanya interrupt periodik aktif. Dipakai
 * loop idle sebagai syarat sumber wake-up sebelum HLT (N7.6a). */
int timer_running(void);

void timer_dump(void);

/*
 * Demonstrasi produsen ISR -> work queue (N7.5f).
 *
 * ISR timer menjadwalkan SATU pekerjaan sekali, pada tick yang tetap, lalu
 * tidak pernah lagi. Callback hanya mencatat konteks; tidak ada log maupun
 * alokasi di dalam ISR. Dipakai untuk membuktikan bahwa callback berjalan di
 * konteks kernel normal, bukan di dalam interrupt.
 */
typedef struct {
    int scheduled_ok;       /* hasil kwork_schedule() dari ISR (0/1) */
    uint64_t scheduled_tick; /* tick saat ISR menjadwalkan */
    uint32_t runs;           /* berapa kali callback benar-benar berjalan */
    int ran_in_interrupt;    /* 1 bila callback melihat konteks interrupt */
    int ran_if_enabled;      /* RFLAGS.IF saat callback berjalan */
    uint64_t ran_tick;       /* tick saat callback berjalan */
} timer_kwork_demo_t;

void timer_kwork_demo_get(timer_kwork_demo_t *out);

/* Dipanggil dari stub assembly untuk setiap interrupt perangkat. */
void interrupt_dispatch(wos_regs_t *r);

#endif /* WOS_TIMER_H */
