/*
 * WowokOS Next - model task (N7.6b.1)
 *
 * Metadata task disimpan di array statis; stack dialokasikan dari kernel heap.
 * Tidak ada scheduler, ready queue, context switch, yield, atau eksekusi task
 * pada milestone ini: seluruh fungsi di sini hanya menyiapkan state.
 *
 * Semua mutasi slot berjalan di critical section irq_save()/irq_restore().
 * Alokasi heap dilakukan di luar critical section (heap punya lock sendiri),
 * lalu slot dipublikasikan setelah seluruh field siap — tidak ada task
 * setengah jadi yang terlihat.
 */
#include <stddef.h>

#include "process_internal.h"

#include "wos/aspace.h"
#include "wos/task.h"

#include "wos/kwork.h"
#include "wos/process.h"
#include "wos/string.h"

#ifdef WOS_HOST_TEST
/* Shim disediakan tests/test_task.c. */
extern uint64_t task_test_irq_save(void);
extern void task_test_irq_restore(uint64_t flags);
extern int task_test_in_interrupt(void);
extern int task_test_if_enabled(void);
extern void *task_test_alloc(uint64_t size);
extern void task_test_free(void *ptr);

#define TASK_SAVE() task_test_irq_save()
#define TASK_RESTORE(f) task_test_irq_restore(f)
#define TASK_IN_ISR() task_test_in_interrupt()
#define TASK_IF_ENABLED() task_test_if_enabled()
#define TASK_ALLOC(n) task_test_alloc(n)
#define TASK_FREE(p) task_test_free(p)

/* Host: task yang terakhir masuk BLOCKED, dipakai stub task_switch_blocked
 * untuk menemukan context yang "berpindah". */
static wos_task_id_t g_test_block_last_id;
#else
#include "wos/io.h"
#include "wos/irq.h"
#include "wos/irq_dispatch.h"
#include "wos/kmem.h"
#include "wos/panic.h"
#include "wos/timer.h"

#define TASK_SAVE() irq_save()
#define TASK_RESTORE(f) irq_restore(f)
#define TASK_IN_ISR() irq_in_interrupt_context()
#define TASK_IF_ENABLED() irq_interrupts_enabled()
#define TASK_ALLOC(n) kmalloc(n)
#define TASK_FREE(p) kfree(p)
#endif

#define TASK_CANARY_SEED 0xC0DEC0DE5A5AA5A5ull

/* Generation 56 bit: (generation << 8) | slot tetap muat di 64 bit. */
#define TASK_GENERATION_MAX 0x00FFFFFFFFFFFFFFull

/* Kontrak layout untuk assembly context switch N7.6b.2: tanpa padding dan
 * offset tetap. Bila salah satu gagal, switch tidak boleh ditulis. */
_Static_assert(sizeof(wos_task_context_t) == 88, "konteks task harus 88 byte");
_Static_assert(offsetof(wos_task_context_t, r15) == 0, "offset r15");
_Static_assert(offsetof(wos_task_context_t, r14) == 8, "offset r14");
_Static_assert(offsetof(wos_task_context_t, r13) == 16, "offset r13");
_Static_assert(offsetof(wos_task_context_t, r12) == 24, "offset r12");
_Static_assert(offsetof(wos_task_context_t, rbx) == 32, "offset rbx");
_Static_assert(offsetof(wos_task_context_t, rbp) == 40, "offset rbp");
_Static_assert(offsetof(wos_task_context_t, rsp) == 48, "offset rsp");
_Static_assert(offsetof(wos_task_context_t, rip) == 56, "offset rip");
_Static_assert(offsetof(wos_task_context_t, rflags) == 64, "offset rflags");
_Static_assert(offsetof(wos_task_context_t, rdi) == 72, "offset rdi");

typedef struct {
    wos_task_state_t state;
    /* 56 bit: batas atas TASK_GENERATION_MAX. Tidak pernah wraparound. */
    uint64_t generation;
    /* Slot pensiun permanen: generation sudah maksimum saat dilepas. */
    int retired;
    /* 1 bila ID task ini sedang berada di ready queue (cegah duplikat). */
    int queued;
    wos_task_id_t id;

    char name[WOS_TASK_NAME_MAX];
    wos_task_entry_t entry;
    void *context;

    uint8_t *stack_alloc; /* awal alokasi = lokasi canary */
    uint64_t stack_alloc_size;
    uint8_t *stack_top;   /* 16-byte aligned */
    uint32_t stack_size;
    uint64_t canary;

    /* N7.7.2: identitas wait queue saat BLOCKED. */
    wos_waitq_t *wq;    /* NULL bila tidak menunggu */
    uint32_t wq_serial; /* snapshot serial queue saat enqueue */
    uint8_t wq_next;    /* indeks slot + 1; 0 = akhir rantai */

    wos_task_context_t ctx;

    /* N8.2.2: jenis context yang disimpan (COOP/IRQ) dan metadata preemption.
     * irq_rsp hanya valid bila ctx_kind == WOS_CTX_IRQ; nilainya diisi epilog
     * IRQ pada N8.2.3, bukan oleh task_preempt_prepare(). */
    uint32_t ctx_kind;
    uint32_t preempt_count;
    uint64_t irq_rsp;
} task_slot_t;

static task_slot_t g_tasks[WOS_TASK_MAX];
static int g_ready;

static void ctx_set_coop(task_slot_t *t);

static uint64_t g_created;
static uint64_t g_rejected_invalid;
static uint64_t g_rejected_no_slot;
static uint64_t g_rejected_alloc;
static uint64_t g_rejected_bind;
static uint64_t g_stack_bytes;

/* --- context switch (N7.6b.2) --- */
static wos_task_context_t g_bootstrap_ctx; /* context permanen bootstrap */

/*
 * N8.4.3.4.2: root PML4 yang dipakai task dan bootstrap. Disimpan sebagai
 * alamat fisik; TCB tidak pernah memegang handle aspace_t.
 */
static uint64_t g_kernel_root;

/*
 * Kontrak layout yang dibaca assembly. Offset lama tidak boleh bergeser:
 * task_switch.S memakai 0..72, irq_stubs.S memakai plan+0/8/16/24.
 */
_Static_assert(offsetof(wos_task_context_t, cr3) == 80,
               "cr3 harus berada di offset 80");
_Static_assert(sizeof(wos_task_context_t) == 88,
               "wos_task_context_t harus 88 byte (11 x 8)");
_Static_assert(offsetof(wos_task_context_t, rsp) == 48,
               "offset rsp adalah kontrak assembly");
_Static_assert(offsetof(wos_task_context_t, rip) == 56,
               "offset rip adalah kontrak assembly");
_Static_assert(offsetof(wos_task_context_t, rflags) == 64,
               "offset rflags adalah kontrak assembly");
_Static_assert(offsetof(wos_task_context_t, rdi) == 72,
               "offset rdi adalah kontrak assembly");
_Static_assert(offsetof(wos_preempt_plan_t, to_cr3) == 32,
               "to_cr3 harus berada di offset 32");
_Static_assert(offsetof(wos_preempt_plan_t, kind) == 24,
               "offset kind adalah kontrak assembly");
_Static_assert(offsetof(wos_preempt_plan_t, to_frame) == 16,
               "offset to_frame adalah kontrak assembly");

/*
 * N8.2.2: identitas current. 0 = bootstrap. Ini SATU-SATUNYA sumber kebenaran
 * di build kernel; flag lama sudah dihapus. Build host tetap memakai simulasi
 * "slot RUNNING" di task_current_id() karena stub task_switch tidak berpindah
 * context.
 */
static volatile wos_task_id_t g_current;

/* N8.2.2: akuntansi scheduler. Semua counter saturasi (tidak pernah wrap). */
static volatile uint32_t g_quantum_left;
static volatile uint32_t g_service_ticks;
static volatile int g_service_due;
static volatile uint32_t g_preempt_disable;

static uint64_t g_preempt_decisions;
static uint64_t g_service_decisions;
static uint64_t g_preempt_skipped_no_ready;
static uint64_t g_preempt_skipped_bootstrap;
static uint64_t g_preempt_bad_state;
static uint64_t g_preempt_bad_context;
static uint64_t g_preempt_block_overflow;
static uint64_t g_preempt_unblock_underflow;
static uint64_t g_preempt_enable_rejected;
static uint64_t g_service_returns;
static uint64_t g_irq_resume_planned;
static volatile int g_preempt_enabled;
static volatile int g_service_pending;

/* N8.2.4.3: rekaman urutan task nyata untuk uji FIFO. Diisi dari task_tick
 * (IF=0) hanya saat perekaman aktif; tidak ada alokasi. */
static volatile int g_handoff_record;
static volatile wos_task_id_t g_handoff[WOS_HANDOFF_RING];
static volatile uint32_t g_handoff_head;
static volatile uint32_t g_handoff_count;

/*
 * N8.2.3: rencana preemption untuk epilog IRQ (ABI internal dengan
 * irq_stubs.S). Single-core dan IF=0 selama dipakai, jadi satu instance
 * statis aman. Offset field adalah kontrak: lihat irq_stubs.S.
 */
wos_preempt_plan_t task_preempt_plan;

/* Dinaikkan task_irq_resume() di assembly setiap frame IRQ benar-benar
 * di-iretq. Dibaca task_get_stats(). */
volatile uint64_t task_irq_resume_count;

/* Dinaikkan irq_stubs.S tepat setelah frame task disimpan: satu hitungan per
 * keberangkatan task yang benar-benar dieksekusi (task->task atau layanan). */
volatile uint64_t task_preempt_switch_count;

static uint64_t g_exited;

static uint64_t g_reaped;
static uint64_t g_canary_failures;
static uint32_t g_switches;
/* Penambahan saturasi: counter diagnostik tidak boleh wrap. */
static uint64_t sat_inc(uint64_t v)
{
    return (v == 0xFFFFFFFFFFFFFFFFull) ? v : v + 1u;
}
static uint32_t g_switch_violations;

/*
 * Ready queue: ring buffer ID task, FIFO, kapasitas WOS_TASK_MAX.
 *
 * INVARIAN:
 *   - hanya task berstatus READY yang boleh berada di queue;
 *   - satu task paling banyak satu kali (dijaga flag slot->queued);
 *   - RUNNING, TERMINATED, dan UNUSED tidak pernah di-enqueue;
 *   - entri yang state-nya berubah (mis. dilepas saat menunggu) dilewati saat
 *     pop dan tidak pernah menjalankan task lama — validasi memakai ID penuh
 *     termasuk generation.
 */
static wos_task_id_t g_rq[WOS_TASK_MAX];
static uint32_t g_rq_head;
static uint32_t g_rq_tail;
static uint32_t g_rq_count;
static uint64_t g_yields;
static uint64_t g_blocks;
static wos_task_runtime_t g_runtime;

#ifndef WOS_HOST_TEST
/* Titik masuk asm (kernel/src/task_switch.S) dan badan C-nya. */
extern void task_entry_trampoline_entry(void *context);
extern uint64_t task_probe_rsp(void);
void task_entry_trampoline_body(void *context) __attribute__((noreturn));
#endif

/* Dibaca ISR: 1 berarti context switch sedang berjalan (interrupt harus mati). */
volatile uint32_t task_switch_guard;
/* rsp tepat di pintu masuk trampoline, dicatat oleh asm (uji V03). */
volatile uint64_t task_trampoline_rsp;
/* N7.7.2: task_switch_blocked() dipanggil dengan IF=1 (kontrak dilanggar).
 * Ditulis asm; dibaca sebagai diagnostik. */
volatile uint32_t task_switch_contract_violations;

uintptr_t task_entry_rip(void)
{
#ifndef WOS_HOST_TEST
    return (uintptr_t)task_entry_trampoline_entry;
#else
    /* Trampoline tidak dikompilasi di host; sentinel non-nol supaya initial
     * context tetap deterministik dan tidak pernah 0. */
    return (uintptr_t)0x1000;
#endif
}

void task_get_runtime(wos_task_runtime_t *out)
{
    if (out == 0)
        return;
    *out = g_runtime;
}

static void count_reject(uint64_t *counter)
{
    uint64_t flags = TASK_SAVE();
    (*counter)++;
    TASK_RESTORE(flags);
}

/* Menyalin nama ke buffer internal; tidak menyimpan pointer pemanggil. */
static void copy_name(char *dst, const char *src)
{
    uint32_t i = 0;
    for (; i + 1 < WOS_TASK_NAME_MAX && src[i] != 0; i++)
        dst[i] = src[i];
    for (; i < WOS_TASK_NAME_MAX; i++)
        dst[i] = 0;
}

static task_slot_t *slot_by_id(wos_task_id_t id)
{
    if (id == 0)
        return 0;
    uint32_t slot = (uint32_t)(id & 0xFFu);
    if (slot >= WOS_TASK_MAX)
        return 0;
    task_slot_t *t = &g_tasks[slot];
    if (t->state == WOS_TASK_UNUSED || t->id != id)
        return 0;
    return t;
}

/* --- ready queue (dipanggil dengan critical section dipegang pemanggil) --- */

static int rq_push(wos_task_id_t id)
{
    if (id == 0 || g_rq_count >= WOS_TASK_MAX)
        return 0;

    uint32_t slot = (uint32_t)(id & 0xFFu);
    if (slot >= WOS_TASK_MAX)
        return 0;

    task_slot_t *t = &g_tasks[slot];
    if (t->id != id || t->queued)
        return 0; /* ID basi atau duplikat */

    g_rq[g_rq_tail] = id;
    g_rq_tail = (g_rq_tail + 1u) % WOS_TASK_MAX;
    g_rq_count++;
    t->queued = 1;
    return 1;
}

static void rq_remove(wos_task_id_t id)
{
    if (g_rq_count == 0)
        return;

    uint32_t n = g_rq_count;
    uint32_t w = g_rq_head;
    uint32_t kept = 0;

    for (uint32_t i = 0; i < n; i++) {
        wos_task_id_t cur = g_rq[(g_rq_head + i) % WOS_TASK_MAX];
        if (cur == id)
            continue;
        g_rq[w] = cur;
        w = (w + 1u) % WOS_TASK_MAX;
        kept++;
    }
    g_rq_count = kept;
    g_rq_tail = w;
}

/* Mengambil task READY berikutnya. Entri basi dilewati, bukan dijalankan. */
static wos_task_id_t rq_pop(void)
{
    while (g_rq_count > 0) {
        wos_task_id_t id = g_rq[g_rq_head];
        g_rq_head = (g_rq_head + 1u) % WOS_TASK_MAX;
        g_rq_count--;

        uint32_t slot = (uint32_t)(id & 0xFFu);
        if (slot >= WOS_TASK_MAX)
            continue;

        task_slot_t *t = &g_tasks[slot];
        if (t->id == id)
            t->queued = 0;
        if (t->id != id || t->state != WOS_TASK_READY)
            continue;

        /* Transisi READY -> RUNNING terjadi bersamaan dengan pengambilan dari
         * queue, sehingga tidak pernah ada task READY yang tidak antre. */
        t->state = WOS_TASK_RUNNING;
        return id;
    }
    return 0;
}

static void rq_reset(void)
{
    g_rq_head = 0;
    g_rq_tail = 0;
    g_rq_count = 0;
}

/*
 * Initial context deterministik. Setiap field diisi eksplisit; tidak ada
 * register yang dibiarkan bergantung pada nilai sebelumnya.
 *
 * rsp = top - 8 dan top 16-byte aligned, sehingga entry melihat rsp % 16 == 8
 * persis seperti setelah sebuah `call` (ABI System V). Slot return address di
 * [rsp] diisi 0 sebagai placeholder; N7.6b.2 wajib menggantinya dengan
 * trampoline exit sebelum task pertama dijalankan.
 */
void task_set_kernel_root(uint64_t root_phys)
{
    g_kernel_root = root_phys;
}

uint64_t task_kernel_root(void)
{
    return g_kernel_root;
}

int task_root_in_use(uint64_t root_phys)
{
    if (root_phys == 0)
        return 0;
    uint64_t flags = TASK_SAVE();
    int used = 0;
    for (int i = 0; i < WOS_TASK_MAX; i++) {
        const task_slot_t *t = &g_tasks[i];
        if (t->state == WOS_TASK_UNUSED)
            continue;
        if (t->ctx.cr3 == root_phys) {
            used = 1;
            break;
        }
    }
    TASK_RESTORE(flags);
    return used;
}

int task_set_aspace_root(wos_task_id_t id, const struct wos_aspace_s *a)
{
    if (a == 0)
        return 0;

    /*
     * N8.4.3.5.3.2: resolusi handle dan penulisan TCB berada dalam SATU
     * region IF=0, sehingga aspace_destroy tidak dapat mengklaim slot di
     * antara keduanya. Root selalu berasal dari registry - tidak ada alamat
     * fisik mentah yang diterima dari pemanggil.
     */
    uint64_t flags = TASK_SAVE();
    uint64_t root = 0;
    if (!aspace_resolve_locked(a, &root) || root == 0) {
        TASK_RESTORE(flags);
        return 0;
    }

    task_slot_t *t = slot_by_id(id);
    if (t == 0 || t->state != WOS_TASK_READY) {
        TASK_RESTORE(flags);
        return 0;
    }

    const wos_process_t *p = process_peek((uint32_t)(t - g_tasks));
    if (p == 0) {
        TASK_RESTORE(flags);
        return 0;
    }
    /* O5: task yang sudah memiliki address space hanya boleh diarahkan ke
     * root yang sama dengan yang tercatat di record process. */
    if (p->aspace_slot != WOS_ASPACE_SLOT_NONE && p->aspace_pml4 != root) {
        TASK_RESTORE(flags);
        return 0;
    }
    /*
     * N8.4.3.5.4.3.2 O9b: process tanpa address space hanya boleh memakai
     * root kernel. Root privat wajib melalui task_create_bound() sehingga
     * selalu punya pemilik di registry.
     */
    if (p->aspace_slot == WOS_ASPACE_SLOT_NONE && root != g_kernel_root) {
        TASK_RESTORE(flags);
        return 0;
    }

    t->ctx.cr3 = root;
    TASK_RESTORE(flags);
    return 1;
}

static wos_task_id_t task_create_impl(const char *name, wos_task_entry_t entry,
                                      void *context, uint32_t stack_size,
                                      const struct wos_aspace_s *a);

static void build_initial_context(task_slot_t *t, wos_task_entry_t entry, void *context)
{
    memset(&t->ctx, 0, sizeof(t->ctx));

    t->ctx.r15 = 0;
    t->ctx.r14 = 0;
    t->ctx.r13 = 0;
    t->ctx.r12 = 0;
    t->ctx.rbx = 0;
    t->ctx.rbp = 0;
    t->ctx.rsp = (uint64_t)(uintptr_t)(t->stack_top - 8);
    /* Masuk lewat trampoline: entry function tidak pernah di-`ret`.
     * Slot [rsp] tetap 0 dan tidak pernah di-pop; trampoline noreturn. */
    t->ctx.rip = task_entry_rip();
    t->ctx.rflags = WOS_TASK_RFLAGS_INIT;
    t->ctx.rdi = (uint64_t)(uintptr_t)context;
    /* Root awal: kernel. TIDAK memakai 0 sebagai fallback; task_init()
     * menolak berjalan tanpa root, jadi nilainya selalu sah di sini. */
    t->ctx.cr3 = g_kernel_root;

    *(uint64_t *)(uintptr_t)(t->stack_top - 8) = 0;

    /* N8.2.2: task baru selalu memakai context kooperatif. */
    ctx_set_coop(t);
}

int task_init(void)
{
    uint64_t flags = TASK_SAVE();

    /* Inisialisasi satu kali: panggilan ulang tidak boleh menghapus task atau
     * mereset statistik. */
    if (g_ready) {
        TASK_RESTORE(flags);
        return 1;
    }

    /* Root harus sudah diserahkan pemanggil (kernel: aspace_kernel_root()).
     * Menolak di sini mencegah context terbentuk dengan cr3 == 0. */
    if (g_kernel_root == 0) {
        TASK_RESTORE(flags);
        return 0;
    }

    /* Bootstrap selalu berjalan di address space kernel. */
    memset(&g_bootstrap_ctx, 0, sizeof(g_bootstrap_ctx));
    g_bootstrap_ctx.cr3 = g_kernel_root;

    memset(g_tasks, 0, sizeof(g_tasks));
    rq_reset();
    g_yields = 0;
    g_blocks = 0;
    g_created = 0;
    g_rejected_invalid = 0;
    g_rejected_no_slot = 0;
    g_rejected_bind = 0;
    g_rejected_alloc = 0;
    g_stack_bytes = 0;
    g_current = 0;
    g_quantum_left = 0;
    g_service_ticks = 0;
    g_service_due = 0;
    g_preempt_disable = 0;
    g_preempt_decisions = 0;
    g_service_decisions = 0;
    g_preempt_skipped_no_ready = 0;
    g_preempt_skipped_bootstrap = 0;
    g_preempt_bad_state = 0;
    g_preempt_bad_context = 0;
    g_preempt_block_overflow = 0;
    g_preempt_unblock_underflow = 0;
    g_preempt_enable_rejected = 0;
    g_service_returns = 0;
    g_irq_resume_planned = 0;
    g_preempt_enabled = 0;
    g_service_pending = 0;
    g_handoff_record = 0;
    g_handoff_head = 0;
    g_handoff_count = 0;
    task_irq_resume_count = 0;
    task_preempt_switch_count = 0;
    g_ready = 1;

    TASK_RESTORE(flags);
    return 1;
}

wos_task_id_t task_create(const char *name, wos_task_entry_t entry,
                          void *context, uint32_t stack_size)
{
    return task_create_impl(name, entry, context, stack_size, 0);
}

wos_task_id_t task_create_bound(const char *name, wos_task_entry_t entry,
                                void *context, uint32_t stack_size,
                                const struct wos_aspace_s *a)
{
    if (a == 0) {
        count_reject(&g_rejected_invalid);
        return 0;
    }
    return task_create_impl(name, entry, context, stack_size, a);
}

static wos_task_id_t task_create_impl(const char *name, wos_task_entry_t entry,
                                      void *context, uint32_t stack_size,
                                      const struct wos_aspace_s *a)
{
    /* Pembuatan task tidak boleh dari ISR: alokasi heap dan publikasi slot
     * bukan operasi interrupt. */
    if (TASK_IN_ISR()) {
        count_reject(&g_rejected_invalid);
        return 0;
    }
    if (!g_ready || name == 0 || name[0] == 0 || entry == 0) {
        count_reject(&g_rejected_invalid);
        return 0;
    }

    if (stack_size == 0)
        stack_size = WOS_TASK_STACK_DEFAULT;
    /* Batas diperiksa pada ukuran yang DIMINTA, sebelum penambahan apa pun,
     * jadi pembulatan di bawah tidak dapat overflow. */
    if (stack_size < WOS_TASK_STACK_MIN || stack_size > WOS_TASK_STACK_MAX) {
        count_reject(&g_rejected_invalid);
        return 0;
    }

    /* Ukuran efektif selalu kelipatan 16. MAX juga kelipatan 16, sehingga
     * pembulatan tidak mungkin melewati MAX; pemeriksaan berikut hanya jaring
     * pengaman bila konstanta itu berubah. */
    uint32_t effective = (uint32_t)((stack_size + 15u) & ~15u);
    if (effective < stack_size || effective > WOS_TASK_STACK_MAX) {
        count_reject(&g_rejected_invalid);
        return 0;
    }

    /* Canary 16 byte + stack efektif (keduanya kelipatan 16). */
    uint64_t total = (uint64_t)WOS_TASK_CANARY_BYTES + (uint64_t)effective;
    uint8_t *alloc = (uint8_t *)TASK_ALLOC(total);
    if (alloc == 0) {
        count_reject(&g_rejected_alloc);
        return 0;
    }

    uint8_t *top = (uint8_t *)(((uintptr_t)alloc + total) & ~(uintptr_t)15u);
    if (((uintptr_t)alloc & 15u) != 0 ||
        (uintptr_t)top < (uintptr_t)alloc + WOS_TASK_CANARY_BYTES + effective) {
        /* Allocator tidak memberi 16-byte alignment: tolak, jangan diam-diam
         * mempersempit stack. */
        TASK_FREE(alloc);
        count_reject(&g_rejected_alloc);
        return 0;
    }

    uint64_t flags = TASK_SAVE();

    int slot = -1;
    for (int i = 0; i < WOS_TASK_MAX; i++) {
        if (g_tasks[i].retired || g_tasks[i].state != WOS_TASK_UNUSED)
            continue;
        if (g_tasks[i].generation >= TASK_GENERATION_MAX) {
            /* Sisa slot yang tidak dapat naik lagi: pensiunkan sekarang. */
            g_tasks[i].retired = 1;
            continue;
        }
        slot = i;
        break;
    }
    if (slot < 0) {
        TASK_RESTORE(flags);
        TASK_FREE(alloc);
        count_reject(&g_rejected_no_slot);
        return 0;
    }

    task_slot_t *t = &g_tasks[slot];
    /* Slot dengan generation maksimum tidak pernah dipilih di atas, jadi
     * penambahan ini tidak dapat melewati TASK_GENERATION_MAX. */
    uint64_t generation = t->generation + 1u;

    memset(t, 0, sizeof(*t));
    t->generation = generation;
    t->id = ((uint64_t)generation << 8) | (uint64_t)(uint32_t)slot;
    copy_name(t->name, name);
    t->entry = entry;
    t->context = context;

    t->stack_alloc = alloc;
    t->stack_alloc_size = total;
    t->stack_top = top;
    t->stack_size = effective;

    t->canary = TASK_CANARY_SEED ^ ((uint64_t)(uint32_t)(slot + 1) << 32) ^
                generation;
    ((uint64_t *)(void *)alloc)[0] = t->canary;
    ((uint64_t *)(void *)alloc)[1] = t->canary;

    build_initial_context(t, entry, context);

    /* Masuk ready queue sebelum dipublikasikan sebagai READY. Bila queue penuh
     * (tidak mungkin dengan 32 slot, tetapi tetap dijaga), seluruh pembuatan
     * dibatalkan supaya tidak ada task READY yang tak pernah dijadwalkan. */
    if (!rq_push(t->id)) {
        memset(t, 0, sizeof(*t));
        t->generation = generation;
        TASK_RESTORE(flags);
        TASK_FREE(alloc);
        count_reject(&g_rejected_no_slot);
        return 0;
    }

    /*
     * N8.4.2.2: record process dibuat di dalam critical section yang sama,
     * setelah rq_push() berhasil dan sebelum state READY dipublikasikan.
     * Semua titik kegagalan task_create() berada SEBELUM baris ini, sehingga
     * tidak pernah ada record ACTIVE yang tertinggal saat pembuatan gagal.
     * process_create() tidak mengalokasikan memori; kegagalannya hanya dapat
     * terjadi pada argumen tidak valid dan tetap ditangani dengan rollback
     * yang sama seperti kegagalan rq_push().
     */
    if (!process_create(t->id)) {
        rq_remove(t->id);
        memset(t, 0, sizeof(*t));
        t->generation = generation;
        TASK_RESTORE(flags);
        TASK_FREE(alloc);
        count_reject(&g_rejected_no_slot);
        return 0;
    }

    /*
     * N8.4.3.5.3.2: binding address space milik process. Dikerjakan setelah
     * record process ada dan SEBELUM publikasi READY, di dalam critical
     * section yang sama, sehingga tidak ada pengamat yang melihat process
     * setengah terikat. process_bind_aspace() mengklaim owner di registry
     * lebih dulu; kegagalan di sini membatalkan seluruh pembuatan.
     */
    if (a != 0) {
        uint64_t bound_root = 0;
        /*
         * process_bind_aspace() memvalidasi handle, mengklaim owner, dan
         * menulis metadata process. Root yang dikembalikan adalah root
         * otoritatif dari registry, jadi penulisan TCB di bawah tidak perlu
         * validasi ulang - dan TIDAK boleh memakai task_set_aspace_root(),
         * yang mensyaratkan state READY sementara di sini state masih UNUSED.
         */
        if (!process_bind_aspace((uint32_t)slot, a, &bound_root)) {
            /*
             * N8.4.3.5.3.2.2: process_create() sudah berhasil, jadi record
             * ACTIVE harus dibatalkan sebelum TCB di-memset. Tanpa langkah
             * ini slot tetap UNUSED tetapi record tetap ACTIVE: invariant I2
             * gagal dan slot tidak dapat dipakai lagi karena process_create()
             * menolak record ACTIVE.
             *
             * Klaim registry belum terjadi (process_bind_aspace menulis
             * metadata hanya setelah klaim berhasil), jadi tidak ada
             * ownership yang perlu dilepas.
             */
            (void)process_abort_create_locked((uint32_t)slot, t->id);
            rq_remove(t->id);
            memset(t, 0, sizeof(*t));
            t->generation = generation;
            TASK_RESTORE(flags);
            TASK_FREE(alloc);
            count_reject(&g_rejected_bind);
            return 0;
        }
        t->ctx.cr3 = bound_root;
    }

    /* Publikasi paling akhir: state berubah dari UNUSED ke READY hanya setelah
     * seluruh field, canary, dan entri queue siap. */
    t->state = WOS_TASK_READY;
    g_created++;
    g_stack_bytes += total;

    wos_task_id_t id = t->id;
    TASK_RESTORE(flags);
    return id;
}

/* N7.7.2: diimplementasikan di bagian wait queue; dipakai task_release. */
static void wq_corrupt(const char *why) __attribute__((noreturn));
static void wq_unlink_locked(wos_waitq_t *wq, task_slot_t *t);

int task_release(wos_task_id_t id)
{
    if (TASK_IN_ISR())
        return 0;

    uint64_t flags = TASK_SAVE();
    task_slot_t *t = slot_by_id(id);
    if (t == 0 || t->state == WOS_TASK_RUNNING) {
        TASK_RESTORE(flags);
        return 0;
    }

    /* Task yang masih menunggu harus dilepas dari rantai lebih dulu, kalau
     * tidak wait queue menyimpan referensi ke slot yang akan di-memset.
     *
     * KEBIJAKAN (F2/N7.7.2.1): unlink dilakukan berdasarkan indeks slot dan
     * TIDAK memvalidasi ulang magic/serial queue. Alasannya: release adalah
     * jalur pembersihan, dan satu-satunya cara serial berubah saat masih ada
     * waiter adalah korupsi memori. Dengan mencari slot di rantai, release
     * tetap berhasil membersihkan tanpa meninggalkan waiter yatim; rantai
     * yang benar-benar rusak akan berhenti di wq_corrupt() (panic), bukan
     * menulis di luar array. Konsekuensinya: mismatch identitas di jalur ini
     * tidak dilaporkan sebagai korupsi — berbeda dari task_wake*(). */
    if (t->state == WOS_TASK_BLOCKED) {
        if (t->wq == 0)
            wq_corrupt("BLOCKED tanpa wait queue saat release");
        wq_unlink_locked(t->wq, t);
        t->wq = 0;
        t->wq_serial = 0;
        t->wq_next = 0;
    }

    uint8_t *alloc = t->stack_alloc;
    uint64_t total = t->stack_alloc_size;

    /* Generation TIDAK direset: ID lama harus tetap tidak valid. Slot yang
     * sudah mencapai maksimum dipensiunkan permanen supaya ID lama tidak
     * pernah dapat menjadi valid kembali. */
    uint64_t generation = t->generation;
    int retired = t->retired || (generation >= TASK_GENERATION_MAX);
    /* N8.4.2.2: state task dan indeks slot harus diambil SEBELUM memset,
     * karena keduanya dipakai untuk memindahkan kepemilikan process. */
    wos_task_state_t prev_state = t->state;
    uint32_t slot = (uint32_t)(t - g_tasks);
    proc_teardown_t td;
    if (t->queued)
        rq_remove(id); /* jangan tinggalkan entri basi di ready queue */
    memset(t, 0, sizeof(*t));
    t->generation = generation;
    t->retired = retired;
    t->state = WOS_TASK_UNUSED;

    /*
     * Snapshot kepemilikan process di region IF=0 yang sama dengan pelepasan
     * TCB. Setelah ini g_proc[slot] tidak lagi memiliki resource apa pun,
     * sehingga slot boleh dipakai ulang tanpa membuat teardown menyentuh
     * pemilik baru (Alternatif B, N8.4.2.1.2).
     */
    process_mark_dead_locked(slot, prev_state, &td);

    if (g_stack_bytes >= total)
        g_stack_bytes -= total;
    else
        g_stack_bytes = 0;

    TASK_RESTORE(flags);

    /* Teardown hanya membaca snapshot; tidak ada lookup ulang ke g_proc. */
    process_teardown(&td);

    if (alloc != 0)
        TASK_FREE(alloc);
    return 1;
}

wos_task_id_t task_current_id(void)
{
#ifdef WOS_HOST_TEST
    /* Host tidak berpindah context: "current" disimulasikan oleh slot RUNNING
     * agar 109 pemanggilan task_test_end_run() dan seluruh assertion lama
     * tetap berlaku. Di kernel, g_current adalah satu-satunya kebenaran. */
    for (int i = 0; i < WOS_TASK_MAX; i++) {
        if (g_tasks[i].state == WOS_TASK_RUNNING)
            return g_tasks[i].id;
    }
    return 0;
#else
    return g_current;
#endif
}

/* N8.2.4.2: transisi ke context kooperatif selalu membuang frame IRQ lama.
 * Pointer basi tidak boleh tetap terlihat "valid" bila kind keliru di-set. */
static void ctx_set_coop(task_slot_t *t)
{
    t->ctx_kind = WOS_CTX_COOP;
    t->irq_rsp = 0;
}

/* N8.2.3: frame IRQ harus berada di dalam stack milik task dan menyisakan
 * ruang untuk 160 byte frame (15 GPR + vector + error + rip/cs/rflags). */
static int ctx_irq_valid(const task_slot_t *t)
{
    if (t == 0 || t->stack_alloc == 0 || t->irq_rsp == 0)
        return 0;
    if ((t->irq_rsp & 7u) != 0)
        return 0;
    uintptr_t lo = (uintptr_t)t->stack_alloc + WOS_TASK_CANARY_BYTES;
    uintptr_t hi = (uintptr_t)t->stack_top;
    uintptr_t f = (uintptr_t)t->irq_rsp;
    if (f < lo)
        return 0;
    return (f + WOS_IRQ_FRAME_BYTES) <= hi;
}

static int slot_canary_ok(const task_slot_t *t)
{
    if (t == 0 || t->stack_alloc == 0)
        return 0;
    /* Hanya membaca dua word di dalam alokasi (canary), tidak melewatinya. */
    const uint64_t *canary = (const uint64_t *)(const void *)t->stack_alloc;
    return canary[0] == t->canary && canary[1] == t->canary;
}

int task_stack_ok(wos_task_id_t id)
{
    return slot_canary_ok(slot_by_id(id));
}

/* Audit struktur satu wait queue (N7.7.2). Mengembalikan 0 atau kode 16..20. */
static int inv_audit_queue(const wos_waitq_t *wq)
{
    if (wq->magic != WOS_WAITQ_MAGIC)
        return 20;
    if (wq->count > WOS_TASK_MAX)
        return 18;

    uint32_t seen = 0;
    uint32_t len = 0;
    uint8_t cur = wq->head;

    while (cur != 0) {
        if (cur > WOS_TASK_MAX)
            return 20;
        uint32_t slot = (uint32_t)(cur - 1u);
        if (seen & (1u << slot))
            return 19;
        seen |= 1u << slot;

        const task_slot_t *w = &g_tasks[slot];
        if (w->state != WOS_TASK_BLOCKED || w->wq != wq ||
            w->wq_serial != wq->serial)
            return 16;

        cur = w->wq_next;
        if (++len > WOS_TASK_MAX)
            return 18;
    }

    if (len != wq->count)
        return 18;
    if (len == 0 && wq->tail != 0)
        return 18;
    return 0;
}

/* N8.4.3.5.2: jumlah record process yang menunjuk {slot, gen}. IF=0. */
static int count_aspace_refs(uint32_t slot, uint32_t gen)
{
    int n = 0;
    for (int i = 0; i < WOS_TASK_MAX; i++) {
        const wos_process_t *p = process_peek((uint32_t)i);
        if (p == 0 || p->state == WOS_PROC_NONE)
            continue;
        if (p->aspace_slot != slot || p->aspace_gen != gen)
            continue;
        n++;
    }
    return n;
}

/* Record pemegang {slot, gen}; 0 bila tidak ada. IF=0. */
static const wos_process_t *aspace_ref_record(uint32_t slot, uint32_t gen)
{
    for (int i = 0; i < WOS_TASK_MAX; i++) {
        const wos_process_t *p = process_peek((uint32_t)i);
        if (p == 0 || p->state == WOS_PROC_NONE)
            continue;
        if (p->aspace_slot == slot && p->aspace_gen == gen)
            return p;
    }
    return 0;
}

/*
 * N8.4.3.5.2.2: audit sisi registry, dijalankan SEBELUM pemeriksaan
 * per-record. Urutan ini yang membuat O1/O2/O3 benar-benar terjangkau:
 * bila pass per-record berjalan lebih dulu, pelanggaran yang sama sudah
 * dilaporkan sebagai O4 dan cabang O1/O2/O3 tidak pernah dieksekusi.
 *
 * Registry adalah otoritas: untuk setiap slot terisi, himpunan record yang
 * menunjuknya harus konsisten dengan (state, owner_pid).
 * Mengembalikan 0 bila konsisten, atau kode error invariant.
 */
static int inv_audit_aspace_ownership(void)
{
    for (uint32_t s = 0; s < WOS_ASPACE_MAX; s++) {
        uint64_t root = 0;
        uint32_t gen = 0;
        uint8_t state = 0;
        wos_task_id_t owner = 0;

        if (!aspace_peek(s, &root, &gen, &state, &owner))
            continue; /* slot kosong: tidak ada metadata untuk diperiksa */

        if (state == WOS_ASPACE_FREE) {
            if (root != 0 || owner != 0)
                return 38; /* O8: slot FREE wajib bersih */
            continue;
        }
        if (owner != 0 && root == aspace_kernel_root())
            return 39; /* O7: root kernel tidak boleh dimiliki process */

        int refs = count_aspace_refs(s, gen);

        if (state == WOS_ASPACE_RETIRED) {
            if (refs != 0)
                return 41; /* O3: RETIRED tidak boleh direferensikan */
            continue;
        }

        /* state == LIVE */
        if (owner == 0) {
            if (refs != 0)
                return 40; /* O2: LIVE tanpa owner tidak boleh dipakai */
            continue;
        }

        /*
         * O1: tepat satu record, dan record itu memang milik owner.
         * Digabung dalam satu kondisi supaya pemeriksaan ini benar-benar
         * load-bearing: bila dipecah dua, menghapus salah satunya tidak
         * membuat test gagal karena cabang lain menutupinya.
         */
        const wos_process_t *rec = (refs == 1) ? aspace_ref_record(s, gen) : 0;
        if (rec == 0 || rec->pid != owner)
            return 42;
    }
    return 0;
}

int task_check_invariants(void)
{
    /* Batasan (F3): yang diperiksa adalah entri yang terdaftar di rantai dan
     * hubungan BLOCKED <-> queue. Orphan yang sudah tidak terdaftar tidak
     * dapat dideteksi bila count kebetulan tetap cocok; lihat catatan di
     * include/wos/task.h. */
    /* Pemeriksaan konsistensi state slot + ready queue. Tidak untuk ISR:
     * memindai 32 slot dengan interrupt mati. */
    uint64_t flags = TASK_SAVE();
    int err = 0;
    uint32_t mask = 0;

    /* N8.4.3.5.2.2: registry lebih dulu, dalam snapshot IF=0 yang sama. */
    err = inv_audit_aspace_ownership();

    if (err != 0) {
        /* sudah ada pelanggaran ownership: lewati pemeriksaan lain */
    } else if (g_rq_count > WOS_TASK_MAX) {
        err = 1;
    } else if (g_rq_count == 0 && g_rq_head != g_rq_tail) {
        err = 2;
    }

#ifndef WOS_HOST_TEST
    /* N8.2.2: identitas current harus konsisten dengan state. Di host,
     * g_current adalah simulasi (task tetap RUNNING setelah dispatch) sehingga
     * pemeriksaan ini hanya berlaku di kernel. */
    if (err == 0 && g_current != 0) {
        uint32_t cslot = (uint32_t)(g_current & 0xFFu);
        if (cslot >= WOS_TASK_MAX) {
            err = 18;
        } else {
            const task_slot_t *c = &g_tasks[cslot];
            if (c->id != g_current || c->state != WOS_TASK_RUNNING ||
                c->queued || c->wq != 0)
                err = 18;
        }
    }
#endif

    for (uint32_t i = 0; i < g_rq_count && err == 0; i++) {
        wos_task_id_t id = g_rq[(g_rq_head + i) % WOS_TASK_MAX];
        uint32_t slot = (uint32_t)(id & 0xFFu);

        if (id == 0 || slot >= WOS_TASK_MAX) {
            err = 3;
            break;
        }
        const task_slot_t *t = &g_tasks[slot];
        if (t->id != id) {
            err = 4; /* ID basi (generation tidak cocok) */
            break;
        }
        if (t->state != WOS_TASK_READY) {
            err = 5; /* hanya READY yang boleh antre */
            break;
        }
        if (!t->queued) {
            err = 6;
            break;
        }
        if (mask & (1u << slot)) {
            err = 7; /* duplikat */
            break;
        }
        mask |= 1u << slot;
    }

    for (int i = 0; i < WOS_TASK_MAX && err == 0; i++) {
        const task_slot_t *t = &g_tasks[i];

        /* N8.2.4.2: ctx_kind harus cocok dengan context yang benar-benar
         * tersimpan. IRQ wajib punya frame valid; COOP tidak boleh menyimpan
         * pointer frame lama; slot mati tidak boleh menyimpan frame hidup. */
        if (t->ctx_kind == WOS_CTX_IRQ) {
            if (t->state == WOS_TASK_UNUSED ||
                t->state == WOS_TASK_TERMINATED)
                err = 19;
            else if (!ctx_irq_valid(t))
                err = 19;
        } else if (t->ctx_kind != WOS_CTX_COOP) {
            err = 19;
        } else if (t->irq_rsp != 0) {
            err = 19;
        }
        if (err != 0)
            break;

        /* N7.7.2: back-pointer wait queue hanya sah untuk BLOCKED. */
        if (t->wq != 0 && t->state != WOS_TASK_BLOCKED) {
            err = 17;
            break;
        }

        switch (t->state) {
        case WOS_TASK_UNUSED:
            if (t->queued)
                err = 8;
            else if (t->stack_alloc != 0)
                err = 9; /* slot kosong tidak boleh punya stack */
            break;
        case WOS_TASK_READY:
            if (!t->queued)
                err = 10;
            else if (t->stack_alloc == 0 || t->stack_top <= t->stack_alloc)
                err = 11;
            else if (t->stack_size < WOS_TASK_STACK_MIN ||
                     t->stack_size > WOS_TASK_STACK_MAX)
                err = 12;
            break;
        case WOS_TASK_RUNNING:
            if (t->queued)
                err = 13; /* task berjalan tidak boleh antre */
            break;
        case WOS_TASK_TERMINATED:
            if (t->queued)
                err = 14; /* task selesai tidak boleh antre */
            break;
        case WOS_TASK_BLOCKED:
            if (t->queued)
                err = 17; /* BLOCKED tidak boleh berada di ready queue */
            else if (t->wq == 0)
                err = 17; /* BLOCKED tanpa wait queue */
            else
                err = inv_audit_queue(t->wq);
            break;
        default:
            err = 15;
            break;
        }
    }

    /*
     * N8.4.2.2: invarian process <-> task (I1..I6, I9, I10). Diperiksa di
     * sini karena hanya berkas ini yang melihat g_tasks[]; tabel process
     * dibaca lewat process_peek() yang hanya-baca dan dipanggil dengan IF=0.
     */
    for (int i = 0; i < WOS_TASK_MAX && err == 0; i++) {
        const wos_process_t *p = process_peek((uint32_t)i);
        const task_slot_t *t = &g_tasks[i];
        if (p == 0) {
            err = 20;
            break;
        }
        int task_used = (t->state != WOS_TASK_UNUSED);
        int id_match = (t->id == p->pid);

        /* N8.4.2.4: nilai enum divalidasi lebih dulu - record dengan state
         * rusak tidak boleh lolos ke pemeriksaan hubungan di bawahnya. */
        if ((uint32_t)p->state > (uint32_t)WOS_PROC_DEAD) {
            err = 29;
            break;
        }

        if (p->state != WOS_PROC_NONE && p->pid == 0) {
            err = 21; /* I1 */
            break;
        }
        if ((p->state == WOS_PROC_ACTIVE || p->state == WOS_PROC_EXITING) &&
            (!task_used || !id_match)) {
            err = 22; /* I2: ACTIVE/EXITING wajib punya task dengan ID sama */
            break;
        }
        if ((t->state == WOS_TASK_READY || t->state == WOS_TASK_RUNNING ||
             t->state == WOS_TASK_BLOCKED) &&
            p->state != WOS_PROC_ACTIVE) {
            err = 23; /* I3: task hidup wajib punya process ACTIVE */
            break;
        }
        if (t->state == WOS_TASK_TERMINATED && p->state != WOS_PROC_EXITING) {
            err = 24; /* I4 */
            break;
        }
        if (t->state == WOS_TASK_UNUSED && p->state != WOS_PROC_NONE &&
            p->state != WOS_PROC_DEAD) {
            err = 25; /* I5 */
            break;
        }
        if (p->state == WOS_PROC_DEAD && task_used) {
            err = 26; /* I6: DEAD hanya boleh menempel pada slot UNUSED */
            break;
        }
        if (p->state == WOS_PROC_DEAD &&
            (p->aspace_pml4 != 0 || p->kstack_va != 0 || p->flags != 0)) {
            err = 27; /* I9: kepemilikan sudah dipindahkan ke snapshot */
            break;
        }
        /*
         * N8.4.3.5.2: invarian kepemilikan address space (O4, O5, O6).
         * Diperiksa SEBELUM I10 di bawah supaya pelanggaran ownership
         * dilaporkan sebagai pelanggaran ownership, bukan sebagai
         * "resource tak terduga".
         */
        if (p->state != WOS_PROC_NONE) {
            /* Record kosong (NONE) tidak memiliki apa pun; field handle-nya
             * tidak bermakna dan sengaja tidak diperiksa. */
            int have_as = (p->aspace_slot != WOS_ASPACE_SLOT_NONE);

            /* O6: process DEAD tidak memiliki handle maupun root cache. */
            if (p->state == WOS_PROC_DEAD && (have_as || p->aspace_pml4 != 0)) {
                err = 33;
                break;
            }
            if (have_as) {
                uint64_t a_root = 0;
                uint32_t a_gen = 0;
                uint8_t a_state = 0;
                wos_task_id_t a_owner = 0;
                if (!aspace_peek(p->aspace_slot, &a_root, &a_gen, &a_state,
                                 &a_owner)) {
                    err = 34; /* O4: slot registry tidak ada */
                    break;
                }
                if (a_gen != p->aspace_gen) {
                    err = 34; /* O4: generation basi */
                    break;
                }
                /*
                 * N8.4.3.5.2.2: konsistensi state dan owner sebuah slot
                 * diperiksa oleh inv_audit_aspace_ownership() yang berjalan
                 * lebih dulu (O1/O2/O3). Pemeriksaan di sini hanya yang
                 * tidak dapat diputuskan registry sendiri: apakah handle
                 * record menunjuk sesuatu yang nyata dan apakah cache-nya
                 * cocok.
                 */
                if (a_root == aspace_kernel_root()) {
                    err = 39; /* O7: root kernel tidak boleh dimiliki process */
                    break;
                }
                if (p->aspace_pml4 != a_root) {
                    err = 37; /* O5: root cache != registry */
                    break;
                }
                if (t->state != WOS_TASK_UNUSED && t->ctx.cr3 != a_root) {
                    err = 37; /* O5: TCB ctx.cr3 != registry */
                    break;
                }
            } else if (t->state != WOS_TASK_UNUSED &&
                       t->ctx.cr3 != g_kernel_root) {
                /*
                 * N8.4.3.5.4.3.2 O9b: process tanpa address space wajib
                 * memakai root kernel. TCB UNUSED dikecualikan karena
                 * memset() mengosongkan ctx.cr3 setelah reap.
                 */
                err = 43;
                break;
            }
        }

        /*
         * I10 (N8.4.2) diperbarui di N8.4.3.5.3.2: process ACTIVE kini BOLEH
         * memiliki address space. Yang masih dilarang adalah kernel stack
         * dan flag kepemilikan lain. Konsistensi address space sendiri
         * diperiksa O1/O4/O5 di atas.
         */
        if (p->state == WOS_PROC_ACTIVE &&
            (p->kstack_va != 0 ||
             (p->flags & ~WOS_PROC_FLAG_AS_OWNED) != 0)) {
            err = 28;
            break;
        }
        if (p->state != WOS_PROC_NONE && (uint32_t)(p->pid & 0xFFu) != (uint32_t)i) {
            /* PID wajib menempel pada slotnya sendiri. Ini sekaligus menutup
             * kemungkinan dua record ACTIVE dengan PID yang sama: PID memuat
             * indeks slot, jadi PID identik hanya mungkin pada slot identik. */
            err = 30;
            break;
        }
        if (((p->flags & WOS_PROC_FLAG_AS_OWNED) != 0) != (p->aspace_pml4 != 0) ||
            ((p->flags & WOS_PROC_FLAG_KSTACK_OWNED) != 0) != (p->kstack_va != 0)) {
            err = 31; /* flag kepemilikan tidak cocok dengan resource */
            break;
        }
    }

    TASK_RESTORE(flags);
    return err;
}

void task_get_stats(wos_task_stats_t *out)
{
    if (out == 0)
        return;

    uint64_t flags = TASK_SAVE();
    memset(out, 0, sizeof(*out));
    out->capacity = WOS_TASK_MAX;
    for (int i = 0; i < WOS_TASK_MAX; i++) {
        if (g_tasks[i].retired)
            out->retired++;
        switch (g_tasks[i].state) {
        case WOS_TASK_UNUSED:
            break;
        case WOS_TASK_READY:
            out->used++;
            out->ready++;
            break;
        case WOS_TASK_RUNNING:
            out->used++;
            out->running++;
            break;
        case WOS_TASK_TERMINATED:
            out->used++;
            out->terminated++;
            break;
        case WOS_TASK_BLOCKED:
            out->used++;
            out->blocked++;
            break;
        }
    }
    out->created = g_created;
    out->rejected_invalid = g_rejected_invalid;
    out->rejected_no_slot = g_rejected_no_slot;
    out->rejected_alloc = g_rejected_alloc;
    out->rejected_bind = g_rejected_bind;
    out->queued = g_rq_count;
    out->yields = g_yields;
    out->blocks = g_blocks;
    out->switches = g_switches;
    out->switch_violations = g_switch_violations;
    out->exited = g_exited;
    out->reaped = g_reaped;
    out->canary_failures = g_canary_failures;
    out->stack_bytes = g_stack_bytes;
    out->preempt_decisions = g_preempt_decisions;
    out->service_decisions = g_service_decisions;
    out->preempt_skipped_no_ready = g_preempt_skipped_no_ready;
    out->preempt_skipped_bootstrap = g_preempt_skipped_bootstrap;
    out->preempt_bad_state = g_preempt_bad_state;
    out->preempt_bad_context = g_preempt_bad_context;
    out->preempt_block_overflow = g_preempt_block_overflow;
    out->preempt_unblock_underflow = g_preempt_unblock_underflow;
    out->preempt_enable_rejected = g_preempt_enable_rejected;
    out->preempt_depth = g_preempt_disable;
    out->preemptions = task_preempt_switch_count;
    out->service_returns = g_service_returns;
    out->irq_resume_planned = g_irq_resume_planned;
    out->irq_frame_resumes = task_irq_resume_count;
    TASK_RESTORE(flags);
}

int task_get_info(wos_task_id_t id, wos_task_info_t *out)
{
    if (out == 0)
        return 0;

    uint64_t flags = TASK_SAVE();
    const task_slot_t *t = slot_by_id(id);
    if (t == 0) {
        TASK_RESTORE(flags);
        return 0;
    }

    memset(out, 0, sizeof(*out));
    out->id = t->id;
    out->state = t->state;
    for (uint32_t i = 0; i < WOS_TASK_NAME_MAX; i++)
        out->name[i] = t->name[i];
    out->stack_alloc = t->stack_alloc;
    out->stack_top = t->stack_top;
    out->stack_size = t->stack_size;
    out->canary = t->canary;
    out->ctx_kind = t->ctx_kind;
    out->context = t->ctx;

    TASK_RESTORE(flags);
    return 1;
}

int task_reap(void)
{
    if (TASK_IN_ISR())
        return 0;
    /* Hanya bootstrap: saat sebuah task berjalan, stack-nya masih dipakai. */
    if (task_current_id() != 0)
        return 0;
    /* Callback work queue bukan bootstrap: tolak sebelum slot, metadata, atau
     * stack disentuh. Tanpa guard ini callback bisa membebaskan stack task
     * TERMINATED yang belum tentu sudah ditinggalkan CPU. */
    if (kwork_in_callback())
        return 0;

    uint8_t *to_free[WOS_TASK_MAX];
    int nfree = 0;
    /* N8.4.2.2: snapshot kepemilikan process per slot yang di-reap.
     * sizeof(proc_teardown_t) == 40 -> 32*40 = 1280 B, ditambah to_free
     * 256 B; total ~1.5 KiB pada bootstrap stack 16 KiB. */
    proc_teardown_t to_teardown[WOS_TASK_MAX];
    int ntd = 0;

    uint64_t flags = TASK_SAVE();
    for (int i = 0; i < WOS_TASK_MAX; i++) {
        task_slot_t *t = &g_tasks[i];
        if (t->state != WOS_TASK_TERMINATED)
            continue;

        if (!slot_canary_ok(t))
            g_canary_failures++;
        if (t->queued) {
            rq_remove(t->id);
            t->queued = 0;
        }

        uint8_t *alloc = t->stack_alloc;
        uint64_t total = t->stack_alloc_size;
        uint64_t generation = t->generation;
        int retired = t->retired || (generation >= TASK_GENERATION_MAX);
        wos_task_state_t prev_state = t->state;

        memset(t, 0, sizeof(*t));
        t->generation = generation;
        t->retired = retired;
        t->state = WOS_TASK_UNUSED;

        /* Snapshot di dalam region IF=0; tidak ada lookup ulang nanti. */
        if (ntd < WOS_TASK_MAX)
            process_mark_dead_locked((uint32_t)i, prev_state, &to_teardown[ntd++]);

        if (g_stack_bytes >= total)
            g_stack_bytes -= total;
        else
            g_stack_bytes = 0;
        g_reaped++;

        if (alloc != 0 && nfree < WOS_TASK_MAX)
            to_free[nfree++] = alloc;
    }
    TASK_RESTORE(flags);

    /* Heap dan resource process dibebaskan di luar critical section, dari
     * snapshot masing-masing - tepat satu kali per slot. */
    for (int i = 0; i < ntd; i++)
        process_teardown(&to_teardown[i]);
    for (int i = 0; i < nfree; i++)
        TASK_FREE(to_free[i]);

    return nfree;
}

uint32_t task_ready_count(void)
{
    uint64_t flags = TASK_SAVE();
    uint32_t n = g_rq_count;
    TASK_RESTORE(flags);
    return n;
}

/* --- N7.7.2: wait queue dan blocking --- */

static uint32_t g_wq_corruption;
static uint32_t g_wq_retired_use;

#ifdef WOS_HOST_TEST
/* Host test dapat memasang handler agar dapat memeriksa state setelah
 * "panic". Tanpa handler, pelanggaran menghentikan test (loop). */
static void (*g_wq_corrupt_handler)(void);
void task_test_set_wq_corrupt_handler(void (*fn)(void))
{
    g_wq_corrupt_handler = fn;
}
#endif

static void wq_corrupt(const char *why) __attribute__((noreturn));
static void wq_corrupt(const char *why)
{
    (void)why;
    g_wq_corruption++;
#ifdef WOS_HOST_TEST
    if (g_wq_corrupt_handler)
        g_wq_corrupt_handler();
    for (;;) {
    }
#else
    kpanic("invariant wait queue dilanggar");
    __builtin_unreachable();
#endif
}

uint32_t task_waitq_corruption(void)
{
    uint64_t flags = TASK_SAVE();
    uint32_t n = g_wq_corruption;
    TASK_RESTORE(flags);
    return n;
}

uint32_t task_switch_contract_errors(void)
{
    return task_switch_contract_violations;
}

enum { WQ_ST_UNINIT = 0, WQ_ST_ACTIVE = 1, WQ_ST_DEAD = 2 };

static int wq_state(const wos_waitq_t *wq)
{
    if (wq->magic == WOS_WAITQ_MAGIC)
        return WQ_ST_ACTIVE;
    if (wq->magic == WOS_WAITQ_DEAD)
        return WQ_ST_DEAD;
    if (wq->magic == 0)
        return WQ_ST_UNINIT;
    return -1; /* magic asing: objek tidak pernah diinisialisasi dengan benar */
}

static uint8_t slot_mark(const task_slot_t *t)
{
    return (uint8_t)((uint32_t)(t - g_tasks) + 1u);
}

/* Panjang rantai + validasi setiap entri. Dipanggil dengan IF=0.
 * Mengembalikan panjang rantai; memanggil wq_corrupt() bila struktur rusak. */
static uint32_t wq_walk(const wos_waitq_t *wq)
{
    uint32_t seen = 0;
    uint32_t len = 0;
    uint8_t cur = wq->head;
    uint8_t last = 0;

    while (cur != 0) {
        if (cur > WOS_TASK_MAX)
            wq_corrupt("wq_next di luar rentang");
        uint32_t slot = (uint32_t)(cur - 1u);
        uint32_t bit = 1u << slot;
        if (seen & bit)
            wq_corrupt("slot duplikat dalam rantai");
        seen |= bit;

        const task_slot_t *t = &g_tasks[slot];
        if (t->state != WOS_TASK_BLOCKED || t->wq != wq ||
            t->wq_serial != wq->serial)
            wq_corrupt("waiter tidak konsisten");

        last = cur;
        cur = t->wq_next;
        len++;
        if (len > WOS_TASK_MAX)
            wq_corrupt("rantai melebihi kapasitas");
    }

    if (len != wq->count)
        wq_corrupt("count tidak sama dengan panjang rantai");
    if (len == 0 && (wq->tail != 0))
        wq_corrupt("tail tidak konsisten saat kosong");
    /* tail wajib menunjuk waiter terakhir; kalau tidak, append berikutnya akan
     * menautkan dari elemen yang salah dan meninggalkan waiter yatim. */
    if (len != 0 && last != wq->tail)
        wq_corrupt("tail tidak menunjuk waiter terakhir");
    return len;
}

/* 1 = queue aktif dan sehat; 0 = dipensiunkan; korupsi -> wq_corrupt(). */
static int wq_require_active(const wos_waitq_t *wq)
{
    int st = wq_state(wq);
    if (st == WQ_ST_DEAD) {
        g_wq_retired_use++;
        return 0;
    }
    if (st != WQ_ST_ACTIVE)
        wq_corrupt("queue belum diinisialisasi atau magic asing");
    (void)wq_walk(wq);
    return 1;
}

int wos_waitq_init(wos_waitq_t *wq)
{
    if (wq == 0)
        return 0;

    uint64_t flags = TASK_SAVE();
    int st = wq_state(wq);

    if (st == -1)
        wq_corrupt("magic asing pada init");
    if (st == WQ_ST_DEAD) {
        g_wq_retired_use++;
        TASK_RESTORE(flags);
        return 0; /* pensiun permanen */
    }
    if (st == WQ_ST_ACTIVE) {
        if (wq->count != 0) {
            TASK_RESTORE(flags);
            return 0; /* masih ada waiter: tidak boleh di-reset */
        }
        if (wq->serial >= WOS_WAITQ_SERIAL_MAX) {
            /* Serial tidak pernah wrap: queue dipensiunkan. */
            wq->magic = WOS_WAITQ_DEAD;
            wq->head = 0;
            wq->tail = 0;
            wq->count = 0;
            TASK_RESTORE(flags);
            return 0;
        }
        wq->serial++;
        wq->head = 0;
        wq->tail = 0;
        wq->count = 0;
        TASK_RESTORE(flags);
        return 1;
    }

    /* Belum pernah diinisialisasi (zero-initialized). */
    wq->serial = 1;
    wq->head = 0;
    wq->tail = 0;
    wq->count = 0;
    wq->magic = WOS_WAITQ_MAGIC;
    TASK_RESTORE(flags);
    return 1;
}

/* Menautkan waiter di ekor. IF=0. 1 = berhasil, 0 = queue pensiun. */
static int wq_append_locked(task_slot_t *t, wos_waitq_t *wq)
{
    int st = wq_state(wq);
    if (st == WQ_ST_DEAD) {
        g_wq_retired_use++;
        return 0;
    }
    if (st != WQ_ST_ACTIVE)
        wq_corrupt("block pada queue belum diinisialisasi");
    if (wq->count >= WOS_TASK_MAX)
        wq_corrupt("count melebihi kapasitas");
    /* Batas indeks diperiksa SEBELUM g_tasks[] disentuh: tail/head yang rusak
     * harus berhenti di panic, bukan menjadi akses di luar array. */
    if (wq->tail > WOS_TASK_MAX)
        wq_corrupt("tail wait queue di luar rentang");
    if (wq->head > WOS_TASK_MAX)
        wq_corrupt("head wait queue di luar rentang");
    /* Indeks nol hanya sah untuk queue kosong. tail == 0 dengan waiter aktif
     * akan membuat append menimpa head dan meninggalkan waiter yatim; head == 0
     * dengan waiter aktif membuat seluruh rantai tak terjangkau. */
    if (wq->count == 0) {
        if (wq->head != 0 || wq->tail != 0)
            wq_corrupt("queue kosong dengan indeks tidak nol");
    } else if (wq->head == 0 || wq->tail == 0) {
        wq_corrupt("waiter aktif dengan head/tail nol");
    }
    /* Struktur penuh divalidasi sebelum entri baru ditautkan: panjang rantai
     * == count, tanpa duplikat, identitas waiter cocok, dan tail menunjuk
     * waiter terakhir. */
    (void)wq_walk(wq);
    if (t->wq != 0)
        wq_corrupt("task sudah berada di wait queue");

    uint8_t mark = slot_mark(t);
    t->wq = wq;
    t->wq_serial = wq->serial;
    t->wq_next = 0;

    if (wq->tail == 0) {
        wq->head = mark;
    } else {
        g_tasks[wq->tail - 1u].wq_next = mark;
    }
    wq->tail = mark;
    wq->count++;

    /* Publikasi paling akhir: BLOCKED hanya setelah rantai siap. */
    t->state = WOS_TASK_BLOCKED;
    return 1;
}

/* Melepas waiter dari rantai. IF=0. */
static void wq_unlink_locked(wos_waitq_t *wq, task_slot_t *t)
{
    uint8_t want = slot_mark(t);
    uint8_t prev = 0;
    uint8_t cur = wq->head;

    while (cur != 0 && cur != want) {
        /* Validasi sebelum g_tasks[cur - 1u]: wq_next yang rusak tidak boleh
         * menjadi indeks di luar array. cur == 0 tetap berarti akhir rantai. */
        if (cur > WOS_TASK_MAX)
            wq_corrupt("wq_next di luar rentang saat unlink");
        prev = cur;
        cur = g_tasks[cur - 1u].wq_next;
    }
    if (cur == 0)
        wq_corrupt("waiter tidak ditemukan di rantai");
    if (wq->count == 0)
        wq_corrupt("unlink pada queue kosong");

    uint8_t next = g_tasks[cur - 1u].wq_next;
    if (prev == 0)
        wq->head = next;
    else
        g_tasks[prev - 1u].wq_next = next;
    if (wq->tail == cur)
        wq->tail = prev;

    g_tasks[cur - 1u].wq_next = 0;
    wq->count--;
}

/* Unlink + bersihkan metadata + READY. IF=0. t wajib BLOCKED. */
static void wake_locked(task_slot_t *t)
{
    wos_waitq_t *wq = t->wq;
    wos_task_id_t id = t->id;

    if (wq == 0)
        wq_corrupt("BLOCKED tanpa wait queue");
    if (wq_state(wq) != WQ_ST_ACTIVE)
        wq_corrupt("BLOCKED pada queue tidak aktif");
    if (t->wq_serial != wq->serial)
        wq_corrupt("serial wait queue tidak cocok");

    wq_unlink_locked(wq, t);
    t->wq = 0;
    t->wq_serial = 0;
    t->wq_next = 0;

    /* Urutan N7.7.1: unlink -> rq_push -> publikasi READY. */
    if (!rq_push(id))
        wq_corrupt("rq_push gagal saat wake");
    t->state = WOS_TASK_READY;
}

int task_wake(wos_task_id_t id)
{
    uint64_t flags = TASK_SAVE();
    task_slot_t *t = slot_by_id(id);
    if (t == 0 || t->state != WOS_TASK_BLOCKED) {
        TASK_RESTORE(flags);
        return 0; /* ID basi atau wake ganda: no-op sah */
    }
    wake_locked(t);
    TASK_RESTORE(flags);
    return 1;
}

int task_wake_one(wos_waitq_t *wq)
{
    if (wq == 0)
        return 0;

    uint64_t flags = TASK_SAVE();
    if (!wq_require_active(wq) || wq->head == 0) {
        TASK_RESTORE(flags);
        return 0;
    }
    wake_locked(&g_tasks[wq->head - 1u]);
    TASK_RESTORE(flags);
    return 1;
}

int task_wake_all(wos_waitq_t *wq)
{
    if (wq == 0)
        return 0;

    uint64_t flags = TASK_SAVE();
    if (!wq_require_active(wq)) {
        TASK_RESTORE(flags);
        return 0;
    }

    int n = 0;
    while (wq->head != 0) {
        wake_locked(&g_tasks[wq->head - 1u]);
        n++;
    }
    TASK_RESTORE(flags);
    return n;
}

/* Transisi RUNNING -> BLOCKED. IF=0, sudah divalidasi pemanggil. */
static int block_commit_locked(task_slot_t *t, wos_waitq_t *wq)
{
    if (!wq_append_locked(t, wq))
        return 0;
    g_blocks++;
#ifdef WOS_HOST_TEST
    g_test_block_last_id = t->id;
#endif
    return 1;
}

int task_block_on(wos_waitq_t *wq)
{
    if (wq == 0)
        return 0;
    if (TASK_IN_ISR() || g_current == 0 || !TASK_IF_ENABLED())
        return 0;

    uint64_t flags = TASK_SAVE();
    task_slot_t *t = slot_by_id(task_current_id());
    if (t == 0 || t->state != WOS_TASK_RUNNING) {
        TASK_RESTORE(flags);
        return 0;
    }
    if (!block_commit_locked(t, wq)) {
        TASK_RESTORE(flags);
        return 0; /* queue pensiun: tidak pernah tidur */
    }

    ctx_set_coop(t);
#ifndef WOS_HOST_TEST
    g_current = 0; /* identitas dilepas di region IF=0 yang sama */
#endif
    /* IF sengaja tidak dipulihkan: transisi + switch berjalan dengan
     * interrupt mati. Kontrak task_switch_blocked(): masuk IF=0. */
    task_switch_blocked(&t->ctx, &g_bootstrap_ctx);
#ifdef WOS_HOST_TEST
    /* Stub host tidak melakukan switch nyata, jadi IF dipulihkan di sini. */
    TASK_RESTORE(flags);
#endif
    return 1; /* resume: IF=1 */
}

int task_wait_on(wos_waitq_t *wq, int (*pred)(void *), void *arg)
{
    if (wq == 0 || pred == 0)
        return 0;
    if (TASK_IN_ISR() || g_current == 0 || !TASK_IF_ENABLED())
        return 0;

    for (;;) {
        uint64_t flags = TASK_SAVE();
        task_slot_t *t = slot_by_id(task_current_id());
        if (t == 0 || t->state != WOS_TASK_RUNNING) {
            TASK_RESTORE(flags);
            return 0;
        }
        if (pred(arg)) {
            TASK_RESTORE(flags);
            return 1; /* kondisi benar-benar terpenuhi */
        }
        if (!block_commit_locked(t, wq)) {
            TASK_RESTORE(flags);
            return 0;
        }
        ctx_set_coop(t);
#ifndef WOS_HOST_TEST
        g_current = 0; /* identitas dilepas di region IF=0 yang sama */
#endif
        task_switch_blocked(&t->ctx, &g_bootstrap_ctx);
#ifdef WOS_HOST_TEST
        TASK_RESTORE(flags); /* stub host: pulihkan simulasi IF */
#endif
        /* Resume: evaluasi ulang. Wake bukan jaminan kondisi terpenuhi. */
    }
}

#ifndef WOS_HOST_TEST
/* --- N7.7.2 demo/diagnostik: wake dari ISR timer --- */

static volatile uint64_t g_demo_wake_id;
static volatile uint64_t g_demo_wake_tick;
static volatile int g_demo_wake_armed;
static volatile int g_demo_wake_fired;
static volatile uint64_t g_demo_wake_fired_tick;

void task_demo_arm_isr_wake(wos_task_id_t id, uint64_t tick)
{
    uint64_t flags = TASK_SAVE();
    g_demo_wake_id = (uint64_t)id;
    g_demo_wake_tick = tick ? tick : (timer_ticks() + 1);
    g_demo_wake_fired = 0;
    g_demo_wake_armed = 1;
    TASK_RESTORE(flags);
}

void task_demo_isr_tick(void)
{
    if (!g_demo_wake_armed)
        return;
    if (timer_ticks() < g_demo_wake_tick)
        return;

    g_demo_wake_armed = 0;
    /* Wake dari ISR: hanya transisi state, tidak ada context switch. */
    g_demo_wake_fired = task_wake((wos_task_id_t)g_demo_wake_id) ? 1 : -1;
    g_demo_wake_fired_tick = timer_ticks();
}

int task_demo_isr_wake_state(void)
{
    return g_demo_wake_fired;
}

uint64_t task_demo_isr_wake_tick(void)
{
    return g_demo_wake_fired_tick;
}
#endif /* !WOS_HOST_TEST */

/* --- N7.6c.4: antrean event input untuk task --- */

static wos_task_input_t g_inq[WOS_TASK_INPUT_CAPACITY];
static uint32_t g_inq_head; /* indeks tulis */
static uint32_t g_inq_tail; /* indeks baca */
static uint32_t g_inq_count;
static uint32_t g_inq_pushed;
static uint32_t g_inq_delivered;
static uint32_t g_inq_dropped;

void task_input_push(const wos_task_input_t *ev)
{
    if (ev == 0)
        return;

    /* Aman dari ISR: irq_save bersarang hanya menyimpan IF yang sudah 0. */
    uint64_t flags = TASK_SAVE();
    if (g_inq_count >= WOS_TASK_INPUT_CAPACITY) {
        /* Kebijakan overflow: event baru dibuang, event lama dipertahankan. */
        g_inq_dropped++;
        TASK_RESTORE(flags);
        return;
    }
    g_inq[g_inq_head] = *ev;
    g_inq_head = (g_inq_head + 1u) % WOS_TASK_INPUT_CAPACITY;
    g_inq_count++;
    g_inq_pushed++;
    TASK_RESTORE(flags);
}

int task_poll_input(wos_task_input_t *out)
{
    /* Bukan ISR, bukan bootstrap, bukan callback work queue: hanya task. */
    if (out == 0 || TASK_IN_ISR() || g_current == 0)
        return 0;

    uint64_t flags = TASK_SAVE();
    if (g_inq_count == 0) {
        TASK_RESTORE(flags);
        return 0;
    }
    *out = g_inq[g_inq_tail];
    g_inq_tail = (g_inq_tail + 1u) % WOS_TASK_INPUT_CAPACITY;
    g_inq_count--;
    g_inq_delivered++;
    TASK_RESTORE(flags);
    return 1;
}

uint32_t task_input_pending(void)
{
    uint64_t flags = TASK_SAVE();
    uint32_t n = g_inq_count;
    TASK_RESTORE(flags);
    return n;
}

uint32_t task_input_delivered(void)
{
    uint64_t flags = TASK_SAVE();
    uint32_t n = g_inq_delivered;
    TASK_RESTORE(flags);
    return n;
}

uint32_t task_input_dropped(void)
{
    uint64_t flags = TASK_SAVE();
    uint32_t n = g_inq_dropped;
    TASK_RESTORE(flags);
    return n;
}

int task_yield(void)
{
    /* Context switch hanya dari normal context dengan IF=1. */
    if (TASK_IN_ISR() || !TASK_IF_ENABLED())
        return 0;
    if (g_current == 0)
        return 0;

    wos_task_id_t id = task_current_id();
    if (id == 0)
        return 0;

    uint64_t flags = TASK_SAVE();
    task_slot_t *t = slot_by_id(id);
    if (t == 0 || t->state != WOS_TASK_RUNNING) {
        TASK_RESTORE(flags);
        return 0;
    }

    /* Tidak ada task READY lain: no-op yang aman, tanpa switch. */
    if (g_rq_count == 0) {
        TASK_RESTORE(flags);
        return 1;
    }

    /* Pindah ke belakang FIFO. rq_push menolak duplikat lewat flag queued,
     * jadi task tidak mungkin masuk queue dua kali. */
    t->state = WOS_TASK_READY;
    if (!rq_push(id)) {
        t->state = WOS_TASK_RUNNING;
        TASK_RESTORE(flags);
        return 0;
    }
    g_yields++;
    ctx_set_coop(t);

#ifndef WOS_HOST_TEST
    /* N8.2.2: state READY dan g_current=0 adalah satu region atomik dengan
     * switch. IF tetap 0 sampai ekor task_switch menyalakannya di stack
     * bootstrap. */
    g_current = 0;
    g_switches++;
    task_switch(&t->ctx, &g_bootstrap_ctx);
    /* Resume: g_current sudah diset oleh pemilih; IF=1 dari ekor switch. */
#else
    TASK_RESTORE(flags);
#endif
    return 1;
}

/*
 * N8.2.2: menjalankan task yang SUDAH RUNNING, di dalam critical section yang
 * sama dengan pemilihan task (W0 dihapus).
 *
 * Precondition (dijamin pemanggil, IF=0):
 *   t != 0, t->state == WOS_TASK_RUNNING, t->queued == 0,
 *   g_current == t->id, flags == TASK_SAVE() dari CS yang sama.
 *
 * Kernel kembali hanya setelah task meninggalkan CPU (block/exit); host
 * kembali segera karena stub task_switch tidak berpindah context.
 * Memulihkan IF tepat satu kali, setelah kontrol aman di bootstrap.
 */
static int task_start_locked(task_slot_t *t, uint64_t flags)
{
#ifndef WOS_HOST_TEST
    if (TASK_IF_ENABLED())
        kpanic("task_start_locked dengan IF=1");

    g_switches++;
    if (t->ctx_kind == WOS_CTX_IRQ) {
        if (!ctx_irq_valid(t))
            kpanic("task_start_locked: frame IRQ tidak valid");
        task_switch_irq_from_coop(&g_bootstrap_ctx, t->irq_rsp, t->ctx.cr3);
    } else {
        task_switch(&g_bootstrap_ctx, &t->ctx);
    }

    /* Bootstrap kembali: bila ini layanan, catat return yang sebenarnya. */
    if (g_service_pending) {
        g_service_pending = 0;
        g_service_returns = sat_inc(g_service_returns);
    }

    /* Kontrol kembali di bootstrap: task sudah meninggalkan CPU. */
    if (g_current != 0)
        kpanic("task_start_locked: g_current tidak dibersihkan task");
    if (t->state == WOS_TASK_RUNNING)
        kpanic("task_start_locked: task masih RUNNING setelah switch");
#else
    /* Host: stub no-op. Task tetap RUNNING dan g_current tetap id sampai
     * task_test_end_run(), sama seperti perilaku lama. */
    task_switch(&g_bootstrap_ctx, &t->ctx);
#endif

    g_service_ticks = 0;
    g_service_due = 0;
    TASK_RESTORE(flags);
    return 1;
}

int task_dispatch(void)
{
    if (TASK_IN_ISR() || !TASK_IF_ENABLED())
        return 0;
    if (g_current != 0)
        return 0; /* dispatch hanya dari bootstrap */
    /* Callback work queue bukan bootstrap: menolak di sini berarti tidak ada
     * dequeue, tidak ada perubahan state, dan tidak ada context switch. */
    if (kwork_in_callback())
        return 0;

    /* Satu critical section: pilih, tandai RUNNING, set identitas, lalu
     * switch. Tidak ada TASK_RESTORE di antaranya (menutup W0). */
    uint64_t flags = TASK_SAVE();
    wos_task_id_t id = rq_pop();
    if (id == 0) {
        TASK_RESTORE(flags);
        return 0; /* tidak ada task READY: kontrol tetap di bootstrap */
    }

    task_slot_t *t = slot_by_id(id);
    if (t == 0) {
        /* rq_pop() hanya mengembalikan slot valid; jaga agar tidak ada task
         * RUNNING yatim bila invariant dilanggar. */
        TASK_RESTORE(flags);
        return 0;
    }

    g_current = id;
    g_quantum_left = WOS_PREEMPT_QUANTUM_TICKS;
    t->preempt_count = 0;

    int ran = task_start_locked(t, flags);

    /* Task berakhir: reap sekarang, masih di bootstrap context. */
    flags = TASK_SAVE();
    t = slot_by_id(id);
    int terminated = (t != 0 && t->state == WOS_TASK_TERMINATED) ? 1 : 0;
    TASK_RESTORE(flags);
    if (terminated)
        task_reap();

    return ran;
}

/* --- N8.2.2: akuntansi quantum dan keputusan preemption --- */

void task_tick(void)
{
    /* Dipanggil handler timer (IF=0). Hanya counter/flag: tidak menyentuh
     * state task, ready queue, atau context switch. */
    if (g_quantum_left > 0)
        g_quantum_left--;

    /* Saturasi: counter berhenti di ambang, tidak pernah wrap. */
    if (g_service_ticks < WOS_BOOTSTRAP_SERVICE_TICKS)
        g_service_ticks++;
    if (g_service_ticks >= WOS_BOOTSTRAP_SERVICE_TICKS)
        g_service_due = 1;

    /* N8.2.4.3: catat task yang benar-benar berjalan pada tick ini. Bootstrap
     * (g_current == 0) tidak dicatat; duplikat berurutan dibuang. */
    if (g_handoff_record) {
        wos_task_id_t cur = g_current;
        if (cur != 0) {
            uint32_t n = g_handoff_count;
            wos_task_id_t last =
                (n == 0)
                    ? 0
                    : g_handoff[(g_handoff_head + WOS_HANDOFF_RING - 1u) %
                                WOS_HANDOFF_RING];
            if (last != cur) {
                g_handoff[g_handoff_head] = cur;
                g_handoff_head = (g_handoff_head + 1u) % WOS_HANDOFF_RING;
                if (n < WOS_HANDOFF_RING)
                    g_handoff_count = n + 1u;
            }
        }
    }
}

void task_handoff_record_start(void)
{
    uint64_t flags = TASK_SAVE();
    g_handoff_head = 0;
    g_handoff_count = 0;
    g_handoff_record = 1;
    TASK_RESTORE(flags);
}

void task_handoff_record_stop(void)
{
    uint64_t flags = TASK_SAVE();
    g_handoff_record = 0;
    TASK_RESTORE(flags);
}

uint32_t task_handoff_count(void)
{
    return g_handoff_count;
}

wos_task_id_t task_handoff_at(uint32_t index)
{
    if (index >= g_handoff_count)
        return 0;
    uint32_t start = (g_handoff_head + WOS_HANDOFF_RING - g_handoff_count) %
                     WOS_HANDOFF_RING;
    return g_handoff[(start + index) % WOS_HANDOFF_RING];
}

int task_preempt_prepare(wos_preempt_plan_t *plan)
{
    if (plan == 0)
        return 0;
    /* Kontrak: hanya dari epilog IRQ, IF=0. */
    if (TASK_IF_ENABLED()) {
        g_preempt_bad_context = sat_inc(g_preempt_bad_context);
        return 0;
    }
    /* Preemption hanya aktif setelah demo/layanan mengizinkannya. */
    if (!g_preempt_enabled)
        return 0;

    if (g_current == 0) {
        /* Bootstrap sedang berjalan: sudah terlayani. */
        g_preempt_skipped_bootstrap = sat_inc(g_preempt_skipped_bootstrap);
        g_service_ticks = 0;
        g_service_due = 0;
        return 0;
    }

    if (g_preempt_disable != 0)
        return 0; /* due tetap sticky; dicoba lagi setelah region selesai */

    task_slot_t *cur = slot_by_id(g_current);
    if (cur == 0 || cur->state != WOS_TASK_RUNNING) {
        g_preempt_bad_state = sat_inc(g_preempt_bad_state);
        return 0;
    }

    /* 1) Layanan bootstrap: deadline waktu, mendahului round-robin. Task yang
     *    berjalan tetap masuk TAIL, jadi FIFO tidak berubah. */
    if (g_service_due) {
        /* N8.4.3.4.2: target layanan adalah bootstrap; root-nya wajib sah
         * SEBELUM state dikomit. */
        if (g_bootstrap_ctx.cr3 == 0) {
            g_preempt_bad_context = sat_inc(g_preempt_bad_context);
            g_service_ticks = 0;
            g_service_due = 0;
            return 0;
        }
        cur->state = WOS_TASK_READY;
        if (!rq_push(cur->id)) {
            cur->state = WOS_TASK_RUNNING;
            return 0;
        }
        /* Frame cur akan disimpan epilog tepat setelah prepare kembali;
         * kosongkan pointer lama supaya tidak pernah terlihat valid. */
        cur->ctx_kind = WOS_CTX_IRQ;
        cur->irq_rsp = 0;
        g_current = 0;
        plan->save_frame = &cur->irq_rsp;
        plan->to_ctx = &g_bootstrap_ctx;
        plan->to_frame = 0;
        plan->kind = WOS_CTX_COOP;
        plan->to_cr3 = g_bootstrap_ctx.cr3; /* == root kernel */
        g_service_decisions = sat_inc(g_service_decisions);
#ifndef WOS_HOST_TEST
        g_service_pending = 1;
#endif
        g_service_ticks = 0;
        g_service_due = 0;
        return 1;
    }

    /* 2) Round-robin: hanya ketika quantum habis. */
    if (g_quantum_left != 0)
        return 0;

    wos_task_id_t next_id = rq_pop();
    if (next_id == 0) {
        g_preempt_skipped_no_ready = sat_inc(g_preempt_skipped_no_ready);
        g_quantum_left = WOS_PREEMPT_QUANTUM_TICKS;
        return 0;
    }

    task_slot_t *next = slot_by_id(next_id);
    if (next == 0) {
        g_preempt_bad_state = sat_inc(g_preempt_bad_state);
        g_quantum_left = WOS_PREEMPT_QUANTUM_TICKS;
        return 0;
    }

    /* Validasi sebelum commit: frame IRQ target harus berada di stack-nya,
     * dan root address space target harus sah. Root diambil dari context
     * kooperatif task tujuan, bukan dari task yang diinterupsi. */
    if ((next->ctx_kind == WOS_CTX_IRQ && !ctx_irq_valid(next)) ||
        next->ctx.cr3 == 0) {
        next->state = WOS_TASK_READY;
        (void)rq_push(next_id);
        g_preempt_bad_state = sat_inc(g_preempt_bad_state);
        g_quantum_left = WOS_PREEMPT_QUANTUM_TICKS;
        return 0;
    }

    cur->state = WOS_TASK_READY;
    if (!rq_push(cur->id)) {
        /* Tidak mungkin: satu entri baru saja di-pop. */
        cur->state = WOS_TASK_RUNNING;
        next->state = WOS_TASK_READY;
        (void)rq_push(next_id);
        g_quantum_left = WOS_PREEMPT_QUANTUM_TICKS;
        return 0;
    }

    /* Frame cur akan disimpan epilog tepat setelah prepare kembali. */
    cur->ctx_kind = WOS_CTX_IRQ;
    cur->irq_rsp = 0;
    g_current = next_id;
    g_quantum_left = WOS_PREEMPT_QUANTUM_TICKS;
    if (next->preempt_count < 0xFFFFFFFFu)
        next->preempt_count++;

    plan->save_frame = &cur->irq_rsp;
    plan->to_ctx = (next->ctx_kind == WOS_CTX_IRQ) ? 0 : &next->ctx;
    plan->to_frame = (next->ctx_kind == WOS_CTX_IRQ) ? next->irq_rsp : 0;
    plan->kind = next->ctx_kind;
    /* Root diambil dari context kooperatif task tujuan untuk kedua jenis
     * transisi: frame interrupt tidak menyimpan root, dan root sebuah task
     * tidak berubah antara context COOP dan IRQ. Untuk kind == COOP ini
     * berarti to_cr3 == to_ctx->cr3 secara konstruksi. */
    plan->to_cr3 = next->ctx.cr3;
    if (next->ctx_kind == WOS_CTX_IRQ)
        g_irq_resume_planned = sat_inc(g_irq_resume_planned);

    g_preempt_decisions = sat_inc(g_preempt_decisions);
    return 1;
}

void task_preempt_enable(void)
{
    /* Kontrak: hanya dari bootstrap. Task yang mengaktifkan preemption untuk
     * dirinya sendiri (atau ISR yang melakukannya) ditolak tanpa mengubah
     * state apa pun. */
    if (TASK_IN_ISR() || g_current != 0) {
        g_preempt_enable_rejected = sat_inc(g_preempt_enable_rejected);
        return;
    }
    /* Idempoten: panggilan berulang tidak mereset akuntansi layanan. */
    if (g_preempt_enabled)
        return;

    uint64_t flags = TASK_SAVE();
    g_preempt_enabled = 1;
    g_service_ticks = 0;
    g_service_due = 0;
    TASK_RESTORE(flags);
}

void task_preempt_block(void)
{
    uint64_t flags = TASK_SAVE();
    if (g_preempt_disable == 0xFFFFFFFFu) {
        g_preempt_block_overflow = sat_inc(g_preempt_block_overflow);
    } else {
        g_preempt_disable++;
    }
    TASK_RESTORE(flags);
}

void task_preempt_unblock(void)
{
    uint64_t flags = TASK_SAVE();
    if (g_preempt_disable == 0) {
        g_preempt_unblock_underflow = sat_inc(g_preempt_unblock_underflow);
    } else {
        g_preempt_disable--;
    }
    TASK_RESTORE(flags);
}

uint32_t task_preempt_depth(void)
{
    return g_preempt_disable;
}

int task_preempt_enabled(void)
{
    return g_preempt_enabled;
}

#ifndef WOS_HOST_TEST
/* Trampoline masuk task. Dipanggil lewat jmp dari task_switch dengan
 * rsp % 16 == 8 (state pasca-call) dan rdi = context task. */
void task_entry_trampoline_body(void *context)
{
    wos_task_id_t id = task_current_id();
    task_slot_t *t = slot_by_id(id);
    if (t == 0 || t->entry == 0)
        kpanic("trampoline task tanpa task aktif");

    t->entry(context);
    task_exit();
}

void task_switch_guard_observe(void)
{
    /* Dipanggil dari ISR: bila guard masih 1, ada interrupt yang masuk di
     * tengah context switch — seharusnya tidak mungkin. */
    if (task_switch_guard != 0)
        g_switch_violations++;
}

void task_exit(void)
{
    wos_task_id_t id = task_current_id();
    if (id == 0 || TASK_IN_ISR() || !irq_interrupts_enabled())
        kpanic("task_exit dari konteks tidak valid");

    task_slot_t *t = slot_by_id(id);
    if (t == 0)
        kpanic("task_exit tanpa slot valid");

    uint64_t flags = TASK_SAVE();
    t->state = WOS_TASK_TERMINATED;
    /*
     * N8.4.2.2: transisi process ACTIVE -> EXITING terjadi di region IF=0 yang
     * sama, sehingga tidak ada observer yang dapat melihat process EXITING
     * sementara task masih RUNNING. Hook diletakkan di sini - bukan di
     * process_exit() - supaya tetap berjalan bila task_exit() dipanggil
     * langsung; dalam hal itu exit_status tetap 0 (nilai awal record).
     */
    process_mark_exiting_locked((uint32_t)(t - g_tasks));
    ctx_set_coop(t);
    g_current = 0; /* N8.2.2: identitas dilepas di region IF=0 yang sama */
    g_exited++;
    (void)flags; /* noreturn: IF tidak pernah dipulihkan di jalur ini */

    /* Stack TIDAK dibebaskan di sini: CPU masih memakainya. Bootstrap yang
     * melakukan reclamation setelah perpindahan selesai. */
    g_switches++;
    task_switch(&t->ctx, &g_bootstrap_ctx);

    kpanic("task_exit kembali dari context switch");
    __builtin_unreachable();
}

int task_run_once(wos_task_id_t id)
{
    if (TASK_IN_ISR() || !TASK_IF_ENABLED())
        return 0;
    if (g_current != 0)
        return 0; /* tidak ada task bersarang */
    /* Callback work queue tidak boleh menjalankan task: tolak sebelum state
     * atau queue disentuh. */
    if (kwork_in_callback())
        return 0;

    /* Satu critical section dari validasi sampai switch (menutup W0). */
    uint64_t flags = TASK_SAVE();
    task_slot_t *t = slot_by_id(id);
    if (t == 0 ||
        (t->state != WOS_TASK_READY && t->state != WOS_TASK_RUNNING)) {
        TASK_RESTORE(flags);
        return 0;
    }
    /* rq_pop() sudah menandai RUNNING; jalur langsung (self-test) menandai di
     * sini. Task yang dijalankan tidak boleh tertinggal di ready queue. */
    if (t->queued) {
        rq_remove(id);
        t->queued = 0;
    }
    t->state = WOS_TASK_RUNNING;
    g_current = id;
    g_quantum_left = WOS_PREEMPT_QUANTUM_TICKS;
    t->preempt_count = 0;

#ifdef WOS_FAULT_SWITCH_WINDOW
    /* Uji detektor V01: buka jendela dengan IF=1 di tengah jalur switch.
     * Preemption diblokir selama jendela supaya task yang sudah RUNNING tidak
     * di-preempt dari stack bootstrap (H2). */
    task_preempt_block();
    task_switch_guard = 1;
    uint64_t t0 = timer_ticks();
    __asm__ volatile("sti");
    while (timer_ticks() == t0)
        __asm__ volatile("pause");
    __asm__ volatile("cli");
    task_switch_guard = 0;
    task_preempt_unblock();
#endif

    return task_start_locked(t, flags);
}

/* --- uji runtime: task benar-benar berjalan di stack sendiri --- */

typedef struct {
    const void *expected;
    uintptr_t stack_mark;
    uint64_t call_rsp; /* rsp saat entry memanggil fungsi C (uji V04) */
    int ctx_ok;
    int calls;
    int helper_ok;
    int if_enabled;    /* IF di dalam task (uji V02) */
} task_probe_t;

__attribute__((noinline)) static int task_probe_helper(int v)
{
    return v * 2;
}

static void task_probe_entry(void *context)
{
    task_probe_t *p = (task_probe_t *)context;
    volatile uint64_t local = 0;

    p->stack_mark = (uintptr_t)&local;
    p->call_rsp = task_probe_rsp();
    p->ctx_ok = (context == p->expected) ? 1 : 0;
    p->if_enabled = irq_interrupts_enabled() ? 1 : 0;
    p->calls++;
    p->helper_ok = (task_probe_helper(21) == 42) ? 1 : 0;
}

/* --- F03: task yang dijalankan lewat run_once dapat memanggil task_yield()
 * dan benar-benar berpindah, lalu dilanjutkan oleh dispatcher --- */

typedef struct {
    int calls;
    int yield_ok;
    int resumed;
} task_yield_probe_t;

static void task_yield_probe_entry(void *context)
{
    task_yield_probe_t *p = (task_yield_probe_t *)context;

    p->calls++;
    if (p->calls == 1) {
        p->yield_ok = task_yield();
        p->resumed = 1; /* dieksekusi setelah dijadwalkan kembali */
    }
}

static void task_companion_entry(void *context)
{
    int *calls = (int *)context;
    (*calls)++;
}

static int task_selftest_yield(void)
{
    task_yield_probe_t probe;
    int companion_calls = 0;
    int ok = 1;

    memset(&probe, 0, sizeof(probe));

    wos_task_id_t a = task_create("y-probe", task_yield_probe_entry, &probe,
                                  WOS_TASK_STACK_MIN);
    wos_task_id_t b = task_create("y-comp", task_companion_entry,
                                  &companion_calls, WOS_TASK_STACK_MIN);
    if (a == 0 || b == 0)
        return 0;

    /* Slice pertama dimulai lewat jalur langsung (self-test): task harus
     * dilepas dari queue, lalu yield harus benar-benar berpindah. */
    if (!task_run_once(a))
        ok = 0;

    wos_task_info_t info;
    if (!task_get_info(a, &info) || info.state != WOS_TASK_READY)
        ok = 0;
    /* yield_ok baru terisi ketika task dilanjutkan; di titik ini cukup
     * dipastikan task kembali READY dan benar-benar mengantre lagi. */
    if (probe.calls != 1)
        ok = 0;
    if (task_ready_count() != 2) /* companion + probe yang mengantre lagi */
        ok = 0;
    if (task_check_invariants() != 0)
        ok = 0;

    /* Bootstrap menguras queue: companion lalu probe (melanjutkan yield). */
    if (!task_dispatch())
        ok = 0;
    if (!task_dispatch())
        ok = 0;

    /* Entry tidak dijalankan ulang: eksekusi melanjutkan tepat setelah
     * task_yield(), jadi calls tetap 1 dan resumed menandai lanjutannya. */
    if (companion_calls != 1 || probe.calls != 1 || probe.resumed != 1 ||
        probe.yield_ok != 1)
        ok = 0;
    if (task_ready_count() != 0)
        ok = 0;
    if (task_check_invariants() != 0)
        ok = 0;

    return ok;
}

int task_selftest(void)
{
    memset(&g_runtime, 0, sizeof(g_runtime));

    if (TASK_IN_ISR() || !irq_interrupts_enabled())
        return 0;
    if (task_current_id() != 0)
        return 0;

    g_runtime.ran = 1;

    volatile uint64_t boot_local = 0xC0FFEE;
    g_runtime.boot_stack_addr = (uint64_t)(uintptr_t)&boot_local;

    int all_ok = 1;

    /* C01: nilai callee-saved bootstrap harus selamat melewati context switch.
     * Task memakai register yang sama dengan nilai berbeda; bila switch tidak
     * memulihkannya, nilai di bawah berubah. */
    register uint64_t cs12 __asm__("r12") = 0x1212121212121212ull;
    register uint64_t cs13 __asm__("r13") = 0x1313131313131313ull;
    register uint64_t cs14 __asm__("r14") = 0x1414141414141414ull;
    register uint64_t cs15 __asm__("r15") = 0x1515151515151515ull;
    __asm__ volatile("" : "+r"(cs12), "+r"(cs13), "+r"(cs14), "+r"(cs15));

    for (int round = 0; round < 2; round++) {
        task_probe_t probe;
        memset(&probe, 0, sizeof(probe));
        probe.expected = &probe;

        wos_task_id_t id = task_create("selftest", task_probe_entry, &probe,
                                       WOS_TASK_STACK_MIN);
        if (id == 0) {
            all_ok = 0;
            break;
        }

        wos_task_info_t info;
        if (!task_get_info(id, &info)) {
            all_ok = 0;
            break;
        }

        if (!task_run_once(id)) {
            all_ok = 0;
            break;
        }
        g_runtime.runs++;

        /* Kontrol kembali di bootstrap. */
        wos_task_stats_t st;
        task_get_stats(&st);
        g_runtime.stack_bytes_at_exit = st.stack_bytes;

        wos_task_info_t after;
        int have_after = task_get_info(id, &after);
        g_runtime.state_terminated =
            (have_after && after.state == WOS_TASK_TERMINATED) ? 1 : 0;
        g_runtime.canary_ok = task_stack_ok(id) ? 1 : 0;
        g_runtime.ctx_ok = probe.ctx_ok;
        g_runtime.task_if_enabled = probe.if_enabled;
        g_runtime.entry_call_rsp = probe.call_rsp;
        g_runtime.trampoline_rsp = task_trampoline_rsp;
        g_runtime.bootstrap_if_after = irq_interrupts_enabled() ? 1 : 0;
        g_runtime.task_stack_addr = (uint64_t)probe.stack_mark;
        g_runtime.in_task_stack =
            (probe.stack_mark >=
                 (uintptr_t)info.stack_alloc + WOS_TASK_CANARY_BYTES &&
             probe.stack_mark < (uintptr_t)info.stack_top)
                ? 1
                : 0;
        g_runtime.boot_intact =
            (boot_local == 0xC0FFEE &&
             probe.stack_mark != g_runtime.boot_stack_addr)
                ? 1
                : 0;

        if (probe.calls != 1 || probe.ctx_ok != 1 || probe.helper_ok != 1 ||
            g_runtime.state_terminated != 1 || g_runtime.canary_ok != 1 ||
            g_runtime.in_task_stack != 1 || g_runtime.boot_intact != 1 ||
            probe.if_enabled != 1 || g_runtime.bootstrap_if_after != 1 ||
            (probe.call_rsp % 16) != 8 ||
            (task_trampoline_rsp % 16) != 8 ||
            g_runtime.stack_bytes_at_exit <
                (uint64_t)WOS_TASK_CANARY_BYTES + WOS_TASK_STACK_MIN)
            all_ok = 0;

        int freed = task_reap();
        if (freed != 1)
            all_ok = 0;
        g_runtime.reaped += freed;

        /* Slot dapat dipakai ulang, tetapi ID lama tidak boleh hidup lagi. */
        wos_task_id_t again = task_create("selftest", task_probe_entry, &probe,
                                          WOS_TASK_STACK_MIN);
        if (again == 0 || again == id) {
            all_ok = 0;
        } else {
            g_runtime.id_changed = 1;
            if (!task_release(again))
                all_ok = 0;
        }
    }

    __asm__ volatile("" : "+r"(cs12), "+r"(cs13), "+r"(cs14), "+r"(cs15));
    int callee_ok = (cs12 == 0x1212121212121212ull &&
                     cs13 == 0x1313131313131313ull &&
                     cs14 == 0x1414141414141414ull &&
                     cs15 == 0x1515151515151515ull)
                        ? 1
                        : 0;
    g_runtime.callee_saved_ok = callee_ok;
    if (!callee_ok)
        all_ok = 0;

    /* F03: yield dari task yang dimulai lewat run_once. */
    g_runtime.yield_test_ok = task_selftest_yield() ? 1 : 0;
    if (!g_runtime.yield_test_ok)
        all_ok = 0;

    g_runtime.switches = g_switches;
    g_runtime.switch_violations = g_switch_violations;

    g_runtime.ok = all_ok;
    return all_ok;
}
#endif /* !WOS_HOST_TEST */

#ifdef WOS_HOST_TEST
static int g_test_block_stay;

void task_test_set_block_stub(int stay)
{
    g_test_block_stay = stay;
}

/* Host tidak menjalankan assembly. Stub ini hanya agar jalur penolakan
 * task_run_once() dapat diuji; pemanggilan yang lolos validasi tidak boleh
 * terjadi di test. */
void task_switch(wos_task_context_t *from, const wos_task_context_t *to)
{
    (void)from;
    (void)to;
}

/*
 * Stub N7.7.2. Host tidak dapat berpindah context, jadi stub ini
 * MENSIMULASIKAN apa yang dilakukan bootstrap: task yang baru saja block
 * langsung "dibangunkan" dan dikembalikan sebagai RUNNING. Ini hanya untuk
 * menguji bookkeeping dan loop task_wait_on(); perilaku assembly, IF, dan
 * urutan dispatch nyata hanya dibuktikan di QEMU.
 */
void task_switch_blocked(wos_task_context_t *from,
                         const wos_task_context_t *to)
{
    (void)from;
    (void)to;

    if (g_test_block_stay)
        return; /* biarkan BLOCKED; test akan wake sendiri */

    task_slot_t *t = slot_by_id(g_test_block_last_id);
    g_test_block_last_id = 0;
    if (t == 0 || t->state != WOS_TASK_BLOCKED)
        return;

    wos_waitq_t *wq = t->wq;
    if (wq != 0 && wq->magic == WOS_WAITQ_MAGIC) {
        wq_unlink_locked(wq, t);
        t->wq = 0;
        t->wq_serial = 0;
        t->wq_next = 0;
    }
    t->state = WOS_TASK_RUNNING;
}

int task_run_once(wos_task_id_t id)
{
    if (TASK_IN_ISR() || !TASK_IF_ENABLED())
        return 0;
    if (g_current != 0)
        return 0;
    if (kwork_in_callback())
        return 0;

    uint64_t flags = TASK_SAVE();
    task_slot_t *t = slot_by_id(id);
    if (t == 0 ||
        (t->state != WOS_TASK_READY && t->state != WOS_TASK_RUNNING)) {
        TASK_RESTORE(flags);
        return 0;
    }
    /* Bookkeeping sama dengan build kernel; host tidak melakukan switch. */
    if (t->queued) {
        rq_remove(id);
        t->queued = 0;
    }
    t->state = WOS_TASK_RUNNING;
    g_current = id;
    g_quantum_left = WOS_PREEMPT_QUANTUM_TICKS;
    t->preempt_count = 0;
    return task_start_locked(t, flags);
}

/* Mendekatkan generation sebuah slot ke batas atas tanpa iterasi miliaran
 * kali. Hanya untuk host test. */
int task_test_set_generation(uint32_t slot, uint64_t generation)
{
    if (slot >= WOS_TASK_MAX || generation > TASK_GENERATION_MAX)
        return 0;
    g_tasks[slot].generation = generation;
    return 1;
}

/* Menjadikan task RUNNING dan menandai seolah sedang dieksekusi, supaya
 * task_yield() dan ready queue dapat diuji di host tanpa context switch. */
int task_test_begin_run(wos_task_id_t id)
{
    uint64_t flags = TASK_SAVE();
    task_slot_t *t = slot_by_id(id);
    if (t == 0 ||
        (t->state != WOS_TASK_READY && t->state != WOS_TASK_RUNNING)) {
        TASK_RESTORE(flags);
        return 0;
    }
    if (t->queued) {
        rq_remove(id);
        t->queued = 0;
    }
    t->state = WOS_TASK_RUNNING;
    g_current = id;
    g_quantum_left = WOS_PREEMPT_QUANTUM_TICKS;
    TASK_RESTORE(flags);
    return 1;
}

void task_test_end_run(void)
{
    g_current = 0;
}

wos_task_id_t task_test_queue_pop(void)
{
    uint64_t flags = TASK_SAVE();
    wos_task_id_t id = rq_pop();
    TASK_RESTORE(flags);
    return id;
}

uint32_t task_test_queue_count(void)
{
    return task_ready_count();
}

int task_test_mark_terminated(wos_task_id_t id)
{
    task_slot_t *t = slot_by_id(id);
    if (t == 0 || t->state == WOS_TASK_UNUSED)
        return 0;
    /* N8.4.2.2: helper ini mensimulasikan task_exit(), jadi hook process
     * harus ikut berjalan agar invarian I4 (TERMINATED <-> EXITING) tetap
     * dapat diperiksa setelahnya. */
    uint64_t flags = TASK_SAVE();
    t->state = WOS_TASK_TERMINATED;
    process_mark_exiting_locked((uint32_t)(t - g_tasks));
    TASK_RESTORE(flags);
    return 1;
}

wos_task_id_t task_test_current_raw(void)
{
    return g_current;
}

uint32_t task_test_quantum_left(void)
{
    return g_quantum_left;
}

uint32_t task_test_service_ticks(void)
{
    return g_service_ticks;
}

int task_test_service_due(void)
{
    return g_service_due;
}

void task_test_set_preempt_depth(uint32_t depth)
{
    g_preempt_disable = depth;
}

uint64_t task_test_get_irq_rsp(wos_task_id_t id)
{
    task_slot_t *t = slot_by_id(id);
    return t ? t->irq_rsp : 0;
}

int task_test_corrupt_canary(wos_task_id_t id)
{
    task_slot_t *t = slot_by_id(id);
    if (t == 0 || t->stack_alloc == 0)
        return 0;
    ((uint64_t *)(void *)t->stack_alloc)[0] ^= 0xFFFFFFFFFFFFFFFFull;
    return 1;
}

int task_test_set_irq_rsp(wos_task_id_t id, uint64_t rsp)
{
    task_slot_t *t = slot_by_id(id);
    if (t == 0)
        return 0;
    t->irq_rsp = rsp;
    return 1;
}

int task_test_irq_frame_valid(wos_task_id_t id)
{
    return ctx_irq_valid(slot_by_id(id));
}

int task_test_set_context_cr3(wos_task_id_t id, uint64_t cr3)
{
    task_slot_t *t = slot_by_id(id);
    if (t == 0)
        return 0;
    t->ctx.cr3 = cr3;
    return 1;
}

int task_test_set_ctx_kind(wos_task_id_t id, uint32_t kind)
{
    task_slot_t *t = slot_by_id(id);
    if (t == 0 || kind > WOS_CTX_IRQ)
        return 0;
    t->ctx_kind = kind;
    return 1;
}

void task_test_reset(void)
{
    memset(g_tasks, 0, sizeof(g_tasks));
    process_test_reset();
    rq_reset();
    g_yields = 0;
    g_ready = 0;
    g_created = 0;
    g_rejected_invalid = 0;
    g_rejected_no_slot = 0;
    g_rejected_alloc = 0;
    g_stack_bytes = 0;
    g_exited = 0;
    g_reaped = 0;
    g_canary_failures = 0;
    g_switches = 0;
    g_switch_violations = 0;
    g_current = 0;
    g_quantum_left = 0;
    g_service_ticks = 0;
    g_service_due = 0;
    g_preempt_disable = 0;
    g_preempt_decisions = 0;
    g_service_decisions = 0;
    g_preempt_skipped_no_ready = 0;
    g_preempt_skipped_bootstrap = 0;
    g_preempt_bad_state = 0;
    g_preempt_bad_context = 0;
    g_preempt_block_overflow = 0;
    g_preempt_unblock_underflow = 0;
    g_preempt_enable_rejected = 0;
    g_service_returns = 0;
    g_irq_resume_planned = 0;
    g_preempt_enabled = 0;
    g_service_pending = 0;
    g_handoff_record = 0;
    g_handoff_head = 0;
    g_handoff_count = 0;
    task_irq_resume_count = 0;
    task_preempt_switch_count = 0;
    g_inq_head = 0;
    g_inq_tail = 0;
    g_inq_count = 0;
    g_inq_pushed = 0;
    g_inq_delivered = 0;
    g_inq_dropped = 0;
    memset(g_inq, 0, sizeof(g_inq));
    g_wq_corruption = 0;
    g_wq_retired_use = 0;
    g_test_block_stay = 0;
    memset(&g_bootstrap_ctx, 0, sizeof(g_bootstrap_ctx));
    memset(&g_runtime, 0, sizeof(g_runtime));
}
#endif
