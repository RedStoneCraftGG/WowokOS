#ifndef WOS_PROCESS_H
#define WOS_PROCESS_H

#include <stdint.h>

#include "wos/task.h"

/*
 * WowokOS Next - model process (N8.4.2.2).
 *
 * Kontrak beku:
 *   - satu process memiliki tepat satu task (1:1);
 *   - PID adalah task ID 64-bit yang sama, TERMASUK generation, sehingga
 *     PID basi ditolak oleh mekanisme generation task yang sudah ada;
 *   - task ID tetap identitas authoritative; process TIDAK punya generation
 *     sendiri;
 *   - tabel process statis dan paralel: indeks process == indeks slot task.
 *
 * Tabel sengaja TIDAK disimpan di dalam TCB: task_create(), task_release(),
 * dan task_reap() melakukan memset seluruh task_slot_t, sehingga pointer atau
 * field process di dalamnya akan terhapus pada setiap transisi lifecycle.
 *
 * Metadata yang TIDAK diduplikasi di sini (tetap milik task): alokasi stack,
 * context CPU, nama, tautan wait queue, ctx_kind, irq_rsp, quantum, dan
 * generation task.
 */

typedef enum {
    WOS_PROC_NONE = 0, /* tidak ada process di slot ini */
    WOS_PROC_ACTIVE,   /* task READY / RUNNING / BLOCKED */
    WOS_PROC_EXITING,  /* task TERMINATED, resource belum dilepas */
    WOS_PROC_DEAD      /* resource sudah dilepas; record masih dapat dibaca */
} wos_process_state_t;

/* Kepemilikan resource. N8.4.2 belum mengalokasikan resource apa pun. */
#define WOS_PROC_FLAG_AS_OWNED 0x1u     /* aspace_pml4 milik process */
#define WOS_PROC_FLAG_KSTACK_OWNED 0x2u /* kstack_va milik process */

/* Record internal; tidak diekspos ke pemanggil. */
typedef struct {
    wos_task_id_t pid;
    wos_process_state_t state;
    int32_t exit_status;
    uint32_t flags;
    /*
     * N8.4.3.5.2: handle registry sebagai referensi kepemilikan.
     * WOS_ASPACE_SLOT_NONE berarti process tidak memiliki address space -
     * keadaan yang sah, bukan error. Belum ada jalur yang mengisi nilai
     * non-NONE pada tahap ini; binding adalah N8.4.3.5.4.
     */
    uint32_t aspace_slot;
    uint32_t aspace_gen;
    uint64_t aspace_pml4; /* root cache; bukan otoritas (lihat aspace.h) */
    uint64_t kstack_va;   /* N8.4.5 */
} wos_process_t;

/*
 * Snapshot untuk pemanggil. Tidak memuat pointer TCB, alokasi stack, maupun
 * context CPU: process_get_info() tidak boleh menjadi jalur bocornya metadata
 * internal task.
 */
typedef struct {
    wos_task_id_t pid;
    wos_process_state_t state;
    int32_t exit_status;
    uint32_t flags;
    uint64_t aspace_pml4;
    uint64_t kstack_va;
} wos_process_info_t;

/*
 * Snapshot kepemilikan resource (Alternatif B, N8.4.2.1.2). Diisi di dalam
 * critical section saat slot dilepas, lalu diproses SETELAH interrupt
 * dipulihkan. process_teardown() hanya membaca record ini - tidak pernah
 * melakukan lookup ulang ke g_proc[] atau g_tasks[], sehingga slot yang sudah
 * dipakai ulang tidak dapat tersentuh.
 */
typedef struct {
    uint32_t slot;
    uint32_t flags;
    wos_task_id_t pid; /* PID lama, hanya untuk diagnostik/assert */
    uint64_t aspace_pml4;
    uint64_t kstack_va;
    /*
     * N8.4.3.4.4: handle registry address space. Kepemilikan dipindahkan
     * LIVE -> RETIRED di dalam critical section process_mark_dead_locked(),
     * jadi record inilah satu-satunya otoritas pembebasan sampai
     * process_teardown() selesai.
     */
    uint32_t aspace_slot;
    uint32_t aspace_gen;
} proc_teardown_t;

/*
 * Counter diagnostik (N8.4.2.4). Dua keluarga, mengikuti konvensi task.c:
 *   - lifetime counter: uint64 biasa (created/exiting/dead/released_before_exit/
 *     teardown_records) - tidak mungkin wrap dalam satu boot;
 *   - counter penolakan: saturasi (rejected_*, teardown_unsupported) - pola
 *     sat_inc() yang sama dengan counter diagnostik task.c, supaya tidak wrap.
 *
 * created - dead BUKAN jumlah ACTIVE: record DEAD dipertahankan sampai slot
 * dipakai ulang, dan task yang dilepas sebelum exit tidak pernah melewati
 * EXITING. Jumlah per-state dihitung dengan memindai tabel (process_snapshot),
 * bukan diturunkan dari counter.
 */
typedef struct {
    uint64_t created;
    uint64_t exiting;              /* transisi ACTIVE -> EXITING */
    uint64_t dead;                 /* transisi -> DEAD */
    uint64_t released_before_exit; /* ACTIVE -> DEAD tanpa pernah task_exit */
    uint64_t teardown_records;
    uint64_t teardown_unsupported; /* resource non-zero padahal belum didukung */
    uint64_t rejected_query;
    uint64_t rejected_create;      /* slot masih ACTIVE/EXITING: pelanggaran I5 */
    uint64_t rejected_transition;  /* transisi tidak sah (DEAD->EXITING, RUNNING->DEAD) */
} wos_process_stats_t;

/* Satu baris snapshot untuk dump. exit_status sudah difinalkan: 0 bila ACTIVE. */
typedef struct {
    uint32_t slot;
    wos_task_id_t pid;
    wos_process_state_t state;
    int32_t exit_status;
    uint32_t flags;
    uint64_t aspace_pml4;
    uint64_t kstack_va;
} wos_process_slot_t;

typedef struct {
    uint32_t active;
    uint32_t exiting;
    uint32_t dead;
    uint32_t rows; /* baris yang benar-benar ditulis ke out[] */
} wos_process_counts_t;

/*
 * Snapshot seluruh record non-NONE dalam SATU critical section, supaya dump
 * tidak mencampur field dari transisi berbeda dan tidak memegang IF=0 selama
 * formatting serial. out boleh NULL (hanya menghitung).
 */
void process_snapshot(wos_process_slot_t *out, uint32_t cap,
                      wos_process_counts_t *counts);

/*
 * Membuat record process untuk task yang baru dibuat. Dipanggil dari
 * task_create() ketika IF=0, setelah rq_push() berhasil dan sebelum state
 * READY dipublikasikan. Tidak mengalokasikan memori.
 * Mengembalikan 1 bila berhasil.
 */
int process_create(wos_task_id_t id);

/*
 * Snapshot metadata process. Aman dari bootstrap, task, maupun ISR (sama
 * seperti task_get_info()). Menerima ACTIVE, EXITING, dan DEAD.
 * Mengembalikan 1 bila PID valid dan record ada.
 */
int process_get_info(wos_task_id_t pid, wos_process_info_t *out);

/*
 * Menyimpan exit status lalu mengakhiri task. Konteks task, IF=1, bukan ISR.
 * Di build kernel: noreturn, memanggil task_exit() tanpa mengubah signature.
 * Di build host: menyimpan status lalu mensimulasikan transisi TERMINATED
 * (task_exit() tidak dikompilasi di host), sehingga urutannya tetap teruji.
 */
#ifdef WOS_HOST_TEST
void process_exit(int32_t status);
#else
void process_exit(int32_t status) __attribute__((noreturn));
#endif

/* --- internal, dipakai task.c --- */

/* IF=0. ACTIVE -> EXITING. Dipanggil dari task_exit(). */
void process_mark_exiting_locked(uint32_t slot);

/*
 * IF=0. Memindahkan kepemilikan resource ke *rec dan mengubah state menjadi
 * DEAD (ACTIVE maupun EXITING). PID dan exit_status dipertahankan.
 * task_state adalah state task SEBELUM TCB di-memset; RUNNING ditolak.
 * *rec selalu diisi (nol bila tidak ada process), sehingga pemanggil dapat
 * memanggil process_teardown() tanpa syarat.
 */
void process_mark_dead_locked(uint32_t slot, wos_task_state_t task_state,
                              proc_teardown_t *rec);

/* IF=1. Hanya membaca *rec. Tidak pernah menyentuh tabel process/task. */
void process_teardown(const proc_teardown_t *rec);

/* Akses baca untuk invariant checker; pemanggil harus memegang IF=0. */
const wos_process_t *process_peek(uint32_t slot);

/* 1 bila ada record process ACTIVE/EXITING yang memakai root ini. IF=0. */
int process_root_in_use(uint64_t root_phys);

/*
 * N8.4.3.5.3.2: mengikat address space ke process. IF=0 wajib (dipanggil dari
 * jalur pembuatan task). Menolak process yang bukan ACTIVE atau yang sudah
 * memiliki address space. Kepemilikan diklaim di registry lebih dulu;
 * kegagalan tidak meninggalkan metadata parsial.
 */
int process_bind_aspace(uint32_t proc_slot, const struct wos_aspace_s *a,
                        uint64_t *root_out);

void process_get_stats(wos_process_stats_t *out);

#ifdef WOS_HOST_TEST
void process_test_reset(void);
uint32_t process_test_teardown_calls(void);
/* Menulis exit_status record tanpa transisi state; dipakai untuk membuktikan
 * bahwa status sementara pada ACTIVE tidak dilaporkan sebagai status final. */
void process_test_set_status(wos_task_id_t pid, int32_t status);
/* N8.4.3.5.2: menulis metadata address space sebuah record; hanya untuk
 * kontrol negatif invariant. Tidak dipakai jalur produksi. */
int process_test_set_aspace(uint32_t slot, uint32_t aspace_slot,
                            uint32_t aspace_gen, uint64_t root);
#endif

#endif /* WOS_PROCESS_H */
