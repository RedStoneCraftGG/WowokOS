/*
 * WowokOS Next - unit test mutex dan counting semaphore (N7.7.3.2)
 *
 * Membuktikan bookkeeping modul sync di atas wait queue N7.7.2: ownership,
 * fast path, jalur menunggu, kebijakan wake, overflow, konteks, dan lifecycle.
 *
 * Host TIDAK menjalankan assembly: stub task_switch_blocked() mensimulasikan
 * bootstrap. Mode `task_test_set_block_stub(1)` membiarkan task BLOCKED agar
 * state dapat diperiksa. Perilaku context switch dan IF runtime hanya
 * dibuktikan di QEMU.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/paging.h"
#include "wos/kwork.h"
#include "wos/sync.h"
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

/* ------------------------------ fixtures ----------------------------- */

static void env_reset(void)
{
    g_in_isr = 0;
    g_if = 1;
    g_depth = 0;
    g_used = 0;
    g_live = 0;

    task_test_set_block_stub(0);
    task_test_set_wq_corrupt_handler(0);
    task_test_reset();
    kwork_test_reset();
    (void)task_init();
    (void)kwork_init();
}

static void entry_noop(void *ctx)
{
    (void)ctx;
}

/* Membuat task dan menjalankannya sampai RUNNING. */
static wos_task_id_t begin_task(const char *name)
{
    wos_task_id_t id = task_create(name, entry_noop, 0, 0);
    if (id == 0)
        return 0;
    if (!task_dispatch())
        return 0;
    return id;
}

static void end_current_task(wos_task_id_t id)
{
    task_test_end_run();
    (void)task_test_mark_terminated(id);
    (void)task_reap();
}

/* ------------------------------- mutex ------------------------------- */

static void test_mutex_init(void)
{
    printf("[S01 mutex init dan re-init]\n");
    env_reset();

    wos_mutex_t m = WOS_MUTEX_INIT;
    CHECK_EQ(m.owner, 0);

    CHECK_EQ(wos_mutex_init(0), 0);
    CHECK_EQ(wos_mutex_init(&m), 1);
    CHECK_EQ(m.owner, 0);
    CHECK_EQ(m.acquisitions, 0);

    /* Re-init saat bersih: boleh, counter diagnostik direset. */
    m.acquisitions = 7;
    CHECK_EQ(wos_mutex_init(&m), 1);
    CHECK_EQ(m.acquisitions, 0);

    /* Re-init saat dimiliki: ditolak, owner tidak hilang. */
    wos_task_id_t a = begin_task("mi-a");
    CHECK(a != 0);
    CHECK_EQ(wos_mutex_lock(&m), 1);
    CHECK_EQ(wos_mutex_init(&m), 0);
    CHECK_EQ(m.owner, a);
    CHECK_EQ(wos_mutex_unlock(&m), 1);
    end_current_task(a);

    CHECK_EQ(wos_mutex_audit(&m), 0);
    CHECK_EQ(g_live, 0);
}

static void test_mutex_try_lock(void)
{
    printf("[S02 try_lock bebas, sibuk, dan self]\n");
    env_reset();

    wos_mutex_t m = WOS_MUTEX_INIT;
    CHECK_EQ(wos_mutex_init(&m), 1);

    wos_task_id_t a = begin_task("tl-a");
    CHECK(a != 0);

    CHECK_EQ(wos_mutex_try_lock(&m), 1);
    CHECK_EQ(m.owner, a);
    CHECK_EQ(m.acquisitions, 1);

    /* Self-lock ditolak, state tidak berubah. */
    CHECK_EQ(wos_mutex_try_lock(&m), 0);
    CHECK_EQ(m.owner, a);

    /* Task lain: sibuk. */
    wos_task_id_t b = task_create("tl-b", entry_noop, 0, 0);
    CHECK(b != 0);
    end_current_task(a);

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), b);
    CHECK_EQ(wos_mutex_try_lock(&m), 0);
    CHECK_EQ(m.owner, a); /* tetap milik A */
    end_current_task(b);

    CHECK_EQ(wos_mutex_audit(&m), 1); /* owner A sudah tidak ada: basi */
    CHECK_EQ(g_live, 0);
}

static void test_mutex_lock_unlock(void)
{
    printf("[S03 lock/unlock happy path dan aturan owner]\n");
    env_reset();

    wos_mutex_t m = WOS_MUTEX_INIT;
    CHECK_EQ(wos_mutex_init(&m), 1);

    wos_task_id_t a = begin_task("lu-a");
    CHECK(a != 0);
    CHECK_EQ(wos_mutex_lock(&m), 1);
    CHECK_EQ(m.owner, a);
    CHECK_EQ(wos_mutex_unlock(&m), 1);
    CHECK_EQ(m.owner, 0);

    /* Double unlock: bukan owner. */
    CHECK_EQ(wos_mutex_unlock(&m), 0);

    /* Non-owner unlock. */
    CHECK_EQ(wos_mutex_lock(&m), 1);
    end_current_task(a);

    wos_task_id_t b = begin_task("lu-b");
    CHECK(b != 0);
    CHECK_EQ(wos_mutex_unlock(&m), 0); /* owner A, bukan B */
    CHECK_EQ(m.owner, a);
    end_current_task(b);

    CHECK_EQ(g_live, 0);
}

static void test_mutex_self_lock(void)
{
    printf("[S04 self-lock pada lock() gagal tanpa menunggu]\n");
    env_reset();

    wos_mutex_t m = WOS_MUTEX_INIT;
    CHECK_EQ(wos_mutex_init(&m), 1);

    wos_task_id_t a = begin_task("sl-a");
    CHECK(a != 0);
    CHECK_EQ(wos_mutex_lock(&m), 1);

    wos_task_stats_t s0, s1;
    task_get_stats(&s0);
    CHECK_EQ(wos_mutex_lock(&m), 0); /* ditolak, bukan deadlock */
    task_get_stats(&s1);
    CHECK_EQ(s1.blocks, s0.blocks);  /* tidak ada transisi BLOCKED */
    CHECK_EQ(m.wq.count, 0);
    CHECK_EQ(m.owner, a);

    CHECK_EQ(wos_mutex_unlock(&m), 1);
    end_current_task(a);
    CHECK_EQ(g_live, 0);
}

static void test_mutex_contention(void)
{
    printf("[S05 kontensi: satu waiter dibangunkan unlock]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_mutex_t m = WOS_MUTEX_INIT;
    CHECK_EQ(wos_mutex_init(&m), 1);

    wos_task_id_t a = begin_task("ct-a");
    wos_task_id_t b = task_create("ct-b", entry_noop, 0, 0);
    CHECK(a != 0 && b != 0);

    CHECK_EQ(wos_mutex_lock(&m), 1); /* A memegang */
    CHECK_EQ(task_yield(), 1);       /* A -> READY, queue [B, A] */
    task_test_end_run();             /* host: yield tidak melakukan switch */

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), b);
    CHECK_EQ(wos_mutex_lock(&m), 0); /* B menunggu */
    CHECK_EQ(m.wq.count, 1);
    CHECK_EQ(m.contentions, 1);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(b, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);
    task_test_end_run();

    /* A lanjut, unlock membangunkan tepat satu. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), a);
    CHECK_EQ(wos_mutex_unlock(&m), 1);
    CHECK_EQ(m.owner, 0);
    CHECK_EQ(m.wq.count, 0);
    CHECK_EQ(task_get_info(b, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    end_current_task(a); /* A selesai; hanya B yang tersisa */

    /* B bangun lalu mengambil sendiri (tanpa handoff). */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), b);
    CHECK_EQ(wos_mutex_try_lock(&m), 1);
    CHECK_EQ(m.owner, b);
    CHECK_EQ(wos_mutex_unlock(&m), 1);
    end_current_task(b);

    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

static void test_mutex_two_waiters(void)
{
    printf("[S06 dua waiter: unlock membangunkan satu saja]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_mutex_t m = WOS_MUTEX_INIT;
    CHECK_EQ(wos_mutex_init(&m), 1);

    wos_task_id_t a = begin_task("tw-a");
    wos_task_id_t b = task_create("tw-b", entry_noop, 0, 0);
    wos_task_id_t c = task_create("tw-c", entry_noop, 0, 0);
    CHECK(a != 0 && b != 0 && c != 0);

    CHECK_EQ(wos_mutex_lock(&m), 1);
    CHECK_EQ(task_yield(), 1); /* A -> READY, queue [B, C, A] */
    task_test_end_run();

    CHECK_EQ(task_dispatch(), 1); /* B */
    CHECK_EQ(task_current_id(), b);
    CHECK_EQ(wos_mutex_lock(&m), 0);
    task_test_end_run();

    CHECK_EQ(task_dispatch(), 1); /* C */
    CHECK_EQ(task_current_id(), c);
    CHECK_EQ(wos_mutex_lock(&m), 0);
    task_test_end_run();
    CHECK_EQ(m.wq.count, 2);

    /* A unlock: hanya head (B) yang bangun. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), a);
    CHECK_EQ(wos_mutex_unlock(&m), 1);
    CHECK_EQ(m.wq.count, 1);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(b, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(task_get_info(c, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);
    end_current_task(a);

    /* B mengambil, unlock membangunkan C, C mengambil. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), b);
    CHECK_EQ(wos_mutex_lock(&m), 1);
    CHECK_EQ(wos_mutex_unlock(&m), 1);
    CHECK_EQ(m.wq.count, 0);
    end_current_task(b);

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), c);
    CHECK_EQ(wos_mutex_lock(&m), 1);
    CHECK_EQ(wos_mutex_unlock(&m), 1);
    end_current_task(c);

    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

static void test_mutex_contexts(void)
{
    printf("[S07 konteks tidak sah ditolak]\n");
    env_reset();

    wos_mutex_t m = WOS_MUTEX_INIT;
    CHECK_EQ(wos_mutex_init(&m), 1);

    /* Bootstrap. */
    CHECK_EQ(wos_mutex_lock(&m), 0);
    CHECK_EQ(wos_mutex_try_lock(&m), 0);
    CHECK_EQ(wos_mutex_unlock(&m), 0);
    CHECK_EQ(m.owner, 0);

    wos_task_id_t a = begin_task("cx-a");
    CHECK(a != 0);

    /* ISR. */
    g_in_isr = 1;
    CHECK_EQ(wos_mutex_lock(&m), 0);
    CHECK_EQ(wos_mutex_try_lock(&m), 0);
    CHECK_EQ(wos_mutex_unlock(&m), 0);
    g_in_isr = 0;

    /* IF=0. */
    g_if = 0;
    CHECK_EQ(wos_mutex_lock(&m), 0);
    CHECK_EQ(wos_mutex_try_lock(&m), 0);
    g_if = 1;

    CHECK_EQ(m.owner, 0);
    end_current_task(a);
    CHECK_EQ(g_live, 0);
}

static wos_mutex_t *g_cb_mutex;
static int g_cb_lock_ret = -1;

static void cb_lock(void *ctx)
{
    (void)ctx;
    g_cb_lock_ret = wos_mutex_lock(g_cb_mutex);
}

static void test_mutex_callback(void)
{
    printf("[S08 lock dari callback work queue ditolak]\n");
    env_reset();

    wos_mutex_t m = WOS_MUTEX_INIT;
    CHECK_EQ(wos_mutex_init(&m), 1);

    g_cb_mutex = &m;
    g_cb_lock_ret = -1;
    CHECK_EQ(kwork_schedule(cb_lock, 0), 1);
    CHECK_EQ(kwork_run(1), 1);
    CHECK_EQ(g_cb_lock_ret, 0);
    CHECK_EQ(m.owner, 0);
}

/* ----------------------------- semaphore ----------------------------- */

static void test_sem_init(void)
{
    printf("[S09 sem init dan batas argumen]\n");
    env_reset();

    wos_sem_t s = { WOS_WAITQ_INIT, 0, 0, 0, 0, 0 };
    CHECK_EQ(wos_sem_init(0, 0, 1), 0);
    CHECK_EQ(wos_sem_init(&s, 0, 0), 0);   /* max 0 */
    CHECK_EQ(wos_sem_init(&s, 3, 2), 0);   /* initial > max */
    CHECK_EQ(wos_sem_init(&s, 2, 4), 1);
    CHECK_EQ(s.count, 2);
    CHECK_EQ(s.max, 4);

    /* Re-init saat ada token: ditolak, token tidak hilang. */
    CHECK_EQ(wos_sem_init(&s, 0, 4), 0);
    CHECK_EQ(s.count, 2);

    /* Habiskan token lalu re-init bersih: boleh. */
    wos_task_id_t a = begin_task("si-a");
    CHECK(a != 0);
    CHECK_EQ(wos_sem_try_wait(&s), 1);
    CHECK_EQ(wos_sem_try_wait(&s), 1);
    CHECK_EQ(s.count, 0);
    CHECK_EQ(wos_sem_init(&s, 1, 4), 1);
    CHECK_EQ(s.count, 1);
    end_current_task(a);

    CHECK_EQ(wos_sem_audit(&s), 0);
    CHECK_EQ(g_live, 0);
}

static void test_sem_fast_path(void)
{
    printf("[S10 try_wait dan wait fast path]\n");
    env_reset();

    wos_sem_t s = { WOS_WAITQ_INIT, 0, 0, 0, 0, 0 };
    CHECK_EQ(wos_sem_init(&s, 2, 3), 1);

    wos_task_id_t a = begin_task("sf-a");
    CHECK(a != 0);

    CHECK_EQ(wos_sem_try_wait(&s), 1);
    CHECK_EQ(s.count, 1);
    CHECK_EQ(wos_sem_wait(&s), 1); /* fast path, tanpa block */
    CHECK_EQ(s.count, 0);
    CHECK_EQ(s.waits, 2);
    CHECK_EQ(wos_sem_try_wait(&s), 0);
    CHECK_EQ(s.waits, 2);

    end_current_task(a);
    CHECK_EQ(g_live, 0);
}

static void test_sem_overflow(void)
{
    printf("[S11 post overflow]\n");
    env_reset();

    wos_sem_t s = { WOS_WAITQ_INIT, 0, 0, 0, 0, 0 };
    CHECK_EQ(wos_sem_init(&s, 0, 2), 1);

    CHECK_EQ(wos_sem_post(&s), 1);
    CHECK_EQ(wos_sem_post(&s), 1);
    CHECK_EQ(s.count, 2);
    CHECK_EQ(wos_sem_post(&s), 0); /* penuh */
    CHECK_EQ(s.count, 2);
    CHECK_EQ(s.overflows, 1);
    CHECK_EQ(s.posts, 2);
}

static void test_sem_wait_block(void)
{
    printf("[S12 wait memblokir lalu post membangunkan]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_sem_t s = { WOS_WAITQ_INIT, 0, 0, 0, 0, 0 };
    CHECK_EQ(wos_sem_init(&s, 0, 4), 1);

    wos_task_id_t a = begin_task("sb-a");
    CHECK(a != 0);
    CHECK_EQ(wos_sem_wait(&s), 0); /* menunggu */
    CHECK_EQ(s.wq.count, 1);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);
    task_test_end_run();

    /* Post dari bootstrap: boleh. */
    CHECK_EQ(wos_sem_post(&s), 1);
    CHECK_EQ(s.count, 1);
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(wos_sem_try_wait(&s), 1);
    CHECK_EQ(s.count, 0);
    end_current_task(a);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_sem_ce1_two_posts(void)
{
    printf("[S13 CE1: dua post membangunkan dua waiter]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_sem_t s = { WOS_WAITQ_INIT, 0, 0, 0, 0, 0 };
    CHECK_EQ(wos_sem_init(&s, 0, 4), 1);

    wos_task_id_t a = begin_task("ce-a");
    CHECK(a != 0);
    CHECK_EQ(wos_sem_wait(&s), 0);
    task_test_end_run();

    wos_task_id_t b = begin_task("ce-b");
    CHECK(b != 0);
    CHECK_EQ(wos_sem_wait(&s), 0);
    task_test_end_run();

    CHECK_EQ(s.wq.count, 2);
    CHECK_EQ(task_ready_count(), 0);

    /* Dua post SEBELUM salah satu waiter berjalan. */
    CHECK_EQ(wos_sem_post(&s), 1);
    CHECK_EQ(wos_sem_post(&s), 1);

    /* Keduanya harus bangun — bukan hanya yang pertama. */
    CHECK_EQ(s.count, 2);
    CHECK_EQ(s.wq.count, 0);
    CHECK_EQ(task_ready_count(), 2);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(task_get_info(b, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);

    CHECK_EQ(task_dispatch(), 1);
    wos_task_id_t first = task_current_id();
    CHECK_EQ(wos_sem_try_wait(&s), 1);
    end_current_task(first);
    CHECK_EQ(task_dispatch(), 1);
    wos_task_id_t second = task_current_id();
    CHECK_EQ(wos_sem_try_wait(&s), 1);
    end_current_task(second);

    CHECK_EQ(s.count, 0);
    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

static void test_sem_isr(void)
{
    printf("[S14 post dari ISR boleh, wait dari ISR ditolak]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_sem_t s = { WOS_WAITQ_INIT, 0, 0, 0, 0, 0 };
    CHECK_EQ(wos_sem_init(&s, 0, 4), 1);

    wos_task_id_t a = begin_task("is-a");
    CHECK(a != 0);
    CHECK_EQ(wos_sem_wait(&s), 0);
    task_test_end_run();

    g_in_isr = 1;
    CHECK_EQ(wos_sem_wait(&s), 0);     /* wait dari ISR ditolak */
    CHECK_EQ(wos_sem_try_wait(&s), 0); /* try_wait juga */
    CHECK_EQ(wos_sem_post(&s), 1);     /* post dari ISR boleh */
    g_in_isr = 0;

    CHECK_EQ(s.count, 1);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(wos_sem_try_wait(&s), 1);
    end_current_task(a);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_retired_queue(void)
{
    printf("[S15 queue pensiun: fast path jalan, blocking gagal]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_sem_t s = { WOS_WAITQ_INIT, 0, 0, 0, 0, 0 };
    CHECK_EQ(wos_sem_init(&s, 1, 4), 1);
    wos_mutex_t m = WOS_MUTEX_INIT;
    CHECK_EQ(wos_mutex_init(&m), 1);

    /* Pensiunkan kedua queue tanpa mengubah token/owner. */
    s.wq.serial = WOS_WAITQ_SERIAL_MAX;
    CHECK_EQ(wos_waitq_init(&s.wq), 0);
    CHECK_EQ(s.wq.magic, WOS_WAITQ_DEAD);
    m.wq.serial = WOS_WAITQ_SERIAL_MAX;
    CHECK_EQ(wos_waitq_init(&m.wq), 0);
    CHECK_EQ(m.wq.magic, WOS_WAITQ_DEAD);

    wos_task_id_t a = begin_task("rq-a");
    CHECK(a != 0);

    /* Fast path tetap berhasil meski queue pensiun. */
    CHECK_EQ(wos_sem_try_wait(&s), 1); /* count 1 -> 0 */
    CHECK_EQ(wos_mutex_try_lock(&m), 1);
    CHECK_EQ(wos_mutex_lock(&m), 0); /* self-lock, tetap ditolak */
    CHECK_EQ(wos_mutex_unlock(&m), 1);

    /* Post tetap boleh; wake_one pada queue pensiun hanya no-op. */
    CHECK_EQ(wos_sem_post(&s), 1);
    CHECK_EQ(wos_sem_wait(&s), 1); /* fast path: count 1 -> 0 */

    /* Blocking path wajib gagal jelas. */
    CHECK_EQ(wos_sem_wait(&s), 0);
    CHECK_EQ(s.wq.count, 0);

    CHECK_EQ(wos_mutex_lock(&m), 1); /* fast path: bebas */
    end_current_task(a);

    wos_task_id_t b = begin_task("rq-b");
    CHECK(b != 0);
    CHECK_EQ(wos_mutex_lock(&m), 0); /* dimiliki A, queue pensiun */
    CHECK_EQ(m.wq.count, 0);         /* tidak pernah menautkan waiter */
    end_current_task(b);
}

static void test_audit(void)
{
    printf("[S16 audit mutex dan semaphore]\n");
    env_reset();

    wos_mutex_t m = WOS_MUTEX_INIT;
    CHECK_EQ(wos_mutex_init(&m), 1);
    CHECK_EQ(wos_mutex_audit(&m), 0);
    CHECK_EQ(wos_mutex_audit(0), 1);

    wos_task_id_t a = begin_task("au-a");
    CHECK(a != 0);
    CHECK_EQ(wos_mutex_lock(&m), 1);
    CHECK_EQ(wos_mutex_audit(&m), 0); /* owner valid */
    end_current_task(a);

    /* Owner basi setelah task di-reap. */
    CHECK_EQ(wos_mutex_audit(&m), 1);

    wos_sem_t s = { WOS_WAITQ_INIT, 0, 0, 0, 0, 0 };
    CHECK_EQ(wos_sem_init(&s, 1, 2), 1);
    CHECK_EQ(wos_sem_audit(&s), 0);
    s.count = 3; /* rusak */
    CHECK_EQ(wos_sem_audit(&s), 1);
    s.count = 1;
    CHECK_EQ(wos_sem_audit(&s), 0);
}

static void test_no_leak(void)
{
    printf("[S17 siklus berulang tanpa kebocoran]\n");
    env_reset();

    wos_mutex_t m = WOS_MUTEX_INIT;
    wos_sem_t s = { WOS_WAITQ_INIT, 0, 0, 0, 0, 0 };
    CHECK_EQ(wos_mutex_init(&m), 1);
    CHECK_EQ(wos_sem_init(&s, 0, 4), 1);

    for (int i = 0; i < 8; i++) {
        wos_task_id_t a = begin_task("nl-a");
        CHECK(a != 0);
        CHECK_EQ(wos_mutex_lock(&m), 1);
        CHECK_EQ(wos_sem_post(&s), 1);
        CHECK_EQ(wos_sem_wait(&s), 1);
        CHECK_EQ(wos_mutex_unlock(&m), 1);
        end_current_task(a);
    }

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(st.created, 8);
    CHECK_EQ(st.reaped, 8);
    CHECK_EQ(m.owner, 0);
    CHECK_EQ(m.wq.count, 0);
    CHECK_EQ(s.count, 0);
    CHECK_EQ(s.wq.count, 0);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(task_check_invariants(), 0);
}

/* --------------------- F1: objek belum diinisialisasi ---------------- */

static void test_uninitialized_objects(void)
{
    printf("[S18 objek belum diinisialisasi ditolak tanpa panic]\n");
    env_reset();

    /* Zero-initialized: magic queue 0. */
    wos_mutex_t m;
    memset(&m, 0, sizeof(m));
    wos_sem_t s;
    memset(&s, 0, sizeof(s));

    /* Bootstrap: konteks sudah ditolak lebih dulu; uji dari task. */
    wos_task_id_t a = begin_task("un-a");
    CHECK(a != 0);

    CHECK_EQ(wos_mutex_lock(&m), 0);
    CHECK_EQ(wos_mutex_try_lock(&m), 0);
    CHECK_EQ(wos_mutex_unlock(&m), 0);
    CHECK_EQ(m.owner, 0); /* tidak ada mutasi */

    CHECK_EQ(wos_sem_wait(&s), 0);     /* dulu panic di wq_append */
    CHECK_EQ(wos_sem_try_wait(&s), 0);
    CHECK_EQ(wos_sem_post(&s), 0);
    CHECK_EQ(s.count, 0);
    CHECK_EQ(s.posts, 0);
    CHECK_EQ(s.overflows, 0);

    /* Objek tetap dapat diinisialisasi setelahnya. */
    CHECK_EQ(wos_mutex_init(&m), 1);
    CHECK_EQ(wos_sem_init(&s, 1, 2), 1);
    CHECK_EQ(wos_mutex_lock(&m), 1);
    CHECK_EQ(wos_mutex_unlock(&m), 1);
    CHECK_EQ(wos_sem_try_wait(&s), 1);

    end_current_task(a);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

/* --------------------- F2: konteks inisialisasi ---------------------- */

static wos_mutex_t g_init_mutex;
static wos_sem_t g_init_sem;
static int g_init_mutex_isr = -1;
static int g_init_sem_isr = -1;
static int g_init_mutex_cb = -1;
static int g_init_sem_cb = -1;

static void cb_init(void *ctx)
{
    (void)ctx;
    g_init_mutex_cb = wos_mutex_init(&g_init_mutex);
    g_init_sem_cb = wos_sem_init(&g_init_sem, 0, 2);
}

static void test_init_contexts(void)
{
    printf("[S19 init hanya dari bootstrap/task]\n");
    env_reset();

    memset(&g_init_mutex, 0, sizeof(g_init_mutex));
    memset(&g_init_sem, 0, sizeof(g_init_sem));

    /* Bootstrap: boleh. */
    CHECK_EQ(wos_mutex_init(&g_init_mutex), 1);
    CHECK_EQ(wos_sem_init(&g_init_sem, 0, 2), 1);

    /* ISR: ditolak, objek tidak berubah. */
    memset(&g_init_mutex, 0, sizeof(g_init_mutex));
    memset(&g_init_sem, 0, sizeof(g_init_sem));
    g_in_isr = 1;
    g_init_mutex_isr = wos_mutex_init(&g_init_mutex);
    g_init_sem_isr = wos_sem_init(&g_init_sem, 0, 2);
    g_in_isr = 0;
    CHECK_EQ(g_init_mutex_isr, 0);
    CHECK_EQ(g_init_sem_isr, 0);
    CHECK_EQ(g_init_mutex.wq.magic, 0);
    CHECK_EQ(g_init_sem.wq.magic, 0);

    /* Callback work queue: ditolak. */
    CHECK_EQ(kwork_schedule(cb_init, 0), 1);
    CHECK_EQ(kwork_run(1), 1);
    CHECK_EQ(g_init_mutex_cb, 0);
    CHECK_EQ(g_init_sem_cb, 0);
    CHECK_EQ(g_init_mutex.wq.magic, 0);
    CHECK_EQ(g_init_sem.wq.magic, 0);

    /* Masih dapat diinisialisasi dari bootstrap setelahnya. */
    CHECK_EQ(wos_mutex_init(&g_init_mutex), 1);
    CHECK_EQ(wos_sem_init(&g_init_sem, 0, 2), 1);
}

/* --------------------- F4: saturasi counter -------------------------- */

static void test_counter_saturation(void)
{
    printf("[S20 counter diagnostik saturasi, bukan wrap]\n");
    env_reset();

    wos_mutex_t m = WOS_MUTEX_INIT;
    wos_sem_t s = { WOS_WAITQ_INIT, 0, 0, 0, 0, 0 };
    CHECK_EQ(wos_mutex_init(&m), 1);
    CHECK_EQ(wos_sem_init(&s, 0, 4), 1);

    wos_task_id_t a = begin_task("sat-a");
    CHECK(a != 0);

    /* acquisitions saturasi, ownership tetap benar. */
    m.acquisitions = 0xFFFFFFFFu;
    CHECK_EQ(wos_mutex_lock(&m), 1);
    CHECK_EQ(m.owner, a);
    CHECK_EQ(m.acquisitions, 0xFFFFFFFFu);
    CHECK_EQ(wos_mutex_unlock(&m), 1);

    /* contentions saturasi. */
    m.contentions = 0xFFFFFFFFu;
    CHECK_EQ(wos_mutex_try_lock(&m), 1);
    CHECK_EQ(m.contentions, 0xFFFFFFFFu);
    CHECK_EQ(wos_mutex_unlock(&m), 1);

    /* posts/waits saturasi; count tetap akurat. */
    s.posts = 0xFFFFFFFFu;
    s.waits = 0xFFFFFFFFu;
    CHECK_EQ(wos_sem_post(&s), 1);
    CHECK_EQ(s.count, 1);
    CHECK_EQ(s.posts, 0xFFFFFFFFu);
    CHECK_EQ(wos_sem_try_wait(&s), 1);
    CHECK_EQ(s.count, 0);
    CHECK_EQ(s.waits, 0xFFFFFFFFu);

    /* overflows saturasi; post tetap ditolak saat penuh. */
    s.overflows = 0xFFFFFFFFu;
    CHECK_EQ(wos_sem_post(&s), 1);
    CHECK_EQ(wos_sem_post(&s), 1);
    CHECK_EQ(wos_sem_post(&s), 1);
    CHECK_EQ(wos_sem_post(&s), 1);
    CHECK_EQ(wos_sem_post(&s), 0); /* penuh */
    CHECK_EQ(s.count, 4);
    CHECK_EQ(s.overflows, 0xFFFFFFFFu);

    end_current_task(a);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

/* --------------------- F5: konteks audit ----------------------------- */

static void test_audit_context(void)
{
    printf("[S21 audit ditolak dari ISR]\n");
    env_reset();

    wos_mutex_t m = WOS_MUTEX_INIT;
    wos_sem_t s = { WOS_WAITQ_INIT, 0, 0, 0, 0, 0 };
    CHECK_EQ(wos_mutex_init(&m), 1);
    CHECK_EQ(wos_sem_init(&s, 0, 2), 1);

    CHECK_EQ(wos_mutex_audit(&m), 0);
    CHECK_EQ(wos_sem_audit(&s), 0);

    g_in_isr = 1;
    CHECK_EQ(wos_mutex_audit(&m), WOS_SYNC_AUDIT_CTX);
    CHECK_EQ(wos_sem_audit(&s), WOS_SYNC_AUDIT_CTX);
    g_in_isr = 0;

    /* Tetap berfungsi setelah konteks kembali normal. */
    CHECK_EQ(wos_mutex_audit(&m), 0);
    CHECK_EQ(wos_sem_audit(&s), 0);
}

/* --------------------- N7.7.4.2: manual-reset event ------------------ */

static void test_event_init(void)
{
    printf("[E01 init dan re-init event]\n");
    env_reset();

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(0), 0);
    CHECK_EQ(wos_event_init(&ev), 1);
    CHECK_EQ(ev.signaled, 0);
    CHECK_EQ(ev.signals, 0);

    /* Re-init saat bersih: boleh, counter direset. */
    ev.signals = 5;
    CHECK_EQ(wos_event_init(&ev), 1);
    CHECK_EQ(ev.signals, 0);

    /* Re-init saat signaled: ditolak, level tidak hilang. */
    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(wos_event_init(&ev), 0);
    CHECK_EQ(ev.signaled, 1);
    CHECK_EQ(wos_event_reset(&ev), 1);

    CHECK_EQ(wos_event_audit(&ev), 0);
}

static void test_event_uninitialized(void)
{
    printf("[E02 objek belum diinisialisasi ditolak]\n");
    env_reset();

    wos_event_t ev;
    memset(&ev, 0, sizeof(ev));

    wos_task_id_t a = begin_task("ev-un");
    CHECK(a != 0);
    CHECK_EQ(wos_event_signal(&ev), 0);
    CHECK_EQ(wos_event_reset(&ev), 0);
    CHECK_EQ(wos_event_try_wait(&ev), 0);
    CHECK_EQ(wos_event_wait(&ev), 0);
    CHECK_EQ(ev.signaled, 0);
    CHECK_EQ(ev.signals, 0);
    end_current_task(a);

    /* Masih dapat diinisialisasi. */
    CHECK_EQ(wos_event_init(&ev), 1);
    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(ev.signaled, 1);
    CHECK_EQ(g_live, 0);
}

static void test_event_signal_before_wait(void)
{
    printf("[E03 signal sebelum wait: waiter langsung lolos]\n");
    env_reset();

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(&ev), 1);
    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(ev.signaled, 1);

    wos_task_id_t a = begin_task("ev-sbw");
    CHECK(a != 0);

    wos_task_stats_t s0, s1;
    task_get_stats(&s0);
    CHECK_EQ(wos_event_wait(&ev), 1); /* tidak menunggu */
    task_get_stats(&s1);
    CHECK_EQ(s1.blocks, s0.blocks);
    CHECK_EQ(ev.wq.count, 0);
    CHECK_EQ(wos_event_try_wait(&ev), 1);

    end_current_task(a);
    CHECK_EQ(g_live, 0);
}

static void test_event_wait_before_signal(void)
{
    printf("[E04 wait sebelum signal]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(&ev), 1);

    wos_task_id_t a = begin_task("ev-wbs");
    CHECK(a != 0);
    CHECK_EQ(wos_event_wait(&ev), 0); /* menunggu */
    CHECK_EQ(ev.wq.count, 1);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);
    task_test_end_run();

    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(ev.wq.count, 0);
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(wos_event_try_wait(&ev), 1);
    end_current_task(a);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_event_many_waiters(void)
{
    printf("[E05 satu signal membangunkan semua waiter]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(&ev), 1);

    wos_task_id_t ids[3];
    for (int i = 0; i < 3; i++) {
        ids[i] = begin_task("ev-many");
        CHECK(ids[i] != 0);
        CHECK_EQ(wos_event_wait(&ev), 0);
        task_test_end_run();
    }
    CHECK_EQ(ev.wq.count, 3);
    CHECK_EQ(task_ready_count(), 0);

    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(ev.wq.count, 0);
    CHECK_EQ(task_ready_count(), 3);
    CHECK_EQ(ev.wakes, 3);

    for (int i = 0; i < 3; i++) {
        CHECK_EQ(task_dispatch(), 1);
        wos_task_id_t cur = task_current_id();
        CHECK_EQ(wos_event_try_wait(&ev), 1); /* level tetap menyala */
        end_current_task(cur);
    }
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

static void test_event_repeat_and_reset(void)
{
    printf("[E06 signal berulang dan reset]\n");
    env_reset();

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(&ev), 1);

    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(wos_event_signal(&ev), 1); /* idempoten */
    CHECK_EQ(ev.signaled, 1);
    CHECK_EQ(ev.signals, 2);

    CHECK_EQ(wos_event_reset(&ev), 1);
    CHECK_EQ(ev.signaled, 0);
    CHECK_EQ(ev.resets, 1);
    CHECK_EQ(wos_event_try_wait(&ev), 0);

    /* Wait setelah reset harus memblokir lagi. */
    task_test_set_block_stub(1);
    wos_task_id_t a = begin_task("ev-rs");
    CHECK(a != 0);
    CHECK_EQ(wos_event_wait(&ev), 0);
    CHECK_EQ(ev.wq.count, 1);
    task_test_end_run();

    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(task_dispatch(), 1);
    end_current_task(a);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_event_reset_before_resume(void)
{
    printf("[E07 reset lalu wait baru: memblokir lagi (host)]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(&ev), 1);

    wos_task_id_t a = begin_task("ev-rbr");
    CHECK(a != 0);
    CHECK_EQ(wos_event_wait(&ev), 0);
    task_test_end_run();

    /* Signal lalu reset sebelum waiter dijalankan. */
    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(wos_event_reset(&ev), 1);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY); /* sudah dibangunkan */

    /* BATASAN HOST: panggilan di bawah adalah panggilan wait BARU dari task
     * yang sudah dilanjutkan, bukan resume di dalam loop task_wait_on().
     * Re-block pada waiter yang sebelumnya dibangunkan dibuktikan di QEMU
     * lewat ev_reset_blocks = 2. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(wos_event_wait(&ev), 0);
    CHECK_EQ(ev.wq.count, 1);
    task_test_end_run();

    /* Signal ulang membebaskannya. */
    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(wos_event_try_wait(&ev), 1);
    wos_task_id_t cur = task_current_id();
    end_current_task(cur);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

static void test_event_isr(void)
{
    printf("[E08 signal dari ISR dan matriks konteks]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(&ev), 1);

    /* Bootstrap: wait/try_wait ditolak, signal/reset boleh. */
    CHECK_EQ(wos_event_wait(&ev), 0);
    CHECK_EQ(wos_event_try_wait(&ev), 0);
    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(wos_event_reset(&ev), 1);

    wos_task_id_t a = begin_task("ev-isr");
    CHECK(a != 0);
    CHECK_EQ(wos_event_wait(&ev), 0);
    task_test_end_run();

    g_in_isr = 1;
    CHECK_EQ(wos_event_wait(&ev), 0);
    CHECK_EQ(wos_event_try_wait(&ev), 0);
    CHECK_EQ(wos_event_signal(&ev), 1); /* signal dari ISR boleh */
    g_in_isr = 0;

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);

    CHECK_EQ(task_dispatch(), 1);
    end_current_task(a);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_event_retired(void)
{
    printf("[E09 queue pensiun]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(&ev), 1);
    ev.wq.serial = WOS_WAITQ_SERIAL_MAX;
    CHECK_EQ(wos_waitq_init(&ev.wq), 0);
    CHECK_EQ(ev.wq.magic, WOS_WAITQ_DEAD);

    wos_task_id_t a = begin_task("ev-ret");
    CHECK(a != 0);

    /* Fast path tetap berjalan; wake tidak mungkin. */
    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(ev.signaled, 1);
    CHECK_EQ(wos_event_try_wait(&ev), 1);
    /* Level menyala: wait lolos lewat predikat tanpa menyentuh queue pensiun. */
    CHECK_EQ(wos_event_wait(&ev), 1);
    CHECK_EQ(ev.wq.count, 0);
    CHECK_EQ(wos_event_reset(&ev), 1);
    CHECK_EQ(wos_event_try_wait(&ev), 0);

    /* Blocking path wajib gagal jelas. */
    CHECK_EQ(wos_event_wait(&ev), 0);
    CHECK_EQ(ev.wq.count, 0);
    end_current_task(a);
}

static void test_event_release_waiter(void)
{
    printf("[E10 task_release saat menunggu event]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(&ev), 1);

    wos_task_id_t a = begin_task("ev-rel");
    CHECK(a != 0);
    CHECK_EQ(wos_event_wait(&ev), 0);
    task_test_end_run();
    CHECK_EQ(ev.wq.count, 1);

    CHECK_EQ(task_release(a), 1);
    CHECK_EQ(ev.wq.count, 0);
    CHECK_EQ(ev.wq.head, 0);
    CHECK_EQ(ev.wq.tail, 0);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

static void test_event_saturation(void)
{
    printf("[E11 saturasi counter event]\n");
    env_reset();

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(&ev), 1);

    ev.signals = 0xFFFFFFFFu;
    ev.resets = 0xFFFFFFFFu;
    ev.wakes = 0xFFFFFFFFu;

    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(ev.signals, 0xFFFFFFFFu);
    CHECK_EQ(ev.signaled, 1);

    CHECK_EQ(wos_event_reset(&ev), 1);
    CHECK_EQ(ev.resets, 0xFFFFFFFFu);
    CHECK_EQ(ev.signaled, 0);

    /* wakes saturasi saat ada waiter nyata. */
    task_test_set_block_stub(1);
    wos_task_id_t a = begin_task("ev-sat");
    CHECK(a != 0);
    CHECK_EQ(wos_event_wait(&ev), 0);
    task_test_end_run();
    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(ev.wakes, 0xFFFFFFFFu);
    CHECK_EQ(ev.signaled, 1);

    CHECK_EQ(task_dispatch(), 1);
    end_current_task(a);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_event_audit(void)
{
    printf("[E12 audit event]\n");
    env_reset();
    task_test_set_block_stub(1);

    /* Objek belum diinisialisasi tidak boleh dilaporkan sehat. */
    wos_event_t zero;
    memset(&zero, 0, sizeof(zero));
    CHECK_EQ(wos_event_audit(&zero), 4);

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(&ev), 1);
    CHECK_EQ(wos_event_audit(&ev), 0);
    CHECK_EQ(wos_event_audit(0), 1);

    g_in_isr = 1;
    CHECK_EQ(wos_event_audit(&ev), WOS_SYNC_AUDIT_CTX);
    g_in_isr = 0;

    /* Level bukan boolean. */
    ev.signaled = 2;
    CHECK_EQ(wos_event_audit(&ev), 1);
    ev.signaled = 0;

    /* Level menyala sementara waiter masih tertaut: tidak konsisten. */
    wos_task_id_t a = begin_task("ev-aud");
    CHECK(a != 0);
    CHECK_EQ(wos_event_wait(&ev), 0);
    task_test_end_run();
    ev.signaled = 1; /* dipaksa */
    CHECK_EQ(wos_event_audit(&ev), 2);
    ev.signaled = 0;

    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(task_dispatch(), 1);
    end_current_task(a);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_event_no_leak(void)
{
    printf("[E13 siklus event tanpa kebocoran]\n");
    env_reset();

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(&ev), 1);

    for (int i = 0; i < 8; i++) {
        wos_task_id_t a = begin_task("ev-nl");
        CHECK(a != 0);
        CHECK_EQ(wos_event_signal(&ev), 1);
        CHECK_EQ(wos_event_wait(&ev), 1); /* level menyala */
        CHECK_EQ(wos_event_reset(&ev), 1);
        end_current_task(a);
    }

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(ev.signaled, 0);
    CHECK_EQ(ev.wq.count, 0);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_event_reinit_with_waiter(void)
{
    printf("[E14 re-init ditolak saat waiter terdaftar]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_event_t ev = WOS_EVENT_INIT;
    CHECK_EQ(wos_event_init(&ev), 1);
    ev.signals = 3; /* penanda: re-init yang ditolak tidak boleh mereset counter */

    wos_task_id_t a = begin_task("ev-rw");
    CHECK(a != 0);
    CHECK_EQ(wos_event_wait(&ev), 0);
    task_test_end_run();

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);
    CHECK_EQ(ev.wq.count, 1);

    /* Re-init harus gagal tanpa mengubah queue, level, counter, atau waiter. */
    CHECK_EQ(wos_event_init(&ev), 0);
    CHECK_EQ(ev.wq.count, 1);
    CHECK_EQ(ev.signaled, 0);
    CHECK_EQ(ev.signals, 3);
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);
    CHECK_EQ(task_check_invariants(), 0);

    /* Waiter tetap dapat dilanjutkan setelah penolakan. */
    CHECK_EQ(wos_event_signal(&ev), 1);
    CHECK_EQ(ev.wq.count, 0);
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(task_dispatch(), 1);
    end_current_task(a);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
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
    printf("WowokOS Next - unit test mutex + semaphore\n\n");

    test_mutex_init();
    test_mutex_try_lock();
    test_mutex_lock_unlock();
    test_mutex_self_lock();
    test_mutex_contention();
    test_mutex_two_waiters();
    test_mutex_contexts();
    test_mutex_callback();
    test_sem_init();
    test_sem_fast_path();
    test_sem_overflow();
    test_sem_wait_block();
    test_sem_ce1_two_posts();
    test_sem_isr();
    test_retired_queue();
    test_audit();
    test_uninitialized_objects();
    test_init_contexts();
    test_counter_saturation();
    test_audit_context();
    test_event_init();
    test_event_uninitialized();
    test_event_signal_before_wait();
    test_event_wait_before_signal();
    test_event_many_waiters();
    test_event_repeat_and_reset();
    test_event_reset_before_resume();
    test_event_isr();
    test_event_retired();
    test_event_release_waiter();
    test_event_saturation();
    test_event_audit();
    test_event_reinit_with_waiter();
    test_event_no_leak();
    test_no_leak();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
