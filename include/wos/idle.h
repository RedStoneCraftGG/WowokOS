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
    /* Dua penghitung pertama menghitung EVENT (satu per HLT). */
    uint64_t hlt_count;    /* berapa kali HLT benar-benar dieksekusi */
    uint64_t wakeup_count; /* berapa kali HLT selesai (CPU bangun) */

    /* Dua penghitung berikut menghitung ITERASI loop, bukan event: nilainya
     * bertambah sekali setiap loop memutuskan untuk tidak tidur, sehingga
     * tumbuh jauh lebih cepat daripada jumlah tick. */
    uint64_t poll_fallback_count; /* iterasi tanpa HLT karena timer tidak berjalan */
    uint64_t if_invalid_count;    /* iterasi tanpa HLT karena timer berjalan
                                   * tetapi IF tidak memenuhi syarat tidur */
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
 *
 * KONTRAK PEMANGGILAN — hanya untuk kernel main/idle loop:
 *   - pemanggil harus berada di normal context (bukan ISR, bukan exception
 *     handler, bukan work queue callback);
 *   - dipanggil setelah input dan work queue diproses pada iterasi yang sama;
 *   - bukan mekanisme yield, bukan scheduler, dan tidak memindahkan eksekusi
 *     ke konteks lain — fungsi ini hanya menidurkan CPU sampai interrupt
 *     berikutnya, lalu kembali ke pemanggil.
 *
 * Guard runtime tetap ada (IF, timer, pekerjaan tertunda, konteks interrupt),
 * tetapi guard itu adalah pertahanan berlapis, bukan izin memanggil dari
 * konteks lain.
 */
int idle_step(void);
#endif

/* Snapshot penghitung. `out` NULL diabaikan. Ditulis hanya oleh loop kernel,
 * jadi pembacaan dari loop yang sama tidak memerlukan lock. */
void idle_get_stats(idle_stats_t *out);

#endif /* WOS_IDLE_H */
