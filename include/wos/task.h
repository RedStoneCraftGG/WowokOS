#ifndef WOS_TASK_H
#define WOS_TASK_H

#include <stdint.h>

/*
 * N8.4.3.5.3.2: aspace.h bergantung pada task.h (wos_task_id_t), sehingga
 * task.h tidak boleh memasukkannya balik. Cukup deklarasi maju tag-nya.
 */
struct wos_aspace_s;

/*
 * Model task (N7.6b.1).
 *
 * Milestone ini HANYA menyediakan metadata, stack, canary, dan initial
 * context. Belum ada scheduler, ready queue, context switch, yield, atau
 * eksekusi task: tidak ada task yang pernah berjalan.
 *
 * TCB disimpan di array statis; stack dialokasikan dari kernel heap.
 */

#define WOS_TASK_MAX 32
#define WOS_TASK_NAME_MAX 16

/*
 * Batas ukuran stack.
 *
 * MIN 4 KiB: ruang terkecil yang masih menampung canary 16 B, satu frame
 * ABI 16 B, dan beberapa frame pemanggilan (printf kernel memakai ~1 KiB).
 * Di bawah itu stack tidak dapat dipakai untuk kode kernel nyata.
 *
 * MAX 32 KiB: 32 task x 32 KiB = 1 MiB, yaitu setengah dari heap 2 MiB
 * (WOS_HEAP_SIZE). Dengan batas ini seluruh slot masih dapat diisi stack
 * maksimum tanpa menghabiskan heap untuk keperluan lain.
 */
#define WOS_TASK_STACK_DEFAULT (16u * 1024u)
#define WOS_TASK_STACK_MIN (4u * 1024u)
#define WOS_TASK_STACK_MAX (32u * 1024u)

/* Canary dua word di dasar alokasi stack. */
#define WOS_TASK_CANARY_WORDS 2u
#define WOS_TASK_CANARY_BYTES (WOS_TASK_CANARY_WORDS * 8u)

/* RFLAGS awal task: bit 1 selalu 1, IF=1 (task berjalan dengan interrupt
 * aktif; context switch nanti tidak boleh mengubah ini). */
#define WOS_TASK_RFLAGS_INIT 0x202ull

/*
 * N8.2.2: parameter scheduler preemptive (belum diaktifkan).
 *
 * QUANTUM 1 tick: satu tick LAPIC (nominal 10 ms pada 100 Hz) per slice.
 * SERVICE 10 tick: batas nominal antar-layanan bootstrap (100 ms), supaya
 * shell dan work queue tetap terlayani saat ada task CPU-bound.
 */
#define WOS_PREEMPT_QUANTUM_TICKS 1u
#define WOS_BOOTSTRAP_SERVICE_TICKS 10u

/*
 * Jenis context yang disimpan di TCB.
 *
 * COOP: context 10 field hasil `call task_switch*` (task baru atau task yang
 *       block/yield). Hanya register callee-saved + rsp/rip/rflags/rdi.
 * IRQ : pointer frame interrupt 160 B di stack task. Belum diimplementasikan
 *       pada N8.2.2; nilainya disiapkan agar diskriminator tidak ambigu.
 */
typedef enum {
    WOS_CTX_COOP = 0,
    WOS_CTX_IRQ = 1
} wos_ctx_kind_t;

/* Ukuran frame interrupt ring 0 pada stack task: 15 GPR (120 B) + vector +
 * error (16 B) + rip/cs/rflags (24 B). Dipakai untuk memvalidasi irq_rsp. */
#define WOS_IRQ_FRAME_BYTES 160u

/*
 * ID task: 0 tidak pernah valid (0 = "tidak ada task").
 * Bentuk: (generation << 8) | slot, generation 56 bit (maksimum
 * 0x00FFFFFFFFFFFFFF). Generation bertambah setiap slot dipakai ulang dan
 * TIDAK PERNAH wraparound: slot yang mencapai maksimum dipensiunkan permanen
 * saat dilepas, sehingga ID lama tidak mungkin menjadi valid kembali.
 */
typedef uint64_t wos_task_id_t;

typedef void (*wos_task_entry_t)(void *context);

typedef enum {
    WOS_TASK_UNUSED = 0,
    WOS_TASK_READY,
    WOS_TASK_RUNNING,
    WOS_TASK_TERMINATED,
    /* Reserved untuk N7.6b berikutnya; belum pernah dipakai. */
    WOS_TASK_BLOCKED
} wos_task_state_t;

/*
 * Konteks CPU yang disimpan di TCB — bukan global state.
 *
 * Urutan field adalah kontrak untuk assembly context switch N7.6b.2: seluruh
 * field berukuran 8 byte dan berurutan, sehingga switch dapat memindahkan
 * blok ini dengan mov berurutan tanpa padding tersembunyi.
 *
 *   offset  0  r15
 *           8  r14
 *          16  r13
 *          24  r12
 *          32  rbx
 *          40  rbp
 *          48  rsp
 *          56  rip
 *          64  rflags
 *          72  rdi   (argumen entry; dipulihkan switch sebelum lompat ke rip)
 *          80  cr3   (N8.4.3.4.2: alamat fisik PML4 root milik task)
 *
 * `cr3` ditambahkan sebagai field KESEBELAS di akhir supaya seluruh offset
 * lama tidak berubah. Ukuran struktur menjadi 88 byte. Nilainya adalah
 * alamat fisik root, BUKAN handle aspace_t: TCB tidak boleh memegang
 * kepemilikan address space.
 *
 * rdi disertakan karena entry task menerima `void *context` di RDI menurut
 * ABI System V. Tanpa field ini, switch harus memakai trampoline tambahan.
 */
typedef struct {
    uint64_t r15;
    uint64_t r14;
    uint64_t r13;
    uint64_t r12;
    uint64_t rbx;
    uint64_t rbp;
    uint64_t rsp;
    uint64_t rip;
    uint64_t rflags;
    uint64_t rdi;
    uint64_t cr3;
} wos_task_context_t;

typedef struct {
    uint32_t capacity;
    uint32_t used;
    uint32_t ready;
    uint32_t running;
    uint32_t terminated;
    uint32_t blocked;

    uint32_t retired;          /* slot yang dipensiunkan permanen */
    uint32_t queued;           /* panjang ready queue saat snapshot */
    uint64_t yields;           /* task_yield() yang diterima */
    uint64_t blocks;           /* transisi RUNNING -> BLOCKED (N7.7.2) */
    uint64_t switches;         /* total context switch (global) */
    uint64_t switch_violations; /* ISR melihat switch belum selesai (global) */

    uint64_t created;
    uint64_t rejected_invalid; /* input salah, ukuran stack salah, dari ISR */
    uint64_t rejected_no_slot; /* tidak ada slot tersedia (termasuk pensiun) */
    uint64_t rejected_alloc;   /* alokasi stack gagal */
    uint64_t rejected_bind;    /* N8.4.3.5.3.2.2: handle binding tidak sah */

    uint64_t exited;           /* task_exit() yang berhasil */
    uint64_t reaped;           /* stack yang dibebaskan bootstrap */
    uint64_t canary_failures;  /* canary rusak saat reclamation */

    uint64_t stack_bytes;      /* total byte stack yang sedang teralokasi */

    /* N8.2.2: diagnostik keputusan scheduler (bukan switch yang dieksekusi). */
    uint64_t preempt_decisions;          /* plan task-to-task dihasilkan */
    uint64_t service_decisions;          /* plan layanan bootstrap dihasilkan */
    uint64_t preempt_skipped_no_ready;   /* quantum habis, tidak ada READY lain */
    uint64_t preempt_skipped_bootstrap;  /* dipanggil saat bootstrap berjalan */
    uint64_t preempt_bad_state;          /* current bukan RUNNING / identitas salah */
    uint64_t preempt_bad_context;        /* dipanggil dengan IF=1 */
    uint64_t preempt_block_overflow;     /* task_preempt_block() melewati batas */
    uint64_t preempt_unblock_underflow;  /* task_preempt_unblock() tanpa block */
    uint64_t preempt_enable_rejected;    /* enable dari task/ISR ditolak */
    uint64_t preempt_depth;              /* kedalaman block saat snapshot */
    uint64_t preemptions;                /* keberangkatan dari task yang dieksekusi (asm) */
    uint64_t service_returns;            /* bootstrap benar-benar di-resume layanan */
    uint64_t irq_resume_planned;         /* plan memilih target ber-context IRQ */
    uint64_t irq_frame_resumes;          /* frame IRQ benar-benar di-iretq (asm) */
} wos_task_stats_t;

/* Snapshot satu task untuk diagnostik dan pengujian. */
typedef struct {
    wos_task_id_t id;
    wos_task_state_t state;
    char name[WOS_TASK_NAME_MAX];

    uint8_t *stack_alloc;  /* awal alokasi (canary) */
    uint8_t *stack_top;    /* alamat tertinggi stack (16-byte aligned) */
    uint32_t stack_size;   /* ukuran stack efektif */
    uint64_t canary;

    wos_task_context_t context;
    uint32_t ctx_kind;     /* WOS_CTX_COOP / WOS_CTX_IRQ */
} wos_task_info_t;

/* Hasil uji runtime context switch (N7.6b.2), dicetak saat boot. */
typedef struct {
    int ran;          /* uji dijalankan (IF=1 dan timer aktif) */
    int ok;           /* seluruh pemeriksaan lulus */
    uint32_t runs;    /* jumlah task yang benar-benar dijalankan */

    int ctx_ok;            /* entry menerima context pointer yang benar */
    int in_task_stack;     /* variabel lokal entry berada di stack task */
    int boot_intact;       /* stack bootstrap tidak berubah */
    int canary_ok;         /* canary utuh sebelum reclamation */
    int state_terminated;  /* task TERMINATED saat kontrol kembali */
    int reaped;            /* jumlah stack yang dibebaskan bootstrap */
    int id_changed;        /* slot dipakai ulang menghasilkan ID baru */
    int callee_saved_ok;   /* r12-r15 bootstrap selamat melewati switch */
    int yield_test_ok;     /* F03: yield dari task yang dimulai run_once */

    int task_if_enabled;      /* IF di dalam task (harus 1) */
    int bootstrap_if_after;   /* IF setelah kembali ke bootstrap (harus 1) */
    uint32_t switches;        /* jumlah context switch yang dieksekusi */
    uint32_t switch_violations; /* ISR melihat switch belum selesai (harus 0) */
    uint64_t trampoline_rsp;  /* rsp di pintu masuk trampoline (uji V03) */
    uint64_t entry_call_rsp;  /* rsp saat entry memanggil fungsi C (uji V04) */

    uint64_t stack_bytes_at_exit; /* stack belum dibebaskan saat exit */
    uint64_t task_stack_addr;     /* contoh alamat di stack task */
    uint64_t boot_stack_addr;     /* contoh alamat di stack bootstrap */
} wos_task_runtime_t;

/*
 * Inisialisasi satu kali. Panggilan berikutnya idempoten: tidak menghapus
 * task yang sudah dibuat dan tidak mereset statistik.
 */
int task_init(void);

/*
 * Alamat masuk task baru: trampoline di build kernel, sentinel tetap di build
 * host (trampoline tidak dikompilasi di sana). Dipakai initial context dan
 * diperiksa oleh test.
 */
uintptr_t task_entry_rip(void);

/* Snapshot hasil uji runtime. `out` NULL diabaikan. */
void task_get_runtime(wos_task_runtime_t *out);

/*
 * Dipanggil dari ISR: mencatat pelanggaran bila interrupt masuk ketika
 * context switch belum selesai (task_switch_guard masih 1). Seharusnya tidak
 * pernah terjadi; penghitungnya adalah bukti runtime untuk uji V01.
 */
void task_switch_guard_observe(void);

/*
 * Membuat task: mengalokasikan stack dari kernel heap, menulis canary, dan
 * menyiapkan initial context. Mengembalikan ID task, atau 0 bila ditolak.
 *
 * Ditolak bila: dipanggil dari konteks interrupt, name/entry NULL atau name
 * kosong, atau stack_size di luar [MIN, MAX] (0 berarti default).
 *
 * `stack_size` adalah ukuran yang DIMINTA. Ukuran efektif dibulatkan ke atas
 * ke kelipatan 16 (4097 -> 4112, 32767 -> 32768) dan itulah yang disimpan di
 * TCB serta dilaporkan `task_get_info()`. Karena MAX kelipatan 16, pembulatan
 * tidak pernah melewati MAX.
 *
 * Pemanggil memiliki `context`; queue hanya menyimpan pointer. Stack tidak
 * pernah dialokasikan sebagian: kegagalan mengembalikan slot ke UNUSED dan
 * membebaskan stack.
 */
/*
 * N8.4.3.5.3.2: membuat task yang langsung memiliki address space. Binding
 * dilakukan setelah record process dibuat dan SEBELUM state READY
 * dipublikasikan, di dalam critical section yang sama. Bila binding gagal,
 * seluruh pembuatan dibatalkan.
 */
wos_task_id_t task_create_bound(const char *name, wos_task_entry_t entry,
                                void *context, uint32_t stack_size,
                                const struct wos_aspace_s *a);

wos_task_id_t task_create(const char *name, wos_task_entry_t entry,
                          void *context, uint32_t stack_size);

/*
 * Melepas task yang tidak sedang berjalan: membebaskan stack dan
 * mengembalikan slot ke UNUSED. Generation tetap dinaikkan pada pemakaian
 * berikutnya, jadi ID lama tetap tidak valid.
 *
 * Ditolak untuk task RUNNING atau ID yang tidak dikenal. Ini primitif
 * pengelolaan slot, bukan task exit: tidak ada perpindahan context.
 */
int task_release(wos_task_id_t id);

/* ID task yang sedang RUNNING, atau 0 bila tidak ada (bootstrap/idle bukan
 * task dan tidak memiliki slot). */
wos_task_id_t task_current_id(void);

/* 1 bila canary stack task utuh. 0 bila task tidak dikenal atau canary rusak. */
int task_stack_ok(wos_task_id_t id);

/*
 * Primitive context switch (N7.6b.2), lihat kernel/src/task_switch.S.
 * Menyimpan context sekarang ke `from` dan melanjutkan `to`.
 *
 * INTERNAL: hanya boleh dipanggil dari normal kernel context dengan IF=1.
 * Pemanggil publik memakai task_run_once() / task_exit() yang memeriksa
 * konteks dan state interrupt.
 */
void task_switch(wos_task_context_t *from, const wos_task_context_t *to);

/*
 * Varian context switch untuk transisi RUNNING -> BLOCKED (N7.7.2).
 * Lihat kernel/src/task_switch.S.
 *
 * INTERNAL. Kontrak berbeda dari task_switch(): pemanggil WAJIB sudah
 * menonaktifkan interrupt (IF=0) sebelum masuk, dan tidak boleh membukanya
 * kembali sebelum memanggil fungsi ini. Semua state transisi (penautan
 * wait queue + BLOCKED) terjadi di dalam jendela IF=0 tersebut, sehingga
 * tidak ada wake yang dapat hilang di antara pemeriksaan dan switch.
 *
 * Context tujuan selalu dilanjutkan dengan IF=1; saat task ini di-resume,
 * eksekusi juga berlanjut dengan IF=1.
 */
void task_switch_blocked(wos_task_context_t *from,
                         const wos_task_context_t *to);

/*
 * N8.2.3: primitif context switch berbasis frame interrupt.
 *
 * task_irq_resume(): melanjutkan frame yang sudah tersimpan di stack task.
 *   rdi = frame_rsp (menunjuk field r15). Tidak kembali; IF dipulihkan iretq.
 *
 * task_switch_irq_from_coop(): menyimpan `from` sebagai context kooperatif
 *   lalu melanjutkan frame IRQ target. Dipakai bootstrap saat men-dispatch
 *   task yang sebelumnya di-preempt.
 *
 * Keduanya INTERNAL: pemanggil wajib IF=0 dan frame sudah tervalidasi.
 */
void task_irq_resume(uint64_t frame_rsp) __attribute__((noreturn));
void task_switch_irq_from_coop(wos_task_context_t *from, uint64_t frame_rsp,
                                uint64_t cr3);

/*
 * Demo/diagnostik N7.7.2: minta handler timer membangunkan `id` pada tick
 * berikutnya, untuk membuktikan wake dari ISR tanpa context switch di ISR.
 * `tick` 0 berarti tick berikutnya. Tidak dipakai jalur produksi.
 */
void task_demo_arm_isr_wake(wos_task_id_t id, uint64_t tick);

/* Dipanggil handler timer setiap tick; no-op bila tidak ada yang diarm. */
void task_demo_isr_tick(void);

/* Hasil wake dari ISR: 0 belum, 1 berhasil, -1 ditolak. */
int task_demo_isr_wake_state(void);
uint64_t task_demo_isr_wake_tick(void);

/*
 * Menjalankan satu task READY sampai task_exit(): menandai RUNNING, berpindah
 * ke stack task, lalu kembali ke bootstrap ketika task selesai.
 *
 * Ditolak bila dipanggil dari konteks interrupt, saat IF=0, atau saat sudah
 * berada di dalam task lain (tidak ada scheduler, jadi tidak ada pemilihan
 * task berikutnya). Mengembalikan 1 bila task sempat berjalan.
 */
int task_run_once(wos_task_id_t id);

/*
 * Menyerahkan CPU secara cooperative. Hanya sah dari task RUNNING, bukan dari
 * ISR, dan hanya saat IF=1. Task dipindah ke belakang ready queue lalu
 * berpindah ke bootstrap; bootstrap memilih task berikutnya.
 *
 * Bila tidak ada task READY lain, ini no-op yang aman (tanpa switch).
 * Mengembalikan 1 bila yield diterima, 0 bila ditolak.
 */
int task_yield(void);

/*
 * Scheduler satu langkah, hanya dari bootstrap: mengambil satu task READY
 * (FIFO), menjalankannya sampai yield/exit, lalu kembali. Task TERMINATED
 * di-reap setelah berakhir. Mengembalikan 1 bila ada task yang dijalankan.
 */
int task_dispatch(void);

/* Panjang ready queue saat ini. */
uint32_t task_ready_count(void);

/*
 * --- N8.2.2: akuntansi quantum dan keputusan preemption ---
 *
 * task_tick() dipanggil handler timer setiap tick (IF=0). Fungsi ini HANYA
 * memperbarui counter dan flag: tidak mengubah state task, ready queue, atau
 * melakukan context switch.
 */
void task_tick(void);

/*
 * Rencana perpindahan context yang dihasilkan task_preempt_prepare().
 *
 *   save_frame : alamat field irq_rsp task yang ditinggalkan; epilog IRQ
 *                menyimpan frame pointer ke sini (dipakai N8.2.3).
 *   to_ctx     : context kooperatif tujuan (valid bila kind == COOP).
 *   to_frame   : frame pointer tujuan (valid bila kind == IRQ).
 *   kind       : WOS_CTX_COOP atau WOS_CTX_IRQ.
 *   to_cr3     : alamat fisik root PML4 tujuan (N8.4.3.4.2). Wajib bukan 0
 *                pada plan yang valid. Untuk kind == COOP nilainya sama
 *                dengan to_ctx->cr3; untuk kind == IRQ nilainya diambil dari
 *                context kooperatif task tujuan, karena frame interrupt
 *                tidak menyimpan root.
 *
 * Layout ini kontrak yang dibaca assembly (irq_stubs.S memakai offset
 * 0, 8, 16, 24); to_cr3 diletakkan di offset 32, di area padding setelah
 * `kind`, sehingga offset lama tidak berubah.
 */
typedef struct {
    uint64_t *save_frame;
    const wos_task_context_t *to_ctx;
    uint64_t to_frame;
    uint32_t kind;
    uint64_t to_cr3;
} wos_preempt_plan_t;

/*
 * Menghasilkan rencana perpindahan context. INTERNAL: hanya bookkeeping.
 *
 * Precondition: IF=0 (dipanggil dari epilog IRQ pada N8.2.3). Fungsi ini
 * TIDAK melakukan context switch dan tidak menyentuh assembly.
 *
 * Mengembalikan 1 bila plan valid dan pemanggil harus berpindah context,
 * 0 bila tidak ada yang perlu dilakukan. Bila 1, state sudah dikomit:
 * task saat ini menjadi READY (kecuali target bootstrap, yang juga READY),
 * target menjadi RUNNING, dan g_current sudah diperbarui.
 */
int task_preempt_prepare(wos_preempt_plan_t *plan);

/*
 * N8.4.3.4.2: root PML4 yang dipakai task dan bootstrap.
 *
 * Nilainya disimpan sebagai alamat fisik (bukan aspace_t) sehingga TCB tidak
 * pernah memegang kepemilikan address space. Sumber otoritatifnya adalah
 * aspace_kernel_root(); pemanggil kernel menyerahkannya sekali setelah
 * aspace_init(). Nilai 0 TIDAK pernah dipakai sebagai fallback: task_init()
 * menolak berjalan tanpa root, dan context yang terbentuk selalu membawa
 * root yang sah.
 */
void task_set_kernel_root(uint64_t root_phys);

/*
 * N8.4.3.4.3: mengikat task ke root address space tertentu. Hanya boleh
 * untuk task READY yang belum pernah dijalankan - mengubah root task yang
 * sedang berjalan akan membuat stack/context-nya tidak lagi terpetakan.
 * Root 0 atau tidak selaras ditolak; tidak ada fallback diam-diam.
 * Pemilik address space (process) tetap di luar cakupan milestone ini.
 */
/*
 * N8.4.3.5.3.2: menulis cache ctx.cr3 dari handle address space yang sudah
 * divalidasi. IF=0 dipegang sendiri; resolusi handle dan penulisan TCB
 * berada dalam satu region.
 *
 * Tidak menerima alamat fisik mentah: root selalu berasal dari registry,
 * sehingga tidak ada jalur penugasan CR3 sembarang. Task yang process-nya
 * sudah memiliki address space hanya boleh diarahkan ke root yang sama
 * dengan yang tercatat (O5).
 */
int task_set_aspace_root(wos_task_id_t id, const struct wos_aspace_s *a);

/*
 * N8.4.3.4.4: 1 bila ada TCB non-UNUSED yang context-nya memakai root ini.
 * Mencakup READY, RUNNING, BLOCKED, dan TERMINATED (selama belum direap).
 * Dipakai lifecycle guard address space.
 */
int task_root_in_use(uint64_t root_phys);
uint64_t task_kernel_root(void);

/*
 * N8.2.3: mengaktifkan preemption timer. Sebelum dipanggil, timer tetap
 * menghitung quantum/deadline tetapi epilog tidak pernah berpindah context.
 * Demo lama berjalan dengan preemption mati agar determinisme pengukurannya
 * tidak berubah.
 */
void task_preempt_enable(void);
int task_preempt_enabled(void);

/*
 * N8.2.4.2: penahan preemption bersarang.
 *
 * block()/unblock() TIDAK mematikan interrupt; keduanya hanya menahan
 * keputusan scheduler. Ini berbeda dari critical section IF=0: selama
 * di-block, interrupt tetap dilayani dan timer tetap menghitung, tetapi
 * epilog IRQ tidak akan berpindah context.
 *
 * Kedalaman bertipe uint32 dan tidak pernah wrap:
 *   - block() pada kedalaman maksimum ditolak dan dihitung di
 *     preempt_block_overflow;
 *   - unblock() pada kedalaman 0 ditolak dan dihitung di
 *     preempt_unblock_underflow.
 * Preemption baru eligible ketika kedalaman kembali 0.
 */
void task_preempt_block(void);
void task_preempt_unblock(void);
uint32_t task_preempt_depth(void);

/*
 * N8.2.4.3: rekaman urutan task yang berjalan, diambil dari handler timer
 * (satu entri per tick, duplikat berurutan dibuang). Dipakai untuk
 * membuktikan urutan round-robin yang sebenarnya, bukan plan.
 *
 * Ring statis; tidak ada alokasi di jalur interrupt. Maksimum
 * WOS_HANDOFF_RING entri; entri tertua hilang saat penuh.
 */
#define WOS_HANDOFF_RING 24u

void task_handoff_record_start(void);
void task_handoff_record_stop(void);
uint32_t task_handoff_count(void);
wos_task_id_t task_handoff_at(uint32_t index);

/*
 * --- N7.7.2: wait queue dan blocking ---
 *
 * Wait queue statis, FIFO untuk waiter yang sudah terdaftar. Objek milik
 * pemanggil (statis atau tertanam); tidak ada alokasi dinamis dan tidak ada
 * API destroy. Queue wajib hidup selama count > 0.
 *
 * Tiga keadaan dibedakan lewat `magic`:
 *   0                  belum pernah diinisialisasi
 *   WOS_WAITQ_MAGIC    aktif
 *   WOS_WAITQ_DEAD     dipensiunkan permanen (serial mencapai maksimum)
 *
 * Objek otomatis wajib di-zero-initialize sebelum init pertama; objek statis
 * boleh memakai WOS_WAITQ_INIT. Validitas ALAMAT objek adalah tanggung jawab
 * pemanggil: magic hanya memvalidasi isi struktur, bukan apakah alamat dapat
 * dibaca.
 */
#define WOS_WAITQ_MAGIC 0x5751u /* 'WQ' */
#define WOS_WAITQ_DEAD 0xDEADu
#define WOS_WAITQ_SERIAL_MAX 0xFFFFFFFFu

typedef struct wos_waitq {
    uint16_t magic;  /* 0 / WOS_WAITQ_MAGIC / WOS_WAITQ_DEAD */
    uint32_t serial; /* identitas; naik saat re-init, tidak pernah wrap */
    uint8_t head;    /* indeks slot + 1; 0 = kosong */
    uint8_t tail;
    uint8_t count;
} wos_waitq_t;

/* Initializer untuk objek statis; urutan mengikuti deklarasi struct. */
#define WOS_WAITQ_INIT { WOS_WAITQ_MAGIC, 1u, 0u, 0u, 0u }

/*
 * Inisialisasi atau re-inisialisasi queue. 1 = aktif.
 * 0 = `wq` NULL, masih ada waiter, atau queue sudah dipensiunkan.
 * Re-init menaikkan serial; serial mencapai maksimum memensiunkan queue
 * secara permanen (tidak dapat dihidupkan kembali).
 */
int wos_waitq_init(wos_waitq_t *wq);

/*
 * Menidurkan task pemanggil sampai dibangunkan. Hanya dari task RUNNING
 * dengan IF=1; ditolak dari ISR, bootstrap, dan callback work queue.
 *
 * 1 = task benar-benar tidur lalu dibangunkan. 0 = konteks tidak sah atau
 * queue dipensiunkan, dan task TIDAK PERNAH tidur.
 */
int task_block_on(wos_waitq_t *wq);

/*
 * Seperti task_block_on(), tetapi predikat diperiksa di dalam critical
 * section yang sama dengan transisi BLOCKED, dan dievaluasi ULANG setelah
 * setiap resume. 1 = predikat benar (langsung atau setelah wake).
 *
 * 0 berarti pemanggilan tidak menghasilkan blokir yang sah: konteks tidak
 * didukung, `wq`/`pred` NULL, atau queue sudah dipensiunkan. Dalam semua
 * kasus itu task TIDAK PERNAH tidur.
 *
 * Predikat wajib murni dan idempoten: tidak mengubah state resource, tidak
 * mengalokasi, tidak memblokir, dan berjalan dengan interrupt mati.
 */
int task_wait_on(wos_waitq_t *wq, int (*pred)(void *), void *arg);

/*
 * Membangunkan task BLOCKED: unlink dari wait queue, masukkan ke ready queue,
 * publikasikan READY. Aman dipanggil dari ISR (tanpa context switch, tanpa
 * alokasi) dan dari konteks normal; IF pemanggil dipertahankan.
 *
 * 1 = transisi terjadi, 0 = ID basi atau task bukan BLOCKED (wake ganda).
 */
int task_wake(wos_task_id_t id);

/* Membangunkan waiter valid paling depan (FIFO). 1 = satu waiter bangun. */
int task_wake_one(wos_waitq_t *wq);

/* Membangunkan seluruh waiter valid. Mengembalikan jumlah yang bangun. */
int task_wake_all(wos_waitq_t *wq);

/* Jumlah pelanggaran invariant wait queue yang terdeteksi (diagnostik). */
uint32_t task_waitq_corruption(void);

/* Jumlah pemanggilan task_switch_blocked() dengan IF=1 (kontrak dilanggar). */
uint32_t task_switch_contract_errors(void);

/*
 * Memeriksa konsistensi state slot dan ready queue.
 * Mengembalikan 0 bila konsisten, atau kode pelanggaran (>0) untuk diagnostik:
 *   1 count queue melebihi kapasitas, 2 head/tail tidak konsisten saat kosong,
 *   3 entri queue tidak valid, 4 ID basi di queue, 5 state bukan READY di queue,
 *   6 flag queued tidak set, 7 duplikat, 8 slot UNUSED masih queued,
 *   9 slot UNUSED punya stack, 10 READY tidak queued, 11 stack READY tidak valid,
 *   12 ukuran stack di luar batas, 13 RUNNING ada di queue,
 *   14 TERMINATED ada di queue, 15 state tidak dikenal,
 *   16 waiter tidak valid (ID/state/serial/back-pointer),
 *   17 BLOCKED tanpa wait queue atau sebaliknya,
 *   18 count tidak sama dengan panjang rantai / head-tail tidak konsisten,
 *   19 slot duplikat dalam satu rantai,
 *   20 wq_next di luar rentang atau magic queue tidak sah.
 * Batasan (F3/N7.7.2.1): invariant memvalidasi entri yang TERDAFTAR di rantai
 * (kode 16-20) dan hubungan BLOCKED <-> queue (kode 17), tetapi TIDAK menjamin
 * deteksi setiap orphan yang sudah tidak terdaftar: task BLOCKED yang punya
 * `wq` valid namun tidak lagi berada di rantai queue itu dapat lolos bila
 * `count` kebetulan tetap cocok dengan panjang rantai. Kondisi tersebut hanya
 * dapat muncul lewat korupsi memori; jalur API normal selalu menautkan sebelum
 * mempublikasikan BLOCKED dan melepas tautan sebelum mengubah state.
 *
 * Jangan dipanggil dari ISR.
 */
int task_check_invariants(void);

/*
 * Berakhir dari task yang sedang berjalan. Noreturn: menandai task TERMINATED,
 * berpindah kembali ke bootstrap, dan TIDAK membebaskan stack miliknya sendiri.
 */
void task_exit(void) __attribute__((noreturn));

/*
 * Reclamation dari bootstrap context: membebaskan stack task TERMINATED,
 * memvalidasi canary, dan mengembalikan slot ke UNUSED (generation tetap).
 * Mengembalikan jumlah stack yang dibebaskan. Aman dipanggil berulang.
 *
 * Ditolak (mengembalikan 0, tanpa menyentuh slot/stack/heap) bila dipanggil
 * dari ISR, dari task yang sedang berjalan, atau dari callback work queue.
 */
int task_reap(void);

/*
 * Uji runtime konteks: membuat dua task kecil, menjalankannya sampai selesai,
 * dan memeriksa stack, context, canary, serta reclamation. Hanya berjalan bila
 * IF=1 (timer aktif); mengembalikan 1 bila seluruh pemeriksaan lulus.
 */
int task_selftest(void);

/* Snapshot statistik. `out` NULL diabaikan. */
void task_get_stats(wos_task_stats_t *out);

/* Snapshot satu task. 0 bila ID tidak dikenal. */
int task_get_info(wos_task_id_t id, wos_task_info_t *out);

/*
 * --- N7.6c.4: antrean event input untuk task ---
 *
 * Input service menyalin setiap event yang juga dikirim ke shell ke antrean
 * ini (fan-out di sisi produsen). Shell tetap mengonsumsi antrean input
 * aslinya, jadi tidak ada event yang dicuri dari shell dan shell tidak
 * berubah perilakunya. Event yang sama karena itu terlihat oleh shell DAN
 * oleh task: itu konsekuensi fan-out, bukan broadcast di dalam antrean task.
 *
 * Kepemilikan: ini SATU antrean global, bukan antrean per-task. Tidak ada
 * salinan di TCB dan tidak ada reservasi per task. task_poll_input()
 * mengambil satu event secara FIFO, dan setiap event hanya dikonsumsi oleh
 * SATU task — tidak ada broadcast. Bila beberapa task melakukan polling,
 * event menjadi milik task yang lebih dahulu melakukan pop; task yang yield
 * di tengah pemrosesan dapat kehilangan sisa event ke task lain.
 *
 * Backlog: antrean TIDAK di-reset saat task dibuat. Task baru dapat menerima
 * event yang sudah masuk sebelum task tersebut ada, jadi isi antrean selalu
 * berarti "hingga 32 event yang masih tersimpan", bukan hanya event yang
 * datang setelah task dibuat.
 *
 * Kapasitas tetap 32, alokasi statis, FIFO. Overflow memakai drop-newest:
 * saat penuh, event BARU dibuang dan dihitung di task_input_dropped();
 * event lama dipertahankan. Tidak ada alokasi dinamis, sehingga aman
 * dipanggil dari ISR.
 *
 * Event yang masuk saat tidak ada task berjalan tetap tersimpan (sampai
 * kapasitas), jadi tidak hilang hanya karena scheduler sedang menganggur.
 */
#define WOS_TASK_INPUT_CAPACITY 32

typedef struct {
    uint16_t key;    /* WOS_KEY_* dari decoder */
    char ch;         /* 0 bila tombol tidak menghasilkan karakter */
    uint8_t mods;    /* WOS_MOD_* saat event terjadi */
    uint8_t pressed; /* 1 = make, 0 = break */
} wos_task_input_t;

/* Dipanggil produsen input (ISR IRQ1 atau jalur polling). Aman dari ISR. */
void task_input_push(const wos_task_input_t *ev);

/*
 * Mengambil satu event tanpa blocking. 1 bila event diambil, 0 bila antrean
 * kosong ATAU konteks tidak sah: ISR, bootstrap, callback work queue, atau
 * `out` NULL. Penolakan tidak mengonsumsi event.
 */
int task_poll_input(wos_task_input_t *out);

uint32_t task_input_pending(void);
uint32_t task_input_delivered(void);
uint32_t task_input_dropped(void);

#ifdef WOS_HOST_TEST
/* Reset penuh untuk host test; tidak ada di build kernel. */
void task_test_reset(void);

/*
 * N7.7.2: host tidak dapat berpindah context. Stub task_switch_blocked()
 * default MENSIMULASIKAN bootstrap (langsung membangunkan task) agar loop
 * task_wait_on() dapat diuji. `stay` = 1 membuat stub tidak membangunkan
 * apa pun, sehingga task tetap BLOCKED dan test dapat memeriksa state lalu
 * memanggil task_wake() sendiri. Ini bookkeeping, bukan bukti assembly.
 */
void task_test_set_block_stub(int stay);

/* Handler dipanggil sebelum "panic" pada pelanggaran invariant wait queue;
 * dipakai test untuk longjmp dan memeriksa state. */
void task_test_set_wq_corrupt_handler(void (*fn)(void));

/* Menyetel generation sebuah slot agar batas atas dapat diuji tanpa iterasi
 * miliaran kali. Gagal bila slot di luar rentang atau generation > maksimum. */
int task_test_set_generation(uint32_t slot, uint64_t generation);

/* Menandai task sebagai TERMINATED tanpa context switch, supaya reclamation
 * dapat diuji di host. */
int task_test_mark_terminated(wos_task_id_t id);

/* Menjadikan task RUNNING seolah sedang dieksekusi (host test saja). */
int task_test_begin_run(wos_task_id_t id);
void task_test_end_run(void);

/* Akses langsung ready queue untuk pengujian FIFO (host test saja). */
wos_task_id_t task_test_queue_pop(void);
uint32_t task_test_queue_count(void);

/* N8.2.2: identitas current mentah (g_current), tanpa simulasi scan. */
wos_task_id_t task_test_current_raw(void);

/* N8.2.2: counter/flag scheduler untuk pengujian. */
uint32_t task_test_quantum_left(void);
uint32_t task_test_service_ticks(void);
int task_test_service_due(void);

/* N8.2.4.2: menyetel kedalaman block langsung untuk menguji overflow. */
void task_test_set_preempt_depth(uint32_t depth);

/* N8.2.4.3: merusak canary sebuah task untuk kontrol negatif host. */
int task_test_corrupt_canary(wos_task_id_t id);

/* N8.2.2: memaksa ctx_kind sebuah task untuk menguji cabang plan. */
int task_test_set_ctx_kind(wos_task_id_t id, uint32_t kind);
/* N8.4.3.4.2: menulis root context langsung; hanya untuk kontrol negatif. */
int task_test_set_context_cr3(wos_task_id_t id, uint64_t cr3);

/* N8.2.3: menyetel/memeriksa frame IRQ tersimpan (host test). */
int task_test_set_irq_rsp(wos_task_id_t id, uint64_t rsp);
int task_test_irq_frame_valid(wos_task_id_t id);
uint64_t task_test_get_irq_rsp(wos_task_id_t id);
#endif

#endif /* WOS_TASK_H */
