#ifndef WOS_KWORK_H
#define WOS_KWORK_H

#include <stdint.h>

/*
 * Work queue kernel generik (N7.5f).
 *
 * Pemisahan yang dijaga modul ini:
 *   - produsen boleh ISR (kwork_schedule) maupun konteks kernel
 *   - konsumen HANYA konteks kernel normal (kwork_run)
 *   - callback tidak pernah dieksekusi di dalam critical section queue
 *
 * Satu entri = satu pasangan (callback, context). Queue menyimpan pointer,
 * tidak menyalin atau membebaskan objek yang ditunjuk.
 *
 * Kapasitas tetap 64 entri, FIFO, alokasi statis. Tidak ada scheduler,
 * kernel thread, context switch, prioritas, coalescing, maupun cancellation.
 */

#define KWORK_QUEUE_CAPACITY 64
#define KWORK_DEFAULT_BUDGET 8

typedef void (*kwork_callback_t)(void *context);

typedef struct {
    uint64_t scheduled;  /* entri yang DITERIMA (bukan percobaan) */
    uint64_t executed;   /* callback yang diambil dari queue dan dipanggil */
    uint64_t rejected_full;
    uint64_t rejected_invalid;
    uint64_t run_calls;
    uint64_t context_rejected;

    uint32_t pending;
    uint32_t high_watermark;
} kwork_stats_t;

/*
 * Inisialisasi satu kali. Panggilan pertama mengosongkan queue dan statistik
 * lalu menandai subsistem siap. Panggilan berikutnya bersifat idempoten:
 * mengembalikan 1 tanpa menghapus entri yang masih menunggu, tanpa mereset
 * statistik, dan tanpa mengganggu worker yang sedang berjalan.
 *
 * Pekerjaan yang sudah diterima tidak boleh hilang diam-diam, jadi
 * kwork_init() TIDAK boleh dipakai sebagai reset.
 */
int kwork_init(void);

#ifdef WOS_HOST_TEST
/* Reset penuh untuk host test. Tidak ada di build kernel. */
void kwork_test_reset(void);
#endif

/*
 * Menjadwalkan satu pekerjaan. Aman dipanggil dari ISR maupun konteks kernel.
 * Gagal (0) bila callback NULL, queue belum diinisialisasi, atau queue penuh —
 * pada kegagalan tidak ada entri yang diubah dan tidak ada alokasi.
 *
 * Kepemilikan `context` tetap pada pemanggil: objek harus tetap hidup sampai
 * callback selesai dijalankan. Pointer ke variabel lokal stack TIDAK aman
 * kecuali masa hidupnya dijamin (mis. lebih luar daripada pemanggilan
 * kwork_run). `context` boleh NULL.
 */
int kwork_schedule(kwork_callback_t callback, void *context);

/*
 * Menjalankan paling banyak `budget` callback di konteks kernel normal.
 * Mengembalikan jumlah callback yang benar-benar dieksekusi.
 *
 * Ditolak (0) bila dipanggil dari konteks interrupt, bila interrupt global
 * sedang mati, bila worker lain sedang aktif (rekursif), atau bila queue belum
 * diinisialisasi. Callback dijalankan TANPA memegang lock queue dan TANPA
 * interrupt dimatikan, sehingga callback boleh menjadwalkan pekerjaan baru.
 *
 * Budget membatasi jumlah callback, bukan durasi eksekusi.
 */
uint32_t kwork_run(uint32_t budget);

/* Snapshot konsisten: 1 bila ada pekerjaan tertunda. */
int kwork_pending(void);

/*
 * 1 bila pemanggil sedang berada di dalam worker work queue, yaitu ketika
 * kwork_run() menjalankan callback (termasuk jeda antar-callback di dalam
 * worker). 0 di luar itu, termasuk saat queue kosong dan saat callback sudah
 * selesai.
 *
 * Tidak mengubah state worker. Dipakai modul task untuk menolak
 * task_dispatch()/task_run_once() dari callback: callback boleh
 * task_create(), tetapi tidak boleh menjalankan task.
 */
int kwork_in_callback(void);

/* Snapshot konsisten seluruh statistik. `stats` NULL diabaikan. */
void kwork_get_stats(kwork_stats_t *stats);

#endif /* WOS_KWORK_H */
