#ifndef WOS_IPC_H
#define WOS_IPC_H

#include <stdint.h>

#include "wos/task.h"

/*
 * IPC (N7.7.5.2): bounded message queue non-blocking.
 *
 * Storage pesan dimiliki pemanggil (`wos_msg_t slots[N]`), bukan kernel.
 * Tidak ada alokasi dinamis; tidak ada context switch di modul ini.
 *
 * Zero-initialization WAJIB sebelum wos_ipc_init(); tidak ada initializer
 * macro karena `slots` harus disediakan pemanggil.
 *
 * PRECONDITION `slots` (tanggung jawab pemanggil, tidak dapat divalidasi):
 *   - wajib menunjuk array `wos_msg_t` yang valid dengan sekurang-kurangnya
 *     `capacity` elemen. Ukuran array tidak dapat diperiksa API secara
 *     portabel, dan kernel menulis hingga `slots[capacity - 1]`; array yang
 *     lebih kecil berarti kernel menulis di luar objek pemanggil.
 *   - alignment array harus memenuhi `_Alignof(wos_msg_t)` (8 byte pada
 *     implementasi ini). Buffer byte yang di-cast menjadi `wos_msg_t *`
 *     tanpa jaminan alignment tidak didukung.
 *   - harus tetap hidup selama queue dipakai.
 *
 * PRECONDITION overlap (tanggung jawab pemanggil, tidak diperiksa runtime):
 *   `msg` pada try_send dan `out` pada try_receive tidak boleh overlap dengan
 *   objek `wos_ipc_t`, array `slots`, atau slot yang sedang diakses. Salinan
 *   memakai memcpy sehingga overlap berarti perilaku tidak terdefinisi.
 *   API TIDAK melakukan pemeriksaan overlap; precondition ini murni kontrak.
 */

#define WOS_IPC_CAPACITY_MAX 64
#define WOS_IPC_PAYLOAD_MAX 32

/*
 * Pesan berukuran tetap 40 byte. `len` menyatakan berapa byte payload yang
 * bermakna (0..32); byte di atas `len` tidak diubah saat receive.
 * `type` opaque bagi kernel.
 */
typedef struct __attribute__((aligned(8))) {
    uint32_t type;
    uint32_t len;
    uint8_t data[WOS_IPC_PAYLOAD_MAX];
} wos_msg_t;

/*
 * Satu queue = satu kanal, N sender dan M receiver. FIFO untuk pesan dan
 * untuk waiter. Satu pesan dikonsumsi tepat satu receiver.
 *
 * rx_wq: waiter "tidak kosong" (receiver)   -- dipakai N7.7.5.3
 * tx_wq: waiter "tidak penuh" (sender)      -- dipakai N7.7.5.3
 */
typedef struct {
    wos_waitq_t rx_wq;
    wos_waitq_t tx_wq;
    wos_msg_t *slots;
    uint32_t capacity;
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    /* Diagnostik, saturasi di UINT32_MAX. waits_* dipakai N7.7.5.3. */
    uint32_t sent;
    uint32_t received;
    uint32_t waits_rx;
    uint32_t waits_tx;
} wos_ipc_t;

/* Nilai balik audit bila dipanggil dari ISR (sama dengan WOS_SYNC_AUDIT_CTX). */
#define WOS_IPC_AUDIT_CTX (-1)

/*
 * 1 = siap. 0 = NULL, capacity di luar 1..64, dipanggil dari ISR/callback,
 * salah satu wait queue pensiun/sibuk, objek masih berisi pesan, atau
 * kedua wait queue tidak sejalan (mixed state).
 *
 * Inisialisasi transaksional: pre-flight kedua wait queue (magic, count, dan
 * sisa serial) dilakukan dalam critical section yang sama dengan commit,
 * sehingga kegagalan tidak pernah meninggalkan queue yang sudah di-init.
 *
 * `slots` wajib memenuhi precondition di atas (ukuran >= capacity, alignment
 * tipe, hidup selama queue dipakai).
 *
 * PRECONDITION KEPEMILIKAN: queue yang sedang dipakai subsistem lain -- mis.
 * queue yang di-attach sebagai publisher input permanen lewat
 * input_ipc_attach() -- TIDAK boleh di-init ulang, diganti storage-nya, atau
 * diakhiri masa hidup storage-nya. IPC core tidak memiliki registry
 * attachment dan TIDAK dapat mendeteksi hubungan tersebut; kontrak ini murni
 * tanggung jawab pemanggil.
 */
int wos_ipc_init(wos_ipc_t *q, wos_msg_t *slots, uint32_t capacity);

/*
 * 1 = pesan masuk antrean. 0 = NULL, len > 32, objek belum siap, atau penuh.
 * Menyalin type/len/payload; buffer pengirim bebas dipakai ulang setelahnya.
 * `msg` tidak boleh overlap dengan `q`, `q->slots`, atau slot aktif.
 */
int wos_ipc_try_send(wos_ipc_t *q, const wos_msg_t *msg);

/*
 * 1 = satu pesan disalin ke `out`. 0 = NULL, objek belum siap, atau kosong.
 * Hanya `len` byte pertama `out->data` yang diubah.
 * `out` tidak boleh overlap dengan `q`, `q->slots`, atau slot aktif.
 */
int wos_ipc_try_receive(wos_ipc_t *q, wos_msg_t *out);

/*
 * Blocking send/receive (N7.7.5.3). Hanya dari task RUNNING dengan IF=1:
 * ISR, bootstrap, dan callback work queue ditolak (0). Bootstrap/ISR memakai
 * try_* yang tidak pernah menunggu.
 *
 * 1 = transfer terjadi (langsung lewat fast path atau setelah menunggu).
 * 0 = argumen tidak sah (q/msg/out NULL, len > 32), objek belum siap, atau
 *     objek pensiun sehingga operasi tidak dapat ditunggu.
 *
 * Perilaku:
 *   - fast path dicoba lebih dulu di dalam critical section;
 *   - menunggu memakai task_wait_on() dengan predikat di dalam CS yang sama
 *     dengan transisi BLOCKED, sehingga tidak ada lost wake-up;
 *   - setelah bangun, kondisi queue DIPERIKSA ULANG: wake bukan penyerahan
 *     resource, dan ISR dapat mengisi slot di antara wake dan commit;
 *   - queue pensiun (retired) tidak pernah ditunggu, tetapi fast path tetap
 *     boleh berhasil.
 *
 * Tidak ada timeout: task dapat menunggu tanpa batas bila tidak ada lawan.
 */
int wos_ipc_send(wos_ipc_t *q, const wos_msg_t *msg);
int wos_ipc_receive(wos_ipc_t *q, wos_msg_t *out);

/*
 * 0 = sehat; >0 = kode temuan; WOS_IPC_AUDIT_CTX dari ISR.
 * Best-effort: struktur diperiksa di dalam critical section, konsistensi
 * waiter didelegasikan ke task_check_invariants() di luarnya.
 */
int wos_ipc_audit(const wos_ipc_t *q);

#ifdef WOS_HOST_TEST
/* Handler dipanggil sebelum "panic" pada korupsi ring; dipakai test untuk
 * longjmp dan memeriksa bahwa tidak ada akses di luar array. */
void ipc_test_set_corrupt_handler(void (*fn)(void));
#else
/* Demo/diagnostik (N7.7.5.3): minta handler timer memanggil
 * wos_ipc_try_send() pada tick tertentu, untuk membuktikan bahwa ISR dapat
 * mengisi slot di antara wake dan commit sender. Tidak dipakai jalur
 * produksi. */
void wos_ipc_demo_arm_isr_send(wos_ipc_t *q, const wos_msg_t *msg,
                               uint64_t tick);
void wos_ipc_demo_isr_tick(void);
int wos_ipc_demo_isr_state(void);
#endif

#endif /* WOS_IPC_H */
