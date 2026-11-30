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
#include "wos/task.h"

#include "wos/kwork.h"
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
_Static_assert(sizeof(wos_task_context_t) == 80, "konteks task harus 80 byte");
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

    wos_task_context_t ctx;
} task_slot_t;

static task_slot_t g_tasks[WOS_TASK_MAX];
static int g_ready;

static uint64_t g_created;
static uint64_t g_rejected_invalid;
static uint64_t g_rejected_no_slot;
static uint64_t g_rejected_alloc;
static uint64_t g_stack_bytes;

/* --- context switch (N7.6b.2) --- */
static wos_task_context_t g_bootstrap_ctx; /* context permanen bootstrap */
static int g_in_task;                      /* 1 saat menjalankan task */
static uint64_t g_exited;
static uint64_t g_reaped;
static uint64_t g_canary_failures;
static uint32_t g_switches;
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

    *(uint64_t *)(uintptr_t)(t->stack_top - 8) = 0;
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

    memset(g_tasks, 0, sizeof(g_tasks));
    rq_reset();
    g_yields = 0;
    g_created = 0;
    g_rejected_invalid = 0;
    g_rejected_no_slot = 0;
    g_rejected_alloc = 0;
    g_stack_bytes = 0;
    g_ready = 1;

    TASK_RESTORE(flags);
    return 1;
}

wos_task_id_t task_create(const char *name, wos_task_entry_t entry,
                          void *context, uint32_t stack_size)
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

    /* Publikasi paling akhir: state berubah dari UNUSED ke READY hanya setelah
     * seluruh field, canary, dan entri queue siap. */
    t->state = WOS_TASK_READY;
    g_created++;
    g_stack_bytes += total;

    wos_task_id_t id = t->id;
    TASK_RESTORE(flags);
    return id;
}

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

    uint8_t *alloc = t->stack_alloc;
    uint64_t total = t->stack_alloc_size;

    /* Generation TIDAK direset: ID lama harus tetap tidak valid. Slot yang
     * sudah mencapai maksimum dipensiunkan permanen supaya ID lama tidak
     * pernah dapat menjadi valid kembali. */
    uint64_t generation = t->generation;
    int retired = t->retired || (generation >= TASK_GENERATION_MAX);
    if (t->queued)
        rq_remove(id); /* jangan tinggalkan entri basi di ready queue */
    memset(t, 0, sizeof(*t));
    t->generation = generation;
    t->retired = retired;
    t->state = WOS_TASK_UNUSED;

    if (g_stack_bytes >= total)
        g_stack_bytes -= total;
    else
        g_stack_bytes = 0;

    TASK_RESTORE(flags);

    if (alloc != 0)
        TASK_FREE(alloc);
    return 1;
}

wos_task_id_t task_current_id(void)
{
    for (int i = 0; i < WOS_TASK_MAX; i++) {
        if (g_tasks[i].state == WOS_TASK_RUNNING)
            return g_tasks[i].id;
    }
    return 0;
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

int task_check_invariants(void)
{
    /* Pemeriksaan konsistensi state slot + ready queue. Tidak untuk ISR:
     * memindai 32 slot dengan interrupt mati. */
    uint64_t flags = TASK_SAVE();
    int err = 0;
    uint32_t mask = 0;

    if (g_rq_count > WOS_TASK_MAX) {
        err = 1;
    } else if (g_rq_count == 0 && g_rq_head != g_rq_tail) {
        err = 2;
    }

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
        default:
            err = 15; /* BLOCKED reserved, belum boleh dipakai */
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
    out->queued = g_rq_count;
    out->yields = g_yields;
    out->switches = g_switches;
    out->switch_violations = g_switch_violations;
    out->exited = g_exited;
    out->reaped = g_reaped;
    out->canary_failures = g_canary_failures;
    out->stack_bytes = g_stack_bytes;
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

        /* Slot kembali UNUSED: reclamation berikutnya tidak akan menemukannya
         * lagi, jadi tidak ada double free. */
        memset(t, 0, sizeof(*t));
        t->generation = generation;
        t->retired = retired;
        t->state = WOS_TASK_UNUSED;

        if (g_stack_bytes >= total)
            g_stack_bytes -= total;
        else
            g_stack_bytes = 0;
        g_reaped++;

        if (alloc != 0 && nfree < WOS_TASK_MAX)
            to_free[nfree++] = alloc;
    }
    TASK_RESTORE(flags);

    /* Heap dibebaskan di luar critical section. */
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
    if (out == 0 || TASK_IN_ISR() || !g_in_task)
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
    if (!g_in_task)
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
    TASK_RESTORE(flags);

#ifndef WOS_HOST_TEST
    /* Kembali ke bootstrap; bootstrap yang memilih task berikutnya. */
    g_switches++;
    task_switch(&t->ctx, &g_bootstrap_ctx);
    /* Dijadwalkan lagi: lanjut tepat setelah task_yield(). */
#endif
    return 1;
}

int task_dispatch(void)
{
    if (TASK_IN_ISR() || !TASK_IF_ENABLED())
        return 0;
    if (g_in_task)
        return 0; /* dispatch hanya dari bootstrap */
    /* Callback work queue bukan bootstrap: menolak di sini berarti tidak ada
     * dequeue, tidak ada perubahan state, dan tidak ada context switch. */
    if (kwork_in_callback())
        return 0;

    uint64_t flags = TASK_SAVE();
    wos_task_id_t id = rq_pop();
    TASK_RESTORE(flags);
    if (id == 0)
        return 0; /* tidak ada task READY: kontrol tetap di bootstrap */

    int ran = task_run_once(id);

    /* Task berakhir: reap sekarang, masih di bootstrap context. */
    flags = TASK_SAVE();
    task_slot_t *t = slot_by_id(id);
    int terminated = (t != 0 && t->state == WOS_TASK_TERMINATED) ? 1 : 0;
    TASK_RESTORE(flags);
    if (terminated)
        task_reap();

    return ran;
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
    g_exited++;
    TASK_RESTORE(flags);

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
    if (g_in_task)
        return 0; /* tidak ada task bersarang: scheduler belum ada */
    /* Callback work queue tidak boleh menjalankan task: tolak sebelum state
     * atau queue disentuh. */
    if (kwork_in_callback())
        return 0;

    uint64_t flags = TASK_SAVE();
    task_slot_t *t = slot_by_id(id);
    if (t == 0 ||
        (t->state != WOS_TASK_READY && t->state != WOS_TASK_RUNNING)) {
        TASK_RESTORE(flags);
        return 0;
    }
    /* rq_pop() sudah menandai RUNNING; jalur langsung (self-test) menandai di
     * sini. Task yang sudah RUNNING tidak dijalankan dua kali karena
     * g_in_task menjaga satu eksekusi pada satu waktu.
     *
     * Task yang dijalankan TIDAK boleh tertinggal di ready queue: jalur
     * langsung (tanpa rq_pop) harus melepasnya di sini, kalau tidak task akan
     * berstatus RUNNING sekaligus antre dan task_yield() akan ditolak karena
     * dianggap duplikat. */
    if (t->queued) {
        rq_remove(id);
        t->queued = 0;
    }
    t->state = WOS_TASK_RUNNING;
    g_in_task = 1;
    TASK_RESTORE(flags);

#ifdef WOS_FAULT_SWITCH_WINDOW
    /* Uji detektor V01: buka jendela dengan IF=1 di tengah jalur switch.
     * Interrupt timer harus melihat task_switch_guard dan menaikkan
     * penghitung pelanggaran. Hanya ada di build fault injection. */
    task_switch_guard = 1;
    uint64_t t0 = timer_ticks();
    while (timer_ticks() == t0)
        __asm__ volatile("pause");
    task_switch_guard = 0;
#endif

    g_switches++;
    task_switch(&g_bootstrap_ctx, &t->ctx);

    /* Kembali ke sini setelah task memanggil task_exit(). */
    g_in_task = 0;
    return 1;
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
/* Host tidak menjalankan assembly. Stub ini hanya agar jalur penolakan
 * task_run_once() dapat diuji; pemanggilan yang lolos validasi tidak boleh
 * terjadi di test. */
void task_switch(wos_task_context_t *from, const wos_task_context_t *to)
{
    (void)from;
    (void)to;
}

int task_run_once(wos_task_id_t id)
{
    if (TASK_IN_ISR() || !TASK_IF_ENABLED())
        return 0;
    if (g_in_task)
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
    g_in_task = 1;
    TASK_RESTORE(flags);
    return 1;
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
    g_in_task = 1;
    TASK_RESTORE(flags);
    return 1;
}

void task_test_end_run(void)
{
    g_in_task = 0;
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
    t->state = WOS_TASK_TERMINATED;
    return 1;
}

void task_test_reset(void)
{
    memset(g_tasks, 0, sizeof(g_tasks));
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
    g_in_task = 0;
    g_inq_head = 0;
    g_inq_tail = 0;
    g_inq_count = 0;
    g_inq_pushed = 0;
    g_inq_delivered = 0;
    g_inq_dropped = 0;
    memset(g_inq, 0, sizeof(g_inq));
    memset(&g_bootstrap_ctx, 0, sizeof(g_bootstrap_ctx));
    memset(&g_runtime, 0, sizeof(g_runtime));
}
#endif
