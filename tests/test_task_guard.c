/*
 * WowokOS Next - unit test guard callback work queue (N7.6c.2)
 *
 * Membuktikan kontrak: callback work queue berjalan di normal context dan
 * boleh membuat task, tetapi TIDAK boleh menjalankan task (dispatch/run_once).
 *
 * Test ini me-link task.c + kwork.c sekaligus sehingga accessor
 * kwork_in_callback() yang diuji adalah implementasi sebenarnya, dan callback
 * dijalankan oleh kwork_run() yang sebenarnya.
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
static uint32_t g_saves;
static uint32_t g_restores;

static uint64_t sim_save(void)
{
    uint64_t flags = (uint64_t)(g_if & 1);
    g_saves++;
    g_if = 0;
    g_depth++;
    return flags;
}

static void sim_restore(uint64_t flags)
{
    g_restores++;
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
    g_saves = 0;
    g_restores = 0;
    g_used = 0;
    g_live = 0;

    task_test_reset();
    kwork_test_reset();
    (void)task_init();
    (void)kwork_init();
}

/* ----------------------------- helpers ------------------------------- */

static void entry_noop(void *ctx)
{
    (void)ctx;
}

typedef struct {
    int saw_in_callback;
    int dispatch_ret;
    int run_once_ret;
    int reap_ret;
    uint32_t ready_before;
    uint32_t ready_after;
    uint64_t switches_before;
    uint64_t switches_after;
    uint64_t reaped_before;
    uint64_t reaped_after;
    uint64_t stack_bytes_before;
    uint64_t stack_bytes_after;
    uint32_t used_before;
    uint32_t used_after;
    uint32_t live_before;
    uint32_t live_after;
    wos_task_info_t info_before;
    wos_task_id_t created;
    int plain_calls;
} guard_probe_t;

static guard_probe_t g_probe;

static void guard_callback(void *ctx)
{
    guard_probe_t *p = (guard_probe_t *)ctx;

    p->saw_in_callback = kwork_in_callback();

    wos_task_stats_t before;
    task_get_stats(&before);
    p->ready_before = before.queued;
    p->switches_before = before.switches;

    /* Keduanya harus ditolak tanpa menyentuh queue/state/switch. */
    p->dispatch_ret = task_dispatch();

    wos_task_stats_t after;
    task_get_stats(&after);
    p->ready_after = after.queued;
    p->switches_after = after.switches;
}

static void plain_callback(void *ctx)
{
    guard_probe_t *p = (guard_probe_t *)ctx;
    p->plain_calls++;
}

/* ------------------------------ tests -------------------------------- */

static void test_accessor(void)
{
    printf("[G01 accessor di luar callback]\n");
    env_reset();

    CHECK_EQ(kwork_in_callback(), 0);
    CHECK_EQ(kwork_pending(), 0);

    /* Callback biasa: accessor 1 di dalam, 0 setelah selesai. */
    g_probe.plain_calls = 0;
    CHECK_EQ(kwork_schedule(plain_callback, &g_probe), 1);
    CHECK_EQ(kwork_run(1), 1);
    CHECK_EQ(g_probe.plain_calls, 1);
    CHECK_EQ(kwork_in_callback(), 0);
}

static void test_dispatch_rejected(void)
{
    printf("[G02/G03 dispatch ditolak dari callback]\n");
    env_reset();

    /* Satu task READY yang menunggu di queue. */
    wos_task_id_t a = task_create("guard-a", entry_noop, 0, 0);
    CHECK(a != 0);
    CHECK_EQ(task_ready_count(), 1);

    memset(&g_probe, 0, sizeof(g_probe));
    CHECK_EQ(kwork_schedule(guard_callback, &g_probe), 1);
    CHECK_EQ(kwork_run(1), 1);

    CHECK_EQ(g_probe.saw_in_callback, 1);   /* accessor benar di dalam */
    CHECK_EQ(g_probe.dispatch_ret, 0);      /* ditolak */
    CHECK_EQ(g_probe.ready_before, 1);      /* queue tidak berubah */
    CHECK_EQ(g_probe.ready_after, 1);
    CHECK_EQ(g_probe.switches_before, g_probe.switches_after);

    /* Task tetap READY dan masih antre. */
    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(task_ready_count(), 1);
    CHECK_EQ(kwork_in_callback(), 0);

    /* Setelah callback selesai, dispatch normal bekerja. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_RUNNING);
    CHECK_EQ(task_ready_count(), 0);
    task_test_end_run();
}

static wos_task_id_t g_target;

static void run_once_callback(void *ctx)
{
    guard_probe_t *p = (guard_probe_t *)ctx;

    p->saw_in_callback = kwork_in_callback();

    wos_task_stats_t before;
    task_get_stats(&before);
    p->switches_before = before.switches;
    p->ready_before = before.queued;

    p->run_once_ret = task_run_once(g_target);

    wos_task_stats_t after;
    task_get_stats(&after);
    p->switches_after = after.switches;
    p->ready_after = after.queued;
}

static void test_run_once_guard(void)
{
    printf("[G02/G03 run_once ditolak dari callback]\n");
    env_reset();

    wos_task_id_t a = task_create("guard-b", entry_noop, 0, 0);
    CHECK(a != 0);
    g_target = a;

    memset(&g_probe, 0, sizeof(g_probe));
    CHECK_EQ(kwork_schedule(run_once_callback, &g_probe), 1);
    CHECK_EQ(kwork_run(1), 1);

    CHECK_EQ(g_probe.saw_in_callback, 1);
    CHECK_EQ(g_probe.run_once_ret, 0); /* ditolak */
    CHECK_EQ(g_probe.ready_before, 1);
    CHECK_EQ(g_probe.ready_after, 1);
    CHECK_EQ(g_probe.switches_before, g_probe.switches_after);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY); /* tidak diubah */
    CHECK_EQ(kwork_in_callback(), 0);
}

static void create_callback(void *ctx)
{
    guard_probe_t *p = (guard_probe_t *)ctx;

    p->saw_in_callback = kwork_in_callback();
    p->created = task_create("from-cb", entry_noop, 0, 0);
}

static void test_create_allowed(void)
{
    printf("[G04 callback boleh task_create]\n");
    env_reset();

    memset(&g_probe, 0, sizeof(g_probe));
    CHECK_EQ(kwork_schedule(create_callback, &g_probe), 1);
    CHECK_EQ(kwork_run(1), 1);

    CHECK_EQ(g_probe.saw_in_callback, 1);
    CHECK(g_probe.created != 0);
    CHECK_EQ(task_ready_count(), 1);

    /* Task dari callback dijalankan lewat dispatch normal. */
    CHECK_EQ(task_dispatch(), 1);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(g_probe.created, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_RUNNING);
    CHECK_EQ(task_ready_count(), 0);
    task_test_end_run();
}

static void test_plain_callback(void)
{
    printf("[G05 callback biasa tetap berjalan]\n");
    env_reset();

    g_probe.plain_calls = 0;
    CHECK_EQ(kwork_schedule(plain_callback, &g_probe), 1);
    CHECK_EQ(kwork_schedule(plain_callback, &g_probe), 1);
    CHECK_EQ(kwork_run(8), 2);
    CHECK_EQ(g_probe.plain_calls, 2);
    CHECK_EQ(kwork_in_callback(), 0);
    CHECK_EQ(kwork_pending(), 0);
}

static wos_task_id_t g_reap_target;

static void reap_callback(void *ctx)
{
    guard_probe_t *p = (guard_probe_t *)ctx;

    p->saw_in_callback = kwork_in_callback();

    wos_task_stats_t before;
    task_get_stats(&before);
    p->reaped_before = before.reaped;
    p->stack_bytes_before = before.stack_bytes;
    p->used_before = before.used;
    p->ready_before = before.queued;
    p->live_before = g_live; /* alokasi heap yang masih hidup */
    (void)task_get_info(g_reap_target, &p->info_before);

    p->reap_ret = task_reap();

    wos_task_stats_t after;
    task_get_stats(&after);
    p->reaped_after = after.reaped;
    p->stack_bytes_after = after.stack_bytes;
    p->used_after = after.used;
    p->ready_after = after.queued;
    p->live_after = g_live;
}

static void test_reap_rejected(void)
{
    printf("[G06/G07 reap ditolak dari callback]\n");
    env_reset();

    /* Satu task TERMINATED di luar ready queue, siap direclaim. */
    wos_task_id_t a = task_create("guard-c", entry_noop, 0, 0);
    CHECK(a != 0);
    CHECK_EQ(task_test_queue_pop(), a);
    CHECK_EQ(task_test_mark_terminated(a), 1);

    wos_task_stats_t s0;
    task_get_stats(&s0);
    CHECK_EQ(s0.used, 1);
    CHECK_EQ(s0.terminated, 1);
    CHECK_EQ(s0.queued, 0);
    CHECK(s0.stack_bytes > 0); /* stack belum dibebaskan */

    g_reap_target = a;
    memset(&g_probe, 0, sizeof(g_probe));
    CHECK_EQ(kwork_schedule(reap_callback, &g_probe), 1);
    CHECK_EQ(kwork_run(1), 1);

    CHECK_EQ(g_probe.saw_in_callback, 1);
    CHECK_EQ(g_probe.reap_ret, 0); /* ditolak sebelum menyentuh apa pun */

    /* Tidak ada stack yang dibebaskan, tidak ada heap yang dilepas. */
    CHECK_EQ(g_probe.reaped_before, g_probe.reaped_after);
    CHECK_EQ(g_probe.stack_bytes_before, g_probe.stack_bytes_after);
    CHECK_EQ(g_probe.live_before, g_probe.live_after);
    CHECK(g_probe.stack_bytes_after > 0);

    /* Slot tetap terpakai dan tidak kembali UNUSED. */
    CHECK_EQ(g_probe.used_before, g_probe.used_after);
    CHECK_EQ(g_probe.ready_before, g_probe.ready_after);
    task_get_stats(&s0);
    CHECK_EQ(s0.used, 1);
    CHECK_EQ(s0.terminated, 1);
    CHECK_EQ(s0.reaped, 0);

    /* Metadata task tidak berubah. */
    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_TERMINATED);
    CHECK_EQ(info.id, g_probe.info_before.id);
    CHECK_EQ(info.stack_alloc, g_probe.info_before.stack_alloc);
    CHECK_EQ(info.stack_top, g_probe.info_before.stack_top);
    CHECK_EQ(info.stack_size, g_probe.info_before.stack_size);
    CHECK_EQ(info.canary, g_probe.info_before.canary);
    CHECK(memcmp(&info.context, &g_probe.info_before.context,
                 sizeof(info.context)) == 0);
    CHECK_EQ(kwork_in_callback(), 0);

    /* Di luar callback reclamation berjalan seperti biasa. */
    CHECK_EQ(task_reap(), 1);
    task_get_stats(&s0);
    CHECK_EQ(s0.used, 0);
    CHECK_EQ(s0.stack_bytes, 0);
    CHECK_EQ(s0.reaped, 1);
    CHECK_EQ(task_get_info(a, &info), 0); /* ID lama tidak valid */
    CHECK_EQ(task_reap(), 0);             /* tidak ada double free */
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
    printf("WowokOS Next - unit test guard callback work queue\n\n");

    test_accessor();
    test_dispatch_rejected();
    test_run_once_guard();
    test_create_allowed();
    test_plain_callback();
    test_reap_rejected();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
