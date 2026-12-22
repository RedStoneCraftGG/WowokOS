/*
 * WowokOS Next - unit test process model (N8.4.2.2)
 *
 * HOST test. Yang dibuktikan di sini adalah kebijakan tabel process dan
 * integrasinya dengan lifecycle task: pembuatan, snapshot, exit, pelepasan,
 * reklamasi berbasis snapshot, dan invarian process <-> task.
 *
 * TIDAK dibuktikan di sini: context switch assembly, IRETQ, atau transisi
 * RUNNING -> TERMINATED yang sesungguhnya (task_exit() tidak dikompilasi di
 * host). Itu dibuktikan di QEMU.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/paging.h"
#include "wos/kwork.h"
#include "wos/aspace.h"
#include "wos/process.h"
#include "wos/task.h"

static int g_pass;
static int g_fail;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (cond) {                                                     \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);    \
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
static int g_alloc_fail;

void *task_test_alloc(uint64_t size)
{
    if (g_alloc_fail)
        return 0;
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

static void env_reset(void)
{
    g_in_isr = 0;
    g_if = 1;
    g_depth = 0;
    g_used = 0;
    g_live = 0;
    g_alloc_fail = 0;

    task_test_reset();
    task_test_set_block_stub(1);
    kwork_test_reset();
    (void)task_init();
    (void)kwork_init();
}

static wos_task_state_t task_state_of(wos_task_id_t id)
{
    wos_task_info_t ti;
    if (!task_get_info(id, &ti))
        return WOS_TASK_UNUSED;
    return ti.state;
}

static wos_process_state_t proc_state_of(uint32_t slot)
{
    const wos_process_t *p = process_peek(slot);
    return p ? p->state : WOS_PROC_NONE;
}

static uint32_t slot_of(wos_task_id_t id)
{
    return (uint32_t)(id & 0xFFu);
}

/* ------------------------------ layout ------------------------------- */

static void test_info_layout(void)
{
    /* Snapshot tidak boleh membawa pointer TCB, alokasi stack, atau context:
     * ukuran tetap dan offset yang dipin membuat penambahan field internal
     * terlihat sebagai perubahan kontrak. */
    CHECK_EQ(sizeof(wos_process_info_t), 40);
    CHECK_EQ(offsetof(wos_process_info_t, pid), 0);
    CHECK_EQ(offsetof(wos_process_info_t, state), 8);
    CHECK_EQ(offsetof(wos_process_info_t, exit_status), 12);
    CHECK_EQ(offsetof(wos_process_info_t, flags), 16);
    CHECK_EQ(offsetof(wos_process_info_t, aspace_pml4), 24);
    CHECK_EQ(offsetof(wos_process_info_t, kstack_va), 32);
    /* N8.4.3.4.4: +8 byte handle registry (slot + gen). */
    CHECK_EQ(sizeof(proc_teardown_t), 40);
}

/* ----------------------------- creation ------------------------------ */

static void test_initial_none(void)
{
    env_reset();
    for (uint32_t i = 0; i < (uint32_t)WOS_TASK_MAX; i++)
        CHECK_EQ((int)proc_state_of(i), (int)WOS_PROC_NONE);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_create_basic(void)
{
    env_reset();
    wos_task_id_t id = task_create("p1", entry_noop, 0, WOS_TASK_STACK_DEFAULT);
    CHECK(id != 0);

    uint32_t slot = slot_of(id);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_ACTIVE);
    CHECK_EQ((int)task_state_of(id), (int)WOS_TASK_READY);

    wos_process_info_t pi;
    CHECK_EQ(process_get_info(id, &pi), 1);
    CHECK_EQ(pi.pid, id);
    CHECK_EQ((int)pi.state, (int)WOS_PROC_ACTIVE);
    CHECK_EQ(pi.exit_status, 0);
    CHECK_EQ(pi.flags, 0);
    CHECK_EQ(pi.aspace_pml4, 0);
    CHECK_EQ(pi.kstack_va, 0);

    wos_process_stats_t st;
    process_get_stats(&st);
    CHECK_EQ(st.created, 1);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_create_multiple(void)
{
    env_reset();
    wos_task_id_t a = task_create("pa", entry_noop, 0, WOS_TASK_STACK_DEFAULT);
    wos_task_id_t b = task_create("pb", entry_noop, 0, WOS_TASK_STACK_DEFAULT);
    wos_task_id_t c = task_create("pc", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(a != 0 && b != 0 && c != 0);
    CHECK(a != b && b != c && a != c);

    /* Tidak ada PID aktif ganda. */
    uint32_t active = 0;
    for (uint32_t i = 0; i < (uint32_t)WOS_TASK_MAX; i++)
        if (proc_state_of(i) == WOS_PROC_ACTIVE)
            active++;
    CHECK_EQ(active, 3);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_create_alloc_failure(void)
{
    env_reset();
    g_alloc_fail = 1;
    wos_task_id_t id = task_create("pz", entry_noop, 0, WOS_TASK_STACK_DEFAULT);
    CHECK_EQ(id, 0);

    wos_process_stats_t st;
    process_get_stats(&st);
    CHECK_EQ(st.created, 0); /* tidak ada record ACTIVE yang tertinggal */

    for (uint32_t i = 0; i < (uint32_t)WOS_TASK_MAX; i++)
        CHECK_EQ((int)proc_state_of(i), (int)WOS_PROC_NONE);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_create_no_slot(void)
{
    env_reset();
    wos_task_id_t ids[WOS_TASK_MAX];
    for (int i = 0; i < WOS_TASK_MAX; i++) {
        char name[WOS_TASK_NAME_MAX];
        name[0] = 'a';
        name[1] = (char)('a' + (i % 26));
        name[2] = 0;
        ids[i] = task_create(name, entry_noop, 0, WOS_TASK_STACK_MIN);
        CHECK(ids[i] != 0);
    }
    /* Slot habis: pembuatan gagal, tidak ada record ACTIVE tambahan. */
    wos_process_stats_t before;
    process_get_stats(&before);
    CHECK_EQ(task_create("over", entry_noop, 0, WOS_TASK_STACK_MIN), 0);
    wos_process_stats_t after;
    process_get_stats(&after);
    CHECK_EQ(after.created, before.created);

    uint32_t active = 0;
    for (uint32_t i = 0; i < (uint32_t)WOS_TASK_MAX; i++)
        if (proc_state_of(i) == WOS_PROC_ACTIVE)
            active++;
    CHECK_EQ(active, (uint32_t)WOS_TASK_MAX);
    CHECK_EQ(task_check_invariants(), 0);
}

/* ------------------------------ query -------------------------------- */

static void test_query_rejects(void)
{
    env_reset();
    wos_process_info_t pi;

    CHECK_EQ(process_get_info(0, &pi), 0);          /* PID 0 */
    CHECK_EQ(process_get_info(12345, &pi), 0);      /* slot kosong */

    /* Slot di luar jangkauan: 0x1FF melebihi WOS_TASK_MAX. */
    CHECK_EQ(process_get_info(((uint64_t)1 << 8) | 200u, &pi), 0);

    wos_task_id_t id = task_create("q1", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    CHECK_EQ(process_get_info(id, 0), 0); /* output NULL */

    /* PID dengan generation berbeda pada slot yang sama: basi. */
    wos_task_id_t stale = (id & ~0xFFFFFFFFFFFFFF00ull) | (((id >> 8) + 1u) << 8);
    CHECK_EQ(process_get_info(stale, &pi), 0);
    CHECK_EQ(process_get_info(id, &pi), 1);

    wos_process_stats_t st;
    process_get_stats(&st);
    CHECK(st.rejected_query >= 4);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_query_exiting_and_dead(void)
{
    env_reset();
    wos_task_id_t id = task_create("q2", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    uint32_t slot = slot_of(id);

    CHECK_EQ(task_run_once(id), 1);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_ACTIVE); /* masih ACTIVE */
    task_test_end_run();

    CHECK_EQ(task_test_mark_terminated(id), 1);
    CHECK_EQ((int)task_state_of(id), (int)WOS_TASK_TERMINATED);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_EXITING);
    CHECK_EQ(task_check_invariants(), 0);

    wos_process_info_t pi;
    CHECK_EQ(process_get_info(id, &pi), 1);
    CHECK_EQ((int)pi.state, (int)WOS_PROC_EXITING);
    CHECK_EQ(pi.pid, id);

    /* Reap: EXITING -> DEAD, record tetap dapat dibaca. */
    CHECK_EQ(task_reap(), 1);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_DEAD);
    CHECK_EQ((int)task_state_of(id), (int)WOS_TASK_UNUSED);
    CHECK_EQ(task_check_invariants(), 0);

    CHECK_EQ(process_get_info(id, &pi), 1);
    CHECK_EQ((int)pi.state, (int)WOS_PROC_DEAD);
    CHECK_EQ(pi.pid, id); /* PID dipertahankan */
    CHECK_EQ(pi.exit_status, 0);
    CHECK_EQ(pi.aspace_pml4, 0);
    CHECK_EQ(pi.kstack_va, 0);
    CHECK_EQ(pi.flags, 0);
}

/* ------------------------------- exit -------------------------------- */

static void test_exit_status(void)
{
    env_reset();
    wos_task_id_t id = task_create("e1", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    uint32_t slot = slot_of(id);
    CHECK_EQ(task_run_once(id), 1);

    process_exit(42); /* host: menyimpan status lalu menandai TERMINATED */
    CHECK_EQ((int)task_state_of(id), (int)WOS_TASK_TERMINATED);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_EXITING);
    task_test_end_run();

    wos_process_info_t pi;
    CHECK_EQ(process_get_info(id, &pi), 1);
    CHECK_EQ(pi.exit_status, 42);

    /* Status bertahan melewati reap. */
    CHECK_EQ(task_reap(), 1);
    CHECK_EQ(process_get_info(id, &pi), 1);
    CHECK_EQ((int)pi.state, (int)WOS_PROC_DEAD);
    CHECK_EQ(pi.exit_status, 42);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_exit_default_status_zero(void)
{
    env_reset();
    wos_task_id_t id = task_create("e2", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    CHECK_EQ(task_run_once(id), 1);
    task_test_end_run();

    /* Jalur task_exit() langsung (disimulasikan helper): status tetap 0. */
    CHECK_EQ(task_test_mark_terminated(id), 1);
    wos_process_info_t pi;
    CHECK_EQ(process_get_info(id, &pi), 1);
    CHECK_EQ((int)pi.state, (int)WOS_PROC_EXITING);
    CHECK_EQ(pi.exit_status, 0);
    CHECK_EQ(task_check_invariants(), 0);
}

/* ------------------------------ release ------------------------------ */

static void test_release_ready(void)
{
    env_reset();
    wos_task_id_t id = task_create("r1", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    uint32_t slot = slot_of(id);
    CHECK_EQ((int)task_state_of(id), (int)WOS_TASK_READY);

    CHECK_EQ(task_release(id), 1);
    CHECK_EQ((int)task_state_of(id), (int)WOS_TASK_UNUSED);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_DEAD);
    CHECK_EQ(task_check_invariants(), 0);

    wos_process_info_t pi;
    CHECK_EQ(process_get_info(id, &pi), 1);
    CHECK_EQ((int)pi.state, (int)WOS_PROC_DEAD);
    CHECK_EQ(pi.exit_status, 0); /* task tidak pernah berjalan */
}

static void test_release_running_rejected(void)
{
    env_reset();
    wos_task_id_t id = task_create("r2", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    CHECK_EQ(task_run_once(id), 1);

    CHECK_EQ(task_release(id), 0); /* RUNNING ditolak */
    CHECK_EQ((int)proc_state_of(slot_of(id)), (int)WOS_PROC_ACTIVE);
    CHECK_EQ(task_check_invariants(), 0);
    task_test_end_run();
}

static void test_release_blocked(void)
{
    env_reset();
    wos_waitq_t wq = WOS_WAITQ_INIT;
    wos_task_id_t id = task_create("r3", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);

    CHECK_EQ(task_run_once(id), 1);
    CHECK_EQ(task_block_on(&wq), 1);
    CHECK_EQ((int)task_state_of(id), (int)WOS_TASK_BLOCKED);
    CHECK_EQ(wq.count, 1u);
    task_test_end_run();

    /* Pelepasan task BLOCKED harus melepas tautan wait queue lebih dulu. */
    CHECK_EQ(task_release(id), 1);
    CHECK_EQ(wq.count, 0u);
    CHECK_EQ((int)proc_state_of(slot_of(id)), (int)WOS_PROC_DEAD);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_release_terminated(void)
{
    env_reset();
    wos_task_id_t id = task_create("r4", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    CHECK_EQ(task_run_once(id), 1);
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(id), 1);
    CHECK_EQ((int)proc_state_of(slot_of(id)), (int)WOS_PROC_EXITING);

    CHECK_EQ(task_release(id), 1);
    CHECK_EQ((int)proc_state_of(slot_of(id)), (int)WOS_PROC_DEAD);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_teardown_exactly_once(void)
{
    env_reset();
    wos_task_id_t id = task_create("t1", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);

    uint32_t before = process_test_teardown_calls();
    CHECK_EQ(task_reap(), 0); /* belum TERMINATED: tidak ada reclamation */
    CHECK_EQ(process_test_teardown_calls(), before);

    CHECK_EQ(task_run_once(id), 1);
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(id), 1);

    CHECK_EQ(task_reap(), 1);
    uint32_t after_first = process_test_teardown_calls();
    CHECK_EQ(after_first, before + 1u);

    /* Reap kedua tidak menemukan slot TERMINATED lagi: tidak ada teardown
     * kedua untuk slot yang sama. */
    CHECK_EQ(task_reap(), 0);
    CHECK_EQ(process_test_teardown_calls(), after_first);
    CHECK_EQ(task_check_invariants(), 0);
}

/* -------------------------- slot reuse race -------------------------- */

static void test_slot_reuse_snapshot(void)
{
    env_reset();
    wos_task_id_t a = task_create("A", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(a != 0);
    uint32_t slot = slot_of(a);
    CHECK_EQ(task_run_once(a), 1);
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(a), 1);

    /* 1. Pindahkan kepemilikan A ke snapshot, lepas slot (DEAD). */
    CHECK_EQ(task_release(a), 1);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_DEAD);

    wos_process_info_t pa;
    CHECK_EQ(process_get_info(a, &pa), 1);
    CHECK_EQ(pa.pid, a);

    /* 2. Slot kini reusable. 3. Process B memakai slot yang sama dengan
     * generation baru. */
    wos_task_id_t b = task_create("B", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(b != 0);
    CHECK_EQ(slot_of(b), slot);
    CHECK(b != a);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_ACTIVE);

    wos_process_info_t pb;
    CHECK_EQ(process_get_info(b, &pb), 1);
    CHECK_EQ(pb.pid, b);
    CHECK_EQ((int)pb.state, (int)WOS_PROC_ACTIVE);
    CHECK_EQ(pb.exit_status, 0);

    /* 4. PID lama tidak valid lagi. */
    CHECK_EQ(process_get_info(a, &pa), 0);

    /* 5. Metadata B tidak berubah oleh apa pun yang berkaitan dengan A. */
    wos_process_info_t pb2;
    CHECK_EQ(process_get_info(b, &pb2), 1);
    CHECK_EQ(memcmp(&pb, &pb2, sizeof(pb)), 0);
    CHECK_EQ(task_check_invariants(), 0);
}

/* --------------------------- negative controls ------------------------ */

/*
 * Kontrol negatif 1: implementasi teardown yang SALAH akan membaca ulang
 * g_proc[slot] setelah critical section. Test ini membuktikan bahwa pada
 * titik itu slot sudah berisi process B, sehingga lookup ulang PASTI mengenai
 * pemilik baru - dan karenanya assertion "B tidak berubah" benar-benar
 * bergigi, bukan sekadar lolos karena kebetulan.
 */
static void test_negative_slot_lookup_would_hit_new_owner(void)
{
    env_reset();
    wos_task_id_t a = task_create("A", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(a != 0);
    uint32_t slot = slot_of(a);
    CHECK_EQ(task_run_once(a), 1);
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(a), 1);
    CHECK_EQ(task_release(a), 1);

    /* Slot dipakai ulang SEBELUM teardown A dijalankan (meniru preemption
     * antara TASK_RESTORE dan process_teardown). */
    wos_task_id_t b = task_create("B", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(b != 0);
    CHECK_EQ(slot_of(b), slot);

    wos_process_info_t pb_before;
    CHECK_EQ(process_get_info(b, &pb_before), 1);

    /* Implementasi yang SALAH akan melakukan lookup slot di titik ini dan
     * PASTI mengenai B, bukan A. Itulah bukti bahwa assertion berikutnya
     * bergigi. */
    const wos_process_t *p = process_peek(slot);
    CHECK(p != 0);
    CHECK_EQ(p->pid, b);
    CHECK(p->pid != a);

    /* Implementasi yang BENAR memakai snapshot A (tanpa resource). */
    proc_teardown_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.slot = slot;
    rec.pid = a;
    process_teardown(&rec);

    /* Metadata B tidak berubah sedikit pun. */
    wos_process_info_t pb_after;
    CHECK_EQ(process_get_info(b, &pb_after), 1);
    CHECK_EQ(memcmp(&pb_before, &pb_after, sizeof(pb_before)), 0);
    CHECK_EQ(task_check_invariants(), 0);
}

/*
 * Kontrol negatif 2: double teardown. Record hasil mark_dead selalu kosong
 * untuk resource, dan mark_dead pada slot yang sudah DEAD tidak memindahkan
 * apa pun - sehingga teardown kedua tidak dapat membebaskan resource dua kali.
 */
static void test_negative_double_teardown(void)
{
    env_reset();
    wos_task_id_t id = task_create("D", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    uint32_t slot = slot_of(id);

    proc_teardown_t r1;
    process_mark_dead_locked(slot, WOS_TASK_READY, &r1);
    CHECK_EQ(r1.pid, id);
    CHECK_EQ(r1.aspace_pml4, 0);
    CHECK_EQ(r1.kstack_va, 0);
    CHECK_EQ(r1.flags, 0);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_DEAD);

    /* Mark kedua pada slot yang sudah DEAD: tidak ada resource untuk
     * dipindahkan. */
    proc_teardown_t r2;
    process_mark_dead_locked(slot, WOS_TASK_READY, &r2);
    CHECK_EQ(r2.aspace_pml4, 0);
    CHECK_EQ(r2.kstack_va, 0);
    CHECK_EQ(r2.flags, 0);

    /* Kedua teardown aman: tidak ada resource yang dibebaskan dua kali. */
    uint32_t before = process_test_teardown_calls();
    process_teardown(&r1);
    process_teardown(&r2);
    CHECK_EQ(process_test_teardown_calls(), before + 2u);

    wos_process_stats_t st;
    process_get_stats(&st);
    CHECK_EQ(st.teardown_unsupported, 0);
}

/*
 * Kontrol negatif 3: mismatch PID/generation. Handle dengan generation lama
 * harus ditolak setelah slot dipakai ulang.
 */
static void test_negative_stale_pid(void)
{
    env_reset();
    wos_task_id_t a = task_create("S", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(a != 0);
    CHECK_EQ(task_release(a), 1);

    wos_task_id_t b = task_create("S", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(b != 0);
    CHECK_EQ(slot_of(b), slot_of(a));
    CHECK(b != a);

    wos_process_info_t pi;
    CHECK_EQ(process_get_info(a, &pi), 0); /* PID basi ditolak */
    CHECK_EQ(process_get_info(b, &pi), 1);
    CHECK_EQ(pi.pid, b);
}

/*
 * Kontrol negatif 4: hook exit yang hilang harus membuat invariant checker
 * gagal. Disimulasikan dengan menghapus tabel process selagi task masih
 * hidup (keadaan yang sama dengan hook yang tidak pernah berjalan).
 */
static void test_negative_missing_hook_detected(void)
{
    env_reset();
    wos_task_id_t id = task_create("M", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    CHECK_EQ(task_check_invariants(), 0);

    process_test_reset(); /* tabel process dikosongkan, task tetap READY */
    CHECK(task_check_invariants() != 0); /* I3 terdeteksi */

    /* Pulihkan agar test berikutnya bersih. */
    env_reset();
    CHECK_EQ(task_check_invariants(), 0);
}

/* ------------------- N8.4.2.3: status dan state --------------------- */

static int32_t exit_and_read(wos_task_id_t id, int32_t status, wos_process_state_t want)
{
    CHECK_EQ(task_run_once(id), 1);
    process_exit(status);
    task_test_end_run();

    wos_process_info_t pi;
    CHECK_EQ(process_get_info(id, &pi), 1);
    CHECK_EQ((int)pi.state, (int)want);
    return pi.exit_status;
}

static void test_exit_status_values(void)
{
    static const int32_t vals[] = {0, 1, -1, INT32_MIN, INT32_MAX};
    for (uint32_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
        env_reset();
        wos_task_id_t id = task_create("sv", entry_noop, 0, WOS_TASK_STACK_MIN);
        CHECK(id != 0);

        /* EXITING: nilai final persis, tanpa konversi. */
        CHECK_EQ(exit_and_read(id, vals[i], WOS_PROC_EXITING), vals[i]);

        /* DEAD: nilai yang sama dipertahankan setelah TCB di-memset. */
        CHECK_EQ(task_reap(), 1);
        wos_process_info_t pi;
        CHECK_EQ(process_get_info(id, &pi), 1);
        CHECK_EQ((int)pi.state, (int)WOS_PROC_DEAD);
        CHECK_EQ(pi.exit_status, vals[i]);
        CHECK_EQ(task_check_invariants(), 0);
    }
}

static void test_active_status_not_final(void)
{
    env_reset();
    wos_task_id_t id = task_create("af", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    uint32_t slot = slot_of(id);

    /* Jalankan dulu agar slot keluar dari ready queue; RUNNING tetap ACTIVE. */
    CHECK_EQ(task_run_once(id), 1);

    /* Nilai "tertunda" ditulis langsung ke record selagi state ACTIVE,
     * meniru jendela antara process_exit() dan task_exit(). */
    process_test_set_status(id, 77);

    wos_process_info_t pi;
    CHECK_EQ(process_get_info(id, &pi), 1);
    CHECK_EQ((int)pi.state, (int)WOS_PROC_ACTIVE);
    CHECK_EQ(pi.exit_status, 0); /* BELUM final: tidak dilaporkan */

    /* Setelah transisi resmi, nilai yang sama menjadi final. */
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(id), 1);
    CHECK_EQ(process_get_info(id, &pi), 1);
    CHECK_EQ((int)pi.state, (int)WOS_PROC_EXITING);
    CHECK_EQ(pi.exit_status, 77);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_EXITING);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_state_transitions(void)
{
    env_reset();
    CHECK_EQ((int)proc_state_of(0), (int)WOS_PROC_NONE);

    wos_task_id_t id = task_create("st", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    uint32_t slot = slot_of(id);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_ACTIVE); /* NONE -> ACTIVE */

    CHECK_EQ(task_run_once(id), 1);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_ACTIVE); /* RUNNING tetap ACTIVE */
    task_test_end_run();

    CHECK_EQ(task_test_mark_terminated(id), 1);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_EXITING); /* ACTIVE -> EXITING */

    CHECK_EQ(task_reap(), 1);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_DEAD); /* EXITING -> DEAD */
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_duplicate_release(void)
{
    env_reset();
    wos_task_id_t id = task_create("dr", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    uint32_t slot = slot_of(id);

    CHECK_EQ(task_release(id), 1);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_DEAD);

    wos_process_info_t before;
    CHECK_EQ(process_get_info(id, &before), 1);

    /* Pelepasan kedua: task sudah UNUSED -> ditolak, DEAD tidak berubah. */
    CHECK_EQ(task_release(id), 0);
    wos_process_info_t after;
    CHECK_EQ(process_get_info(id, &after), 1);
    CHECK_EQ((int)after.state, (int)WOS_PROC_DEAD);
    CHECK_EQ(memcmp(&before, &after, sizeof(before)), 0);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_release_without_execution_status_zero(void)
{
    env_reset();
    wos_task_id_t id = task_create("rx", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    CHECK_EQ(task_release(id), 1);

    wos_process_info_t pi;
    CHECK_EQ(process_get_info(id, &pi), 1);
    CHECK_EQ((int)pi.state, (int)WOS_PROC_DEAD);
    CHECK_EQ(pi.exit_status, 0); /* tidak berpura-pura menjalani task_exit() */
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_lifecycle_stress(void)
{
    env_reset();
    for (int i = 0; i < 20; i++) {
        int32_t want = (int32_t)(i - 10); /* -10..9, termasuk 0 */
        wos_task_id_t id = task_create("ls", entry_noop, 0, WOS_TASK_STACK_MIN);
        CHECK(id != 0);
        CHECK_EQ(exit_and_read(id, want, WOS_PROC_EXITING), want);
        CHECK_EQ(task_reap(), 1);

        wos_process_info_t pi;
        CHECK_EQ(process_get_info(id, &pi), 1);
        CHECK_EQ((int)pi.state, (int)WOS_PROC_DEAD);
        CHECK_EQ(pi.exit_status, want);
        CHECK_EQ(task_check_invariants(), 0);
    }

    /* Tidak ada record ACTIVE/EXITING yang tersisa (slot yang tak pernah
     * dipakai tetap NONE, jadi yang diperiksa adalah "tidak ada yang hidup"). */
    for (uint32_t i = 0; i < (uint32_t)WOS_TASK_MAX; i++) {
        wos_process_state_t ps = proc_state_of(i);
        CHECK(ps != WOS_PROC_ACTIVE && ps != WOS_PROC_EXITING);
    }

    wos_process_stats_t st;
    process_get_stats(&st);
    CHECK_EQ(st.created, 20);
    CHECK_EQ(st.dead, 20);
    CHECK_EQ(st.teardown_unsupported, 0);
}

static void test_generation_increments(void)
{
    env_reset();
    wos_task_id_t prev = 0;
    for (int i = 0; i < 5; i++) {
        wos_task_id_t id = task_create("gen", entry_noop, 0, WOS_TASK_STACK_MIN);
        CHECK(id != 0);
        CHECK_EQ(slot_of(id), 0u); /* slot terendah selalu dipakai ulang */
        if (prev != 0) {
            CHECK((id >> 8) > (prev >> 8)); /* generation naik monoton */
            wos_process_info_t pi;
            CHECK_EQ(process_get_info(prev, &pi), 0); /* PID lama basi */
        }
        CHECK_EQ(task_release(id), 1);
        prev = id;
    }
    CHECK_EQ(task_check_invariants(), 0);
}

/* ----------------- N8.4.2.4: diagnostics dan snapshot ----------------- */

static void test_counts_and_snapshot(void)
{
    env_reset();
    wos_process_counts_t c;

    process_snapshot(0, 0, &c); /* hanya menghitung */
    CHECK_EQ(c.active, 0u);
    CHECK_EQ(c.exiting, 0u);
    CHECK_EQ(c.dead, 0u);
    CHECK_EQ(c.rows, 0u);

    wos_task_id_t a = task_create("c1", entry_noop, 0, WOS_TASK_STACK_MIN);
    wos_task_id_t b = task_create("c2", entry_noop, 0, WOS_TASK_STACK_MIN);
    wos_task_id_t d = task_create("c3", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(a != 0 && b != 0 && d != 0);

    process_snapshot(0, 0, &c);
    CHECK_EQ(c.active, 3u);
    CHECK_EQ(c.exiting, 0u);
    CHECK_EQ(c.dead, 0u);

    /* Satu task keluar, satu dilepas tanpa eksekusi. */
    CHECK_EQ(task_run_once(a), 1);
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(a), 1);
    CHECK_EQ(task_release(b), 1);

    wos_process_slot_t rows[WOS_TASK_MAX];
    process_snapshot(rows, WOS_TASK_MAX, &c);
    CHECK_EQ(c.active, 1u);
    CHECK_EQ(c.exiting, 1u);
    CHECK_EQ(c.dead, 1u);
    CHECK_EQ(c.rows, 3u);

    /* Baris memuat PID dan state yang benar; ACTIVE melaporkan status 0. */
    uint32_t seen_active = 0, seen_exiting = 0, seen_dead = 0;
    for (uint32_t i = 0; i < c.rows; i++) {
        const wos_process_t *pp = process_peek(rows[i].slot);
        CHECK(pp != 0);
        CHECK_EQ(rows[i].pid, pp->pid);
        if (rows[i].state == WOS_PROC_ACTIVE) {
            seen_active++;
            CHECK_EQ(rows[i].exit_status, 0);
        } else if (rows[i].state == WOS_PROC_EXITING) {
            seen_exiting++;
        } else if (rows[i].state == WOS_PROC_DEAD) {
            seen_dead++;
        }
        CHECK_EQ(rows[i].flags, 0u);
        CHECK_EQ(rows[i].aspace_pml4, 0);
        CHECK_EQ(rows[i].kstack_va, 0);
    }
    CHECK_EQ(seen_active, 1u);
    CHECK_EQ(seen_exiting, 1u);
    CHECK_EQ(seen_dead, 1u);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_snapshot_cap(void)
{
    env_reset();
    for (int i = 0; i < 4; i++)
        CHECK(task_create("cap", entry_noop, 0, WOS_TASK_STACK_MIN) != 0);

    wos_process_slot_t rows[2];
    wos_process_counts_t c;
    process_snapshot(rows, 2, &c);
    CHECK_EQ(c.rows, 2u);      /* dibatasi cap */
    CHECK_EQ(c.active, 4u);    /* hitungan tetap lengkap */
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_released_before_exit_counter(void)
{
    env_reset();
    wos_process_stats_t st0, st1;

    process_get_stats(&st0);

    /* Jalur exit tidak boleh menambah released_before_exit. */
    wos_task_id_t a = task_create("rb1", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(a != 0);
    CHECK_EQ(task_run_once(a), 1);
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(a), 1);
    CHECK_EQ(task_reap(), 1);

    process_get_stats(&st1);
    CHECK_EQ(st1.released_before_exit, st0.released_before_exit);
    CHECK_EQ(st1.exiting, st0.exiting + 1u);
    CHECK_EQ(st1.dead, st0.dead + 1u);

    /* Pelepasan READY menambah released_before_exit, bukan exiting. */
    wos_task_id_t b = task_create("rb2", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(b != 0);
    CHECK_EQ(task_release(b), 1);

    process_get_stats(&st1);
    CHECK_EQ(st1.released_before_exit, st0.released_before_exit + 1u);
    CHECK_EQ(st1.exiting, st0.exiting + 1u); /* tidak bertambah lagi */
    CHECK_EQ(st1.dead, st0.dead + 2u);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_rejected_transition_counter(void)
{
    env_reset();
    wos_process_stats_t st0, st1;

    wos_task_id_t id = task_create("rt", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    uint32_t slot = slot_of(id);

    process_get_stats(&st0);

    /* Pelepasan process milik task RUNNING: ditolak dan dihitung. */
    proc_teardown_t rec;
    process_mark_dead_locked(slot, WOS_TASK_RUNNING, &rec);
    process_get_stats(&st1);
    CHECK_EQ(st1.rejected_transition, st0.rejected_transition + 1u);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_ACTIVE); /* tidak berubah */
    CHECK_EQ(rec.aspace_pml4, 0);                             /* record tetap nol */

    /* Hook exit pada process yang sudah DEAD: transisi tidak sah. */
    CHECK_EQ(task_release(id), 1);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_DEAD);
    process_get_stats(&st0);
    process_mark_exiting_locked(slot);
    process_get_stats(&st1);
    CHECK_EQ(st1.rejected_transition, st0.rejected_transition + 1u);
    CHECK_EQ((int)proc_state_of(slot), (int)WOS_PROC_DEAD);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_snapshot_masks_pending_status(void)
{
    env_reset();
    wos_task_id_t id = task_create("sm", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    CHECK_EQ(task_run_once(id), 1);
    process_test_set_status(id, -12345); /* status tertunda, masih ACTIVE */

    wos_process_slot_t rows[WOS_TASK_MAX];
    wos_process_counts_t c;
    process_snapshot(rows, WOS_TASK_MAX, &c);
    CHECK_EQ(c.rows, 1u);
    CHECK_EQ(rows[0].state, WOS_PROC_ACTIVE);
    CHECK_EQ(rows[0].exit_status, 0); /* tidak dilaporkan sebagai final */

    /* Setelah transisi resmi, snapshot memuat nilai final. */
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(id), 1);
    process_snapshot(rows, WOS_TASK_MAX, &c);
    CHECK_EQ(rows[0].state, WOS_PROC_EXITING);
    CHECK_EQ(rows[0].exit_status, -12345);
    CHECK_EQ(task_check_invariants(), 0);
}

/* ------------------------------- main -------------------------------- */

/* ------------- N8.4.3.5.2: invariant kepemilikan address space -------- */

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
#define ASP_T_ROOT 0x0000000020000000ULL
#define ASP_T_ROOT2 0x0000000030000000ULL

/* Registry kosong + root kernel sintetis; tidak ada slot yang dialokasikan. */
static void asp_env(void)
{
    aspace_test_init(&asp_stub, ASP_KTEST_ROOT, ASP_KTEST_ROOT);
}

static void test_aspace_ownership_invariants(void)
{
    printf("[P31 invariant kepemilikan address space]\n");

    /*
     * N8.4.3.5.2.2: setiap assertion mematok KODE ERROR yang diharapkan,
     * bukan sekadar "!= 0". Dengan begitu test benar-benar membuktikan
     * cabang yang dimaksud dieksekusi, dan akan gagal bila cabang itu
     * dihilangkan.
     */

    /* --- baseline: tanpa binding, invariant harus lulus --- */
    env_reset();
    asp_env();
    wos_task_id_t a = task_create("own-a", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(a != 0);
    uint32_t slot = (uint32_t)(a & 0xFFu);
    CHECK_EQ(task_check_invariants(), 0);

    /* --- O8 (38): slot FREE tidak boleh menyimpan owner --- */
    asp_env();
    CHECK_EQ(aspace_test_set_slot(0, 0, 1, WOS_ASPACE_FREE, a), 1);
    CHECK_EQ(task_check_invariants(), 38);

    /* --- O8 (38): slot FREE tidak boleh menyimpan root --- */
    asp_env();
    CHECK_EQ(aspace_test_set_slot(0, ASP_T_ROOT, 1, WOS_ASPACE_FREE, 0), 1);
    CHECK_EQ(task_check_invariants(), 38);

    /* --- O7 (39): root kernel tidak boleh dimiliki process --- */
    asp_env();
    CHECK_EQ(process_test_set_aspace(slot, 0, 1, ASP_KTEST_ROOT), 1);
    CHECK_EQ(aspace_test_set_slot(0, ASP_KTEST_ROOT, 1, WOS_ASPACE_LIVE, a), 1);
    CHECK_EQ(task_check_invariants(), 39);

    /* --- O2 (40): LIVE tanpa owner tidak boleh direferensikan record --- */
    asp_env();
    CHECK_EQ(process_test_set_aspace(slot, 0, 1, ASP_T_ROOT), 1);
    CHECK_EQ(aspace_test_set_slot(0, ASP_T_ROOT, 1, WOS_ASPACE_LIVE, 0), 1);
    CHECK_EQ(task_check_invariants(), 40);

    /* --- O3 (41): RETIRED tidak boleh direferensikan record --- */
    asp_env();
    CHECK_EQ(process_test_set_aspace(slot, 0, 1, ASP_T_ROOT), 1);
    CHECK_EQ(aspace_test_set_slot(0, ASP_T_ROOT, 1, WOS_ASPACE_RETIRED, a), 1);
    CHECK_EQ(task_check_invariants(), 41);

    /* --- O1 (42): owner tercatat tetapi tidak ada record yang memegang --- */
    asp_env();
    /* Record harus benar-benar kosong: sisa kasus sebelumnya masih memegang
     * slot 0, yang akan membuat refs == 1 dan bukan lagi kasus O1 ini. */
    CHECK_EQ(process_test_set_aspace(slot, WOS_ASPACE_SLOT_NONE, 0, 0), 1);
    CHECK_EQ(aspace_test_set_slot(0, ASP_T_ROOT, 1, WOS_ASPACE_LIVE, a), 1);
    CHECK_EQ(task_check_invariants(), 42);

    /* --- O1 (42): record memegang slot, tetapi owner registry lain --- */
    asp_env();
    CHECK_EQ(process_test_set_aspace(slot, 0, 1, ASP_T_ROOT), 1);
    CHECK_EQ(aspace_test_set_slot(0, ASP_T_ROOT, 1, WOS_ASPACE_LIVE, a + 1u), 1);
    CHECK_EQ(task_check_invariants(), 42);

    /* --- O4 (34): handle menunjuk slot registry yang tidak ada --- */
    asp_env();
    CHECK_EQ(process_test_set_aspace(slot, 0, 1, ASP_T_ROOT), 1);
    CHECK_EQ(task_check_invariants(), 34);

    /* --- O4 (34): generation record basi pada slot RETIRED --- */
    asp_env();
    CHECK_EQ(process_test_set_aspace(slot, 0, 1, ASP_T_ROOT), 1);
    CHECK_EQ(aspace_test_set_slot(0, ASP_T_ROOT, 2, WOS_ASPACE_RETIRED, a), 1);
    CHECK_EQ(task_check_invariants(), 34);

    /* --- O5 (37): root cache process berbeda dari registry --- */
    asp_env();
    CHECK_EQ(process_test_set_aspace(slot, 0, 1, ASP_T_ROOT2), 1);
    CHECK_EQ(aspace_test_set_slot(0, ASP_T_ROOT, 1, WOS_ASPACE_LIVE, a), 1);
    CHECK_EQ(task_check_invariants(), 37);

    /* --- O6 (33): process DEAD tidak boleh menyimpan handle --- */
    env_reset();
    asp_env();
    a = task_create("own-d", entry_noop, 0, WOS_TASK_STACK_MIN);
    slot = (uint32_t)(a & 0xFFu);
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(a), 1);
    CHECK_EQ(task_reap(), 1);
    CHECK_EQ(process_peek(slot)->state, WOS_PROC_DEAD);
    CHECK_EQ(process_peek(slot)->aspace_slot, WOS_ASPACE_SLOT_NONE);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(process_test_set_aspace(slot, 0, 1, 0), 1);
    CHECK_EQ(task_check_invariants(), 33);

    /* --- metadata tidak berubah oleh pemeriksaan --- */
    CHECK_EQ(process_peek(slot)->aspace_slot, 0u);
    uint64_t r = 0;
    uint32_t g = 0;
    uint8_t st = 0;
    wos_task_id_t ow = 0;
    (void)aspace_peek(0, &r, &g, &st, &ow);

    /* Kembalikan modul aspace ke keadaan tidak siap agar suite lain bersih. */
    aspace_test_reset();
}


/* -------- N8.4.3.5.3.2: binding address space milik process --------- */

#define BIND_ROOT 0x0000000020000000ULL
#define BIND_ROOT2 0x0000000030000000ULL

static aspace_t bind_slot(uint32_t slot, uint32_t gen, uint64_t root)
{
    aspace_t h;
    h.slot = slot;
    h.gen = gen;
    (void)aspace_test_set_slot(slot, root, gen, WOS_ASPACE_LIVE, 0);
    return h;
}

static void test_process_binding(void)
{
    printf("[P32 binding address space milik process]\n");

    /* --- jalur sukses: task lahir sudah memiliki address space --- */
    env_reset();
    asp_env();
    aspace_t h = bind_slot(0, 1, BIND_ROOT);
    wos_task_id_t a = task_create_bound("bd-a", entry_noop, 0,
                                        WOS_TASK_STACK_MIN, &h);
    CHECK(a != 0);
    uint32_t slot = (uint32_t)(a & 0xFFu);
    CHECK_EQ(process_peek(slot)->state, WOS_PROC_ACTIVE);
    CHECK_EQ(process_peek(slot)->aspace_slot, 0u);
    CHECK_EQ(process_peek(slot)->aspace_gen, 1u);
    CHECK_EQ(process_peek(slot)->aspace_pml4, BIND_ROOT);
    CHECK_EQ(process_peek(slot)->flags & WOS_PROC_FLAG_AS_OWNED, WOS_PROC_FLAG_AS_OWNED);

    wos_task_info_t ti;
    CHECK_EQ(task_get_info(a, &ti), 1);
    CHECK_EQ(ti.context.cr3, BIND_ROOT);
    CHECK_EQ(ti.state, WOS_TASK_READY);
    CHECK_EQ(task_check_invariants(), 0);

    /* O5: task yang sudah memiliki address space tidak dapat dipindah ke
     * root lain, walaupun handle tujuan sah dan LIVE. */
    aspace_t h2 = bind_slot(1, 1, BIND_ROOT2);
    CHECK_EQ(task_set_aspace_root(a, &h2), 0);
    CHECK_EQ(task_get_info(a, &ti), 1);
    CHECK_EQ(ti.context.cr3, BIND_ROOT);

    /* --- address space yang sudah dimiliki tidak dapat diklaim lagi --- */
    wos_task_id_t b = task_create_bound("bd-b", entry_noop, 0,
                                        WOS_TASK_STACK_MIN, &h);
    CHECK_EQ(b, 0);
    CHECK_EQ(process_peek(slot)->aspace_slot, 0u); /* pemilik lama utuh */

    /* --- handle tidak sah / basi / RETIRED ditolak --- */
    env_reset();
    asp_env();
    h = bind_slot(0, 1, BIND_ROOT);
    CHECK_EQ(task_create_bound("bd-n", entry_noop, 0, WOS_TASK_STACK_MIN, 0), 0);
    aspace_t stale = {0, 9};
    CHECK_EQ(task_create_bound("bd-s", entry_noop, 0, WOS_TASK_STACK_MIN, &stale), 0);
    aspace_t retired = {1, 1};
    (void)aspace_test_set_slot(1, BIND_ROOT2, 1, WOS_ASPACE_RETIRED, 0);
    CHECK_EQ(task_create_bound("bd-r", entry_noop, 0, WOS_TASK_STACK_MIN, &retired), 0);
    aspace_t far = {WOS_ASPACE_MAX + 1u, 1};
    CHECK_EQ(task_create_bound("bd-f", entry_noop, 0, WOS_TASK_STACK_MIN, &far), 0);

    /* Tidak ada task yang lahir dari percobaan gagal. */
    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0u);
    /* Handle yang gagal tidak meninggalkan owner. */
    uint32_t gen = 0;
    uint8_t state = 0;
    wos_task_id_t ow = 0xFFFF;
    (void)aspace_peek(0, 0, &gen, &state, &ow);
    CHECK_EQ(ow, 0);

    /* --- root kernel tidak boleh dimiliki process (O7) --- */
    env_reset();
    asp_env();
    aspace_t k = bind_slot(0, 1, ASP_KTEST_ROOT);
    CHECK_EQ(task_create_bound("bd-k", entry_noop, 0, WOS_TASK_STACK_MIN, &k), 0);
    task_get_stats(&st);
    CHECK_EQ(st.used, 0u);

    /*
     * N8.4.3.5.3.2.2: process_bind_aspace() bukan API publik lagi. Cakupan
     * "sudah dimiliki" dan "satu process satu address space" dibuktikan
     * lewat task_create_bound() di atas (kasus bd-b).
     */

    aspace_test_reset();
}

/*
 * N8.4.3.5.3.2.2: setiap kegagalan binding harus mengembalikan record
 * process ke NONE dan membiarkan slot task dapat dipakai lagi - dalam
 * lifecycle yang SAMA (tanpa env_reset di antaranya).
 */
/* Slot yang akan dipilih task_create berikutnya (record NONE/DEAD). */
static uint32_t next_free_slot(void)
{
    for (uint32_t i = 0; i < (uint32_t)WOS_TASK_MAX; i++) {
        wos_process_state_t st = process_peek(i)->state;
        if (st == WOS_PROC_NONE || st == WOS_PROC_DEAD)
            return i;
    }
    return (uint32_t)WOS_TASK_MAX;
}

static void test_bind_failure_rollback(void)
{
    printf("[P33 rollback kegagalan binding]\n");
    env_reset();
    asp_env();

    /* Pemilik sah untuk kasus "sudah dimiliki process lain". */
    aspace_t owned = bind_slot(0, 1, 0x40000000ULL);
    wos_task_id_t owner = task_create_bound("own", entry_noop, 0,
                                            WOS_TASK_STACK_MIN, &owned);
    CHECK(owner != 0);
    CHECK_EQ(task_check_invariants(), 0);

    aspace_t far = {WOS_ASPACE_MAX + 2u, 1};
    aspace_t stale = {1, 9};
    aspace_t retired = {2, 1};
    (void)aspace_test_set_slot(2, BIND_ROOT2, 1, WOS_ASPACE_RETIRED, 0);
    aspace_t kroot = {3, 1};
    (void)aspace_test_set_slot(3, ASP_KTEST_ROOT, 1, WOS_ASPACE_LIVE, 0);

    const aspace_t *cases[] = {&far, &stale, &retired, &owned, &kroot};
    const char *names[] = {"far", "stale", "retired", "owned", "kroot"};

    for (int i = 0; i < 5; i++) {
        uint32_t s = next_free_slot();
        CHECK(s < (uint32_t)WOS_TASK_MAX);

        CHECK_EQ(task_create_bound(names[i], entry_noop, 0,
                                   WOS_TASK_STACK_MIN, cases[i]), 0);

        /* Record kembali ke NONE, bukan ACTIVE/EXITING/DEAD. */
        CHECK_EQ(process_peek(s)->state, WOS_PROC_NONE);
        CHECK_EQ(process_peek(s)->pid, 0u);
        CHECK_EQ(process_peek(s)->aspace_slot, WOS_ASPACE_SLOT_NONE);
        CHECK_EQ(process_peek(s)->aspace_pml4, 0u);
        CHECK_EQ(task_check_invariants(), 0);

        /* Slot yang sama langsung dapat dipakai lagi, tanpa env_reset. */
        wos_task_id_t again = task_create("reuse", entry_noop, 0,
                                          WOS_TASK_STACK_MIN);
        CHECK(again != 0);
        CHECK_EQ((uint32_t)(again & 0xFFu), s);
        CHECK_EQ(process_peek(s)->state, WOS_PROC_ACTIVE);
        CHECK_EQ(task_check_invariants(), 0);

        task_test_end_run();
        CHECK_EQ(task_test_mark_terminated(again), 1);
        CHECK_EQ(task_reap(), 1);
        CHECK_EQ(task_check_invariants(), 0);
    }

    /* NULL ditolak sebelum alokasi apa pun: tidak ada yang perlu di-rollback. */
    wos_task_stats_t st;
    task_get_stats(&st);
    uint64_t used_before = st.used;
    CHECK_EQ(task_create_bound("null", entry_noop, 0, WOS_TASK_STACK_MIN, 0), 0);
    task_get_stats(&st);
    CHECK_EQ(st.used, used_before);
    CHECK_EQ(task_check_invariants(), 0);

    /* Counter diagnostik memisahkan kegagalan binding dari kehabisan slot. */
    task_get_stats(&st);
    CHECK_EQ(st.rejected_bind, 5u);
    CHECK_EQ(st.rejected_no_slot, 0u);

    /* Ownership milik process lain tidak tersentuh. */
    uint32_t gen = 0;
    uint8_t state = 0;
    wos_task_id_t ow = 0;
    (void)aspace_peek(0, 0, &gen, &state, &ow);
    CHECK_EQ(ow, owner);
    CHECK_EQ(state, WOS_ASPACE_LIVE);

    aspace_test_reset();
}

/* -------- N8.4.3.5.4.2: siklus hidup task terikat (end-to-end) -------- */

#define PA_PAGES 64
static uint8_t g_parena[PA_PAGES * 4096] __attribute__((aligned(4096)));
static uint8_t g_pused[PA_PAGES];
static int g_plive;
static int g_pdouble;
static uint64_t g_pkroot;

static int pa_idx(uint64_t page)
{
    uintptr_t base = (uintptr_t)g_parena;
    if (page < base || page - base >= (uintptr_t)sizeof(g_parena))
        return -1;
    if (((page - base) % 4096u) != 0)
        return -1;
    return (int)((page - base) / 4096u);
}

static uint64_t pa_alloc(void *ctx)
{
    (void)ctx;
    for (int i = 0; i < PA_PAGES; i++) {
        if (!g_pused[i]) {
            g_pused[i] = 1;
            g_plive++;
            memset(g_parena + (size_t)i * 4096u, 0, 4096u);
            return (uint64_t)(uintptr_t)(g_parena + (size_t)i * 4096u);
        }
    }
    return 0;
}

static void pa_release(void *ctx, uint64_t page)
{
    (void)ctx;
    int i = pa_idx(page);
    if (i < 0 || !g_pused[i]) {
        g_pdouble++;
        return;
    }
    g_pused[i] = 0;
    g_plive--;
}

static const paging_alloc_t g_pal = {pa_alloc, pa_release, 0};

static void parena_init(void)
{
    memset(g_pused, 0, sizeof(g_pused));
    g_plive = 0;
    g_pdouble = 0;
    g_pkroot = pa_alloc(0);
    uint64_t lo = pa_alloc(0);
    uint64_t hi = pa_alloc(0);
    uint64_t *l4 = (uint64_t *)(uintptr_t)g_pkroot;
    l4[0] = lo | PTE_P | PTE_RW;
    l4[511] = hi | PTE_P | PTE_RW;
    aspace_test_init(&g_pal, g_pkroot, g_pkroot);
    /* Tanpa pemindai, pre_free_ok() menolak membebaskan (fail-closed). */
    aspace_set_ref_scanners(task_root_in_use, process_root_in_use);
}

/* A. Siklus lengkap: create -> bind -> exit -> reap -> reclaim. */
static void test_bound_lifecycle(void)
{
    printf("[P34 siklus hidup task terikat]\n");
    env_reset();
    parena_init();
    int live0 = g_plive;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = 0;
    CHECK_EQ(aspace_root_of(&a, &root), 1);
    CHECK_EQ(g_plive, live0 + 1);

    wos_task_id_t id = task_create_bound("bd-life", entry_noop, 0,
                                         WOS_TASK_STACK_MIN, &a);
    CHECK(id != 0);

    uint64_t r = 0;
    uint32_t gen = 0;
    uint8_t st = 0;
    wos_task_id_t ow = 0;
    (void)aspace_peek(a.slot, &r, &gen, &st, &ow);
    CHECK_EQ(st, WOS_ASPACE_LIVE);
    CHECK_EQ(ow, id);
    CHECK_EQ(r, root);
    CHECK_EQ(task_check_invariants(), 0);

    /* Exit + reap: teardown mengklaim lalu membebaskan. */
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(id), 1);
    CHECK_EQ(task_reap(), 1);

    /* Registry kembali FREE dengan generation naik; PMM kembali ke baseline. */
    (void)aspace_peek(a.slot, &r, &gen, &st, &ow);
    CHECK_EQ(st, WOS_ASPACE_FREE);
    CHECK_EQ(r, 0u);
    CHECK_EQ(ow, 0);
    CHECK_EQ(gen, a.gen + 1u);
    CHECK_EQ(g_plive, live0);
    CHECK_EQ(g_pdouble, 0);
    CHECK_EQ(task_check_invariants(), 0);

    aspace_test_reset();
}

/* B. Jalur process_exit() pada task terikat. */
static void test_bound_process_exit(void)
{
    printf("[P35 process_exit pada task terikat]\n");
    env_reset();
    parena_init();
    int live0 = g_plive;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    wos_task_id_t id = task_create_bound("bd-exit", entry_noop, 0,
                                         WOS_TASK_STACK_MIN, &a);
    CHECK(id != 0);
    uint32_t slot = (uint32_t)(id & 0xFFu);

    CHECK_EQ(task_dispatch(), 1);
    process_exit(42);
    CHECK_EQ(process_peek(slot)->exit_status, 42);
    CHECK_EQ(process_peek(slot)->state, WOS_PROC_EXITING);
    CHECK_EQ(task_check_invariants(), 0);

    CHECK_EQ(task_reap(), 1);
    CHECK_EQ(process_peek(slot)->state, WOS_PROC_DEAD);
    CHECK_EQ(process_peek(slot)->exit_status, 42);
    CHECK_EQ(g_plive, live0);
    CHECK_EQ(task_check_invariants(), 0);

    aspace_test_reset();
}

/* C. Reclamation ditolak selama masih ada referensi task lain. */
/* Pemindai referensi palsu untuk menguji jalur blokir reklamasi. */
static uint64_t g_fake_ref_root;
static int g_fake_ref_on;

static int fake_task_ref(uint64_t root)
{
    return (g_fake_ref_on && root == g_fake_ref_root) ? 1 : 0;
}

static void test_bound_reference_protection(void)
{
    printf("[P36 proteksi referensi saat reklamasi]\n");
    env_reset();
    parena_init();
    int live0 = g_plive;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = 0;
    CHECK_EQ(aspace_root_of(&a, &root), 1);

    wos_task_id_t owner = task_create_bound("bd-own", entry_noop, 0,
                                            WOS_TASK_STACK_MIN, &a);
    CHECK(owner != 0);

    /*
     * N8.4.3.5.4.3.2: dengan O9b, task unbound tidak dapat lagi menunjuk root
     * privat - satu address space hanya dimiliki satu process. Jalur blokir
     * karena itu diuji lewat pemindai referensi, bukan task kedua.
     */
    wos_task_id_t other = task_create("bd-other", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(other != 0);
    CHECK_EQ(task_set_aspace_root(other, &a), 0); /* O9b menolak */

    g_fake_ref_root = root;
    g_fake_ref_on = 1;
    aspace_set_ref_scanners(fake_task_ref, process_root_in_use);

    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(owner), 1);
    CHECK_EQ(task_reap(), 1);

    /* Reklamasi ditolak: root masih direferensikan. */
    CHECK_EQ(g_plive, live0 + 1);
    uint64_t r = 0;
    uint32_t gen = 0;
    uint8_t st = 0;
    wos_task_id_t ow = 0;
    (void)aspace_peek(a.slot, &r, &gen, &st, &ow);
    CHECK_EQ(st, WOS_ASPACE_RETIRED);
    CHECK_EQ(ow, owner); /* owner dipertahankan sebagai diagnostik */

    /* Setelah referensi hilang, reklamasi dapat dicoba ulang. */
    g_fake_ref_on = 0;
    aspace_set_ref_scanners(task_root_in_use, process_root_in_use);
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(other), 1);
    CHECK_EQ(task_reap(), 1);
    CHECK_EQ(aspace_free_retired(&a, owner), 1);
    CHECK_EQ(g_plive, live0);

    aspace_test_reset();
}

/*
 * C2. Klaim gagal saat process menjadi DEAD: metadata tidak boleh dihapus
 * diam-diam. Gate harus memakai handle (aspace_slot), bukan cache root -
 * dengan gate cache, record yang slot-nya terisi tetapi root-nya nol akan
 * dilewati dan dibersihkan, sehingga AS yatim tidak terlihat.
 */
static void test_dead_claim_failure_keeps_metadata(void)
{
    printf("[P38 klaim gagal saat DEAD mempertahankan metadata]\n");
    env_reset();
    parena_init();

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    CHECK_EQ(aspace_claim_owner(&a, 0x0000000900000009ULL, 0), 1);

    wos_task_id_t id = task_create("bd-incon", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(id != 0);
    uint32_t slot = (uint32_t)(id & 0xFFu);

    /* Record mengaku memiliki slot, tetapi cache root-nya nol. */
    CHECK_EQ(process_test_set_aspace(slot, a.slot, a.gen, 0), 1);

    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(id), 1);
    CHECK_EQ(task_reap(), 1);

    /* Metadata dipertahankan: handle tidak hilang diam-diam. Registry pass
     * (O1, err 42) melaporkan slot LIVE ber-owner tanpa record pemegang. */
    CHECK_EQ(process_peek(slot)->state, WOS_PROC_DEAD);
    CHECK_EQ(process_peek(slot)->aspace_slot, a.slot);
    CHECK_EQ(task_check_invariants(), 42);

    /* Bersihkan untuk suite berikutnya. */
    CHECK_EQ(process_test_set_aspace(slot, WOS_ASPACE_SLOT_NONE, 0, 0), 1);
    aspace_test_reset();
}

/* D. 32 siklus berulang: arena dan registry kembali ke baseline. */
static void test_bound_lifecycle_cycles(void)
{
    printf("[P37 siklus berulang task terikat]\n");
    env_reset();
    parena_init();
    int live0 = g_plive;

    for (int i = 0; i < 32; i++) {
        aspace_t a;
        CHECK_EQ(aspace_create(&a), 1);
        wos_task_id_t id = task_create_bound("bd-cyc", entry_noop, 0,
                                             WOS_TASK_STACK_MIN, &a);
        CHECK(id != 0);
        CHECK_EQ(task_check_invariants(), 0);

        task_test_end_run();
        CHECK_EQ(task_test_mark_terminated(id), 1);
        CHECK_EQ(task_reap(), 1);
        CHECK_EQ(g_plive, live0);

        /* Tidak ada slot yang tertinggal RETIRED. */
        for (uint32_t s2 = 0; s2 < WOS_ASPACE_MAX; s2++) {
            uint32_t g2 = 0;
            uint8_t st2 = 0;
            (void)aspace_peek(s2, 0, &g2, &st2, 0);
            CHECK(st2 != WOS_ASPACE_RETIRED);
        }
        CHECK_EQ(task_check_invariants(), 0);
    }
    CHECK_EQ(g_pdouble, 0);
    CHECK_EQ(g_plive, live0);

    aspace_test_reset();
}

/* -------- N8.4.3.5.4.3.2: O9b - unbound wajib root kernel -------- */

static void test_o9b_unbound_kernel_root(void)
{
    printf("[P39 O9b: task tanpa address space memakai root kernel]\n");
    env_reset();
    parena_init();
    /* Samakan root kernel task dengan root arena agar handle kernel cocok. */
    task_set_kernel_root(g_pkroot);

    uint64_t kroot = task_kernel_root();
    CHECK(kroot != 0);

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = 0;
    CHECK_EQ(aspace_root_of(&a, &root), 1);
    CHECK(root != kroot);

    /* 1. Unbound READY task: ctx.cr3 == kernel root, checker lulus. */
    wos_task_id_t u = task_create("o9-u", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(u != 0);
    wos_task_info_t ti;
    CHECK_EQ(task_get_info(u, &ti), 1);
    CHECK_EQ(ti.context.cr3, kroot);
    CHECK_EQ(task_check_invariants(), 0);

    /* 2. Setter menolak root privat untuk task unbound. */
    CHECK_EQ(task_set_aspace_root(u, &a), 0);
    CHECK_EQ(task_get_info(u, &ti), 1);
    CHECK_EQ(ti.context.cr3, kroot);

    /* 3. Setter menerima kernel handle untuk task unbound. */
    CHECK_EQ(task_set_aspace_root(u, aspace_kernel()), 1);
    CHECK_EQ(task_get_info(u, &ti), 1);
    CHECK_EQ(ti.context.cr3, kroot);
    CHECK_EQ(task_check_invariants(), 0);

    /* 4. Task terikat hanya menerima root miliknya. */
    wos_task_id_t b = task_create_bound("o9-b", entry_noop, 0,
                                        WOS_TASK_STACK_MIN, &a);
    CHECK(b != 0);
    CHECK_EQ(task_get_info(b, &ti), 1);
    CHECK_EQ(ti.context.cr3, root);
    aspace_t other;
    CHECK_EQ(aspace_create(&other), 1);
    CHECK_EQ(task_set_aspace_root(b, &other), 0);
    CHECK_EQ(task_set_aspace_root(b, &a), 1);
    CHECK_EQ(task_get_info(b, &ti), 1);
    CHECK_EQ(ti.context.cr3, root);
    CHECK_EQ(task_check_invariants(), 0);

    /* 5. Injeksi root privat pada task unbound -> error 43. */
    CHECK_EQ(task_test_set_context_cr3(u, root), 1);
    CHECK_EQ(task_check_invariants(), 43);
    CHECK_EQ(task_test_set_context_cr3(u, kroot), 1);
    CHECK_EQ(task_check_invariants(), 0);

    /*
     * 6. Transisi EXITING. task_check_invariants() tidak dapat dipanggil di
     * titik ini: task TERMINATED masih berada di ready queue sehingga checker
     * melaporkan error 5 (antre) sebelum mencapai O9b. Yang diperiksa hanya
     * transisi state; ctx.cr3 tidak berubah sejak READY yang sudah diuji.
     */
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(u), 1);
    CHECK_EQ(process_peek((uint32_t)(u & 0xFFu))->state, WOS_PROC_EXITING);

    /* 7. Reap: TCB UNUSED dengan ctx.cr3 nol tidak boleh false positive. */
    CHECK_EQ(task_reap(), 1);
    CHECK_EQ(task_check_invariants(), 0);

    /* Slot reuse: task baru di slot yang sama kembali memakai kernel root. */
    wos_task_id_t u2 = task_create("o9-u2", entry_noop, 0, WOS_TASK_STACK_MIN);
    CHECK(u2 != 0);
    CHECK_EQ((uint32_t)(u2 & 0xFFu), (uint32_t)(u & 0xFFu));
    CHECK_EQ(task_get_info(u2, &ti), 1);
    CHECK_EQ(ti.context.cr3, kroot);
    CHECK_EQ(task_check_invariants(), 0);

    task_set_kernel_root(0x0000000010000000ULL);
    aspace_test_reset();
}

/* -------- N8.4.3.5.4.4: NC1 destroy ditolak pada AS milik process -------- */

static void test_nc_destroy_owned(void)
{
    printf("[P40 NC1 destroy ditolak pada address space milik process]\n");
    env_reset();
    parena_init();
    int live0 = g_plive;

    aspace_t a;
    CHECK_EQ(aspace_create(&a), 1);
    uint64_t root = 0;
    CHECK_EQ(aspace_root_of(&a, &root), 1);
    CHECK_EQ(g_plive, live0 + 1);

    wos_task_id_t id = task_create_bound("nc1", entry_noop, 0,
                                         WOS_TASK_STACK_MIN, &a);
    CHECK(id != 0);

    uint64_t r = 0;
    uint32_t gen = 0;
    uint8_t st = 0;
    wos_task_id_t ow = 0;
    (void)aspace_peek(a.slot, &r, &gen, &st, &ow);
    CHECK_EQ(st, WOS_ASPACE_LIVE);
    CHECK_EQ(ow, id);
    CHECK_EQ(r, root);
    int live1 = g_plive;

    /* Destroy publik harus DITOLAK selama process masih memilikinya. */
    CHECK_EQ(aspace_destroy(&a), 0);
    CHECK_EQ(aspace_is_valid(&a), 1);
    CHECK_EQ(g_plive, live1);           /* tidak ada halaman dibebaskan */

    /* Registry identik: tetap LIVE, owner dan root tidak berubah. */
    (void)aspace_peek(a.slot, &r, &gen, &st, &ow);
    CHECK_EQ(st, WOS_ASPACE_LIVE);
    CHECK_EQ(ow, id);
    CHECK_EQ(r, root);
    CHECK_EQ(gen, a.gen);

    /* Proses tetap dapat menyelesaikan lifecycle normal. */
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(id), 1);
    CHECK_EQ(task_reap(), 1);
    CHECK_EQ(process_peek((uint32_t)(id & 0xFFu))->state, WOS_PROC_DEAD);

    /* Teardown sah sudah mereklamasi: FREE, owner nol, PMM baseline. */
    (void)aspace_peek(a.slot, &r, &gen, &st, &ow);
    CHECK_EQ(st, WOS_ASPACE_FREE);
    CHECK_EQ(ow, 0);
    CHECK_EQ(g_plive, live0);
    CHECK_EQ(g_pdouble, 0);
    CHECK_EQ(aspace_is_valid(&a), 0);
    CHECK_EQ(aspace_destroy(&a), 0); /* handle sudah tidak valid */
    CHECK_EQ(task_check_invariants(), 0);

    aspace_test_reset();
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
    test_info_layout();
    test_initial_none();
    test_create_basic();
    test_create_multiple();
    test_create_alloc_failure();
    test_create_no_slot();
    test_query_rejects();
    test_query_exiting_and_dead();
    test_exit_status();
    test_exit_default_status_zero();
    test_release_ready();
    test_release_running_rejected();
    test_release_blocked();
    test_release_terminated();
    test_teardown_exactly_once();
    test_slot_reuse_snapshot();
    test_negative_slot_lookup_would_hit_new_owner();
    test_negative_double_teardown();
    test_negative_stale_pid();
    test_negative_missing_hook_detected();
    test_exit_status_values();
    test_aspace_ownership_invariants();
    test_process_binding();
    test_bind_failure_rollback();
    test_bound_lifecycle();
    test_bound_process_exit();
    test_bound_reference_protection();
    test_bound_lifecycle_cycles();
    test_dead_claim_failure_keeps_metadata();
    test_o9b_unbound_kernel_root();
    test_nc_destroy_owned();
    test_active_status_not_final();
    test_state_transitions();
    test_duplicate_release();
    test_release_without_execution_status_zero();
    test_lifecycle_stress();
    test_generation_increments();
    test_counts_and_snapshot();
    test_snapshot_cap();
    test_released_before_exit_counter();
    test_rejected_transition_counter();
    test_snapshot_masks_pending_status();

    printf("%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
