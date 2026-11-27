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

#include "wos/string.h"

#ifdef WOS_HOST_TEST
/* Shim disediakan tests/test_task.c. */
extern uint64_t task_test_irq_save(void);
extern void task_test_irq_restore(uint64_t flags);
extern int task_test_in_interrupt(void);
extern void *task_test_alloc(uint64_t size);
extern void task_test_free(void *ptr);

#define TASK_SAVE() task_test_irq_save()
#define TASK_RESTORE(f) task_test_irq_restore(f)
#define TASK_IN_ISR() task_test_in_interrupt()
#define TASK_ALLOC(n) task_test_alloc(n)
#define TASK_FREE(p) task_test_free(p)
#else
#include "wos/io.h"
#include "wos/irq_dispatch.h"
#include "wos/kmem.h"

#define TASK_SAVE() irq_save()
#define TASK_RESTORE(f) irq_restore(f)
#define TASK_IN_ISR() irq_in_interrupt_context()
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
    t->ctx.rip = (uint64_t)(uintptr_t)entry;
    t->ctx.rflags = WOS_TASK_RFLAGS_INIT;
    t->ctx.rdi = (uint64_t)(uintptr_t)context;

    *(uint64_t *)(uintptr_t)(t->stack_top - 8) = 0; /* return address placeholder */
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

    /* Publikasi paling akhir: state berubah dari UNUSED ke READY hanya setelah
     * seluruh field dan canary siap. */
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

int task_stack_ok(wos_task_id_t id)
{
    const task_slot_t *t = slot_by_id(id);
    if (t == 0 || t->stack_alloc == 0)
        return 0;

    /* Hanya membaca dua word di dalam alokasi (canary), tidak melewatinya. */
    const uint64_t *canary = (const uint64_t *)(const void *)t->stack_alloc;
    return canary[0] == t->canary && canary[1] == t->canary;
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

#ifdef WOS_HOST_TEST
/* Mendekatkan generation sebuah slot ke batas atas tanpa iterasi miliaran
 * kali. Hanya untuk host test. */
int task_test_set_generation(uint32_t slot, uint64_t generation)
{
    if (slot >= WOS_TASK_MAX || generation > TASK_GENERATION_MAX)
        return 0;
    g_tasks[slot].generation = generation;
    return 1;
}

void task_test_reset(void)
{
    memset(g_tasks, 0, sizeof(g_tasks));
    g_ready = 0;
    g_created = 0;
    g_rejected_invalid = 0;
    g_rejected_no_slot = 0;
    g_rejected_alloc = 0;
    g_stack_bytes = 0;
}
#endif
