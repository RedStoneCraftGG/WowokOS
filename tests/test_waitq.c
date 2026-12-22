/*
 * WowokOS Next - unit test wait queue dan blocking (N7.7.2)
 *
 * Membuktikan bookkeeping: lifecycle queue, FIFO, transisi BLOCKED,
 * wake, wake ganda, wait_on dengan predikat, release, jalur korupsi, dan
 * invariant 1-20.
 *
 * Host TIDAK menjalankan assembly: stub task_switch_blocked() mensimulasikan
 * bootstrap. Perilaku context switch, IF runtime, dan HLT hanya dibuktikan
 * di QEMU.
 */
#include <setjmp.h>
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

/* ------------------------- simulasi IF + shim ------------------------- */

static int g_in_isr;
static int g_if = 1;
static int g_depth;

static uint64_t sim_save(void)
{
    uint64_t flags = (uint64_t)(g_if & 1);
    g_if = 0;
    g_depth++;
    return flags;
}

static void sim_restore(uint64_t flags)
{
    if (g_depth > 0)
        g_depth--;
    g_if = (int)(flags & 1u);
}

uint64_t task_test_irq_save(void) { return sim_save(); }
void task_test_irq_restore(uint64_t flags) { sim_restore(flags); }
int task_test_in_interrupt(void) { return g_in_isr; }
int task_test_if_enabled(void) { return g_if; }

uint64_t kwork_test_irq_save(void) { return sim_save(); }
void kwork_test_irq_restore(uint64_t flags) { sim_restore(flags); }
int kwork_test_in_interrupt(void) { return g_in_isr; }
int kwork_test_if_enabled(void) { return g_if; }

/* ---------------------------- allocator ------------------------------ */

#define ARENA_SIZE (1024u * 1024u)
static uint8_t g_arena[ARENA_SIZE] __attribute__((aligned(16)));
static size_t g_used;
static uint32_t g_live;

void *task_test_alloc(uint64_t size)
{
    uint64_t rounded = (size + 15u) & ~(uint64_t)15u;
    if (g_used + rounded + 16u > ARENA_SIZE)
        return 0;
    uint8_t *p = &g_arena[g_used];
    g_used += (size_t)(rounded + 16u);
    *(uint64_t *)(void *)p = rounded;
    g_live++;
    return p + 16;
}

void task_test_free(void *ptr)
{
    if (ptr == 0)
        return;
    if (g_live > 0)
        g_live--;
}

/* --------------------------- corruption harness ----------------------- */

static jmp_buf g_jb;
static int g_trapped;

static void corrupt_jmp(void)
{
    /* longjmp melewati TASK_RESTORE: kembalikan simulasi IF supaya test
     * berikutnya tidak berjalan dengan interrupt "mati". */
    g_if = 1;
    g_depth = 0;
    g_trapped = 1;
    longjmp(g_jb, 1);
}

static void trap_begin(void)
{
    g_trapped = 0;
    task_test_set_wq_corrupt_handler(corrupt_jmp);
}

static void trap_end(void)
{
    task_test_set_wq_corrupt_handler(0);
}

/* 1 bila pemanggilan fn() memicu jalur korupsi. */
#define EXPECT_CORRUPT(call)                                            \
    do {                                                                \
        trap_begin();                                                   \
        if (setjmp(g_jb) == 0) {                                        \
            call;                                                       \
        }                                                               \
        trap_end();                                                     \
        CHECK_EQ(g_trapped, 1);                                         \
    } while (0)

static int pred_flag(void *arg);
static int pred_count3(void *arg);

/* ------------------------------ fixtures ----------------------------- */

static void env_reset(void)
{
    g_in_isr = 0;
    g_if = 1;
    g_depth = 0;
    g_used = 0;
    g_live = 0;
    g_trapped = 0;

    task_test_set_block_stub(0);
    task_test_set_wq_corrupt_handler(0);
    task_test_reset();
    (void)task_init();
}

static void entry_noop(void *ctx)
{
    (void)ctx;
}

static wos_task_id_t begin_task(const char *name)
{
    wos_task_id_t id = task_create(name, entry_noop, 0, 0);
    if (id == 0)
        return 0;
    if (!task_dispatch())
        return 0;
    return id;
}

/* Menjalankan satu task sampai BLOCKED, lalu mengembalikan kontrol ke
 * bootstrap (g_current=0) seperti setelah context switch nyata. */
static void block_current(wos_waitq_t *wq, int expect)
{
    int r = task_block_on(wq);
    CHECK_EQ(r, expect);
    task_test_end_run();
}

static void cleanup_task(wos_task_id_t id)
{
    (void)task_test_mark_terminated(id);
    (void)task_reap();
}

/* ------------------------------- tests ------------------------------- */

static void test_init_lifecycle(void)
{
    printf("[W01 init, reinit, dan tiga keadaan]\n");
    env_reset();

    wos_waitq_t wq;
    memset(&wq, 0, sizeof(wq));

    CHECK_EQ(wq.magic, 0); /* belum diinisialisasi */
    CHECK_EQ(wos_waitq_init(&wq), 1);
    CHECK_EQ(wq.magic, WOS_WAITQ_MAGIC);
    CHECK_EQ(wq.serial, 1);
    CHECK_EQ(wq.count, 0);
    CHECK_EQ(wq.head, 0);

    /* Re-init bersih: serial naik, queue tetap kosong. */
    CHECK_EQ(wos_waitq_init(&wq), 1);
    CHECK_EQ(wq.serial, 2);
    CHECK_EQ(wq.count, 0);

    CHECK_EQ(wos_waitq_init(0), 0);

    /* Initializer statis setara. */
    wos_waitq_t st = WOS_WAITQ_INIT;
    CHECK_EQ(st.magic, WOS_WAITQ_MAGIC);
    CHECK_EQ(st.serial, 1);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_reinit_with_waiter(void)
{
    printf("[W02 init ulang ditolak saat ada waiter]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_waitq_t wq = WOS_WAITQ_INIT;
    wos_task_id_t a = begin_task("w-a");
    CHECK(a != 0);
    block_current(&wq, 1);
    CHECK_EQ(wq.count, 1);

    CHECK_EQ(wos_waitq_init(&wq), 0); /* masih ada waiter */
    CHECK_EQ(wq.count, 1);
    CHECK_EQ(wq.serial, 1); /* tidak berubah */
    CHECK_EQ(task_check_invariants(), 0);

    CHECK_EQ(task_wake(a), 1);
    CHECK_EQ(task_dispatch(), 1);
    task_test_end_run();
    cleanup_task(a);
    CHECK_EQ(wq.count, 0);
}

static void test_retired_queue(void)
{
    printf("[W03 serial maksimum memensiunkan queue permanen]\n");
    env_reset();

    wos_waitq_t wq = WOS_WAITQ_INIT;
    wq.serial = WOS_WAITQ_SERIAL_MAX - 1u;

    /* Re-init terakhir: serial naik tepat ke maksimum, masih aktif. */
    CHECK_EQ(wos_waitq_init(&wq), 1);
    CHECK_EQ(wq.serial, WOS_WAITQ_SERIAL_MAX);
    CHECK_EQ(wq.magic, WOS_WAITQ_MAGIC);

    /* Re-init berikutnya memensiunkan, bukan wrap. */
    CHECK_EQ(wos_waitq_init(&wq), 0);
    CHECK_EQ(wq.magic, WOS_WAITQ_DEAD);
    CHECK_EQ(wq.serial, WOS_WAITQ_SERIAL_MAX);

    /* Tidak dapat dihidupkan kembali. */
    CHECK_EQ(wos_waitq_init(&wq), 0);
    CHECK_EQ(wq.magic, WOS_WAITQ_DEAD);

    /* Block pada queue pensiun: tidak pernah tidur. */
    wos_task_id_t a = begin_task("w-ret");
    CHECK(a != 0);
    CHECK_EQ(task_block_on(&wq), 0);
    task_test_end_run();
    CHECK_EQ(task_check_invariants(), 0);

    /* Wake pada queue pensiun: no-op. */
    CHECK_EQ(task_wake_all(&wq), 0);
    CHECK_EQ(task_wake_one(&wq), 0);

    cleanup_task(a);
}

static void test_fifo_order(void)
{
    printf("[W04 FIFO: wake_one membangunkan waiter paling depan]\n");
    env_reset();

    task_test_set_block_stub(1); /* tetap BLOCKED sampai di-wake manual */

    wos_waitq_t wq = WOS_WAITQ_INIT;
    wos_task_id_t a = begin_task("f-a");
    CHECK(a != 0);
    block_current(&wq, 1);
    wos_task_id_t b = begin_task("f-b");
    CHECK(b != 0);
    block_current(&wq, 1);
    wos_task_id_t c = begin_task("f-c");
    CHECK(c != 0);
    block_current(&wq, 1);

    CHECK_EQ(wq.count, 3);
    CHECK_EQ(task_check_invariants(), 0);

    wos_task_info_t info;
    CHECK_EQ(task_wake_one(&wq), 1);
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(task_get_info(b, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);

    CHECK_EQ(task_wake_one(&wq), 1);
    CHECK_EQ(task_get_info(b, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(task_get_info(c, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);

    CHECK_EQ(task_wake_one(&wq), 1);
    CHECK_EQ(task_get_info(c, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(wq.count, 0);
    CHECK_EQ(task_wake_one(&wq), 0); /* kosong */

    /* Ketiganya READY dan antre; jalankan sampai selesai. */
    CHECK_EQ(task_ready_count(), 3);
    while (task_dispatch()) {
        wos_task_id_t id = task_current_id();
        task_test_end_run();
        cleanup_task(id);
    }
    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

static void test_block_wake(void)
{
    printf("[W05 block -> wake -> RUNNING]\n");
    env_reset();

    task_test_set_block_stub(1);
    wos_waitq_t wq = WOS_WAITQ_INIT;

    wos_task_id_t a = begin_task("b-a");
    CHECK(a != 0);
    block_current(&wq, 1);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);
    CHECK_EQ(task_ready_count(), 0); /* BLOCKED tidak di ready queue */
    CHECK_EQ(wq.count, 1);

    CHECK_EQ(task_wake(a), 1);
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(task_ready_count(), 1);

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), a);
    task_test_end_run();
    cleanup_task(a);

    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

static void test_wake_idempotent(void)
{
    printf("[W06 wake ganda dan wake pada non-BLOCKED]\n");
    env_reset();

    task_test_set_block_stub(1);
    wos_waitq_t wq = WOS_WAITQ_INIT;

    wos_task_id_t a = begin_task("d-a");
    CHECK(a != 0);
    block_current(&wq, 1);

    CHECK_EQ(task_wake(a), 1);
    CHECK_EQ(task_wake(a), 0); /* sudah READY */
    CHECK_EQ(wq.count, 0);

    /* Wake pada task READY lain: no-op. */
    wos_task_id_t b = task_create("d-b", entry_noop, 0, 0);
    CHECK(b != 0);
    CHECK_EQ(task_wake(b), 0);

    /* Wake ID basi: no-op. */
    CHECK_EQ(task_wake(0), 0);
    CHECK_EQ(task_wake(0xFFFFFFFFull), 0);

    CHECK_EQ(task_dispatch(), 1);
    wos_task_id_t cur = task_current_id();
    task_test_end_run();
    cleanup_task(cur);
    CHECK_EQ(task_dispatch(), 1);
    cur = task_current_id();
    task_test_end_run();
    cleanup_task(cur);

    CHECK_EQ(task_check_invariants(), 0);
}

static void test_wake_all(void)
{
    printf("[W07 wake_all membangunkan seluruh waiter]\n");
    env_reset();

    task_test_set_block_stub(1);
    wos_waitq_t wq = WOS_WAITQ_INIT;

    wos_task_id_t ids[4];
    for (int i = 0; i < 4; i++) {
        ids[i] = begin_task("all-x");
        CHECK(ids[i] != 0);
        block_current(&wq, 1);
    }
    CHECK_EQ(wq.count, 4);
    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(task_check_invariants(), 0);

    CHECK_EQ(task_wake_all(&wq), 4);
    CHECK_EQ(wq.count, 0);
    CHECK_EQ(task_ready_count(), 4);
    CHECK_EQ(task_check_invariants(), 0);

    while (task_dispatch()) {
        wos_task_id_t id = task_current_id();
        task_test_end_run();
        cleanup_task(id);
    }
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

static void test_wait_pred_true(void)
{
    printf("[W08 predikat sudah true: tidak pernah block]\n");
    env_reset();

    wos_waitq_t wq = WOS_WAITQ_INIT;
    int flag = 1;

    wos_task_id_t a = begin_task("p-true");
    CHECK(a != 0);

    wos_task_stats_t s0, s1;
    task_get_stats(&s0);
    CHECK_EQ(task_wait_on(&wq, pred_flag, &flag), 1);
    task_get_stats(&s1);
    CHECK_EQ(s1.blocks, s0.blocks); /* tidak ada transisi BLOCKED */
    CHECK_EQ(wq.count, 0);
    task_test_end_run();

    cleanup_task(a);
    CHECK_EQ(task_check_invariants(), 0);
}

static int pred_flag(void *arg)
{
    return (*(int *)arg) != 0;
}

static int pred_count3(void *arg)
{
    int *calls = (int *)arg;
    (*calls)++;
    return *calls >= 3;
}

static void test_wait_pred_repeat(void)
{
    printf("[W09 predikat false berulang lalu true]\n");
    env_reset();

    /* Stub default membangunkan segera: loop harus mengevaluasi ulang. */
    wos_waitq_t wq = WOS_WAITQ_INIT;
    int calls = 0;

    wos_task_id_t a = begin_task("p-rep");
    CHECK(a != 0);

    wos_task_stats_t s0, s1;
    task_get_stats(&s0);
    CHECK_EQ(task_wait_on(&wq, pred_count3, &calls), 1);
    task_get_stats(&s1);

    CHECK_EQ(calls, 3);                    /* dievaluasi ulang tiap resume */
    CHECK_EQ(s1.blocks - s0.blocks, 2);    /* dua kali block sebelum true */
    CHECK_EQ(wq.count, 0);                 /* tidak tertinggal di queue */
    task_test_end_run();

    cleanup_task(a);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_release_blocked(void)
{
    printf("[W10 release terhadap BLOCKED]\n");
    env_reset();

    task_test_set_block_stub(1);
    wos_waitq_t wq = WOS_WAITQ_INIT;

    wos_task_id_t a = begin_task("rel-a");
    CHECK(a != 0);
    block_current(&wq, 1);
    CHECK_EQ(wq.count, 1);

    CHECK_EQ(task_release(a), 1);
    CHECK_EQ(wq.count, 0);
    CHECK_EQ(wq.head, 0);
    CHECK_EQ(wq.tail, 0);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 0); /* slot kembali UNUSED */
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);

    /* Queue masih dapat dipakai setelah waiter dilepas. */
    wos_task_id_t b = begin_task("rel-b");
    CHECK(b != 0);
    block_current(&wq, 1);
    CHECK_EQ(task_wake(b), 1);
    CHECK_EQ(task_dispatch(), 1);
    task_test_end_run();
    cleanup_task(b);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_context_rejection(void)
{
    printf("[W11 matriks penolakan konteks]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_waitq_t wq = WOS_WAITQ_INIT;
    int zero = 0;

    /* Bootstrap (tidak ada task RUNNING). */
    CHECK_EQ(task_block_on(&wq), 0);
    CHECK_EQ(task_wait_on(&wq, pred_flag, &zero), 0);
    CHECK_EQ(wq.count, 0);

    /* Dari ISR: block ditolak, wake tetap boleh. */
    wos_task_id_t a = begin_task("ctx-a");
    CHECK(a != 0);
    g_in_isr = 1;
    CHECK_EQ(task_block_on(&wq), 0);
    g_in_isr = 0;
    CHECK_EQ(wq.count, 0);
    block_current(&wq, 1);
    g_in_isr = 1;
    CHECK_EQ(task_wake(a), 1);
    g_in_isr = 0;
    CHECK_EQ(task_dispatch(), 1);
    task_test_end_run();
    cleanup_task(a);

    /* Argumen NULL. */
    CHECK_EQ(task_block_on(0), 0);
    CHECK_EQ(task_wait_on(0, pred_flag, &zero), 0);

    /* IF=0: block ditolak, wake tetap boleh. */
    wos_task_id_t b = begin_task("ctx-b");
    CHECK(b != 0);
    g_if = 0;
    CHECK_EQ(task_block_on(&wq), 0);
    g_if = 1;
    block_current(&wq, 1);
    g_if = 0;
    CHECK_EQ(task_wake(b), 1);
    g_if = 1;
    CHECK_EQ(task_dispatch(), 1);
    task_test_end_run();
    cleanup_task(b);

    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(wq.count, 0);
}

static void test_corruption_identity(void)
{
    printf("[W12 serial mismatch -> korupsi]\n");
    env_reset();

    task_test_set_block_stub(1);
    wos_waitq_t wq = WOS_WAITQ_INIT;

    wos_task_id_t a = begin_task("c-id");
    CHECK(a != 0);
    block_current(&wq, 1);

    uint32_t c0 = task_waitq_corruption();
    wq.serial++; /* queue "di-init ulang" di belakang task */

    EXPECT_CORRUPT((void)task_wake(a));
    CHECK(task_waitq_corruption() > c0);

    /* State tidak diubah: masih BLOCKED dan masih di rantai. */
    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);
    CHECK_EQ(wq.count, 1);

    /* Pulihkan agar cleanup konsisten. */
    wq.serial--;
    CHECK_EQ(task_wake(a), 1);
    CHECK_EQ(task_dispatch(), 1);
    task_test_end_run();
    cleanup_task(a);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_corruption_chain(void)
{
    printf("[W13 rantai rusak dan count mismatch -> korupsi]\n");
    env_reset();

    task_test_set_block_stub(1);
    wos_waitq_t wq = WOS_WAITQ_INIT;

    wos_task_id_t a = begin_task("c-ch");
    CHECK(a != 0);
    block_current(&wq, 1);

    /* count tidak sama dengan panjang rantai. */
    wq.count = 5;
    uint32_t c0 = task_waitq_corruption();
    EXPECT_CORRUPT((void)task_wake_all(&wq));
    CHECK(task_waitq_corruption() > c0);

    /* head di luar rentang. */
    wq.count = 1;
    uint8_t good_head = wq.head;
    wq.head = 99;
    c0 = task_waitq_corruption();
    EXPECT_CORRUPT((void)task_wake_one(&wq));
    CHECK(task_waitq_corruption() > c0);

    wq.head = good_head;
    CHECK_EQ(task_check_invariants(), 0);

    CHECK_EQ(task_wake(a), 1);
    CHECK_EQ(task_dispatch(), 1);
    task_test_end_run();
    cleanup_task(a);
}

static void test_no_leak(void)
{
    printf("[W14 siklus berulang tanpa kebocoran]\n");
    env_reset();

    task_test_set_block_stub(1);
    wos_waitq_t wq = WOS_WAITQ_INIT;

    for (int i = 0; i < 8; i++) {
        wos_task_id_t a = begin_task("leak-a");
        CHECK(a != 0);
        block_current(&wq, 1);
        CHECK_EQ(task_wake(a), 1);
        CHECK_EQ(task_dispatch(), 1);
        task_test_end_run();
        cleanup_task(a);
        CHECK_EQ(wq.count, 0);
    }

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(st.created, 8);
    CHECK_EQ(st.reaped, 8);
    CHECK_EQ(st.blocks, 8);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_bounds_append(void)
{
    printf("[W15 batas indeks: append menolak tail di luar rentang]\n");
    env_reset();

    task_test_set_block_stub(1);
    wos_waitq_t wq = WOS_WAITQ_INIT;

    wos_task_id_t a = begin_task("bnd-a");
    CHECK(a != 0);

    /* tail rusak: tanpa validasi, append akan menulis g_tasks[98]. */
    wq.tail = 99;
    uint32_t c0 = task_waitq_corruption();
    EXPECT_CORRUPT((void)task_block_on(&wq));
    CHECK(task_waitq_corruption() > c0);

    /* Tidak ada mutasi sebelum panic: task tetap RUNNING, queue tetap kosong. */
    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_RUNNING);
    CHECK_EQ(wq.count, 0);
    CHECK_EQ(wq.head, 0);

    /* head rusak juga ditolak sebelum dipakai (masih di konteks task). */
    wq.tail = 0;
    wq.head = 99;
    c0 = task_waitq_corruption();
    EXPECT_CORRUPT((void)task_block_on(&wq));
    CHECK(task_waitq_corruption() > c0);
    CHECK_EQ(wq.count, 0);

    wq.head = 0;
    task_test_end_run();
    cleanup_task(a);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_bounds_unlink(void)
{
    printf("[W16 batas indeks: unlink menolak head di luar rentang]\n");
    env_reset();

    task_test_set_block_stub(1);
    wos_waitq_t wq = WOS_WAITQ_INIT;

    wos_task_id_t a = begin_task("bnd-b");
    CHECK(a != 0);
    block_current(&wq, 1);
    CHECK_EQ(wq.count, 1);

    /* Rantai dirusak: release harus berhenti di panic, bukan g_tasks[98]. */
    uint8_t good_head = wq.head;
    wq.head = 99;
    uint32_t c0 = task_waitq_corruption();
    EXPECT_CORRUPT((void)task_release(a));
    CHECK(task_waitq_corruption() > c0);

    /* Task belum dilepas: masih BLOCKED dan slot masih terpakai. */
    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);
    CHECK_EQ(wq.count, 1);

    /* Pulihkan lalu bersihkan lewat jalur normal. */
    wq.head = good_head;
    CHECK_EQ(task_wake(a), 1);
    CHECK_EQ(task_dispatch(), 1);
    task_test_end_run();
    cleanup_task(a);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

static void test_bounds_zero_indices(void)
{
    printf("[W17 head/tail nol dan count tidak konsisten ditolak]\n");
    env_reset();

    task_test_set_block_stub(1);
    wos_waitq_t wq = WOS_WAITQ_INIT;

    wos_task_id_t a = begin_task("z-a");
    CHECK(a != 0);
    block_current(&wq, 1);
    wos_task_id_t b = begin_task("z-b");
    CHECK(b != 0);
    block_current(&wq, 1);
    CHECK_EQ(wq.count, 2);

    uint8_t good_head = wq.head;
    uint8_t good_tail = wq.tail;

    /* Task ketiga tetap RUNNING dan mencoba block pada queue yang rusak. */
    wos_task_id_t c = begin_task("z-c");
    CHECK(c != 0);

    /* tail = 0 padahal queue non-kosong: append akan menimpa head. */
    wq.tail = 0;
    uint32_t c0 = task_waitq_corruption();
    EXPECT_CORRUPT((void)task_block_on(&wq));
    CHECK(task_waitq_corruption() > c0);
    CHECK_EQ(wq.count, 2);          /* tidak ada mutasi */
    CHECK_EQ(wq.head, good_head);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(c, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_RUNNING); /* tidak pernah block */

    /* head = 0 padahal queue non-kosong: seluruh rantai tak terjangkau. */
    wq.tail = good_tail;
    wq.head = 0;
    c0 = task_waitq_corruption();
    EXPECT_CORRUPT((void)task_block_on(&wq));
    CHECK(task_waitq_corruption() > c0);
    CHECK_EQ(wq.count, 2);
    CHECK_EQ(wq.tail, good_tail);

    /* count tidak sama dengan panjang rantai. */
    wq.head = good_head;
    wq.count = 3;
    c0 = task_waitq_corruption();
    EXPECT_CORRUPT((void)task_block_on(&wq));
    CHECK(task_waitq_corruption() > c0);
    CHECK_EQ(wq.count, 3); /* nilai rusak tidak diubah oleh append */

    /* Pulihkan: queue harus kembali sehat dan dapat dipakai. */
    wq.count = 2;
    CHECK_EQ(task_check_invariants(), 0);

    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(c), 1);
    CHECK_EQ(task_reap(), 1);

    CHECK_EQ(task_wake_all(&wq), 2);
    CHECK_EQ(wq.count, 0);
    CHECK_EQ(task_check_invariants(), 0);

    while (task_dispatch()) {
        wos_task_id_t id = task_current_id();
        task_test_end_run();
        cleanup_task(id);
    }
    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(task_check_invariants(), 0);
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
    printf("WowokOS Next - unit test wait queue\n\n");

    test_init_lifecycle();
    test_reinit_with_waiter();
    test_retired_queue();
    test_fifo_order();
    test_block_wake();
    test_wake_idempotent();
    test_wake_all();
    test_wait_pred_true();
    test_wait_pred_repeat();
    test_release_blocked();
    test_context_rejection();
    test_corruption_identity();
    test_corruption_chain();
    test_bounds_append();
    test_bounds_unlink();
    test_bounds_zero_indices();
    test_no_leak();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
