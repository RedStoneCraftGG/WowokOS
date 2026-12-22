/*
 * WowokOS Next - unit test scheduler preemptive, bookkeeping (N8.2.2)
 *
 * Seluruh test di sini HOST test. Yang dibuktikan hanya bookkeeping:
 * identitas current, ctx_kind, transisi dispatch yang atomik (W0), akuntansi
 * quantum, deadline layanan bootstrap, dan keputusan task_preempt_prepare().
 *
 * TIDAK dibuktikan di sini: pemulihan frame interrupt, context switch
 * assembly, pemulihan IF, atau HLT. task_switch() adalah stub no-op di host,
 * sehingga task tetap RUNNING setelah task_dispatch() dan g_current tetap
 * menunjuk task sampai task_test_end_run().
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/paging.h"
#include "wos/kwork.h"
#include "wos/aspace.h"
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
    (void)ptr;
    if (g_live > 0)
        g_live--;
}

/* ------------------------------ fixtures ----------------------------- */

static void entry_noop(void *ctx)
{
    (void)ctx;
}

static void env_reset_common(void)
{
    g_in_isr = 0;
    g_if = 1;
    g_depth = 0;
    g_used = 0;
    g_live = 0;

    task_test_reset();
    task_test_set_block_stub(1);
    kwork_test_reset();
    (void)task_init();
    (void)kwork_init();
}

static void env_reset(void)
{
    env_reset_common();
    /* N8.2.3: preemption harus diaktifkan eksplisit. */
    task_preempt_enable();
}

static wos_task_id_t make_task(const char *name)
{
    return task_create(name, entry_noop, 0, WOS_TASK_STACK_MIN);
}

static void end_task(wos_task_id_t id)
{
    task_test_end_run();
    if (id != 0) {
        (void)task_test_mark_terminated(id);
        (void)task_reap();
    }
}

/* prepare() wajib dipanggil dengan IF=0. */
static int prepare(wos_preempt_plan_t *pl)
{
    int saved = g_if;
    g_if = 0;
    int r = task_preempt_prepare(pl);
    g_if = saved;
    return r;
}

/* --------------------- N8.4.3.4.2: root address space ------------------ */

/*
 * Yang dibuktikan di host: plumbing field dan kebijakan pengisian. TIDAK ada
 * `mov %cr3` di sini - host tidak dapat mengeksekusinya dan tidak memiliki
 * TLB. Perpindahan CR3 yang sesungguhnya dibuktikan di QEMU.
 */
static void test_cr3_plumbing(void)
{
    printf("[P29 root address space pada context dan plan]\n");

    /* --- layout: kontrak yang dibaca assembly --- */
    CHECK_EQ(offsetof(wos_task_context_t, cr3), 80);
    CHECK_EQ(sizeof(wos_task_context_t), 88);
    CHECK_EQ(offsetof(wos_task_context_t, rsp), 48);
    CHECK_EQ(offsetof(wos_task_context_t, rip), 56);
    CHECK_EQ(offsetof(wos_task_context_t, rflags), 64);
    CHECK_EQ(offsetof(wos_task_context_t, rdi), 72);
    CHECK_EQ(offsetof(wos_preempt_plan_t, save_frame), 0);
    CHECK_EQ(offsetof(wos_preempt_plan_t, to_ctx), 8);
    CHECK_EQ(offsetof(wos_preempt_plan_t, to_frame), 16);
    CHECK_EQ(offsetof(wos_preempt_plan_t, kind), 24);
    CHECK_EQ(offsetof(wos_preempt_plan_t, to_cr3), 32);

    /* --- context awal task membawa root kernel --- */
    env_reset();
    uint64_t kroot = task_kernel_root();
    CHECK(kroot != 0);

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);

    wos_task_info_t ai;
    CHECK_EQ(task_get_info(a, &ai), 1);
    CHECK_EQ(ai.context.cr3, kroot);
    CHECK_EQ(ai.ctx_kind, WOS_CTX_COOP);

    /* --- plan COOP: to_cr3 == to_ctx->cr3 --- */
    CHECK_EQ(task_dispatch(), 1);
    task_tick();
    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 1);
    CHECK_EQ(pl.kind, WOS_CTX_COOP);
    CHECK(pl.to_ctx != 0);
    CHECK_EQ(pl.to_cr3, pl.to_ctx->cr3);
    CHECK_EQ(pl.to_cr3, kroot);

    /* --- plan IRQ: root diambil dari context task TUJUAN --- */
    env_reset();
    a = make_task("a");
    b = make_task("b");
    CHECK_EQ(task_dispatch(), 1); /* a RUNNING, queue [b] */

    wos_task_info_t bi;
    CHECK_EQ(task_get_info(b, &bi), 1);
    uint64_t frame = (uint64_t)(uintptr_t)(bi.stack_top - WOS_IRQ_FRAME_BYTES);
    CHECK_EQ(task_test_set_ctx_kind(b, WOS_CTX_IRQ), 1);
    CHECK_EQ(task_test_set_irq_rsp(b, frame), 1);
    CHECK_EQ(task_test_irq_frame_valid(b), 1);

    task_tick();
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 1);
    CHECK_EQ(pl.kind, WOS_CTX_IRQ);
    CHECK_EQ(pl.to_ctx, 0);
    CHECK_EQ(pl.to_cr3, bi.context.cr3);
    CHECK_EQ(pl.to_cr3, kroot);

    /* --- layanan bootstrap: root kernel, bukan root task --- */
    env_reset();
    a = make_task("a");
    b = make_task("b");
    CHECK(a != 0 && b != 0);
    CHECK_EQ(task_dispatch(), 1);
    /* Beri task root berbeda supaya "root task" dan "root kernel" dapat
       dibedakan oleh assertion. */
    CHECK_EQ(task_test_set_context_cr3(a, 0x0000000020000000ULL), 1);
    for (uint32_t i = 0; i < WOS_BOOTSTRAP_SERVICE_TICKS; i++)
        task_tick();
    CHECK_EQ(task_test_service_due(), 1);
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 1);
    CHECK_EQ(pl.kind, WOS_CTX_COOP);
    CHECK(pl.to_ctx != 0);
    CHECK_EQ(pl.to_cr3, kroot);
    CHECK_EQ(pl.to_cr3, pl.to_ctx->cr3);
    CHECK_EQ(task_test_current_raw(), 0);

    /* --- kontrol negatif: root target 0 harus ditolak, tanpa switch --- */
    env_reset();
    a = make_task("a");
    b = make_task("b");
    CHECK_EQ(task_dispatch(), 1); /* a RUNNING, queue [b] */
    CHECK_EQ(task_test_set_context_cr3(b, 0), 1);
    task_tick();
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 0);
    CHECK_EQ(task_test_current_raw(), a);      /* tidak berpindah */
    CHECK_EQ(task_test_queue_count(), 1);      /* b dikembalikan ke queue */
    CHECK_EQ(task_test_queue_pop(), b);

    /* --- kontrol negatif: task_init menolak tanpa root --- */
    task_test_reset();
    task_set_kernel_root(0);
    CHECK_EQ(task_init(), 0);
    task_set_kernel_root(kroot);
    CHECK_EQ(task_init(), 1);
    CHECK_EQ(task_kernel_root(), kroot);
}

/* ------------- N8.4.3.4.3: pengikatan root ke task ------------------- */

/*
 * Host hanya membuktikan kebijakan pengikatan dan bahwa plan membawa root
 * TUJUAN. Instruksi `mov %reg, %cr3` tidak dapat dieksekusi di host; bukti
 * perpindahan sesungguhnya ada di QEMU (cr3_demo).
 */
static uint64_t asp_stub_alloc(void *ctx)
{
    (void)ctx;
    return 0;
}

static void asp_stub_release(void *ctx, uint64_t page)
{
    (void)ctx;
    (void)page;
}

static const paging_alloc_t asp_stub = {asp_stub_alloc, asp_stub_release, 0};

#define ASP_KTEST_ROOT 0x0000000010000000ULL

/* Fixture: registry kosong dengan root kernel sintetis. */
static void asp_env(void)
{
    aspace_test_init(&asp_stub, ASP_KTEST_ROOT, ASP_KTEST_ROOT);
}

/* Membuat slot LIVE dengan root/gen tertentu lalu mengembalikan handle-nya. */
static aspace_t asp_handle(uint32_t slot, uint32_t gen, uint64_t root)
{
    aspace_t h;
    h.slot = slot;
    h.gen = gen;
    (void)aspace_test_set_slot(slot, root, gen, WOS_ASPACE_LIVE, 0);
    return h;
}

static void test_cr3_binding(void)
{
    printf("[P30 pengikatan root address space ke task]\n");
    env_reset();
    asp_env();

    uint64_t kroot = task_kernel_root();
    CHECK(kroot != 0);

    uint64_t ra = 0x0000000020000000ULL;
    uint64_t rb = 0x0000000030000000ULL;
    aspace_t ha = asp_handle(0, 1, ra);
    aspace_t hb = asp_handle(1, 1, rb);

    /* --- O9b: task tanpa address space hanya boleh memakai root kernel --- */
    wos_task_id_t u = make_task("u");
    CHECK(u != 0);
    wos_task_info_t ai;
    CHECK_EQ(task_get_info(u, &ai), 1);
    CHECK_EQ(ai.context.cr3, kroot);

    /* Handle tidak sah ditolak. */
    CHECK_EQ(task_set_aspace_root(u, 0), 0);
    CHECK_EQ(task_set_aspace_root(0, &ha), 0);
    /* Generation basi, slot di luar rentang, RETIRED ditolak. */
    aspace_t stale = {0, 99};
    CHECK_EQ(task_set_aspace_root(u, &stale), 0);
    aspace_t far = {WOS_ASPACE_MAX + 3u, 1};
    CHECK_EQ(task_set_aspace_root(u, &far), 0);
    aspace_t retired = {2, 1};
    (void)aspace_test_set_slot(2, 0x40000000ULL, 1, WOS_ASPACE_RETIRED, 0);
    CHECK_EQ(task_set_aspace_root(u, &retired), 0);
    /* Root privat ditolak untuk task unbound (O9b). */
    CHECK_EQ(task_set_aspace_root(u, &ha), 0);
    CHECK_EQ(task_get_info(u, &ai), 1);
    CHECK_EQ(ai.context.cr3, kroot);
    /* Handle kernel diterima. */
    CHECK_EQ(task_set_aspace_root(u, aspace_kernel()), 1);
    CHECK_EQ(task_get_info(u, &ai), 1);
    CHECK_EQ(ai.context.cr3, kroot);
    CHECK_EQ(task_check_invariants(), 0);

    /* --- task terikat: masing-masing memakai root miliknya --- */
    env_reset();
    asp_env();
    ha = asp_handle(0, 1, ra);
    hb = asp_handle(1, 1, rb);
    wos_task_id_t a = task_create_bound("a", entry_noop, 0,
                                        WOS_TASK_STACK_MIN, &ha);
    wos_task_id_t b = task_create_bound("b", entry_noop, 0,
                                        WOS_TASK_STACK_MIN, &hb);
    CHECK(a != 0 && b != 0);
    CHECK_EQ(task_get_info(a, &ai), 1);
    CHECK_EQ(ai.context.cr3, ra);
    CHECK_EQ(task_get_info(b, &ai), 1);
    CHECK_EQ(ai.context.cr3, rb);
    CHECK_EQ(task_check_invariants(), 0);

    /* Task terikat tidak boleh dipindah ke root lain (O5). */
    CHECK_EQ(task_set_aspace_root(a, &hb), 0);
    CHECK_EQ(task_get_info(a, &ai), 1);
    CHECK_EQ(ai.context.cr3, ra);

    /* Task RUNNING tidak boleh diikat ulang. */
    CHECK_EQ(task_dispatch(), 1); /* a RUNNING */
    CHECK_EQ(task_set_aspace_root(a, &ha), 0);
    CHECK_EQ(task_get_info(a, &ai), 1);
    CHECK_EQ(ai.context.cr3, ra);

    /* Plan round-robin membawa root TUJUAN (b), bukan root task berjalan. */
    task_tick();
    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 1);
    CHECK_EQ(pl.kind, WOS_CTX_COOP);
    CHECK_EQ(pl.to_cr3, rb);
    CHECK(pl.to_cr3 != ra);
    CHECK_EQ(pl.to_cr3, pl.to_ctx->cr3);

    /* Layanan bootstrap tetap memakai root kernel, bukan root task. */
    env_reset();
    asp_env();
    ha = asp_handle(0, 1, ra);
    a = task_create_bound("a", entry_noop, 0, WOS_TASK_STACK_MIN, &ha);
    CHECK(a != 0);
    CHECK_EQ(task_dispatch(), 1);
    for (uint32_t i = 0; i < WOS_BOOTSTRAP_SERVICE_TICKS; i++)
        task_tick();
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 1);
    CHECK_EQ(pl.to_cr3, kroot);
    CHECK(pl.to_cr3 != ra);

    aspace_test_reset();
}

/* ------------------------------- tests -------------------------------- */

static void test_current_identity(void)
{
    printf("[P01 identitas current]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0);
    CHECK(b != 0);
    CHECK_EQ(task_test_current_raw(), 0);

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_test_current_raw(), a);
    CHECK_EQ(task_current_id(), a);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_RUNNING);

    /* Dispatch kedua ditolak: satu task pada satu waktu. */
    CHECK_EQ(task_dispatch(), 0);
    CHECK_EQ(task_test_queue_count(), 1);

    end_task(a);
    CHECK_EQ(task_test_current_raw(), 0);
}

static void test_dispatch_atomic_bookkeeping(void)
{
    printf("[P02 dispatch atomik + W0]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);

    CHECK_EQ(task_dispatch(), 1);
    /* Postcondition W0: identitas sudah terpasang saat dispatch kembali. */
    CHECK_EQ(task_test_current_raw(), a);
    CHECK_EQ(task_test_quantum_left(), WOS_PREEMPT_QUANTUM_TICKS);

    /* task_run_once menolak saat sudah ada current. */
    CHECK_EQ(task_run_once(b), 0);
    CHECK_EQ(task_test_current_raw(), a);

    end_task(a);
    CHECK_EQ(task_test_current_raw(), 0);
}

static void test_ctx_kind(void)
{
    printf("[P03 ctx_kind]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.ctx_kind, WOS_CTX_COOP);
    CHECK_EQ(task_get_info(b, &info), 1);
    CHECK_EQ(info.ctx_kind, WOS_CTX_COOP);

    /* Block menandai COOP secara eksplisit. */
    wos_waitq_t wq;
    memset(&wq, 0, sizeof(wq)); /* magic 0 = queue segar */
    CHECK_EQ(wos_waitq_init(&wq), 1);
    CHECK_EQ(task_dispatch(), 1); /* a RUNNING */
    CHECK_EQ(task_block_on(&wq), 1);
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);
    CHECK_EQ(info.ctx_kind, WOS_CTX_COOP);

    task_test_end_run();
    task_test_mark_terminated(a);
    task_test_mark_terminated(b);
    task_reap();

    /* Yield juga menandai COOP. */
    env_reset();
    a = make_task("a2");
    b = make_task("b2");
    CHECK(a != 0 && b != 0);
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_yield(), 1);
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(info.ctx_kind, WOS_CTX_COOP);

    end_task(a);
    task_test_mark_terminated(b);
    task_reap();
}

static void test_quantum_and_round_robin(void)
{
    printf("[P04 quantum habis + FIFO task-to-task]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    wos_task_id_t c = make_task("c");
    CHECK(a != 0 && b != 0 && c != 0);

    CHECK_EQ(task_dispatch(), 1); /* a RUNNING, queue [b, c] */
    CHECK_EQ(task_test_quantum_left(), 1);

    task_tick();
    CHECK_EQ(task_test_quantum_left(), 0);

    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 1);

    /* b diambil dari head; a masuk tail. */
    CHECK_EQ(task_test_current_raw(), b);
    CHECK_EQ(pl.kind, WOS_CTX_COOP);
    CHECK_EQ(pl.to_frame, 0);
    CHECK(pl.to_ctx != 0);
    CHECK(pl.save_frame != 0);
    CHECK_EQ(task_test_quantum_left(), WOS_PREEMPT_QUANTUM_TICKS);

    CHECK_EQ(task_test_queue_count(), 2);
    CHECK_EQ(task_test_queue_pop(), c);
    CHECK_EQ(task_test_queue_pop(), a);
    CHECK_EQ(task_test_queue_pop(), 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.preempt_decisions, 1);
    CHECK_EQ(st.service_decisions, 0);
    CHECK_EQ(st.irq_frame_resumes, 0);
}

static void test_no_alternative(void)
{
    printf("[P05 tanpa READY lain]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    CHECK(a != 0);
    CHECK_EQ(task_dispatch(), 1);

    task_tick();
    CHECK_EQ(task_test_quantum_left(), 0);

    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 0);

    CHECK_EQ(task_test_current_raw(), a);
    CHECK_EQ(task_test_quantum_left(), WOS_PREEMPT_QUANTUM_TICKS);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.preempt_skipped_no_ready, 1);
    CHECK_EQ(st.preempt_decisions, 0);

    end_task(a);
}

static void test_service_deadline(void)
{
    printf("[P06 deadline layanan bootstrap]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);
    CHECK_EQ(task_dispatch(), 1); /* queue [b] */

    for (uint32_t i = 0; i < WOS_BOOTSTRAP_SERVICE_TICKS; i++)
        task_tick();
    CHECK_EQ(task_test_service_ticks(), WOS_BOOTSTRAP_SERVICE_TICKS);
    CHECK_EQ(task_test_service_due(), 1);

    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 1);

    /* Target bootstrap: kind COOP, tanpa frame IRQ. */
    CHECK_EQ(pl.kind, WOS_CTX_COOP);
    CHECK_EQ(pl.to_frame, 0);
    CHECK(pl.to_ctx != 0);
    CHECK_EQ(task_test_current_raw(), 0);

    /* a tetap di tail; b tetap di head. FIFO tidak berubah. */
    CHECK_EQ(task_test_queue_count(), 2);
    CHECK_EQ(task_test_queue_pop(), b);
    CHECK_EQ(task_test_queue_pop(), a);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.service_decisions, 1);
    CHECK_EQ(st.preempt_decisions, 0);
    CHECK_EQ(task_test_service_ticks(), 0);
    CHECK_EQ(task_test_service_due(), 0);
}

static void test_service_saturation(void)
{
    printf("[P07 saturasi counter layanan]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    CHECK(a != 0);
    CHECK_EQ(task_dispatch(), 1);

    for (uint32_t i = 0; i < 1000u; i++)
        task_tick();

    /* Saturasi: berhenti di ambang, tidak pernah wrap. */
    CHECK_EQ(task_test_service_ticks(), WOS_BOOTSTRAP_SERVICE_TICKS);
    CHECK_EQ(task_test_service_due(), 1);

    end_task(a);
}

static void test_service_sticky_while_disabled(void)
{
    printf("[P08 due sticky saat preemption dimatikan]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);
    CHECK_EQ(task_dispatch(), 1);

    for (uint32_t i = 0; i < WOS_BOOTSTRAP_SERVICE_TICKS; i++)
        task_tick();
    CHECK_EQ(task_test_service_due(), 1);

    task_preempt_block();
    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 0);
    CHECK_EQ(task_test_service_due(), 1); /* tidak dihapus */
    CHECK_EQ(task_test_service_ticks(), WOS_BOOTSTRAP_SERVICE_TICKS);
    CHECK_EQ(task_test_current_raw(), a);

    task_preempt_unblock();
    CHECK_EQ(prepare(&pl), 1);
    CHECK_EQ(pl.kind, WOS_CTX_COOP);
    CHECK_EQ(task_test_current_raw(), 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.service_decisions, 1);
}

static void test_service_fifo_three(void)
{
    printf("[P09 FIFO lintas layanan (3 task)]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    wos_task_id_t c = make_task("c");
    CHECK(a != 0 && b != 0 && c != 0);

    CHECK_EQ(task_dispatch(), 1); /* queue [b, c] */
    for (uint32_t i = 0; i < WOS_BOOTSTRAP_SERVICE_TICKS; i++)
        task_tick();

    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 1);

    /* a masuk tail: urutan tetap b, c, a. */
    CHECK_EQ(task_test_queue_pop(), b);
    CHECK_EQ(task_test_queue_pop(), c);
    CHECK_EQ(task_test_queue_pop(), a);
}

static void test_invalid_current_state(void)
{
    printf("[P10 state current tidak sah]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    CHECK(a != 0);
    CHECK_EQ(task_dispatch(), 1);

    /* g_current menunjuk task yang sudah TERMINATED. */
    CHECK_EQ(task_test_mark_terminated(a), 1);

    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.preempt_bad_state, 1);
    CHECK_EQ(st.preempt_decisions, 0);

    end_task(a);
}

static void test_bootstrap_skip(void)
{
    printf("[P11 bootstrap tidak dapat di-preempt]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    CHECK(a != 0);
    CHECK_EQ(task_test_current_raw(), 0);

    for (uint32_t i = 0; i < WOS_BOOTSTRAP_SERVICE_TICKS; i++)
        task_tick();
    CHECK_EQ(task_test_service_due(), 1);

    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.preempt_skipped_bootstrap, 1);
    /* Bootstrap sedang berjalan: deadline dianggap terlayani. */
    CHECK_EQ(task_test_service_ticks(), 0);
    CHECK_EQ(task_test_service_due(), 0);
}

static void test_if_required(void)
{
    printf("[P12 prepare menolak IF=1]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    CHECK(a != 0);
    CHECK_EQ(task_dispatch(), 1);

    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    g_if = 1;
    CHECK_EQ(task_preempt_prepare(&pl), 0);
    CHECK_EQ(task_test_current_raw(), a);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.preempt_bad_context, 1);

    end_task(a);
}

static void test_run_once_guards(void)
{
    printf("[P13 guard task_run_once]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);

    /* IF=0 ditolak. */
    g_if = 0;
    CHECK_EQ(task_run_once(a), 0);
    g_if = 1;

    /* IF=1 tetapi sudah ada current: ditolak. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_run_once(b), 0);
    CHECK_EQ(task_test_current_raw(), a);

    end_task(a);
}

static void test_irq_target_plan(void)
{
    printf("[P14 plan menuju target IRQ]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);
    CHECK_EQ(task_dispatch(), 1);

    /* Simulasikan b sebagai task hasil preemption: context IRQ dengan frame
     * yang benar-benar berada di dalam stack-nya. */
    wos_task_info_t bi;
    CHECK_EQ(task_get_info(b, &bi), 1);
    uint64_t frame = (uint64_t)(uintptr_t)(bi.stack_top - WOS_IRQ_FRAME_BYTES);
    CHECK_EQ(task_test_set_ctx_kind(b, WOS_CTX_IRQ), 1);
    CHECK_EQ(task_test_set_irq_rsp(b, frame), 1);
    CHECK_EQ(task_test_irq_frame_valid(b), 1);

    task_tick();
    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 1);

    CHECK_EQ(pl.kind, WOS_CTX_IRQ);
    CHECK_EQ(pl.to_ctx, 0);
    CHECK_EQ(pl.to_frame, frame);
    CHECK_EQ(task_test_current_raw(), b);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.irq_resume_planned, 1);
    /* Host tidak menjalankan assembly: belum ada frame yang benar-benar
     * di-iretq dan belum ada switch yang dieksekusi. */
    CHECK_EQ(st.irq_frame_resumes, 0);
    CHECK_EQ(st.preemptions, 0);
    CHECK_EQ(st.preempt_decisions, 1);

    /* Task yang ditinggalkan ditandai IRQ (frame akan disimpan epilog). */
    wos_task_info_t ai;
    CHECK_EQ(task_get_info(a, &ai), 1);
    CHECK_EQ(ai.ctx_kind, WOS_CTX_IRQ);
    CHECK_EQ(ai.state, WOS_TASK_READY);
}

static void test_invalid_irq_frame(void)
{
    printf("[P17 frame IRQ tidak valid ditolak]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);
    CHECK_EQ(task_dispatch(), 1);

    CHECK_EQ(task_test_set_ctx_kind(b, WOS_CTX_IRQ), 1);
    CHECK_EQ(task_test_set_irq_rsp(b, 0), 1); /* nol */

    task_tick();
    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 0);

    /* Rollback: b tetap READY+queued, a tetap RUNNING. */
    CHECK_EQ(task_test_current_raw(), a);
    CHECK_EQ(task_test_queue_count(), 1);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.preempt_bad_state, 1);
    CHECK_EQ(st.preempt_decisions, 0);
}

static void test_irq_frame_bounds(void)
{
    printf("[P18 batas frame IRQ]\n");
    env_reset();

    wos_task_id_t b = make_task("b");
    CHECK(b != 0);

    wos_task_info_t bi;
    CHECK_EQ(task_get_info(b, &bi), 1);
    uintptr_t top = (uintptr_t)bi.stack_top;
    uintptr_t base = (uintptr_t)bi.stack_alloc;

    CHECK_EQ(task_test_set_irq_rsp(b, top - WOS_IRQ_FRAME_BYTES), 1);
    CHECK_EQ(task_test_irq_frame_valid(b), 1);

    /* Kurang ruang untuk frame 160 byte. */
    CHECK_EQ(task_test_set_irq_rsp(b, top - 8), 1);
    CHECK_EQ(task_test_irq_frame_valid(b), 0);

    /* Di bawah batas canary. */
    CHECK_EQ(task_test_set_irq_rsp(b, base), 1);
    CHECK_EQ(task_test_irq_frame_valid(b), 0);

    /* Tidak selaras 8 byte. */
    CHECK_EQ(task_test_set_irq_rsp(b, top - WOS_IRQ_FRAME_BYTES + 4), 1);
    CHECK_EQ(task_test_irq_frame_valid(b), 0);

    /* Nol. */
    CHECK_EQ(task_test_set_irq_rsp(b, 0), 1);
    CHECK_EQ(task_test_irq_frame_valid(b), 0);

    /* Task tanpa stack (belum pernah dibuat) tidak valid. */
    CHECK_EQ(task_test_irq_frame_valid(0xDEADull), 0);
}

static void test_service_reset_on_dispatch(void)
{
    printf("[P15 dispatch mereset akuntansi layanan]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    CHECK(a != 0);

    for (uint32_t i = 0; i < WOS_BOOTSTRAP_SERVICE_TICKS; i++)
        task_tick();
    CHECK_EQ(task_test_service_due(), 1);

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_test_service_ticks(), 0);
    CHECK_EQ(task_test_service_due(), 0);
    CHECK_EQ(task_test_quantum_left(), WOS_PREEMPT_QUANTUM_TICKS);

    end_task(a);
}

static void test_preempt_block_nested(void)
{
    printf("[P19 block/unblock bersarang]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);
    CHECK_EQ(task_dispatch(), 1);
    task_tick();

    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(task_preempt_depth(), 0);
    CHECK_EQ(prepare(&pl), 1); /* baseline: preemption eligible */

    env_reset();
    a = make_task("a2");
    b = make_task("b2");
    CHECK(a != 0 && b != 0);
    CHECK_EQ(task_dispatch(), 1);
    task_tick();

    task_preempt_block();
    CHECK_EQ(task_preempt_depth(), 1);
    CHECK_EQ(prepare(&pl), 0);

    task_preempt_block();
    CHECK_EQ(task_preempt_depth(), 2);
    CHECK_EQ(prepare(&pl), 0);

    task_preempt_block();
    CHECK_EQ(task_preempt_depth(), 3);
    CHECK_EQ(prepare(&pl), 0);

    task_preempt_unblock();
    CHECK_EQ(task_preempt_depth(), 2);
    CHECK_EQ(prepare(&pl), 0);

    task_preempt_unblock();
    CHECK_EQ(task_preempt_depth(), 1);
    CHECK_EQ(prepare(&pl), 0);

    task_preempt_unblock();
    CHECK_EQ(task_preempt_depth(), 0);
    CHECK_EQ(prepare(&pl), 1); /* eligible lagi */
    CHECK_EQ(task_test_current_raw(), b);
}

static void test_preempt_block_bounds(void)
{
    printf("[P20 underflow/overflow block]\n");
    env_reset();

    /* Underflow: unblock tanpa block. */
    CHECK_EQ(task_preempt_depth(), 0);
    task_preempt_unblock();
    CHECK_EQ(task_preempt_depth(), 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.preempt_unblock_underflow, 1);

    /* Overflow: kedalaman maksimum tidak boleh wrap. */
    task_test_set_preempt_depth(0xFFFFFFFFu);
    task_preempt_block();
    CHECK_EQ(task_preempt_depth(), 0xFFFFFFFFu);
    task_get_stats(&st);
    CHECK_EQ(st.preempt_block_overflow, 1);

    task_test_set_preempt_depth(0);
    CHECK_EQ(task_preempt_depth(), 0);
}

static void test_enable_bootstrap_only(void)
{
    printf("[P21 enable hanya dari bootstrap]\n");
    env_reset_common();

    CHECK_EQ(task_preempt_enabled(), 0);

    /* Dari konteks task: ditolak. */
    wos_task_id_t a = make_task("a");
    CHECK(a != 0);
    CHECK_EQ(task_dispatch(), 1);
    task_preempt_enable();
    CHECK_EQ(task_preempt_enabled(), 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.preempt_enable_rejected, 1);

    /* Dari konteks ISR: ditolak. */
    task_test_end_run();
    g_in_isr = 1;
    task_preempt_enable();
    g_in_isr = 0;
    CHECK_EQ(task_preempt_enabled(), 0);
    task_get_stats(&st);
    CHECK_EQ(st.preempt_enable_rejected, 2);

    /* Dari bootstrap: diterima. */
    task_preempt_enable();
    CHECK_EQ(task_preempt_enabled(), 1);

    task_test_mark_terminated(a);
    task_reap();
}

static void test_enable_idempotent(void)
{
    printf("[P22 enable idempoten]\n");
    env_reset_common();

    task_preempt_enable();
    CHECK_EQ(task_preempt_enabled(), 1);
    for (uint32_t i = 0; i < 5; i++)
        task_tick();
    CHECK_EQ(task_test_service_ticks(), 5);

    /* Panggilan kedua tidak mereset akuntansi layanan. */
    task_preempt_enable();
    CHECK_EQ(task_preempt_enabled(), 1);
    CHECK_EQ(task_test_service_ticks(), 5);
}

static void test_ctx_lifecycle_clears_frame(void)
{
    printf("[P23 transisi COOP membuang frame IRQ]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);
    CHECK_EQ(task_dispatch(), 1);

    wos_task_info_t bi;
    CHECK_EQ(task_get_info(a, &bi), 1);
    uint64_t frame = (uint64_t)(uintptr_t)(bi.stack_top - WOS_IRQ_FRAME_BYTES);

    CHECK_EQ(task_test_set_ctx_kind(a, WOS_CTX_IRQ), 1);
    CHECK_EQ(task_test_set_irq_rsp(a, frame), 1);
    CHECK_EQ(task_test_get_irq_rsp(a), frame);

    /* Yield: context kooperatif baru, pointer frame lama dibuang. */
    CHECK_EQ(task_yield(), 1);
    CHECK_EQ(task_test_get_irq_rsp(a), 0);
    wos_task_info_t ai;
    CHECK_EQ(task_get_info(a, &ai), 1);
    CHECK_EQ(ai.ctx_kind, WOS_CTX_COOP);

    /* Block: sama. */
    CHECK_EQ(task_test_begin_run(a), 1);
    wos_waitq_t wq;
    memset(&wq, 0, sizeof(wq));
    CHECK_EQ(wos_waitq_init(&wq), 1);
    CHECK_EQ(task_block_on(&wq), 1);
    CHECK_EQ(task_test_get_irq_rsp(a), 0);
    CHECK_EQ(task_get_info(a, &ai), 1);
    CHECK_EQ(ai.ctx_kind, WOS_CTX_COOP);

    task_test_end_run();
    task_test_mark_terminated(a);
    task_test_mark_terminated(b);
    task_reap();
}

static void test_ctx_invariants(void)
{
    printf("[P24 invariant ctx_kind]\n");
    env_reset();

    /* IRQ tanpa frame. */
    wos_task_id_t a = make_task("a");
    CHECK(a != 0);
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_test_set_ctx_kind(a, WOS_CTX_IRQ), 1);
    CHECK_EQ(task_test_set_irq_rsp(a, 0), 1);
    CHECK_EQ(task_check_invariants(), 19);

    /* COOP dengan pointer frame basi. */
    env_reset();
    a = make_task("a2");
    CHECK(a != 0);
    CHECK_EQ(task_dispatch(), 1);
    wos_task_info_t ai;
    CHECK_EQ(task_get_info(a, &ai), 1);
    CHECK_EQ(task_test_set_irq_rsp(
                 a, (uint64_t)(uintptr_t)(ai.stack_top - WOS_IRQ_FRAME_BYTES)),
             1);
    CHECK_EQ(task_check_invariants(), 19);

    /* TERMINATED tidak boleh menyimpan frame hidup. */
    env_reset();
    a = make_task("a3");
    CHECK(a != 0);
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_get_info(a, &ai), 1);
    CHECK_EQ(task_test_set_ctx_kind(a, WOS_CTX_IRQ), 1);
    CHECK_EQ(task_test_set_irq_rsp(
                 a, (uint64_t)(uintptr_t)(ai.stack_top - WOS_IRQ_FRAME_BYTES)),
             1);
    CHECK_EQ(task_test_mark_terminated(a), 1);
    CHECK_EQ(task_check_invariants(), 19);
}

static void test_ctx_repeated_transitions(void)
{
    printf("[P25 transisi COOP<->IRQ berulang]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);
    CHECK_EQ(task_dispatch(), 1);

    wos_task_info_t ai;
    CHECK_EQ(task_get_info(a, &ai), 1);
    uint64_t frame = (uint64_t)(uintptr_t)(ai.stack_top - WOS_IRQ_FRAME_BYTES);

    for (int i = 0; i < 3; i++) {
        CHECK_EQ(task_test_set_ctx_kind(a, WOS_CTX_IRQ), 1);
        CHECK_EQ(task_test_set_irq_rsp(a, frame), 1);
        CHECK_EQ(task_yield(), 1);
        CHECK_EQ(task_test_get_irq_rsp(a), 0);
        CHECK_EQ(task_test_begin_run(a), 1);
    }

    task_test_end_run();
    task_test_mark_terminated(a);
    task_test_mark_terminated(b);
    task_reap();
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_single_task_service(void)
{
    printf("[P26 layanan bootstrap satu task]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    CHECK(a != 0);
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_test_current_raw(), a);

    for (uint32_t i = 0; i < WOS_BOOTSTRAP_SERVICE_TICKS; i++)
        task_tick();
    CHECK_EQ(task_test_service_due(), 1);

    wos_preempt_plan_t pl;
    memset(&pl, 0, sizeof(pl));
    CHECK_EQ(prepare(&pl), 1);

    /* Satu-satunya task dikembalikan ke READY dan bootstrap terlayani. */
    CHECK_EQ(pl.kind, WOS_CTX_COOP);
    CHECK_EQ(task_test_current_raw(), 0);
    CHECK_EQ(task_test_queue_count(), 1);

    wos_task_info_t ai;
    CHECK_EQ(task_get_info(a, &ai), 1);
    CHECK_EQ(ai.state, WOS_TASK_READY);

    /* Dispatch berikutnya mengembalikan task yang sama. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_test_current_raw(), a);
    CHECK_EQ(task_test_service_ticks(), 0);
    CHECK_EQ(task_test_service_due(), 0);

    end_task(a);
}

static void test_handoff_ring(void)
{
    printf("[P27 rekaman urutan handoff]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);

    task_handoff_record_start();
    CHECK_EQ(task_handoff_count(), 0);

    CHECK_EQ(task_test_begin_run(a), 1);
    task_tick();
    task_tick(); /* duplikat berurutan dibuang */
    CHECK_EQ(task_handoff_count(), 1);
    CHECK_EQ(task_handoff_at(0), a);
    task_test_end_run();

    CHECK_EQ(task_test_begin_run(b), 1);
    task_tick();
    CHECK_EQ(task_handoff_count(), 2);
    CHECK_EQ(task_handoff_at(1), b);
    task_test_end_run();

    CHECK_EQ(task_test_begin_run(a), 1);
    task_tick();
    CHECK_EQ(task_handoff_count(), 3);
    CHECK_EQ(task_handoff_at(2), a);
    task_test_end_run();

    task_handoff_record_stop();
    /* Di luar jendela rekam, tick tidak menambah entri. */
    CHECK_EQ(task_test_begin_run(b), 1);
    task_tick();
    CHECK_EQ(task_handoff_count(), 3);
    task_test_end_run();

    CHECK_EQ(task_handoff_at(3), 0);
}

static void test_canary_corruption(void)
{
    printf("[P28 kontrol negatif canary]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    CHECK(a != 0);
    CHECK_EQ(task_dispatch(), 1);
    task_test_end_run();

    CHECK_EQ(task_test_corrupt_canary(a), 1);
    CHECK_EQ(task_test_mark_terminated(a), 1);
    CHECK_EQ(task_reap(), 1);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.canary_failures, 1);
    CHECK_EQ(st.used, 0);
}

static void test_existing_lifecycle_still_ok(void)
{
    printf("[P16 regresi lifecycle ringkas]\n");
    env_reset();

    wos_task_id_t a = make_task("a");
    wos_task_id_t b = make_task("b");
    CHECK(a != 0 && b != 0);

    CHECK_EQ(task_dispatch(), 1);
    end_task(a);
    CHECK_EQ(task_test_current_raw(), 0);

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), b);
    end_task(b);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(task_waitq_corruption(), 0);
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

    printf("== unit test host: scheduler preemptive (bookkeeping) ==\n");

    test_current_identity();
    test_dispatch_atomic_bookkeeping();
    test_ctx_kind();
    test_quantum_and_round_robin();
    test_no_alternative();
    test_service_deadline();
    test_service_saturation();
    test_service_sticky_while_disabled();
    test_service_fifo_three();
    test_invalid_current_state();
    test_bootstrap_skip();
    test_if_required();
    test_run_once_guards();
    test_cr3_plumbing();
    test_cr3_binding();
    test_irq_target_plan();
    test_invalid_irq_frame();
    test_irq_frame_bounds();
    test_service_reset_on_dispatch();
    test_preempt_block_nested();
    test_preempt_block_bounds();
    test_enable_bootstrap_only();
    test_enable_idempotent();
    test_ctx_lifecycle_clears_frame();
    test_ctx_invariants();
    test_ctx_repeated_transitions();
    test_single_task_service();
    test_handoff_ring();
    test_canary_corruption();
    test_existing_lifecycle_still_ok();

    printf("%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
