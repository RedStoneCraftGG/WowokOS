#ifndef WOS_IDLE_H
#define WOS_IDLE_H

#include <stdint.h>

/*
 * Loop idle dan HLT (N7.6a).
 *
 * CPU hanya boleh tidur bila SEMUA syarat berikut benar:
 *   - interrupt global aktif (IF=1) sebelum tidur
 *   - ada sumber wake-up periodik (timer LAPIC berjalan)
 *   - tidak ada pekerjaan tertunda di work queue
 *   - tidak berjalan di konteks interrupt
 *
 * Pemeriksaan dilakukan di dalam critical section, lalu `sti; hlt` dieksekusi
 * berurutan. Interrupt yang datang pada jendela bayangan STI tetap tertunda
 * dan langsung membangunkan HLT, sehingga tidak ada wakeup yang hilang.
 *
 * Tidak ada scheduler, task, maupun context switch di sini.
 */

typedef struct {
    uint64_t hlt_count;           /* berapa kali HLT benar-benar dieksekusi */
    uint64_t wakeup_count;        /* berapa kali HLT selesai (CPU bangun) */
    uint64_t poll_fallback_count; /* iterasi tanpa HLT karena timer tidak ada */
    uint64_t if_invalid_count;    /* permintaan tidur ditolak karena IF=0 */
} idle_stats_t;

/* Mengosongkan penghitung. Tidak menyentuh state interrupt. */
void idle_init(void);

/*
 * Fungsi murni: boleh tidur atau tidak. Dipisahkan supaya tabel keputusan
 * dapat diuji di host tanpa instruksi privileged.
 */
int idle_decide(int if_enabled, int timer_ok, int work_pending, int in_interrupt);

#ifndef WOS_HOST_TEST
/*
 * Satu langkah idle: periksa kondisi di critical section lalu `sti; hlt` bila
 * aman. Mengembalikan 1 bila CPU sempat tidur, 0 bila tetap di loop normal.
 */
int idle_step(void);
#endif

/* Snapshot penghitung. `out` NULL diabaikan. Ditulis hanya oleh loop kernel,
 * jadi pembacaan dari loop yang sama tidak memerlukan lock. */
void idle_get_stats(idle_stats_t *out);

#endif /* WOS_IDLE_H */
