/*
 * WowokOS Next - unit test model task (N7.6b.1)
 *
 * Menguji TCB, slot, ID/generation, stack (ukuran, alignment, canary), dan
 * initial context. Tidak ada context switching di sini: task tidak pernah
 * dijalankan.
 *
 * Shim menyediakan irq_save/irq_restore (simulasi IF), penanda konteks
 * interrupt, dan allocator arena dengan injeksi kegagalan.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/paging.h"
#include "wos/task.h"

static int g_pass;
static int g_fail;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (cond) {                                                     \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);     \
        }                                                               \
    } while (0)

#define CHECK_EQ(a, b)                                                  \
    do {                                                                \
        unsigned long long _a = (unsigned long long)(a);                \
        unsigned long long _b = (unsigned long long)(b);                \
        if (_a == _b) {                                                 \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("  FAIL %s:%d  %s == %s (0x%llx != 0x%llx)\n",        \
                   __FILE__, __LINE__, #a, #b, _a, _b);                 \
        }                                                               \
    } while (0)

/* --------------------- shim interrupt + allocator --------------------- */

static int g_in_isr;
static int g_if = 1;
static int g_depth;
static int g_underflow;
static uint32_t g_saves;
static uint32_t g_restores;

uint64_t task_test_irq_save(void)
{
    uint64_t flags = (uint64_t)(g_if & 1);
    g_saves++;
    g_if = 0;
    g_depth++;
    return flags;
}

void task_test_irq_restore(uint64_t flags)
{
    g_restores++;
    if (g_depth <= 0)
        g_underflow++;
    else
        g_depth--;
    g_if = (int)(flags & 1u);
}

int task_test_in_interrupt(void)
{
    return g_in_isr;
}

int task_test_if_enabled(void)
{
    return g_if;
}

/* kwork.c ikut di-link karena task.c memanggil kwork_in_callback(); shim-nya
 * memakai simulasi IF yang sama supaya critical section bersarang tetap
 * konsisten. */
uint64_t kwork_test_irq_save(void)
{
    return task_test_irq_save();
}

void kwork_test_irq_restore(uint64_t flags)
{
    task_test_irq_restore(flags);
}

int kwork_test_in_interrupt(void)
{
    return g_in_isr;
}

int kwork_test_if_enabled(void)
{
    return g_if;
}

#define ARENA_SIZE (4u * 1024u * 1024u)

/*
 * Allocator arena dengan free list (bukan bump saja), supaya siklus
 * create/reap berulang benar-benar mendaur ulang memori seperti kmalloc.
 * Setiap blok: header 16 byte {size, next} + payload 16-byte aligned.
 */
typedef struct test_blk {
    struct test_blk *next;
    uint64_t size;
} test_blk_t;

static uint8_t g_arena[ARENA_SIZE] __attribute__((aligned(16)));
static size_t g_used;
static test_blk_t *g_free_list;
static int g_fail_next;
static uint32_t g_live_allocs;
static uint64_t g_live_bytes;
static uint32_t g_alloc_calls;

void *task_test_alloc(uint64_t size)
{
    g_alloc_calls++;
    if (g_fail_next > 0) {
        g_fail_next--;
        return 0;
    }

    uint64_t rounded = (size + 15u) & ~(uint64_t)15u;

    /* first-fit pada blok yang pernah dibebaskan */
    test_blk_t **pp = &g_free_list;
    while (*pp != 0) {
        if ((*pp)->size >= rounded) {
            test_blk_t *b = *pp;
            *pp = b->next;
            b->next = 0;
            g_live_allocs++;
            g_live_bytes += rounded;
            return (uint8_t *)b + 16;
        }
        pp = &(*pp)->next;
    }

    if (g_used + 16u + rounded > ARENA_SIZE)
        return 0;

    test_blk_t *b = (test_blk_t *)(void *)&g_arena[g_used];
    g_used += (size_t)(16u + rounded);
    b->next = 0;
    b->size = rounded;
    g_live_allocs++;
    g_live_bytes += rounded;
    return (uint8_t *)b + 16; /* tetap 16-byte aligned */
}

void task_test_free(void *ptr)
{
    if (ptr == 0)
        return;
    test_blk_t *b = (test_blk_t *)(void *)((uint8_t *)ptr - 16);
    if (g_live_allocs > 0)
        g_live_allocs--;
    if (g_live_bytes >= b->size)
        g_live_bytes -= b->size;
    b->next = g_free_list;
    g_free_list = b;
}

static void test_env_reset(void)
{
    g_in_isr = 0;
    g_if = 1;
    g_depth = 0;
    g_underflow = 0;
    g_saves = 0;
    g_restores = 0;
    g_used = 0;
    g_free_list = 0;
    g_fail_next = 0;
    g_live_allocs = 0;
    g_live_bytes = 0;
    g_alloc_calls = 0;
}

static void fresh(void)
{
    test_env_reset();
    task_test_reset();
    task_init();
}

static int sections_ok(void)
{
    return g_saves == g_restores && g_depth == 0 && g_underflow == 0;
}

/* ---------------------------- helpers -------------------------------- */

static void entry_a(void *ctx)
{
    (void)ctx;
}

static void entry_b(void *ctx)
{
    (void)ctx;
}

static wos_task_id_t make(const char *name)
{
    return task_create(name, entry_a, 0, 0);
}

/* ------------------------------ tests -------------------------------- */

static void test_init(void)
{
    printf("[T01 inisialisasi]\n");
    test_env_reset();
    task_test_reset();

    CHECK_EQ(task_init(), 1);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.capacity, WOS_TASK_MAX);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.ready, 0);
    CHECK_EQ(st.running, 0);
    CHECK_EQ(st.created, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(task_current_id(), 0);
}

static void test_reinit(void)
{
    printf("[T02 init ulang tidak menghapus task]\n");
    fresh();

    wos_task_id_t id = make("satu");
    CHECK(id != 0);

    wos_task_stats_t before;
    task_get_stats(&before);

    CHECK_EQ(task_init(), 1); /* panggilan ulang */

    wos_task_stats_t after;
    task_get_stats(&after);
    CHECK_EQ(after.used, before.used);
    CHECK_EQ(after.created, before.created);
    CHECK_EQ(after.stack_bytes, before.stack_bytes);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(id, &info), 1);
}

static void test_capacity(void)
{
    printf("[T03/T04 kapasitas 32 dan penolakan ke-33]\n");
    fresh();

    wos_task_id_t ids[WOS_TASK_MAX];
    for (int i = 0; i < WOS_TASK_MAX; i++) {
        ids[i] = make("t");
        CHECK(ids[i] != 0);
    }

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, WOS_TASK_MAX);
    CHECK_EQ(st.ready, WOS_TASK_MAX);
    CHECK_EQ(st.rejected_no_slot, 0);

    uint64_t live_before = g_live_bytes;
    CHECK_EQ(make("ke-33"), 0);

    task_get_stats(&st);
    CHECK_EQ(st.used, WOS_TASK_MAX);
    CHECK_EQ(st.rejected_no_slot, 1);
    CHECK_EQ(g_live_bytes, live_before); /* stack yang terlanjur dialokasikan dibebaskan */
}

static void test_ids(void)
{
    printf("[T05/T06 ID unik dan slot reuse]\n");
    fresh();

    wos_task_id_t a = make("a");
    wos_task_id_t b = make("b");
    CHECK(a != 0);
    CHECK(b != 0);
    CHECK(a != b);

    /* ID berbeda juga untuk slot berbeda dengan generation sama. */
    wos_task_info_t ia, ib;
    CHECK_EQ(task_get_info(a, &ia), 1);
    CHECK_EQ(task_get_info(b, &ib), 1);
    CHECK(ia.id != ib.id);

    /* Reuse slot: release lalu buat lagi. */
    CHECK_EQ(task_release(a), 1);
    CHECK_EQ(task_get_info(a, 0), 0);
    CHECK_EQ(task_stack_ok(a), 0);

    wos_task_id_t c = make("c");
    CHECK(c != 0);
    CHECK(c != a); /* generation naik, ID lama tidak valid */
    CHECK(c != b);

    /* ID lama tidak boleh cocok dengan task baru. */
    CHECK_EQ(task_get_info(a, &ia), 0);
    wos_task_info_t ic;
    CHECK_EQ(task_get_info(c, &ic), 1);
    CHECK_EQ(ic.state, WOS_TASK_READY);
}

static void test_stack_sizes(void)
{
    printf("[T07/T08/T09/T10/T20 ukuran stack]\n");
    fresh();

    /* default */
    wos_task_id_t d = make("default");
    wos_task_info_t info;
    CHECK_EQ(task_get_info(d, &info), 1);
    CHECK_EQ(info.stack_size, WOS_TASK_STACK_DEFAULT);

    /* custom */
    wos_task_id_t c = task_create("custom", entry_a, 0, 8192);
    CHECK(c != 0);
    CHECK_EQ(task_get_info(c, &info), 1);
    CHECK_EQ(info.stack_size, 8192);

    /* minimum */
    CHECK_EQ(task_create("kecil", entry_a, 0, WOS_TASK_STACK_MIN - 1), 0);
    wos_task_id_t mn = task_create("min", entry_a, 0, WOS_TASK_STACK_MIN);
    CHECK(mn != 0);

    /* maksimum */
    CHECK_EQ(task_create("besar", entry_a, 0, WOS_TASK_STACK_MAX + 1), 0);
    wos_task_id_t mx = task_create("max", entry_a, 0, WOS_TASK_STACK_MAX);
    CHECK(mx != 0);

    /* overflow / nilai ekstrem ditolak sebelum penambahan apa pun */
    CHECK_EQ(task_create("ovf", entry_a, 0, 0xFFFFFFFFu), 0);
    CHECK_EQ(task_create("ovf2", entry_a, 0, WOS_TASK_STACK_MAX * 2u), 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.rejected_invalid, 4);
}

static void test_stack_rounding(void)
{
    printf("[stack: requested vs effective]\n");
    fresh();

    static const struct {
        uint32_t requested;
        uint32_t effective;
    } cases[] = {
        { 4096, 4096 }, { 4097, 4112 }, { 4100, 4112 },
        { 16001, 16016 }, { 32767, 32768 }, { 32768, 32768 },
    };

    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        wos_task_id_t id = task_create("round", entry_a, 0, cases[i].requested);
        CHECK(id != 0);

        wos_task_info_t info;
        CHECK_EQ(task_get_info(id, &info), 1);
        CHECK_EQ(info.stack_size, cases[i].effective);
        CHECK_EQ(info.stack_size % 16, 0);

        /* Area stack tepat sebesar ukuran efektif, canary tetap di luarnya. */
        CHECK_EQ((uintptr_t)info.stack_top - (uintptr_t)info.stack_alloc,
                 WOS_TASK_CANARY_BYTES + info.stack_size);
        CHECK(info.context.rsp >=
              (uintptr_t)info.stack_alloc + WOS_TASK_CANARY_BYTES);
        CHECK_EQ(info.context.rsp % 16, 8);
    }

    /* Di atas MAX tetap ditolak, termasuk nilai yang pembulatannya akan
     * melewati MAX. */
    CHECK_EQ(task_create("over", entry_a, 0, 32769), 0);
    CHECK_EQ(task_create("under", entry_a, 0, 4095), 0);
}

static void test_generation_retirement(void)
{
    printf("[generation: batas atas dan pensiun]\n");
    fresh();

    const uint64_t gen_max = 0x00FFFFFFFFFFFFFFull;

    /* Generation normal bertambah setiap slot dipakai ulang. */
    wos_task_id_t a = make("gen-a");
    CHECK(a != 0);
    CHECK_EQ((uint64_t)a >> 8, 1);
    CHECK_EQ((uint64_t)(a & 0xFFu), 0);

    CHECK_EQ(task_release(a), 1);

    wos_task_id_t b = make("gen-b");
    CHECK(b != 0);
    CHECK_EQ((uint64_t)b >> 8, 2);
    CHECK(b != a);
    CHECK_EQ(task_get_info(a, 0), 0); /* ID lama tetap ditolak */

    /* Dekatkan slot 0 ke batas atas (tanpa iterasi miliaran kali). */
    CHECK_EQ(task_release(b), 1);
    CHECK_EQ(task_test_set_generation(0, gen_max - 1), 1);

    wos_task_id_t c = make("gen-max");
    CHECK(c != 0);
    CHECK_EQ((uint64_t)c & 0xFFu, 0);      /* masih slot 0 */
    CHECK_EQ((uint64_t)c >> 8, gen_max);   /* tidak wrap ke 0 */

    /* Dilepas pada generation maksimum: slot pensiun permanen. */
    CHECK_EQ(task_release(c), 1);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.retired, 1);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(task_get_info(c, 0), 0);

    /* Slot pensiun tidak dipilih lagi. */
    wos_task_id_t d = make("gen-d");
    CHECK(d != 0);
    CHECK((uint64_t)(d & 0xFFu) != 0);

    /* task_init() tidak menghidupkan kembali slot pensiun. */
    CHECK_EQ(task_init(), 1);
    task_get_stats(&st);
    CHECK_EQ(st.retired, 1);

    wos_task_id_t e = make("gen-e");
    CHECK(e != 0);
    CHECK((uint64_t)(e & 0xFFu) != 0);

    /* Slot lain yang belum pensiun tetap dapat dipakai ulang. */
    CHECK_EQ(task_release(d), 1);
    wos_task_id_t f = make("gen-f");
    CHECK(f != 0);
    CHECK_EQ((uint64_t)f & 0xFFu, (uint64_t)d & 0xFFu);
    CHECK(f != d);

    task_get_stats(&st);
    CHECK_EQ(st.retired, 1);
    CHECK_EQ(st.used, 2); /* e dan f */

    /* Helper test menolak argumen di luar batas. */
    CHECK_EQ(task_test_set_generation(WOS_TASK_MAX, 1), 0);
    CHECK_EQ(task_test_set_generation(0, gen_max + 1), 0);
}

static void test_invalid_input(void)
{
    printf("[T11/T12/T21 entry, context, dan konteks ISR]\n");
    fresh();

    /* entry NULL */
    CHECK_EQ(task_create("x", 0, 0, 0), 0);
    /* nama NULL / kosong */
    CHECK_EQ(task_create(0, entry_a, 0, 0), 0);
    CHECK_EQ(task_create("", entry_a, 0, 0), 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.rejected_invalid, 3);

    /* context NULL diterima */
    wos_task_id_t id = task_create("nullctx", entry_a, 0, 0);
    CHECK(id != 0);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(id, &info), 1);
    CHECK_EQ(info.context.rdi, 0);

    /* dari konteks interrupt: ditolak, tidak mengubah apa pun */
    uint32_t used_before = st.used;
    g_in_isr = 1;
    CHECK_EQ(task_create("isr", entry_a, 0, 0), 0);
    g_in_isr = 0;

    task_get_stats(&st);
    CHECK_EQ(st.used, used_before + 1);
    CHECK_EQ(st.rejected_invalid, 4);
}

static void test_name_copy(void)
{
    printf("[T13 nama disalin]\n");
    fresh();

    char buf[WOS_TASK_NAME_MAX];
    memset(buf, 0, sizeof(buf));
    strcpy(buf, "alpha");

    wos_task_id_t id = task_create(buf, entry_a, 0, 0);
    CHECK(id != 0);

    /* ubah buffer pemanggil: nama task tidak boleh ikut berubah */
    memset(buf, 'z', sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;

    wos_task_info_t info;
    CHECK_EQ(task_get_info(id, &info), 1);
    CHECK(strcmp(info.name, "alpha") == 0);
    CHECK_EQ(info.name[WOS_TASK_NAME_MAX - 1], 0);

    /* nama panjang dipotong dan tetap NUL-terminated */
    wos_task_id_t l = task_create("0123456789ABCDEFGHIJ", entry_a, 0, 0);
    CHECK(l != 0);
    CHECK_EQ(task_get_info(l, &info), 1);
    CHECK_EQ(strlen(info.name), WOS_TASK_NAME_MAX - 1);
    CHECK(strcmp(info.name, "0123456789ABCDE") == 0);
}

static void test_alloc_failure(void)
{
    printf("[T14 kegagalan alokasi tidak meninggalkan task]\n");
    fresh();

    wos_task_stats_t before;
    task_get_stats(&before);
    uint64_t live_before = g_live_bytes;

    g_fail_next = 1;
    CHECK_EQ(make("gagal"), 0);

    wos_task_stats_t after;
    task_get_stats(&after);
    CHECK_EQ(after.used, before.used);
    CHECK_EQ(after.created, before.created);
    CHECK_EQ(after.rejected_alloc, 1);
    CHECK_EQ(g_live_bytes, live_before); /* tidak ada kebocoran */

    /* slot masih dapat dipakai setelah kegagalan */
    wos_task_id_t ok = make("ok");
    CHECK(ok != 0);
    CHECK_EQ(task_stack_ok(ok), 1);
}

static void test_stack_layout(void)
{
    printf("[T15/T19 alignment dan layout stack]\n");
    fresh();

    wos_task_id_t id = make("layout");
    wos_task_info_t info;
    CHECK_EQ(task_get_info(id, &info), 1);

    /* canary menempati 16 byte pertama alokasi */
    CHECK_EQ((uintptr_t)info.stack_alloc % 16, 0);
    CHECK_EQ((uintptr_t)info.stack_top % 16, 0);

    /* stack efektif tepat sebesar yang diminta, di atas canary */
    CHECK_EQ((uintptr_t)info.stack_top - (uintptr_t)info.stack_alloc,
             WOS_TASK_CANARY_BYTES + info.stack_size);

    /* rsp awal: ABI System V — rsp % 16 == 8 seperti setelah `call` */
    CHECK_EQ(info.context.rsp % 16, 8);
    CHECK_EQ(info.context.rsp, (uintptr_t)info.stack_top - 8);

    /* slot return address ada di dalam stack dan masih placeholder */
    CHECK_EQ(*(uint64_t *)(uintptr_t)info.context.rsp, 0);

    /* rsp berada di dalam area stack, bukan di canary */
    CHECK(info.context.rsp >= (uintptr_t)info.stack_alloc + WOS_TASK_CANARY_BYTES);
    CHECK(info.context.rsp < (uintptr_t)info.stack_top);
}

static void test_canary(void)
{
    printf("[T16/T17 canary valid dan terdeteksi rusak]\n");
    fresh();

    wos_task_id_t id = make("canary");
    CHECK_EQ(task_stack_ok(id), 1);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(id, &info), 1);

    uint64_t *canary = (uint64_t *)(void *)info.stack_alloc;
    uint64_t saved0 = canary[0];
    uint64_t saved1 = canary[1];

    /* simulasi overflow yang mencapai canary */
    canary[0] = saved0 ^ 0xFFu;
    CHECK_EQ(task_stack_ok(id), 0);

    canary[0] = saved0;
    CHECK_EQ(task_stack_ok(id), 1);

    canary[1] = saved1 ^ 0xFFu;
    CHECK_EQ(task_stack_ok(id), 0);

    canary[1] = saved1;
    CHECK_EQ(task_stack_ok(id), 1);

    /* ID tidak dikenal */
    CHECK_EQ(task_stack_ok(0), 0);
    CHECK_EQ(task_stack_ok(id + 0x1000), 0);
}

static void test_initial_context(void)
{
    printf("[T18 initial context deterministik]\n");
    fresh();

    static int payload_a;
    static int payload_b;

    wos_task_id_t a = task_create("ctx-a", entry_a, &payload_a, 0);
    wos_task_id_t b = task_create("ctx-b", entry_b, &payload_b, 0);
    CHECK(a != 0);
    CHECK(b != 0);

    wos_task_info_t ia, ib;
    CHECK_EQ(task_get_info(a, &ia), 1);
    CHECK_EQ(task_get_info(b, &ib), 1);

    /* register callee-saved dimulai dari nol, eksplisit */
    CHECK_EQ(ia.context.r15, 0);
    CHECK_EQ(ia.context.r14, 0);
    CHECK_EQ(ia.context.r13, 0);
    CHECK_EQ(ia.context.r12, 0);
    CHECK_EQ(ia.context.rbx, 0);
    CHECK_EQ(ia.context.rbp, 0);

    /* rip menunjuk trampoline, bukan entry: entry tidak pernah di-`ret`. */
    CHECK_EQ(ia.context.rip, task_entry_rip());
    CHECK_EQ(ib.context.rip, task_entry_rip());
    CHECK(ia.context.rip != (uintptr_t)entry_a);
    CHECK(ia.context.rip != 0);
    CHECK_EQ(ia.context.rdi, (uintptr_t)&payload_a);
    CHECK_EQ(ib.context.rdi, (uintptr_t)&payload_b);
    CHECK_EQ(ia.context.rflags, WOS_TASK_RFLAGS_INIT);
    CHECK_EQ(ia.context.rflags & 0x200u, 0x200u); /* IF=1 */

    /* dua task berbeda punya stack berbeda */
    CHECK(ia.context.rsp != ib.context.rsp);

    /* deterministik: task ketiga dengan parameter sama menghasilkan field
     * non-stack yang identik dengan task pertama */
    wos_task_id_t c = task_create("ctx-c", entry_a, &payload_a, 0);
    wos_task_info_t ic;
    CHECK_EQ(task_get_info(c, &ic), 1);
    CHECK_EQ(ic.context.rip, ia.context.rip);
    CHECK_EQ(ic.context.rdi, ia.context.rdi);
    CHECK_EQ(ic.context.rflags, ia.context.rflags);
    CHECK_EQ(ic.context.r15, ia.context.r15);
    CHECK_EQ(ic.context.rbp, ia.context.rbp);
}

static void test_ready_queue(void)
{
    printf("[S01/S02 FIFO dan queue kosong]\n");
    fresh();

    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(task_test_queue_pop(), 0); /* kosong: tanpa panic */

    wos_task_id_t a = make("q-a");
    wos_task_id_t b = make("q-b");
    wos_task_id_t c = make("q-c");
    CHECK(a != 0);
    CHECK(b != 0);
    CHECK(c != 0);
    CHECK_EQ(task_ready_count(), 3);

    CHECK_EQ(task_test_queue_pop(), a);
    CHECK_EQ(task_test_queue_pop(), b);
    CHECK_EQ(task_test_queue_pop(), c);
    CHECK_EQ(task_test_queue_pop(), 0);
    CHECK_EQ(task_ready_count(), 0);
}

static void test_queue_capacity(void)
{
    printf("[S03 queue penuh]\n");
    fresh();

    for (int i = 0; i < WOS_TASK_MAX; i++)
        CHECK(make("full") != 0);
    CHECK_EQ(task_ready_count(), WOS_TASK_MAX);

    /* Slot ke-33 ditolak; queue tidak berubah. */
    CHECK_EQ(make("over"), 0);
    CHECK_EQ(task_ready_count(), WOS_TASK_MAX);
}

static void test_queue_dedup(void)
{
    printf("[S04 tidak ada duplikat saat yield]\n");
    fresh();

    wos_task_id_t a = make("dup-a");
    wos_task_id_t b = make("dup-b");
    CHECK(a != 0);
    CHECK(b != 0);
    CHECK_EQ(task_ready_count(), 2);

    CHECK_EQ(task_test_begin_run(a), 1); /* A keluar dari queue */
    CHECK_EQ(task_ready_count(), 1);

    CHECK_EQ(task_yield(), 1); /* A masuk belakang sekali saja */
    CHECK_EQ(task_ready_count(), 2);

    CHECK_EQ(task_test_queue_pop(), b);
    CHECK_EQ(task_test_queue_pop(), a);
    CHECK_EQ(task_test_queue_pop(), 0);
    task_test_end_run();
}

static void test_queue_terminated(void)
{
    printf("[S05 task TERMINATED tidak dijadwalkan]\n");
    fresh();

    wos_task_id_t a = make("dead");
    CHECK(a != 0);
    CHECK_EQ(task_ready_count(), 1);

    /* Hook menandai TERMINATED tanpa melepas queue: entri menjadi basi. */
    CHECK_EQ(task_test_mark_terminated(a), 1);
    CHECK_EQ(task_test_queue_pop(), 0); /* dilewati, tidak dijalankan */
    CHECK_EQ(task_ready_count(), 0);
}

static void test_queue_reuse(void)
{
    printf("[S06 slot reuse tidak merusak queue]\n");
    fresh();

    wos_task_id_t a = make("reuse-a");
    CHECK(a != 0);
    CHECK_EQ(task_test_queue_pop(), a);
    CHECK_EQ(task_test_begin_run(a), 1);
    CHECK_EQ(task_test_mark_terminated(a), 1);
    task_test_end_run();
    CHECK_EQ(task_reap(), 1);
    CHECK_EQ(task_ready_count(), 0);

    wos_task_id_t b = make("reuse-b");
    CHECK(b != 0);
    CHECK(b != a);
    CHECK_EQ(task_ready_count(), 1);
    CHECK_EQ(task_test_queue_pop(), b);
}

static void test_yield_rules(void)
{
    printf("[S10/S11/S12 aturan yield]\n");
    fresh();

    wos_task_id_t a = make("y-a");
    CHECK(a != 0);
    CHECK_EQ(task_test_begin_run(a), 1);

    /* S10: tidak ada task READY lain -> no-op sukses, tanpa switch */
    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(task_yield(), 1);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_RUNNING);
    CHECK_EQ(task_ready_count(), 0);

    /* S11: IF=0 ditolak */
    g_if = 0;
    CHECK_EQ(task_yield(), 0);
    g_if = 1;

    /* S12: dari ISR ditolak */
    g_in_isr = 1;
    CHECK_EQ(task_yield(), 0);
    g_in_isr = 0;

    /* dari bootstrap (bukan task) ditolak */
    task_test_end_run();
    CHECK_EQ(task_yield(), 0);
}

static void test_yield_order(void)
{
    printf("[S07/S08 round-robin FIFO]\n");
    fresh();

    wos_task_id_t a = make("r-a");
    wos_task_id_t b = make("r-b");
    wos_task_id_t c = make("r-c");
    CHECK(a != 0);
    CHECK(b != 0);
    CHECK(c != 0);
    CHECK_EQ(task_ready_count(), 3);

    CHECK_EQ(task_test_begin_run(a), 1); /* queue: b, c */
    CHECK_EQ(task_yield(), 1);           /* queue: b, c, a */
    CHECK_EQ(task_test_queue_pop(), b);

    CHECK_EQ(task_test_begin_run(b), 1); /* queue: c, a */
    CHECK_EQ(task_yield(), 1);           /* queue: c, a, b */
    CHECK_EQ(task_test_queue_pop(), c);
    CHECK_EQ(task_test_queue_pop(), a);
    CHECK_EQ(task_test_queue_pop(), b);
    CHECK_EQ(task_test_queue_pop(), 0);

    task_test_end_run();
}

static void test_create_while_ready(void)
{
    printf("[H07/H08 create saat scheduler aktif]\n");
    fresh();

    wos_task_id_t a = make("c-a");
    wos_task_id_t b = make("c-b");
    CHECK(a != 0);
    CHECK(b != 0);
    CHECK_EQ(task_ready_count(), 2);

    /* task baru masuk BELAKANG FIFO */
    wos_task_id_t c = make("c-c");
    CHECK(c != 0);
    CHECK_EQ(task_ready_count(), 3);
    CHECK_EQ(task_test_queue_pop(), a);
    CHECK_EQ(task_test_queue_pop(), b);
    CHECK_EQ(task_test_queue_pop(), c);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_create_from_task(void)
{
    printf("[H07b create dari dalam task RUNNING]\n");
    fresh();

    wos_task_id_t parent = make("parent");
    CHECK(parent != 0);
    CHECK_EQ(task_test_begin_run(parent), 1);
    CHECK_EQ(task_ready_count(), 0);

    wos_task_id_t child = make("child");
    CHECK(child != 0);
    CHECK_EQ(task_ready_count(), 1); /* anak antre, induk tetap RUNNING */
    CHECK_EQ(task_test_queue_pop(), child);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(parent, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_RUNNING);
    CHECK_EQ(task_check_invariants(), 0);
    task_test_end_run();
}

static void test_exit_positions(void)
{
    printf("[H15 exit pada posisi FIFO berbeda]\n");
    fresh();

    wos_task_id_t a = make("e-a");
    wos_task_id_t b = make("e-b");
    wos_task_id_t c = make("e-c");
    CHECK(a != 0);
    CHECK(b != 0);
    CHECK(c != 0);
    CHECK_EQ(task_ready_count(), 3);

    /* queue awal [a, b, c]; dua yield memutar urutan, lalu C exit di tengah. */
    CHECK_EQ(task_test_queue_pop(), a); /* queue: b, c */
    CHECK_EQ(task_test_begin_run(a), 1);
    CHECK_EQ(task_yield(), 1); /* queue: b, c, a */
    task_test_end_run();

    CHECK_EQ(task_test_queue_pop(), b); /* queue: c, a */
    CHECK_EQ(task_test_begin_run(b), 1);
    CHECK_EQ(task_yield(), 1); /* queue: c, a, b */
    task_test_end_run();

    CHECK_EQ(task_test_queue_pop(), c); /* queue: a, b */
    CHECK_EQ(task_test_begin_run(c), 1);
    CHECK_EQ(task_test_mark_terminated(c), 1);
    task_test_end_run();
    CHECK_EQ(task_reap(), 1);

    CHECK_EQ(task_ready_count(), 2); /* a dan b tidak terganggu */
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(task_test_queue_pop(), a);
    CHECK_EQ(task_test_queue_pop(), b);
    CHECK_EQ(task_ready_count(), 0);
}

static void test_boundaries(void)
{
    printf("[H10/H11/H17 kondisi batas]\n");
    fresh();

    /* kosong */
    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(task_test_queue_pop(), 0);
    CHECK_EQ(task_reap(), 0);
    CHECK_EQ(task_check_invariants(), 0);

    /* satu task: yield tanpa READY lain adalah no-op */
    wos_task_id_t a = make("only");
    CHECK(a != 0);
    CHECK_EQ(task_test_begin_run(a), 1);
    CHECK_EQ(task_yield(), 1);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_RUNNING);
    CHECK_EQ(task_check_invariants(), 0);

    CHECK_EQ(task_test_mark_terminated(a), 1);
    task_test_end_run();
    CHECK_EQ(task_reap(), 1);
    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(task_check_invariants(), 0);

    /* seluruh slot terpakai + queue penuh */
    for (int i = 0; i < WOS_TASK_MAX; i++)
        CHECK(make("all") != 0);
    CHECK_EQ(task_ready_count(), WOS_TASK_MAX);
    CHECK_EQ(make("over"), 0);
    CHECK_EQ(task_check_invariants(), 0);

    /* semua terminated menunggu reap, lalu reap sekaligus */
    for (int i = 0; i < WOS_TASK_MAX; i++) {
        wos_task_id_t id = task_test_queue_pop();
        CHECK(id != 0);
        CHECK_EQ(task_test_begin_run(id), 1);
        CHECK_EQ(task_test_mark_terminated(id), 1);
        task_test_end_run();
    }
    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(task_reap(), WOS_TASK_MAX);
    CHECK_EQ(task_reap(), 0); /* tidak ada double free */

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(g_live_allocs, 0);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_lifecycle_stress(void)
{
    printf("[H13/H21 stress siklus lifecycle]\n");
    fresh();

    uint64_t heap_before = g_live_bytes;
    const int cycles = 40;
    const int per_cycle = 8;

    for (int c = 0; c < cycles; c++) {
        for (int i = 0; i < per_cycle; i++)
            CHECK(make("stress") != 0);
        CHECK_EQ(task_ready_count(), per_cycle);

        /* dua putaran yield, putaran ketiga exit */
        for (int round = 0; round < 3; round++) {
            for (int i = 0; i < per_cycle; i++) {
                wos_task_id_t id = task_test_queue_pop();
                CHECK(id != 0);
                CHECK_EQ(task_test_begin_run(id), 1);
                if (round == 2) {
                    CHECK_EQ(task_test_mark_terminated(id), 1);
                    task_test_end_run();
                    CHECK_EQ(task_reap(), 1);
                } else {
                    CHECK_EQ(task_yield(), 1);
                    task_test_end_run();
                }
                CHECK_EQ(task_check_invariants(), 0);
            }
        }

        CHECK_EQ(task_ready_count(), 0);
        CHECK_EQ(g_live_bytes, heap_before); /* tidak ada kebocoran */
    }

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.created, (uint64_t)cycles * per_cycle);
    CHECK_EQ(st.reaped, (uint64_t)cycles * per_cycle);
    CHECK_EQ(g_live_allocs, 0);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_run_once_dequeues(void)
{
    printf("[F01/F02/F05/F06 run_once melepas task dari queue]\n");
    fresh();

    wos_task_id_t a = make("ro-a");
    CHECK(a != 0);
    CHECK_EQ(task_ready_count(), 1);

    /* Jalur langsung (self-test): task harus keluar dari queue. */
    CHECK_EQ(task_run_once(a), 1);
    CHECK_EQ(task_ready_count(), 0);      /* F01 */
    CHECK_EQ(task_check_invariants(), 0); /* F02: tidak ada RUNNING di queue */

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_RUNNING);

    /* Selesai: TERMINATED tidak boleh antre, lalu direap tepat sekali. */
    CHECK_EQ(task_test_mark_terminated(a), 1);
    task_test_end_run();
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(task_reap(), 1); /* F05 */
    CHECK_EQ(task_reap(), 0);
    CHECK_EQ(task_ready_count(), 0); /* F06 */

    /* F08: slot dipakai ulang, ID lama tetap tidak valid. */
    CHECK_EQ(task_get_info(a, 0), 0);
    wos_task_id_t b = make("ro-b");
    CHECK(b != 0);
    CHECK(b != a);
    CHECK_EQ(task_ready_count(), 1);
    CHECK_EQ(task_test_queue_pop(), b);
}

static void test_run_once_fifo(void)
{
    printf("[F04 FIFO tetap terjaga]\n");
    fresh();

    wos_task_id_t a = make("f-a");
    wos_task_id_t b = make("f-b");
    wos_task_id_t c = make("f-c");
    CHECK(a != 0);
    CHECK(b != 0);
    CHECK(c != 0);
    CHECK_EQ(task_ready_count(), 3);

    /* Mengeluarkan A dari tengah-antrean tidak boleh mengubah urutan B, C. */
    CHECK_EQ(task_run_once(a), 1);
    CHECK_EQ(task_ready_count(), 2);
    CHECK_EQ(task_test_queue_pop(), b);
    CHECK_EQ(task_test_queue_pop(), c);
    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(task_check_invariants(), 0);
    task_test_end_run();
}

static void test_dispatch_path(void)
{
    printf("[F07 jalur dispatch normal tetap bekerja]\n");
    fresh();

    wos_task_id_t a = make("d-a");
    wos_task_id_t b = make("d-b");
    CHECK(a != 0);
    CHECK(b != 0);

    /* rq_pop menandai RUNNING dan mengeluarkan dari queue. */
    CHECK_EQ(task_test_queue_pop(), a);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_RUNNING);
    CHECK_EQ(task_ready_count(), 1);
    CHECK_EQ(task_check_invariants(), 0);

    /* yield: kembali ke belakang FIFO di belakang B. */
    CHECK_EQ(task_test_begin_run(a), 1);
    CHECK_EQ(task_yield(), 1);
    CHECK_EQ(task_test_queue_pop(), b);
    CHECK_EQ(task_test_queue_pop(), a);
    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(task_check_invariants(), 0);
    task_test_end_run();
}

static void test_run_once_reject(void)
{
    printf("[C20/C21 penolakan context switch]\n");
    fresh();

    wos_task_id_t id = make("run");
    CHECK(id != 0);

    /* dari konteks interrupt */
    g_in_isr = 1;
    CHECK_EQ(task_run_once(id), 0);
    g_in_isr = 0;

    /* dengan IF=0 */
    g_if = 0;
    CHECK_EQ(task_run_once(id), 0);
    g_if = 1;

    /* state tidak berubah: task tetap READY */
    wos_task_info_t info;
    CHECK_EQ(task_get_info(id, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);

    /* ID tidak dikenal */
    CHECK_EQ(task_run_once(0), 0);
    CHECK_EQ(task_run_once(0xDEADull), 0);
}

static void test_reap(void)
{
    printf("[T25-T27 reclamation dari bootstrap]\n");
    fresh();

    wos_task_id_t id = make("reap");
    CHECK(id != 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK(st.stack_bytes > 0);
    uint32_t live = g_live_allocs;

    /* Belum TERMINATED: tidak ada yang dibebaskan. */
    CHECK_EQ(task_reap(), 0);
    CHECK_EQ(g_live_allocs, live);

    CHECK_EQ(task_test_mark_terminated(id), 1);
    CHECK_EQ(task_stack_ok(id), 1); /* canary utuh sebelum reclamation */

    CHECK_EQ(task_reap(), 1);
    CHECK_EQ(g_live_allocs, live - 1); /* tepat satu free */

    task_get_stats(&st);
    CHECK_EQ(st.reaped, 1);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.terminated, 0);

    /* Reap berulang tidak membebaskan dua kali. */
    CHECK_EQ(task_get_info(id, 0), 0);
    CHECK_EQ(task_reap(), 0);
    CHECK_EQ(g_live_allocs, live - 1);

    /* Slot dipakai ulang dengan ID baru. */
    wos_task_id_t again = make("reap2");
    CHECK(again != 0);
    CHECK(again != id);
}

static void test_reap_canary_corrupt(void)
{
    printf("[T28 canary rusak saat reclamation]\n");
    fresh();

    wos_task_id_t id = make("corrupt");
    wos_task_info_t info;
    CHECK_EQ(task_get_info(id, &info), 1);

    uint64_t *canary = (uint64_t *)(void *)info.stack_alloc;
    canary[0] ^= 0xFFu;
    CHECK_EQ(task_stack_ok(id), 0);

    CHECK_EQ(task_test_mark_terminated(id), 1);

    uint32_t live = g_live_allocs;
    CHECK_EQ(task_reap(), 1); /* tetap dibebaskan, bukan dibocorkan */
    CHECK_EQ(g_live_allocs, live - 1);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.canary_failures, 1);
    CHECK_EQ(st.reaped, 1);
}

static void test_if_preserved(void)
{
    printf("[T22 IF dipertahankan]\n");
    fresh();

    test_env_reset();
    wos_task_id_t id = make("if");
    CHECK(id != 0);
    CHECK_EQ(g_if, 1);
    CHECK_EQ(sections_ok(), 1);

    test_env_reset();
    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(g_if, 1);
    CHECK_EQ(sections_ok(), 1);

    test_env_reset();
    wos_task_info_t info;
    CHECK_EQ(task_get_info(id, &info), 1);
    CHECK_EQ(g_if, 1);
    CHECK_EQ(sections_ok(), 1);

    test_env_reset();
    CHECK_EQ(task_stack_ok(id), 1);
    CHECK_EQ(g_if, 1);

    test_env_reset();
    CHECK_EQ(task_release(id), 1);
    CHECK_EQ(g_if, 1);
    CHECK_EQ(sections_ok(), 1);

    /* IF awal 0 juga dipertahankan */
    test_env_reset();
    g_if = 0;
    CHECK(make("if0") != 0); /* ID valid meski IF=0 */
    CHECK_EQ(g_if, 0);
    CHECK_EQ(sections_ok(), 1);
}

static void test_release_rules(void)
{
    printf("[release: ID tidak dikenal dan slot kembali UNUSED]\n");
    fresh();

    CHECK_EQ(task_release(0), 0);
    CHECK_EQ(task_release(0xDEADBEEF), 0);

    wos_task_id_t id = make("rel");
    CHECK(id != 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 1);
    uint64_t bytes = st.stack_bytes;
    CHECK(bytes > 0);

    CHECK_EQ(task_release(id), 1);

    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(st.created, 1); /* statistik pembuatan tidak ikut direset */
    CHECK_EQ(task_release(id), 0); /* sudah dilepas */
}


/* Resolver identitas host: alamat fisik simulasi == pointer host. */
static int test_identity_resolve(void *ctx, uint64_t pa, void **out)
{
    (void)ctx;
    if (out == 0)
        return 0;
    *out = (void *)(uintptr_t)pa;
    return 1;
}

int main(void)
{
    /* N8.4.3.4.2: root kernel sintetis untuk konteks task di host. */
    task_set_kernel_root(0x0000000010000000ULL);
    paging_set_resolver(test_identity_resolve, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test model task\n\n");

    test_init();
    test_reinit();
    test_capacity();
    test_ids();
    test_stack_sizes();
    test_stack_rounding();
    test_generation_retirement();
    test_invalid_input();
    test_name_copy();
    test_alloc_failure();
    test_stack_layout();
    test_canary();
    test_initial_context();
    test_ready_queue();
    test_queue_capacity();
    test_queue_dedup();
    test_queue_terminated();
    test_queue_reuse();
    test_yield_rules();
    test_yield_order();
    test_create_while_ready();
    test_create_from_task();
    test_exit_positions();
    test_boundaries();
    test_lifecycle_stress();
    test_run_once_dequeues();
    test_run_once_fifo();
    test_dispatch_path();
    test_run_once_reject();
    test_reap();
    test_reap_canary_corrupt();
    test_if_preserved();
    test_release_rules();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
