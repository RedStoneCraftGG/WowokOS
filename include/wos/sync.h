#ifndef WOS_SYNC_H
#define WOS_SYNC_H

#include <stdint.h>

#include "wos/task.h"

/*
 * Sinkronisasi kernel (N7.7.3.2): mutex non-recursive dan counting semaphore
 * di atas wait queue N7.7.2.
 *
 * Model eksekusi yang diasumsikan (tidak diubah oleh modul ini):
 *   - cooperative, single-core, kernel-mode
 *   - tidak ada preemption, SMP, handoff, timeout, atau prioritas warisan
 *   - ISR tidak pernah melakukan context switch
 *
 * Konsekuensi penting: setelah predikat bernilai benar dan task kembali dari
 * task_wait_on(), tidak ada task lain yang dapat berjalan sampai task ini
 * mengklaim resource. Klaim karena itu dilakukan segera, di dalam critical
 * section pendek, tanpa yield/block di antaranya.
 */

/* ------------------------------- mutex ------------------------------- */

/*
 * Mutex non-recursive. `owner == 0` berarti bebas; ID 0 tidak pernah menjadi
 * owner. Pemilik disimpan sebagai wos_task_id_t (bergeneration), sehingga ID
 * task lama tidak dapat dianggap sebagai pemilik setelah slot dipakai ulang.
 *
 * Tidak ada ownership handoff: unlock mengosongkan owner lalu membangunkan
 * satu waiter; waiter itu bersaing lagi seperti task lain.
 *
 * LARANGAN: task tidak boleh keluar (task_exit) saat masih memegang mutex.
 * Tidak ada cleanup otomatis; mutex akan terkunci selamanya.
 */
typedef struct {
    wos_waitq_t wq;
    wos_task_id_t owner;
    /* Diagnostik, saturasi di UINT32_MAX (tidak pernah wrap) dan tidak
     * memengaruhi ownership maupun nilai balik API. */
    uint32_t acquisitions; /* lock berhasil */
    uint32_t contentions;  /* lock yang harus menunggu */
} wos_mutex_t;

#define WOS_MUTEX_INIT { WOS_WAITQ_INIT, 0, 0, 0 }

/*
 * 1 = siap dipakai. 0 = NULL, dipanggil dari ISR atau callback work queue,
 * queue pensiun, atau objek masih aktif (owner != 0 atau masih ada waiter)
 * sehingga re-init akan membuang state.
 *
 * Konteks yang diizinkan: bootstrap dan task. ISR dan callback work queue
 * ditolak karena init mengubah state objek.
 */
int wos_mutex_init(wos_mutex_t *mutex);

/* 1 = didapat tanpa menunggu. 0 = sibuk, self-lock, atau konteks tidak sah. */
int wos_mutex_try_lock(wos_mutex_t *mutex);

/*
 * 1 = didapat. 0 = gagal dan task TIDAK menunggu: konteks tidak sah,
 * self-lock, atau wait queue pensiun.
 *
 * Hanya dari task RUNNING dengan IF=1. Menunggu tanpa batas waktu.
 */
int wos_mutex_lock(wos_mutex_t *mutex);

/*
 * 1 = dilepas dan satu waiter dibangunkan (bila ada). 0 = bukan owner,
 * double unlock, atau konteks tidak sah.
 */
int wos_mutex_unlock(wos_mutex_t *mutex);

/* ---------------------------- semaphore ------------------------------ */

/*
 * Counting semaphore. 0 <= count <= max; binary semaphore = max 1.
 *
 * Objek yang belum diinisialisasi (magic queue 0) ditolak oleh semua operasi
 * dengan nilai balik 0, bukan panic. Queue pensiun tetap mengizinkan fast
 * path dan menolak jalur blocking.
 *
 * Setiap post yang berhasil menaikkan count dan memanggil task_wake_one()
 * TANPA SYARAT (no-op bila tidak ada waiter). Kondisi "hanya saat count
 * berubah 0->1" menyebabkan lost wake-up ketika dua post terjadi sebelum
 * waiter pertama berjalan.
 */
typedef struct {
    wos_waitq_t wq;
    uint32_t count;
    uint32_t max;
    /* Diagnostik, saturasi di UINT32_MAX. Konservasi token
     * (initial + posts - waits == count) hanya berlaku sampai salah satu
     * counter saturasi; saturasi tidak memengaruhi count maupun wake-up. */
    uint32_t posts;     /* post berhasil */
    uint32_t waits;     /* wait berhasil */
    uint32_t overflows; /* post ditolak karena count == max */
} wos_sem_t;

/*
 * 1 = siap. 0 = NULL, max == 0, initial > max, dipanggil dari ISR atau
 * callback work queue, queue pensiun, atau objek masih aktif (count != 0
 * atau ada waiter).
 *
 * Konteks yang diizinkan: bootstrap dan task.
 */
int wos_sem_init(wos_sem_t *sem, uint32_t initial, uint32_t max);

/* 1 = satu token diambil. 0 = count nol, konteks tidak sah. Task saja. */
int wos_sem_try_wait(wos_sem_t *sem);

/* 1 = satu token diambil (langsung atau setelah menunggu). Task saja. */
int wos_sem_wait(wos_sem_t *sem);

/*
 * 1 = token ditambah dan satu waiter dibangunkan. 0 = overflow (count tetap,
 * overflows bertambah) atau NULL.
 *
 * Boleh dari task, bootstrap, ISR, dan callback work queue.
 */
int wos_sem_post(wos_sem_t *sem);

/* --------------------------- diagnostik ------------------------------ */

/* Nilai balik audit bila dipanggil dari konteks yang tidak diizinkan (ISR). */
#define WOS_SYNC_AUDIT_CTX (-1)

/*
 * 0 = sehat; >0 = kode temuan (owner basi, count > max, queue rusak);
 * WOS_SYNC_AUDIT_CTX bila dipanggil dari ISR.
 *
 * Konteks: task atau bootstrap, bukan ISR (audit memanggil
 * task_check_invariants() yang memindai 32 slot dengan interrupt mati).
 *
 * Audit bersifat BEST-EFFORT, bukan snapshot atomik: bagian owner/count
 * dibaca di dalam satu critical section, bagian queue diperiksa setelahnya,
 * sehingga ISR dapat mengubah state di antara keduanya. Nilai baliknya untuk
 * diagnostik, bukan untuk keputusan sinkronisasi.
 */
int wos_mutex_audit(const wos_mutex_t *mutex);
int wos_sem_audit(const wos_sem_t *sem);

#ifndef WOS_HOST_TEST
/*
 * Demo/diagnostik N7.7.3.2: minta handler timer memanggil wos_sem_post()
 * pada tick berikutnya, untuk membuktikan post dari ISR. Tidak dipakai jalur
 * produksi.
 */
void wos_sem_demo_arm_isr_post(wos_sem_t *sem, uint64_t tick);
void wos_sem_demo_isr_tick(void);
int wos_sem_demo_isr_state(void); /* 0 belum, 1 berhasil, -1 ditolak */
#endif

/* --------------------------- manual-reset event ----------------------- */

/*
 * Event manual-reset: level "signaled" bertahan sampai di-reset eksplisit.
 *
 *   signal() : signaled = 1, lalu membangunkan SEMUA waiter (wake-all pada
 *              setiap pemanggilan yang berhasil, bukan hanya transisi 0->1)
 *   reset()  : signaled = 0, tidak membangunkan siapa pun
 *   wait()   : menunggu sampai signaled != 0; TIDAK mengonsumsi level
 *   try_wait(): cek level tanpa menunggu dan tanpa mengonsumsi
 *
 * Semantik LEVEL-TRIGGERED: task_wait_on() mengevaluasi ulang predikat setelah
 * resume, sehingga signal() yang diikuti reset() sebelum waiter yang
 * dibangunkan berjalan akan membuat waiter itu kembali BLOCKED. Ini disengaja.
 *
 * Event tidak memiliki owner dan tidak menghitung token. Untuk bangun
 * sekali-kali (auto-reset) gunakan counting semaphore dengan max 1.
 */
typedef struct {
    wos_waitq_t wq;
    uint32_t signaled; /* 0/1 */
    /* Diagnostik, saturasi di UINT32_MAX. */
    uint32_t signals;
    uint32_t resets;
    uint32_t wakes; /* total waiter yang dibangunkan */
} wos_event_t;

#define WOS_EVENT_INIT { WOS_WAITQ_INIT, 0, 0, 0, 0 }

/*
 * 1 = siap. 0 = NULL, dipanggil dari ISR/callback, queue pensiun, atau event
 * masih aktif (signaled != 0 atau masih ada waiter).
 *
 * Konteks yang diizinkan: bootstrap dan task.
 */
int wos_event_init(wos_event_t *ev);

/*
 * 1 = level dinyalakan. 0 = NULL atau objek belum diinisialisasi.
 * Boleh dari ISR, bootstrap, callback, dan task; tidak melakukan context
 * switch, hanya transisi state + wake-all.
 */
int wos_event_signal(wos_event_t *ev);

/* 1 = level dimatikan. 0 = NULL atau objek belum diinisialisasi. Semua konteks. */
int wos_event_reset(wos_event_t *ev);

/* 1 = level menyala, 0 = tidak menyala / konteks salah. Task saja. */
int wos_event_try_wait(wos_event_t *ev);

/* 1 = level menyala (langsung atau setelah menunggu). Task saja. */
int wos_event_wait(wos_event_t *ev);

/*
 * 0 = sehat; 4 = objek belum diinisialisasi (bukan "sehat"); 1 = level bukan
 * boolean; 2 = level menyala tetapi masih ada waiter tertaut; 3 = invariant
 * task/wait queue rusak; WOS_SYNC_AUDIT_CTX bila dipanggil dari ISR.
 * Best-effort, bukan snapshot atomik.
 */
int wos_event_audit(const wos_event_t *ev);

#ifndef WOS_HOST_TEST
/* Demo/diagnostik: minta handler timer memanggil wos_event_signal() pada
 * tick tertentu. Tidak dipakai jalur produksi. */
void wos_event_demo_arm_isr_signal(wos_event_t *ev, uint64_t tick);
void wos_event_demo_isr_tick(void);
int wos_event_demo_isr_state(void);
#endif

#endif /* WOS_SYNC_H */
