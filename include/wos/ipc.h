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
 * salah satu wait queue pensiun/sibuk, atau objek masih berisi pesan.
 *
 * Inisialisasi transaksional: pre-flight kedua wait queue (magic, count, dan
 * sisa serial) dilakukan dalam critical section yang sama dengan commit,
 * sehingga kegagalan tidak pernah meninggalkan queue yang sudah di-init.
 */
int wos_ipc_init(wos_ipc_t *q, wos_msg_t *slots, uint32_t capacity);

/*
 * 1 = pesan masuk antrean. 0 = NULL, len > 32, objek belum siap, atau penuh.
 * Menyalin type/len/payload; buffer pengirim bebas dipakai ulang setelahnya.
 */
int wos_ipc_try_send(wos_ipc_t *q, const wos_msg_t *msg);

/*
 * 1 = satu pesan disalin ke `out`. 0 = NULL, objek belum siap, atau kosong.
 * Hanya `len` byte pertama `out->data` yang diubah.
 */
int wos_ipc_try_receive(wos_ipc_t *q, wos_msg_t *out);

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
#endif

#endif /* WOS_IPC_H */
