/*
 * WowokOS Next - unit test IPC queue non-blocking (N7.7.5.2)
 *
 * Membuktikan bookkeeping: inisialisasi transaksional, readiness, invariant
 * ring, FIFO, copy semantics, dan audit. Host tidak menjalankan assembly;
 * perilaku runtime (context switch, ISR, HLT) tidak diuji di sini.
 */
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/ipc.h"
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

/* ------------------------------ fixtures ----------------------------- */

static wos_msg_t g_slots[WOS_IPC_CAPACITY_MAX];
static wos_msg_t g_slots_b[WOS_IPC_CAPACITY_MAX];

static void env_reset(void)
{
    g_in_isr = 0;
    g_if = 1;
    g_depth = 0;
    g_used = 0;
    g_live = 0;

    task_test_set_block_stub(0);
    task_test_reset();
    kwork_test_reset();
    (void)task_init();
    (void)kwork_init();
    ipc_test_set_corrupt_handler(0);

    memset(g_slots, 0, sizeof(g_slots));
    memset(g_slots_b, 0, sizeof(g_slots_b));
}

static void mk_msg(wos_msg_t *m, uint32_t type, uint32_t len, uint8_t fill)
{
    memset(m, 0, sizeof(*m));
    m->type = type;
    m->len = len;
    for (uint32_t i = 0; i < len && i < WOS_IPC_PAYLOAD_MAX; i++)
        m->data[i] = (uint8_t)(fill + i);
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

static void end_current_task(wos_task_id_t id)
{
    task_test_end_run();
    (void)task_test_mark_terminated(id);
    (void)task_reap();
}

/* ------------------------------- tests ------------------------------- */

static void test_init_args(void)
{
    printf("[P01 init: argumen dan batas kapasitas]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));

    CHECK_EQ(wos_ipc_init(0, g_slots, 8), 0);
    CHECK_EQ(wos_ipc_init(&q, 0, 8), 0);
    CHECK_EQ(wos_ipc_init(&q, g_slots, 0), 0);
    CHECK_EQ(wos_ipc_init(&q, g_slots, 65), 0);
    CHECK_EQ(wos_ipc_init(&q, g_slots, 0xFFFFFFFFu), 0);
    CHECK_EQ(q.rx_wq.magic, 0); /* tidak ada mutasi */

    CHECK_EQ(wos_ipc_init(&q, g_slots, 1), 1); /* mailbox */
    CHECK_EQ(q.capacity, 1);
    CHECK_EQ(q.count, 0);

    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 64), 1); /* batas maksimum */
    CHECK_EQ(q.capacity, 64);
    CHECK_EQ(wos_ipc_audit(&q), 0);
}

static void test_zero_initialized(void)
{
    printf("[P02 objek zero-initialized ditolak]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    wos_msg_t m;
    mk_msg(&m, 1, 4, 0x10);

    CHECK_EQ(wos_ipc_try_send(&q, &m), 0);
    CHECK_EQ(wos_ipc_try_receive(&q, &m), 0);
    CHECK_EQ(wos_ipc_audit(&q), 1); /* belum siap */
    CHECK_EQ(q.count, 0);
}

static void test_transactional_init(void)
{
    printf("[P03 init transaksional saat serial tx habis]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));

    /* Objek aktif (kedua queue MAGIC), lalu tx dibuat tepat di batas serial
     * sehingga init berikutnya akan memensiunkannya. Mixed state tidak dapat
     * dipakai di sini: init menolaknya (lihat P16). */
    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 1);
    q.tx_wq.serial = WOS_WAITQ_SERIAL_MAX;

    CHECK_EQ(wos_ipc_init(&q, g_slots_b, 8), 0);
    CHECK_EQ(q.rx_wq.magic, WOS_WAITQ_MAGIC); /* rx TIDAK ter-init ulang */
    CHECK_EQ(q.tx_wq.magic, WOS_WAITQ_MAGIC); /* tx tidak dipensiunkan */
    CHECK_EQ(q.tx_wq.serial, WOS_WAITQ_SERIAL_MAX);
    CHECK_EQ(q.slots, g_slots); /* storage lama dipertahankan */
    CHECK_EQ(q.capacity, 4);
    CHECK_EQ(q.head, 0);
    CHECK_EQ(q.count, 0);

    /* Setelah serial tx dipulihkan, re-init bersih berhasil. */
    q.tx_wq.serial = 1;
    CHECK_EQ(wos_ipc_init(&q, g_slots_b, 8), 1);
    CHECK_EQ(q.rx_wq.magic, WOS_WAITQ_MAGIC);
    CHECK_EQ(q.tx_wq.magic, WOS_WAITQ_MAGIC);
    CHECK_EQ(q.slots, g_slots_b);
    CHECK_EQ(q.capacity, 8);
    CHECK_EQ(wos_ipc_audit(&q), 0);
}

static void test_serial_boundary(void)
{
    printf("[P04 batas serial MAX-1 dan MAX]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));

    /* Objek aktif lebih dulu: mixed state ditolak (lihat P16), jadi batas
     * serial diuji pada objek yang kedua queue-nya sudah aktif. */
    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 1);

    /* MAX-1 masih boleh: init menaikkan ke MAX dan berhasil. */
    q.rx_wq.serial = WOS_WAITQ_SERIAL_MAX - 1u;
    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 1);
    CHECK_EQ(q.rx_wq.serial, WOS_WAITQ_SERIAL_MAX);

    /* Re-init berikutnya: rx akan pensiun -> ditolak tanpa mutasi. */
    uint32_t rx_serial = q.rx_wq.serial;
    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 0);
    CHECK_EQ(q.rx_wq.magic, WOS_WAITQ_MAGIC); /* tidak dipensiunkan */
    CHECK_EQ(q.rx_wq.serial, rx_serial);
}

static void test_fifo_and_copy(void)
{
    printf("[P05 FIFO tiga pesan dan copy semantics]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 8), 1);

    wos_msg_t m;
    for (uint32_t i = 1; i <= 3; i++) {
        mk_msg(&m, 100 + i, 4, (uint8_t)(i * 10));
        CHECK_EQ(wos_ipc_try_send(&q, &m), 1);
        memset(&m, 0xEE, sizeof(m)); /* buffer pengirim dipakai ulang */
    }
    CHECK_EQ(q.count, 3);
    CHECK_EQ(q.sent, 3);

    wos_msg_t out;
    for (uint32_t i = 1; i <= 3; i++) {
        memset(&out, 0, sizeof(out));
        CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
        CHECK_EQ(out.type, 100 + i);
        CHECK_EQ(out.len, 4);
        CHECK_EQ(out.data[0], (uint8_t)(i * 10));
        CHECK_EQ(out.data[3], (uint8_t)(i * 10 + 3));
    }
    CHECK_EQ(q.count, 0);
    CHECK_EQ(q.received, 3);
    CHECK_EQ(wos_ipc_audit(&q), 0);
}

static void test_len_bounds(void)
{
    printf("[P06 len 0, 32, dan 33]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 1);

    wos_msg_t m;
    wos_msg_t out;

    /* len 0: payload boleh NULL. */
    memset(&m, 0, sizeof(m));
    m.type = 7;
    m.len = 0;
    CHECK_EQ(wos_ipc_try_send(&q, &m), 1);

    memset(&out, 0xAA, sizeof(out));
    CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
    CHECK_EQ(out.type, 7);
    CHECK_EQ(out.len, 0);
    CHECK_EQ(out.data[0], 0xAA); /* byte di atas len tidak diubah */

    /* len 32: penuh satu payload. */
    mk_msg(&m, 8, 32, 0x40);
    CHECK_EQ(wos_ipc_try_send(&q, &m), 1);
    CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
    CHECK_EQ(out.len, 32);
    CHECK_EQ(out.data[31], (uint8_t)(0x40 + 31));

    /* len 33 ditolak, tanpa mutasi. */
    mk_msg(&m, 9, 33, 0x55);
    CHECK_EQ(wos_ipc_try_send(&q, &m), 0);
    CHECK_EQ(q.count, 0);
    CHECK_EQ(q.sent, 2);
}

static void test_capacity_one(void)
{
    printf("[P07 kapasitas 1: kosong dan penuh]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 1), 1);

    wos_msg_t m;
    wos_msg_t out;
    mk_msg(&m, 1, 2, 0x01);

    CHECK_EQ(q.head, 0);
    CHECK_EQ(q.tail, 0);
    CHECK_EQ(q.count, 0); /* kosong: head == tail */

    CHECK_EQ(wos_ipc_try_send(&q, &m), 1);
    CHECK_EQ(q.count, 1);
    CHECK_EQ(q.head, 0);
    CHECK_EQ(q.tail, 0); /* penuh: head == tail */

    CHECK_EQ(wos_ipc_try_send(&q, &m), 0); /* penuh */
    CHECK_EQ(q.count, 1);

    CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
    CHECK_EQ(out.type, 1);
    CHECK_EQ(q.count, 0);
    CHECK_EQ(q.head, 0);
    CHECK_EQ(q.tail, 0);
    CHECK_EQ(wos_ipc_audit(&q), 0);
}

static void test_capacity_eight(void)
{
    printf("[P08 kapasitas 8: kosong, sebagian, penuh]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 8), 1);

    wos_msg_t m;
    wos_msg_t out;

    /* kosong */
    CHECK_EQ(q.head, q.tail);
    CHECK_EQ(q.count, 0);

    /* sebagian: 3 pesan */
    for (uint32_t i = 0; i < 3; i++) {
        mk_msg(&m, (uint32_t)(i + 1), 1, (uint8_t)i);
        CHECK_EQ(wos_ipc_try_send(&q, &m), 1);
    }
    CHECK_EQ(q.count, 3);
    CHECK_EQ(q.head, 0);
    CHECK_EQ(q.tail, 3);
    CHECK(q.head != q.tail);
    CHECK_EQ(wos_ipc_audit(&q), 0);

    /* penuh: 8 pesan */
    for (uint32_t i = 3; i < 8; i++) {
        mk_msg(&m, (uint32_t)(i + 1), 1, (uint8_t)i);
        CHECK_EQ(wos_ipc_try_send(&q, &m), 1);
    }
    CHECK_EQ(q.count, 8);
    CHECK_EQ(q.head, q.tail); /* penuh: head == tail */
    CHECK_EQ(wos_ipc_try_send(&q, &m), 0);
    CHECK_EQ(wos_ipc_audit(&q), 0);

    /* FIFO tetap benar setelah penuh. */
    for (uint32_t i = 0; i < 8; i++) {
        CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
        CHECK_EQ(out.type, i + 1);
    }
    CHECK_EQ(q.count, 0);
    CHECK_EQ(q.head, q.tail);
}

static void test_wraparound(void)
{
    printf("[P09 wraparound ring]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 1);

    wos_msg_t m;
    wos_msg_t out;

    /* Isi penuh, kosongkan 2, isi 2 lagi -> tail/head membungkus. */
    for (uint32_t i = 0; i < 4; i++) {
        mk_msg(&m, 10 + i, 1, (uint8_t)i);
        CHECK_EQ(wos_ipc_try_send(&q, &m), 1);
    }
    for (uint32_t i = 0; i < 2; i++)
        CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);

    CHECK_EQ(q.head, 2);
    CHECK_EQ(q.tail, 0); /* sudah membungkus */
    CHECK_EQ(q.count, 2);

    for (uint32_t i = 0; i < 2; i++) {
        mk_msg(&m, 20 + i, 1, (uint8_t)i);
        CHECK_EQ(wos_ipc_try_send(&q, &m), 1);
    }
    CHECK_EQ(q.count, 4);
    CHECK_EQ(q.head, q.tail); /* penuh setelah wrap */

    /* Urutan: 12, 13, 20, 21 */
    CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
    CHECK_EQ(out.type, 12);
    CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
    CHECK_EQ(out.type, 13);
    CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
    CHECK_EQ(out.type, 20);
    CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
    CHECK_EQ(out.type, 21);
    CHECK_EQ(wos_ipc_audit(&q), 0);
}

static void test_readiness(void)
{
    printf("[P10 readiness: aktif, retired, campuran]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 1);

    wos_msg_t m;
    wos_msg_t out;
    mk_msg(&m, 1, 1, 0x11);

    /* Kedua queue aktif: normal. */
    CHECK_EQ(wos_ipc_try_send(&q, &m), 1);

    /* Campuran: satu queue pensiun -> fail closed. */
    q.rx_wq.magic = WOS_WAITQ_DEAD;
    CHECK_EQ(wos_ipc_try_send(&q, &m), 0);
    CHECK_EQ(wos_ipc_try_receive(&q, &out), 0);
    CHECK_EQ(wos_ipc_audit(&q), 1);
    q.rx_wq.magic = WOS_WAITQ_MAGIC;

    /* Kedua queue pensiun: fast path tetap berjalan. */
    q.rx_wq.serial = WOS_WAITQ_SERIAL_MAX;
    q.tx_wq.serial = WOS_WAITQ_SERIAL_MAX;
    CHECK_EQ(wos_waitq_init(&q.rx_wq), 0);
    CHECK_EQ(wos_waitq_init(&q.tx_wq), 0);
    CHECK_EQ(q.rx_wq.magic, WOS_WAITQ_DEAD);
    CHECK_EQ(q.tx_wq.magic, WOS_WAITQ_DEAD);

    CHECK_EQ(wos_ipc_try_send(&q, &m), 1); /* count 1 -> 2 */
    CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
    CHECK_EQ(out.type, 1);
    CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
    CHECK_EQ(q.count, 0);
    CHECK_EQ(wos_ipc_audit(&q), 0);

    /* Re-init objek retired ditolak. */
    CHECK_EQ(wos_ipc_init(&q, g_slots_b, 4), 0);
}

static void test_reinit_with_waiter(void)
{
    printf("[P11 re-init saat ada waiter di rx_wq/tx_wq]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 1);

    wos_task_id_t a = begin_task("ipc-w1");
    CHECK(a != 0);
    CHECK_EQ(task_block_on(&q.rx_wq), 1);
    task_test_end_run();
    CHECK_EQ(q.rx_wq.count, 1);

    CHECK_EQ(wos_ipc_init(&q, g_slots_b, 4), 0); /* ditolak */
    CHECK_EQ(q.rx_wq.count, 1);
    CHECK_EQ(q.slots, g_slots); /* storage tidak berubah */
    CHECK_EQ(task_check_invariants(), 0);

    CHECK_EQ(task_wake_one(&q.rx_wq), 1);
    CHECK_EQ(task_dispatch(), 1);
    end_current_task(a);

    /* Waiter pada tx_wq. */
    wos_task_id_t b = begin_task("ipc-w2");
    CHECK(b != 0);
    CHECK_EQ(task_block_on(&q.tx_wq), 1);
    task_test_end_run();
    CHECK_EQ(q.tx_wq.count, 1);
    CHECK_EQ(wos_ipc_init(&q, g_slots_b, 4), 0);
    CHECK_EQ(q.tx_wq.count, 1);
    CHECK_EQ(task_wake_one(&q.tx_wq), 1);
    CHECK_EQ(task_dispatch(), 1);
    end_current_task(b);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

static void test_counters(void)
{
    printf("[P12 counter dan saturasi]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 1);

    wos_msg_t m;
    wos_msg_t out;
    mk_msg(&m, 1, 1, 0x22);

    for (int i = 0; i < 8; i++) {
        CHECK_EQ(wos_ipc_try_send(&q, &m), 1);
        CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
    }
    CHECK_EQ(q.sent, 8);
    CHECK_EQ(q.received, 8);
    CHECK_EQ(q.count, 0);

    /* Saturasi tidak mengubah operasi. */
    q.sent = 0xFFFFFFFFu;
    q.received = 0xFFFFFFFFu;
    CHECK_EQ(wos_ipc_try_send(&q, &m), 1);
    CHECK_EQ(q.sent, 0xFFFFFFFFu);
    CHECK_EQ(q.count, 1);
    CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
    CHECK_EQ(q.received, 0xFFFFFFFFu);
    CHECK_EQ(q.count, 0);
    CHECK_EQ(wos_ipc_audit(&q), 0);
}

static void test_audit_codes(void)
{
    printf("[P13 kode audit]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_audit(&q), 1); /* belum siap */

    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 1);
    CHECK_EQ(wos_ipc_audit(&q), 0);
    CHECK_EQ(wos_ipc_audit(0), 1);

    g_in_isr = 1;
    CHECK_EQ(wos_ipc_audit(&q), WOS_IPC_AUDIT_CTX);
    g_in_isr = 0;

    q.count = 5; /* > capacity */
    CHECK_EQ(wos_ipc_audit(&q), 3);
    q.count = 0;

    q.head = 9; /* di luar rentang */
    CHECK_EQ(wos_ipc_audit(&q), 4);
    q.head = 0;

    /* Penuh tetapi head != tail. */
    q.count = 4;
    q.head = 0;
    q.tail = 1;
    CHECK_EQ(wos_ipc_audit(&q), 5);

    /* Sebagian: count tidak cocok dengan jarak head..tail. */
    q.count = 2;
    q.head = 0;
    q.tail = 3;
    CHECK_EQ(wos_ipc_audit(&q), 6);

    /* len slot rusak. */
    q.count = 1;
    q.head = 0;
    q.tail = 1;
    g_slots[0].len = 99;
    CHECK_EQ(wos_ipc_audit(&q), 7);
    g_slots[0].len = 0;
    CHECK_EQ(wos_ipc_audit(&q), 0);
}

/* ------------------- korupsi ring: tanpa akses OOB ------------------- */

static jmp_buf g_jb;
static int g_trapped;

static void corrupt_jmp(void)
{
    g_if = 1; /* longjmp melewati IPC_RESTORE */
    g_depth = 0;
    g_trapped = 1;
    longjmp(g_jb, 1);
}

static void test_corrupt_ring_no_oob(void)
{
    printf("[P14 ring rusak tidak mengakses di luar array]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 1);

    wos_msg_t out;
    ipc_test_set_corrupt_handler(corrupt_jmp);

    /* head di luar rentang: try_receive harus berhenti di panic, bukan
     * mengakses g_slots[999]. */
    q.head = 999;
    g_trapped = 0;
    if (setjmp(g_jb) == 0)
        (void)wos_ipc_try_receive(&q, &out);
    CHECK_EQ(g_trapped, 1);
    q.head = 0;

    /* count > capacity. */
    q.count = 9;
    g_trapped = 0;
    if (setjmp(g_jb) == 0)
        (void)wos_ipc_try_send(&q, &out);
    CHECK_EQ(g_trapped, 1);
    q.count = 0;

    /* Penuh tetapi head != tail. */
    q.count = 4;
    q.tail = 2;
    g_trapped = 0;
    if (setjmp(g_jb) == 0)
        (void)wos_ipc_try_receive(&q, &out);
    CHECK_EQ(g_trapped, 1);
    q.count = 0;
    q.tail = 0;

    ipc_test_set_corrupt_handler(0);
    CHECK_EQ(wos_ipc_audit(&q), 0);
}

static void test_conservation(void)
{
    printf("[P15 konservasi sent/received/count]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 8), 1);

    wos_msg_t m;
    wos_msg_t out;
    int bad = 0;

    for (int round = 0; round < 64; round++) {
        for (int i = 0; i < 5; i++) {
            mk_msg(&m, (uint32_t)(round * 5 + i), 4, (uint8_t)round);
            (void)wos_ipc_try_send(&q, &m);
        }
        for (int i = 0; i < 3; i++)
            (void)wos_ipc_try_receive(&q, &out);

        if (q.sent - q.received != q.count)
            bad = 1;
        if (q.count > q.capacity)
            bad = 1;
        if (wos_ipc_audit(&q) != 0)
            bad = 1;
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_mixed_state_init(void)
{
    printf("[P16 init menolak mixed state tanpa memutasi objek]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 1);

    wos_msg_t m;
    mk_msg(&m, 7, 4, 0x5A);
    CHECK_EQ(wos_ipc_try_send(&q, &m), 1);
    CHECK_EQ(q.count, 1);

    uint32_t sent = q.sent;
    uint32_t received = q.received;
    uint32_t head = q.head;
    uint32_t tail = q.tail;

    /* Rusak: rx kembali fresh, tx tetap aktif -> mixed state dengan pesan. */
    q.rx_wq.magic = 0;
    q.rx_wq.serial = 0;

    uint32_t rx_serial = q.rx_wq.serial;
    uint32_t tx_serial = q.tx_wq.serial;

    CHECK_EQ(wos_ipc_init(&q, g_slots_b, 8), 0);

    /* Tidak ada mutasi: pesan, storage, kapasitas, indeks, counter utuh. */
    CHECK_EQ(q.count, 1);
    CHECK_EQ(q.slots, g_slots);
    CHECK_EQ(q.capacity, 4);
    CHECK_EQ(q.head, head);
    CHECK_EQ(q.tail, tail);
    CHECK_EQ(q.sent, sent);
    CHECK_EQ(q.received, received);
    CHECK_EQ(q.rx_wq.magic, 0);
    CHECK_EQ(q.tx_wq.magic, WOS_WAITQ_MAGIC);
    /* Serial tidak tersentuh: init berhenti sebelum wos_waitq_init(). */
    CHECK_EQ(q.rx_wq.serial, rx_serial);
    CHECK_EQ(q.tx_wq.serial, tx_serial);

    /* Arah campuran sebaliknya juga ditolak. */
    q.rx_wq.magic = WOS_WAITQ_MAGIC;
    q.rx_wq.serial = 1;
    q.tx_wq.magic = 0;
    q.tx_wq.serial = 0;

    rx_serial = q.rx_wq.serial;
    tx_serial = q.tx_wq.serial;

    CHECK_EQ(wos_ipc_init(&q, g_slots_b, 8), 0);
    CHECK_EQ(q.count, 1);
    CHECK_EQ(q.slots, g_slots);
    CHECK_EQ(q.capacity, 4);
    CHECK_EQ(q.rx_wq.serial, rx_serial);
    CHECK_EQ(q.tx_wq.serial, tx_serial);

    /* Setelah kedua queue dipulihkan, pesan lama masih dapat diterima:
     * penolakan di atas benar-benar tidak membuang isi queue. */
    q.tx_wq.magic = WOS_WAITQ_MAGIC;
    q.tx_wq.serial = 1;
    wos_msg_t out;
    CHECK_EQ(wos_ipc_try_receive(&q, &out), 1);
    CHECK_EQ(out.type, 7);
    CHECK_EQ(out.len, 4);
    CHECK_EQ(out.data[0], 0x5A);
    CHECK_EQ(out.data[3], 0x5D);
    CHECK_EQ(q.count, 0);
    CHECK_EQ(wos_ipc_audit(&q), 0);

    /* Mixed state dengan count == 0 pun ditolak, bukan "diperbaiki" diam-diam. */
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots, 4), 1);
    q.rx_wq.magic = 0;
    q.rx_wq.serial = 0;

    rx_serial = q.rx_wq.serial;
    tx_serial = q.tx_wq.serial;

    CHECK_EQ(wos_ipc_init(&q, g_slots_b, 8), 0);
    CHECK_EQ(q.rx_wq.magic, 0);
    CHECK_EQ(q.tx_wq.magic, WOS_WAITQ_MAGIC);
    CHECK_EQ(q.slots, g_slots);
    CHECK_EQ(q.capacity, 4);
    CHECK_EQ(q.rx_wq.serial, rx_serial);
    CHECK_EQ(q.tx_wq.serial, tx_serial);

    /* Kedua queue fresh tetap dapat di-init (objek zero-initialized). */
    memset(&q, 0, sizeof(q));
    CHECK_EQ(wos_ipc_init(&q, g_slots_b, 8), 1);
    CHECK_EQ(q.slots, g_slots_b);
    CHECK_EQ(q.capacity, 8);
    CHECK_EQ(wos_ipc_audit(&q), 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test IPC (non-blocking)\n\n");

    test_init_args();
    test_zero_initialized();
    test_transactional_init();
    test_serial_boundary();
    test_fifo_and_copy();
    test_len_bounds();
    test_capacity_one();
    test_capacity_eight();
    test_wraparound();
    test_readiness();
    test_reinit_with_waiter();
    test_counters();
    test_audit_codes();
    test_corrupt_ring_no_oob();
    test_mixed_state_init();
    test_conservation();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
