/*
 * WowokOS Next - unit test lifecycle task dan stress slot (N7.7.6.3)
 *
 * X04-A producer berhenti setelah mengirim, X04-B release waiter BLOCKED,
 * X04-C release task READY hasil wake, X04-D batas lifecycle objek sinkron.
 * X05-A..C stress 32 slot task: create serentak, block/wake/terminate/reap,
 * lalu reuse slot dengan generation baru.
 *
 * Semua test di sini HOST test. task_exit() tidak dikompilasi di build host
 * (ia memanggil task_switch dan panic bila kembali), jadi terminasi
 * disimulasikan lewat task_test_mark_terminated(). Yang dibuktikan adalah
 * bookkeeping lifecycle: state, wait queue, ready queue, stack, generation,
 * dan invariant. Context switch nyata, pemulihan IF, dan HLT hanya
 * dibuktikan di QEMU (demo X04-A di kernel/src/main.c).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/paging.h"
#include "wos/ipc.h"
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
static size_t g_live_bytes;

void *task_test_alloc(uint64_t size)
{
    uint64_t rounded = (size + 15u) & ~(uint64_t)15u;
    if (g_used + rounded + 16u > ARENA_SIZE)
        return 0;
    uint8_t *p = &g_arena[g_used];
    g_used += (size_t)(rounded + 16u);
    *(uint64_t *)(void *)p = rounded;
    g_live++;
    g_live_bytes += (size_t)rounded;
    return p + 16;
}

void task_test_free(void *ptr)
{
    if (ptr == 0)
        return;
    size_t rounded = (size_t)(*(const uint64_t *)((const uint8_t *)ptr - 16));
    if (g_live_bytes >= rounded)
        g_live_bytes -= rounded;
    else
        g_live_bytes = 0;
    if (g_live > 0)
        g_live--;
}

/* ------------------------------ fixtures ----------------------------- */

static wos_msg_t g_slots[WOS_IPC_CAPACITY_MAX];
static wos_ipc_t g_q;

static void env_reset(void)
{
    g_in_isr = 0;
    g_if = 1;
    g_depth = 0;
    g_used = 0;
    g_live = 0;
    g_live_bytes = 0;

    task_test_reset();
    /* Harus SETELAH task_test_reset(): reset mengembalikan stub ke 0. */
    task_test_set_block_stub(1);
    kwork_test_reset();
    (void)task_init();
    (void)kwork_init();
    ipc_test_set_corrupt_handler(0);

    memset(g_slots, 0, sizeof(g_slots));
    memset(&g_q, 0, sizeof(g_q));
}

static void mk_msg(wos_msg_t *m, uint32_t type, uint32_t len, uint8_t a,
                   uint8_t b)
{
    memset(m, 0, sizeof(*m));
    m->type = type;
    m->len = len;
    m->data[0] = a;
    m->data[1] = b;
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

/* Terminasi + reclamation, hanya dari bootstrap. */
static void terminate_and_reap(wos_task_id_t id)
{
    task_test_end_run();
    (void)task_test_mark_terminated(id);
    (void)task_reap();
}

static int state_of(wos_task_id_t id)
{
    wos_task_info_t info;
    if (!task_get_info(id, &info))
        return -1;
    return (int)info.state;
}

/* ================================ X04-A =============================== */

/*
 * Producer mengirim dua pesan lalu berhenti. Host tidak dapat memanggil
 * task_exit(), jadi terminasi disimulasikan; yang diuji adalah urutan
 * bookkeeping: TERMINATED terlihat sebelum reap, reap hanya dari bootstrap,
 * stack dibebaskan, ID lama tidak valid, dan consumer tetap menerima pesan.
 */
static void test_x04a_producer_exit(void)
{
    printf("[X04-A producer berhenti setelah mengirim, consumer lanjut]\n");
    env_reset();
    CHECK_EQ(wos_ipc_init(&g_q, g_slots, 2), 1);

    wos_task_id_t prod = begin_task("x04a-p");
    CHECK(prod != 0);
    for (uint32_t i = 0; i < 2; i++) {
        wos_msg_t m;
        mk_msg(&m, 0x7400u + i + 1u, 2, 0x4Au, (uint8_t)(i + 1u));
        CHECK_EQ(wos_ipc_send(&g_q, &m), 1);
    }
    CHECK_EQ(g_q.count, 2);

    /* Reap ditolak saat masih ada task RUNNING: kontrak bootstrap-only. */
    CHECK_EQ(task_reap(), 0);

    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(prod), 1);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(prod, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_TERMINATED);

    wos_task_stats_t st_before;
    task_get_stats(&st_before);
    CHECK(st_before.stack_bytes > 0);

    /* Reap dari bootstrap: satu task, stack kembali. */
    CHECK_EQ(task_reap(), 1);
    CHECK_EQ(task_get_info(prod, &info), 0); /* ID lama tidak valid */
    CHECK_EQ(task_wake(prod), 0);

    wos_task_stats_t st_after;
    task_get_stats(&st_after);
    CHECK_EQ(st_after.stack_bytes, 0);
    CHECK_EQ(st_after.used, 0);

    /* Consumer masih menerima kedua pesan yang dikirim sebelum producer mati. */
    wos_task_id_t cons = begin_task("x04a-c");
    CHECK(cons != 0);
    wos_msg_t out;
    CHECK_EQ(wos_ipc_receive(&g_q, &out), 1);
    CHECK_EQ(out.type, 0x7401u);
    CHECK_EQ(out.data[1], 1);
    CHECK_EQ(wos_ipc_receive(&g_q, &out), 1);
    CHECK_EQ(out.type, 0x7402u);
    CHECK_EQ(out.data[1], 2);
    terminate_and_reap(cons);

    CHECK_EQ(g_q.sent, 2);
    CHECK_EQ(g_q.received, 2);
    CHECK_EQ(g_q.count, 0);
    CHECK_EQ(g_q.rx_wq.count, 0);
    CHECK_EQ(g_q.tx_wq.count, 0);
    CHECK_EQ(wos_ipc_audit(&g_q), 0);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(task_test_queue_count(), 0);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(g_live_bytes, 0);
}

/* ================================ X04-B =============================== */

static void test_x04b_release_blocked(void)
{
    printf("[X04-B release consumer saat BLOCKED]\n");
    env_reset();
    CHECK_EQ(wos_ipc_init(&g_q, g_slots, 2), 1);

    wos_task_id_t cons = begin_task("x04b-c");
    CHECK(cons != 0);

    wos_msg_t out;
    CHECK_EQ(wos_ipc_receive(&g_q, &out), 0); /* kosong -> BLOCKED */
    CHECK_EQ(state_of(cons), WOS_TASK_BLOCKED);
    CHECK_EQ(g_q.rx_wq.count, 1);
    CHECK_EQ(g_q.rx_wq.head, (uint8_t)((cons & 0xFFu) + 1u));
    task_test_end_run();

    /* Release dari bootstrap: unlink sebelum slot di-memset. */
    CHECK_EQ(task_release(cons), 1);
    CHECK_EQ(g_q.rx_wq.count, 0);
    CHECK_EQ(g_q.rx_wq.head, 0);
    CHECK_EQ(g_q.rx_wq.tail, 0);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(cons, &info), 0);
    CHECK_EQ(task_wake(cons), 0);
    CHECK_EQ(task_release(cons), 0); /* sudah dilepas */

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(task_test_queue_count(), 0);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(task_waitq_corruption(), 0);
    CHECK_EQ(wos_ipc_audit(&g_q), 0);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(g_live_bytes, 0);
}

/* ================================ X04-C =============================== */

static void test_x04c_release_ready(void)
{
    printf("[X04-C release task READY setelah wake]\n");
    env_reset();
    CHECK_EQ(wos_ipc_init(&g_q, g_slots, 2), 1);

    wos_task_id_t cons = begin_task("x04c-c");
    CHECK(cons != 0);

    wos_msg_t out;
    CHECK_EQ(wos_ipc_receive(&g_q, &out), 0);
    CHECK_EQ(state_of(cons), WOS_TASK_BLOCKED);
    CHECK_EQ(g_q.rx_wq.count, 1);
    task_test_end_run();

    wos_msg_t m;
    mk_msg(&m, 0x7501u, 2, 0x5Bu, 1);
    CHECK_EQ(wos_ipc_try_send(&g_q, &m), 1);

    /* READY: sudah TIDAK terdaftar di wait queue, tetapi ada di ready queue. */
    CHECK_EQ(state_of(cons), WOS_TASK_READY);
    CHECK_EQ(g_q.rx_wq.count, 0);
    CHECK_EQ(g_q.rx_wq.head, 0);
    CHECK_EQ(task_test_queue_count(), 1);

    /* Release task READY: rq_remove harus ikut, bukan hanya slot. */
    CHECK_EQ(task_release(cons), 1);
    CHECK_EQ(task_test_queue_count(), 0);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(cons, &info), 0);
    CHECK_EQ(task_wake(cons), 0);

    /* Pesan tidak ikut hilang: release task bukan operasi queue. */
    CHECK_EQ(g_q.count, 1);
    CHECK_EQ(wos_ipc_try_receive(&g_q, &out), 1);
    CHECK_EQ(out.type, 0x7501u);
    CHECK_EQ(g_q.count, 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(wos_ipc_audit(&g_q), 0);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(g_live_bytes, 0);
}

/* ================================ X04-D =============================== */

/*
 * Batas lifecycle objek sinkron. Hanya penolakan yang DIJAMIN API yang
 * diassert; READY-but-in-flight adalah tanggung jawab pemanggil (external
 * lifecycle synchronization) dan tidak diklaim terdeteksi.
 *
 * Catatan keterbatasan: "mutex dengan waiter tetapi tanpa owner" tidak dapat
 * terjadi lewat API -- waiter hanya ada selama owner != 0. Karena itu kasus
 * yang diuji adalah owner+waiter sekaligus.
 */
static void test_x04d_object_lifecycle(void)
{
    printf("[X04-D batas lifecycle semaphore/mutex/event]\n");
    env_reset();

    /* --- Semaphore: count aktif (bukan initial count) --- */
    wos_sem_t s1;
    memset(&s1, 0, sizeof(s1));
    CHECK_EQ(wos_sem_init(&s1, 2, 4), 1);
    CHECK_EQ(s1.count, 2);
    CHECK_EQ(wos_sem_init(&s1, 0, 4), 0); /* token aktif: ditolak */
    CHECK_EQ(s1.count, 2);

    /* --- Semaphore: waiter (count 0) --- */
    wos_sem_t s2;
    memset(&s2, 0, sizeof(s2));
    CHECK_EQ(wos_sem_init(&s2, 0, 4), 1);
    wos_task_id_t w1 = begin_task("x04d-sw");
    CHECK(w1 != 0);
    CHECK_EQ(wos_sem_wait(&s2), 0);
    CHECK_EQ(state_of(w1), WOS_TASK_BLOCKED);
    CHECK_EQ(s2.wq.count, 1);
    CHECK_EQ(s2.count, 0);
    CHECK_EQ(wos_sem_init(&s2, 1, 4), 0); /* waiter: ditolak */
    CHECK_EQ(s2.count, 0);
    CHECK_EQ(s2.wq.count, 1);
    task_test_end_run();

    CHECK_EQ(wos_sem_post(&s2), 1); /* wake + token */
    CHECK_EQ(state_of(w1), WOS_TASK_READY);
    CHECK_EQ(task_run_once(w1), 1);
    CHECK_EQ(wos_sem_wait(&s2), 1); /* ambil token */
    terminate_and_reap(w1);
    CHECK_EQ(s2.count, 0);
    CHECK_EQ(wos_sem_audit(&s2), 0);

    /* --- Mutex: owner --- */
    wos_mutex_t m1;
    memset(&m1, 0, sizeof(m1));
    CHECK_EQ(wos_mutex_init(&m1), 1);
    wos_task_id_t a = begin_task("x04d-m");
    CHECK(a != 0);
    CHECK_EQ(wos_mutex_lock(&m1), 1);
    CHECK_EQ(wos_mutex_init(&m1), 0); /* owner aktif: ditolak */
    CHECK_EQ(m1.owner, a);

    /* --- Mutex: owner + waiter (waiter tanpa owner tidak reachable) --- */
    wos_task_id_t b = task_create("x04d-mw", entry_noop, 0, 0);
    CHECK(b != 0);
    CHECK_EQ(task_yield(), 1); /* A -> READY; B tetap di depan queue */
    task_test_end_run();

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), b);
    CHECK_EQ(wos_mutex_lock(&m1), 0); /* sibuk -> BLOCKED */
    CHECK_EQ(state_of(b), WOS_TASK_BLOCKED);
    CHECK_EQ(m1.wq.count, 1);
    CHECK_EQ(m1.owner, a);
    CHECK_EQ(wos_mutex_init(&m1), 0);
    CHECK_EQ(m1.owner, a);
    CHECK_EQ(m1.wq.count, 1);
    task_test_end_run();

    /* Bersihkan: A unlock (wake B), lalu terminasi keduanya. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), a);
    CHECK_EQ(wos_mutex_unlock(&m1), 1);
    CHECK_EQ(state_of(b), WOS_TASK_READY);
    terminate_and_reap(a);
    CHECK_EQ(task_run_once(b), 1);
    CHECK_EQ(wos_mutex_lock(&m1), 1);
    CHECK_EQ(wos_mutex_unlock(&m1), 1);
    terminate_and_reap(b);
    CHECK_EQ(m1.owner, 0);
    CHECK_EQ(m1.wq.count, 0);
    CHECK_EQ(wos_mutex_audit(&m1), 0);

    /* --- Event: signaled --- */
    wos_event_t e1;
    memset(&e1, 0, sizeof(e1));
    CHECK_EQ(wos_event_init(&e1), 1);
    CHECK_EQ(wos_event_signal(&e1), 1);
    CHECK_EQ(e1.signaled, 1);
    CHECK_EQ(wos_event_init(&e1), 0); /* level aktif: ditolak */
    CHECK_EQ(e1.signaled, 1);
    CHECK_EQ(wos_event_reset(&e1), 1);

    /* --- Event: waiter --- */
    wos_event_t e2;
    memset(&e2, 0, sizeof(e2));
    CHECK_EQ(wos_event_init(&e2), 1);
    wos_task_id_t w2 = begin_task("x04d-ew");
    CHECK(w2 != 0);
    CHECK_EQ(wos_event_wait(&e2), 0);
    CHECK_EQ(state_of(w2), WOS_TASK_BLOCKED);
    CHECK_EQ(e2.wq.count, 1);
    CHECK_EQ(wos_event_init(&e2), 0); /* waiter: ditolak */
    CHECK_EQ(e2.signaled, 0);
    CHECK_EQ(e2.wq.count, 1);
    task_test_end_run();

    CHECK_EQ(wos_event_signal(&e2), 1);
    CHECK_EQ(state_of(w2), WOS_TASK_READY);
    CHECK_EQ(task_run_once(w2), 1);
    CHECK_EQ(wos_event_wait(&e2), 1);
    terminate_and_reap(w2);
    CHECK_EQ(e2.wq.count, 0);
    CHECK_EQ(wos_event_audit(&e2), 0);

    /* --- Setelah quiesce: reinit berhasil dan serial naik tepat satu --- */
    wos_ipc_t q2;
    memset(&q2, 0, sizeof(q2));
    wos_msg_t slots2[4];
    memset(slots2, 0, sizeof(slots2));
    CHECK_EQ(wos_ipc_init(&q2, slots2, 4), 1);
    uint32_t rx_serial = q2.rx_wq.serial;
    uint32_t tx_serial = q2.tx_wq.serial;
    CHECK_EQ(wos_ipc_init(&q2, slots2, 4), 1);
    CHECK_EQ(q2.rx_wq.serial, rx_serial + 1u);
    CHECK_EQ(q2.tx_wq.serial, tx_serial + 1u);
    CHECK_EQ(q2.count, 0);
    CHECK_EQ(wos_ipc_audit(&q2), 0);

    uint32_t m_serial = m1.wq.serial;
    CHECK_EQ(wos_mutex_init(&m1), 1);
    CHECK_EQ(m1.wq.serial, m_serial + 1u);
    CHECK_EQ(wos_mutex_audit(&m1), 0);

    uint32_t e_serial = e1.wq.serial;
    CHECK_EQ(wos_event_init(&e1), 1);
    CHECK_EQ(e1.wq.serial, e_serial + 1u);
    CHECK_EQ(wos_event_audit(&e1), 0);

    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(task_waitq_corruption(), 0);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(g_live_bytes, 0);
}

/* ================================ X05 ================================ */

#define X05_N WOS_TASK_MAX

static wos_task_id_t g_ids[X05_N];
static wos_task_id_t g_ids1[X05_N];

static void x05_create_all(const char *prefix)
{
    for (uint32_t i = 0; i < X05_N; i++) {
        char name[12];
        name[0] = prefix[0];
        name[1] = prefix[1];
        name[2] = '0';
        name[3] = (char)('0' + (i / 10u) % 10u);
        name[4] = (char)('0' + i % 10u);
        name[5] = 0;
        g_ids[i] = task_create(name, entry_noop, 0, WOS_TASK_STACK_MIN);
        CHECK(g_ids[i] != 0);
    }
}

static void test_x05a_create_all(void)
{
    printf("[X05-A 32 task serentak + batas slot]\n");
    env_reset();

    x05_create_all("xa");

    uint32_t mask = 0;
    for (uint32_t i = 0; i < X05_N; i++) {
        CHECK(g_ids[i] != 0);
        uint32_t slot = (uint32_t)(g_ids[i] & 0xFFu);
        CHECK(slot < X05_N);
        CHECK_EQ(mask & (1u << slot), 0); /* tidak ada duplikat slot */
        mask |= 1u << slot;
        g_ids1[i] = g_ids[i];
    }
    CHECK_EQ(mask, 0xFFFFFFFFu); /* seluruh slot terpakai */

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.created, X05_N);
    CHECK_EQ(st.used, X05_N);
    CHECK_EQ(st.ready, X05_N);
    CHECK_EQ(st.queued, X05_N);
    CHECK_EQ(task_test_queue_count(), X05_N);
    CHECK_EQ(g_live, X05_N);

    /* Task ke-33 harus gagal tanpa merusak state. */
    wos_task_id_t extra = task_create("xa-extra", entry_noop, 0, 0);
    CHECK_EQ(extra, 0);
    task_get_stats(&st);
    CHECK_EQ(st.created, X05_N);
    CHECK_EQ(st.rejected_no_slot, 1);
    CHECK_EQ(st.used, X05_N);
    CHECK_EQ(g_live, X05_N);
    CHECK_EQ(task_test_queue_count(), X05_N);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_x05b_block_wake_reap(void)
{
    printf("[X05-B block, wake, terminate, reap 32 task]\n");
    env_reset();

    wos_waitq_t wq = WOS_WAITQ_INIT;
    x05_create_all("xb");

    /* Blokir seluruh task pada satu wait queue yang sah. */
    for (uint32_t i = 0; i < X05_N; i++) {
        CHECK_EQ(task_run_once(g_ids[i]), 1);
        CHECK_EQ(task_block_on(&wq), 1);
        CHECK_EQ(state_of(g_ids[i]), WOS_TASK_BLOCKED);
        task_test_end_run();
    }
    CHECK_EQ(wq.count, X05_N);
    CHECK_EQ(task_test_queue_count(), 0);
    CHECK_EQ(task_check_invariants(), 0);

    /* Wake semua: 32 READY tanpa duplikat. */
    CHECK_EQ(task_wake_all(&wq), X05_N);
    CHECK_EQ(wq.count, 0);
    CHECK_EQ(wq.head, 0);
    CHECK_EQ(wq.tail, 0);
    CHECK_EQ(task_test_queue_count(), X05_N);
    CHECK_EQ(task_check_invariants(), 0);

    /* Dispatch FIFO, terminasi, reap dari bootstrap. Urutan dispatch harus
     * mengikuti urutan wake (rantai wait queue = urutan blokir): task yang
     * muncul di task_current_id() adalah ID yang diharapkan, bukan indeks. */
    uint32_t reaped = 0;
    for (uint32_t i = 0; i < X05_N; i++) {
        CHECK_EQ(task_dispatch(), 1);
        wos_task_id_t id = task_current_id();
        CHECK(id != 0);
        CHECK_EQ(id, g_ids[i]); /* urutan ready queue, bukan sekadar hitungan */
        task_test_end_run();
        CHECK_EQ(task_test_mark_terminated(id), 1);
        reaped += (uint32_t)task_reap();
    }
    CHECK_EQ(reaped, X05_N);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.reaped, X05_N);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(task_test_queue_count(), 0);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(task_waitq_corruption(), 0);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(g_live_bytes, 0);
}

static void test_x05c_reuse_generation(void)
{
    printf("[X05-C reuse slot, generation, stale ID]\n");
    env_reset();

    /* Siklus 1: buat 32, catat ID + generation, lalu release saat READY. */
    x05_create_all("xc");
    uint64_t gen1[X05_N];
    uint32_t slot1[X05_N];
    for (uint32_t i = 0; i < X05_N; i++) {
        CHECK(g_ids[i] != 0);
        slot1[i] = (uint32_t)(g_ids[i] & 0xFFu);
        gen1[i] = (uint64_t)g_ids[i] >> 8;
        g_ids1[i] = g_ids[i];
    }
    CHECK_EQ(task_test_queue_count(), X05_N);

    for (uint32_t i = 0; i < X05_N; i++)
        CHECK_EQ(task_release(g_ids[i]), 1);
    CHECK_EQ(task_test_queue_count(), 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(g_live_bytes, 0);

    /* Stale ID dari siklus 1 harus ditolak. */
    uint32_t stale_rejected = 0;
    for (uint32_t i = 0; i < X05_N; i++) {
        wos_task_info_t info;
        if (task_get_info(g_ids1[i], &info) == 0)
            stale_rejected++;
        CHECK_EQ(task_wake(g_ids1[i]), 0);
        CHECK_EQ(task_release(g_ids1[i]), 0);
    }
    CHECK_EQ(stale_rejected, X05_N);

    /* Siklus 2: slot yang sama dipakai ulang, generation naik. */
    x05_create_all("xd");
    uint32_t mask = 0;
    for (uint32_t i = 0; i < X05_N; i++) {
        CHECK(g_ids[i] != 0);
        CHECK(g_ids[i] != (wos_task_id_t)g_ids1[i]); /* ID baru berbeda */
        uint32_t slot = (uint32_t)(g_ids[i] & 0xFFu);
        CHECK_EQ(slot, slot1[i]);                     /* slot sama dipakai ulang */
        CHECK(((uint64_t)g_ids[i] >> 8) > gen1[i]);    /* generation naik */
        mask |= 1u << slot;
    }
    CHECK_EQ(mask, 0xFFFFFFFFu);
    CHECK_EQ(task_test_queue_count(), X05_N);

    /* Kedua siklus berhasil membuat 32 task: counter kumulatif harus 64. */
    task_get_stats(&st);
    CHECK_EQ(st.created, 2 * X05_N);

    /* Release READY sekali lagi: tidak ada sisa apa pun. */
    for (uint32_t i = 0; i < X05_N; i++)
        CHECK_EQ(task_release(g_ids[i]), 1);

    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(task_test_queue_count(), 0);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(task_waitq_corruption(), 0);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(g_live_bytes, 0);
}

/* =============================== main ================================ */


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
    printf("WowokOS Next - unit test lifecycle task + stress slot\n\n");

    test_x04a_producer_exit();
    test_x04b_release_blocked();
    test_x04c_release_ready();
    test_x04d_object_lifecycle();
    test_x05a_create_all();
    test_x05b_block_wake_reap();
    test_x05c_reuse_generation();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
