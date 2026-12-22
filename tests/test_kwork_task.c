/*
 * WowokOS Next - unit test integrasi deferred work -> task (N7.6c.3)
 *
 * Membuktikan jalur nyata tanpa scheduler kedua:
 *   kwork_schedule() -> kwork_run() -> callback -> task_create()
 *   -> bootstrap task_dispatch() -> yield/exit -> task_reap()
 *
 * Callback hanya membuat task. Tidak ada dispatch/run_once/yield/exit/reap di
 * dalam callback; eksekusi task sepenuhnya milik bootstrap.
 *
 * Host tidak menjalankan assembly, jadi entry task tidak dieksekusi di sini:
 * yang diuji adalah bookkeeping scheduler (state, ready queue, akuntansi
 * stack/heap). Urutan eksekusi nyata dibuktikan di QEMU oleh task_demo_deferred().
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/paging.h"
#include "wos/kwork.h"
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

static void env_reset(void)
{
    g_in_isr = 0;
    g_if = 1;
    g_depth = 0;
    g_used = 0;
    g_live = 0;

    task_test_reset();
    kwork_test_reset();
    (void)task_init();
    (void)kwork_init();
}

/* ----------------------------- helpers ------------------------------- */

static int g_entry_calls;

static void entry_count(void *ctx)
{
    (void)ctx;
    g_entry_calls++;
}

typedef struct {
    int in_callback;
    int ready_at_end;
    int ran_at_end;
    int finished;
    wos_task_id_t a;
    wos_task_id_t b;
} deferred_probe_t;

static deferred_probe_t g_p;

static void create_one_cb(void *ctx)
{
    (void)ctx;
    g_p.in_callback = kwork_in_callback();
    g_p.a = task_create("int-a", entry_count, 0, 0);
    g_p.ready_at_end = (int)task_ready_count();
    g_p.ran_at_end = g_entry_calls;
    g_p.finished = 1;
}

static void create_two_cb(void *ctx)
{
    (void)ctx;
    g_p.in_callback = kwork_in_callback();
    g_p.a = task_create("int-a", entry_count, 0, 0);
    g_p.b = task_create("int-b", entry_count, 0, 0);
    g_p.ready_at_end = (int)task_ready_count();
    g_p.ran_at_end = g_entry_calls;
    g_p.finished = 1;
}

/* ------------------------------ tests -------------------------------- */

static void test_callback_creates_task(void)
{
    printf("[I01 callback membuat task tanpa mengeksekusinya]\n");
    env_reset();

    memset(&g_p, 0, sizeof(g_p));
    g_entry_calls = 0;

    CHECK_EQ(kwork_schedule(create_one_cb, 0), 1);
    CHECK_EQ(kwork_pending(), 1);
    CHECK_EQ(kwork_run(1), 1); /* callback dieksekusi worker nyata */

    CHECK_EQ(g_p.in_callback, 1);
    CHECK(g_p.a != 0);
    CHECK_EQ(g_p.ready_at_end, 1); /* task READY dan antre */
    CHECK_EQ(g_p.ran_at_end, 0);   /* belum satu slice pun di callback */

    /* Callback selesai: bukan lagi konteks worker, tidak ada task aktif. */
    CHECK_EQ(kwork_in_callback(), 0);
    CHECK_EQ(kwork_pending(), 0);
    CHECK_EQ(task_current_id(), 0);
    CHECK_EQ(g_p.finished, 1);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(g_p.a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(task_ready_count(), 1);
    CHECK_EQ(g_entry_calls, 0);
}

static void test_bootstrap_dispatches(void)
{
    printf("[I02 bootstrap menjalankan task setelah callback selesai]\n");

    /* Lanjutan I01: callback sudah selesai sebelum dispatch dipanggil. */
    CHECK_EQ(g_p.finished, 1);
    CHECK_EQ(task_dispatch(), 1);

    CHECK_EQ(task_current_id(), g_p.a); /* konteks task, bukan bootstrap */
    CHECK_EQ(task_ready_count(), 0);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(g_p.a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_RUNNING);

    /* Kembali ke bootstrap, lalu task berakhir dan direap seperti biasa. */
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(g_p.a), 1);
    CHECK_EQ(task_current_id(), 0);
    CHECK_EQ(task_reap(), 1);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(st.reaped, 1);
    CHECK_EQ(g_live, 0); /* heap kembali ke baseline */
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(task_reap(), 0);
}

static void test_two_tasks_fifo_yield(void)
{
    printf("[I03 dua task dari satu callback: FIFO, yield, exit, reap]\n");
    env_reset();

    memset(&g_p, 0, sizeof(g_p));
    g_entry_calls = 0;

    CHECK_EQ(kwork_schedule(create_two_cb, 0), 1);
    CHECK_EQ(kwork_run(1), 1);
    CHECK_EQ(g_p.in_callback, 1);
    CHECK(g_p.a != 0 && g_p.b != 0 && g_p.a != g_p.b);
    CHECK_EQ(g_p.ready_at_end, 2);
    CHECK_EQ(g_p.ran_at_end, 0);
    CHECK_EQ(task_ready_count(), 2);

    /* A dijalankan bootstrap; B masih antre. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), g_p.a);
    CHECK_EQ(task_test_queue_count(), 1);

    /* A yield: kembali ke belakang queue, B tetap di depan (FIFO). */
    CHECK_EQ(task_yield(), 1);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(g_p.a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(task_ready_count(), 2);
    task_test_end_run();

    /* B dijalankan lebih dulu karena antre lebih awal. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), g_p.b);
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(g_p.b), 1);
    CHECK_EQ(task_reap(), 1);

    /* A mendapat slice terakhir, lalu keluar dan direap. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), g_p.a);
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(g_p.a), 1);
    CHECK_EQ(task_reap(), 1);

    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(task_current_id(), 0);
    CHECK_EQ(task_check_invariants(), 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(st.reaped, 2);
    CHECK_EQ(g_live, 0);
}

static void test_repeated_cycles(void)
{
    printf("[I04 siklus berulang: tidak ada kebocoran stack/heap]\n");
    env_reset();

    int cycles = 8;
    for (int i = 0; i < cycles; i++) {
        memset(&g_p, 0, sizeof(g_p));
        CHECK_EQ(kwork_schedule(create_one_cb, 0), 1);
        CHECK_EQ(kwork_run(1), 1);
        CHECK(g_p.a != 0);
        CHECK_EQ(g_p.ran_at_end, 0);
        CHECK_EQ(task_dispatch(), 1);
        CHECK_EQ(task_current_id(), g_p.a);
        task_test_end_run();
        CHECK_EQ(task_test_mark_terminated(g_p.a), 1);
        CHECK_EQ(task_reap(), 1);
    }

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(st.created, (uint64_t)cycles);
    CHECK_EQ(st.reaped, (uint64_t)cycles);
    CHECK_EQ(st.exited, 0); /* exit tidak dipanggil di host */
    CHECK_EQ(g_live, 0);
    CHECK_EQ(kwork_in_callback(), 0);
    CHECK_EQ(kwork_pending(), 0);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_callback_cannot_dispatch_here(void)
{
    printf("[I05 callback tidak meninggalkan task aktif]\n");
    env_reset();

    /* Callback membuat dua task tetapi tidak menyentuh scheduler; setelah
     * kwork_run() tidak ada task RUNNING dan queue tidak berubah. */
    memset(&g_p, 0, sizeof(g_p));
    CHECK_EQ(kwork_schedule(create_two_cb, 0), 1);
    CHECK_EQ(kwork_run(8), 1);
    CHECK_EQ(g_p.ready_at_end, 2);
    CHECK_EQ(task_current_id(), 0);
    CHECK_EQ(task_ready_count(), 2);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.running, 0);
    CHECK_EQ(st.ready, 2);
    CHECK_EQ(task_check_invariants(), 0);

    /* Bersihkan lewat jalur normal. */
    while (task_dispatch()) {
        wos_task_id_t id = task_current_id();
        task_test_end_run();
        CHECK_EQ(task_test_mark_terminated(id), 1);
        CHECK_EQ(task_reap(), 1);
    }
    CHECK_EQ(task_ready_count(), 0);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(task_check_invariants(), 0);
}

/* ------------------- N7.7.6.4.2: guard konteks task ------------------ */

static int g_m1_cb_ran;
static int g_m1_inner_ret;

static void m1_cb(void *ctx)
{
    (void)ctx;
    g_m1_cb_ran++;
}

static void m1_recursive_cb(void *ctx)
{
    (void)ctx;
    g_m1_inner_ret = (int)kwork_run(1);
    g_m1_cb_ran++;
}

/*
 * M1: task tidak boleh menjalankan worker. Bila diizinkan dan callback
 * memblokir, frame kwork_run() beku di stack task dan g_worker_active
 * tertinggal aktif. Host tidak mengeksekusi entry task, tetapi konteks task
 * di sini nyata: state RUNNING + task_current_id() != 0, jalur yang sama
 * dengan kernel.
 */
static void test_run_rejects_task_context(void)
{
    printf("[M1 kwork_run ditolak dari konteks task]\n");
    env_reset();

    wos_task_id_t t = task_create("m1-t", entry_count, 0, 0);
    CHECK(t != 0);
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), t);

    g_m1_cb_ran = 0;
    CHECK_EQ(kwork_schedule(m1_cb, 0), 1);
    CHECK_EQ(kwork_pending(), 1);

    /* Ditolak sebelum queue/statistik/worker disentuh. */
    CHECK_EQ(kwork_run(1), 0);
    CHECK_EQ(g_m1_cb_ran, 0);
    CHECK_EQ(kwork_in_callback(), 0);
    CHECK_EQ(kwork_pending(), 1);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(t, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_RUNNING); /* bukan BLOCKED */
    CHECK_EQ(task_ready_count(), 0);

    kwork_stats_t ks;
    kwork_get_stats(&ks);
    CHECK_EQ(ks.scheduled, 1);
    CHECK_EQ(ks.executed, 0);
    CHECK_EQ(ks.context_rejected, 1);

    /* Bootstrap: pekerjaan yang tertunda tetap dapat dijalankan. */
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(t), 1);
    CHECK_EQ(task_reap(), 1);
    CHECK_EQ(kwork_run(1), 1);
    CHECK_EQ(g_m1_cb_ran, 1);
    CHECK_EQ(kwork_pending(), 0);
    CHECK_EQ(kwork_in_callback(), 0);

    kwork_get_stats(&ks);
    CHECK_EQ(ks.executed, 1);

    /* Regresi: ISR dan IF=0 tetap ditolak tanpa efek samping. */
    CHECK_EQ(kwork_schedule(m1_cb, 0), 1);
    g_in_isr = 1;
    CHECK_EQ(kwork_run(1), 0);
    g_in_isr = 0;
    g_if = 0;
    CHECK_EQ(kwork_run(1), 0);
    g_if = 1;
    CHECK_EQ(g_m1_cb_ran, 1);
    CHECK_EQ(kwork_pending(), 1);
    CHECK_EQ(kwork_run(1), 1);
    CHECK_EQ(g_m1_cb_ran, 2);

    /* Rekursi dari dalam callback tetap ditolak. */
    g_m1_inner_ret = -1;
    CHECK_EQ(kwork_schedule(m1_recursive_cb, 0), 1);
    CHECK_EQ(kwork_run(1), 1);
    CHECK_EQ(g_m1_inner_ret, 0);
    CHECK_EQ(g_m1_cb_ran, 3);
    CHECK_EQ(kwork_in_callback(), 0);
    CHECK_EQ(kwork_pending(), 0);

    CHECK_EQ(task_ready_count(), 0);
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
    printf("WowokOS Next - unit test integrasi deferred work -> task\n\n");

    test_callback_creates_task();
    test_bootstrap_dispatches();
    test_two_tasks_fifo_yield();
    test_repeated_cycles();
    test_callback_cannot_dispatch_here();
    test_run_rejects_task_context();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
