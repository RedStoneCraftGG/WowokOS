/*
 * WowokOS Next - unit test keyboard -> IPC (N7.7.5.4)
 *
 * Membuktikan bookkeeping jalur publish: attachment, salinan payload,
 * penghitungan drop, konteks ISR, dan wake receiver. Host tidak menjalankan
 * assembly atau IRQ nyata; IRQ1, EOI, dan context switch hanya dibuktikan
 * di QEMU.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/paging.h"
#include "wos/input_ipc.h"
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

#define QCAP 4

static wos_msg_t g_slots[QCAP];
static wos_ipc_t g_q;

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
}

static void drain_queue(void)
{
    wos_msg_t out;
    while (wos_ipc_try_receive(&g_q, &out))
        ;
}

static kb_event_t ev_of(uint16_t key, char ch, uint8_t mods, uint8_t pressed)
{
    kb_event_t e;
    e.key = key;
    e.ch = ch;
    e.mods = mods;
    e.pressed = pressed;
    return e;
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

/* Harus dijalankan SEBELUM attachment: setelah terpasang tidak ada detach. */
static void test_no_attach(void)
{
    printf("[K01 tanpa attachment: publish no-op]\n");
    env_reset();

    memset(&g_q, 0, sizeof(g_q));
    CHECK_EQ(wos_ipc_init(&g_q, g_slots, QCAP), 1);

    CHECK_EQ(input_ipc_attached(), 0);

    kb_event_t e = ev_of(WOS_KEY_A, 'a', 0, 1);
    CHECK_EQ(input_ipc_publish(&e), 0);
    CHECK_EQ(input_ipc_publish(0), 0);
    CHECK_EQ(g_q.count, 0);
    CHECK_EQ(g_q.sent, 0);
    CHECK_EQ(input_ipc_published(), 0);
    CHECK_EQ(input_ipc_dropped(), 0); /* tanpa attach tidak dihitung drop */
}

static void test_attach_invalid(void)
{
    printf("[K02 attach tidak sah ditolak]\n");
    env_reset();

    wos_ipc_t q;
    memset(&q, 0, sizeof(q));

    CHECK_EQ(input_ipc_attach(0), 0);
    CHECK_EQ(input_ipc_attach(&q), 0); /* slots NULL / belum init */

    CHECK_EQ(wos_ipc_init(&q, g_slots, 2), 1);

    /* capacity di luar batas, walau magic aktif. */
    uint32_t cap = q.capacity;
    q.capacity = 0;
    CHECK_EQ(input_ipc_attach(&q), 0);
    q.capacity = WOS_IPC_CAPACITY_MAX + 1u;
    CHECK_EQ(input_ipc_attach(&q), 0);
    q.capacity = cap;

    /* Queue pensiun ditolak. */
    q.rx_wq.magic = WOS_WAITQ_DEAD;
    CHECK_EQ(input_ipc_attach(&q), 0);
    q.rx_wq.magic = WOS_WAITQ_MAGIC;

    /* Magic asing juga ditolak. */
    q.tx_wq.magic = 0x1234;
    CHECK_EQ(input_ipc_attach(&q), 0);
    q.tx_wq.magic = WOS_WAITQ_MAGIC;

    /*
     * Metadata ring tidak konsisten. Semua harus ditolak di sini, bukan
     * menjadi panic di dalam IRQ1 pada publikasi pertama.
     */
    q.count = q.capacity + 1u; /* count > capacity */
    CHECK_EQ(input_ipc_attach(&q), 0);
    q.count = 0;

    q.head = q.capacity; /* head di luar rentang */
    CHECK_EQ(input_ipc_attach(&q), 0);
    q.head = 0;

    q.tail = q.capacity; /* tail di luar rentang */
    CHECK_EQ(input_ipc_attach(&q), 0);
    q.tail = 0;

    q.count = 1; /* relasi count != (tail + cap - head) % cap */
    CHECK_EQ(input_ipc_attach(&q), 0);
    q.count = 0;

    q.count = q.capacity; /* penuh tetapi head != tail */
    q.tail = 1;
    CHECK_EQ(input_ipc_attach(&q), 0);
    q.count = 0;
    q.tail = 0;

    g_slots[0].len = WOS_IPC_PAYLOAD_MAX + 1u; /* len slot rusak */
    q.count = 1;
    q.tail = 1;
    CHECK_EQ(input_ipc_attach(&q), 0);
    g_slots[0].len = 0;
    q.count = 0;
    q.tail = 0;

    CHECK_EQ(input_ipc_attached(), 0); /* tidak ada yang menempel */
    CHECK_EQ(wos_ipc_audit(&q), 0);    /* queue kembali sehat */
}

static void test_attach_and_deliver(void)
{
    printf("[K03 attach valid, payload tersalin utuh]\n");
    env_reset();

    memset(&g_q, 0, sizeof(g_q));
    CHECK_EQ(wos_ipc_init(&g_q, g_slots, QCAP), 1);
    CHECK_EQ(input_ipc_attach(&g_q), 1);
    CHECK_EQ(input_ipc_attached(), 1);
    CHECK_EQ(input_ipc_attach(&g_q), 1); /* idempoten */

    /* Queue kedua ditolak: tidak ada detach. */
    wos_ipc_t other;
    static wos_msg_t other_slots[2];
    memset(&other, 0, sizeof(other));
    CHECK_EQ(wos_ipc_init(&other, other_slots, 2), 1);
    CHECK_EQ(input_ipc_attach(&other), 0);

    kb_event_t e = ev_of(WOS_KEY_B, 'B', WOS_MOD_SHIFT, 1);
    CHECK_EQ(input_ipc_publish(&e), 1);
    CHECK_EQ(g_q.count, 1);
    CHECK_EQ(input_ipc_published(), 1);
    CHECK_EQ(input_ipc_dropped(), 0);

    wos_msg_t m;
    CHECK_EQ(wos_ipc_try_receive(&g_q, &m), 1);
    CHECK_EQ(m.type, WOS_IPC_TYPE_KBD);
    CHECK_EQ(m.len, sizeof(wos_ipc_kbd_t));
    CHECK_EQ(m.len <= WOS_IPC_PAYLOAD_MAX, 1);

    wos_ipc_kbd_t k;
    memcpy(&k, m.data, sizeof(k));
    CHECK_EQ(k.key, WOS_KEY_B);
    CHECK_EQ((unsigned char)k.ch, 'B');
    CHECK_EQ(k.mods, WOS_MOD_SHIFT);
    CHECK_EQ(k.pressed, 1);
}

static void test_copy_semantics(void)
{
    printf("[K04 produsen boleh memakai ulang buffer-nya]\n");
    env_reset();

    kb_event_t e = ev_of(WOS_KEY_C, 'c', 0, 1);
    CHECK_EQ(input_ipc_publish(&e), 1);

    /* Ubah sumber setelah publish: isi queue tidak boleh ikut berubah. */
    e.key = WOS_KEY_Z;
    e.ch = 'z';
    e.mods = WOS_MOD_CTRL;
    e.pressed = 0;

    wos_msg_t m;
    CHECK_EQ(wos_ipc_try_receive(&g_q, &m), 1);
    wos_ipc_kbd_t k;
    memcpy(&k, m.data, sizeof(k));
    CHECK_EQ(k.key, WOS_KEY_C);
    CHECK_EQ((unsigned char)k.ch, 'c');
    CHECK_EQ(k.mods, 0);
    CHECK_EQ(k.pressed, 1);
}

static void test_full_queue_drop(void)
{
    printf("[K05 queue penuh: drop dihitung, isi queue utuh]\n");
    env_reset();

    for (int i = 0; i < QCAP; i++) {
        kb_event_t e = ev_of((uint16_t)(WOS_KEY_A + i), (char)('a' + i), 0, 1);
        CHECK_EQ(input_ipc_publish(&e), 1);
    }
    CHECK_EQ(g_q.count, QCAP);

    uint32_t pub = input_ipc_published();
    kb_event_t extra = ev_of(WOS_KEY_F1, 0, 0, 1);
    CHECK_EQ(input_ipc_publish(&extra), 0);
    CHECK_EQ(input_ipc_dropped(), 1);
    CHECK_EQ(input_ipc_published(), pub);
    CHECK_EQ(g_q.count, QCAP);

    /* Pesan lama tidak tertimpa dan urutannya tetap. */
    wos_msg_t m;
    wos_ipc_kbd_t k;
    CHECK_EQ(wos_ipc_try_receive(&g_q, &m), 1);
    memcpy(&k, m.data, sizeof(k));
    CHECK_EQ(k.key, WOS_KEY_A);
    CHECK_EQ((char)k.ch, 'a');

    drain_queue();
    CHECK_EQ(g_q.count, 0);
}

static void test_isr_context(void)
{
    printf("[K06 publish dari konteks ISR: tanpa transisi BLOCKED]\n");
    env_reset();

    wos_task_stats_t st0, st1;
    task_get_stats(&st0);

    g_in_isr = 1;
    kb_event_t e = ev_of(WOS_KEY_D, 'd', 0, 1);
    CHECK_EQ(input_ipc_publish(&e), 1);
    g_in_isr = 0;

    task_get_stats(&st1);
    CHECK_EQ(st1.blocks, st0.blocks); /* tidak ada yang memblokir */
    CHECK_EQ(st1.queued, st0.queued);
    CHECK_EQ(g_q.count, 1);
    drain_queue();
}

static void test_wakes_blocked_receiver(void)
{
    printf("[K07 publish membangunkan receiver yang BLOCKED]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_task_id_t a = begin_task("k07-a");
    CHECK(a != 0);

    wos_msg_t out;
    CHECK_EQ(wos_ipc_receive(&g_q, &out), 0); /* kosong -> menunggu */
    CHECK_EQ(g_q.rx_wq.count, 1);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_BLOCKED);
    task_test_end_run();

    g_in_isr = 1;
    kb_event_t e = ev_of(WOS_KEY_E, 'e', 0, 1);
    CHECK_EQ(input_ipc_publish(&e), 1);
    g_in_isr = 0;

    CHECK_EQ(g_q.rx_wq.count, 0);
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), a);
    CHECK_EQ(wos_ipc_receive(&g_q, &out), 1);
    wos_ipc_kbd_t k;
    memcpy(&k, out.data, sizeof(k));
    CHECK_EQ(k.key, WOS_KEY_E);
    CHECK_EQ((unsigned char)k.ch, 'e');
    end_current_task(a);

    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(wos_ipc_audit(&g_q), 0);
    CHECK_EQ(g_live, 0);
}

static void test_saturation(void)
{
    printf("[K08 counter saturasi, bukan wrap]\n");
    env_reset();

    input_ipc_test_set_counters(0xFFFFFFFFu, 0xFFFFFFFFu);

    kb_event_t e = ev_of(WOS_KEY_F2, 0, 0, 1);
    CHECK_EQ(input_ipc_publish(&e), 1); /* sukses */
    CHECK_EQ(input_ipc_published(), 0xFFFFFFFFu);

    drain_queue();
    for (int i = 0; i < QCAP; i++)
        CHECK_EQ(input_ipc_publish(&e), 1);
    CHECK_EQ(input_ipc_publish(&e), 0); /* penuh -> drop */
    CHECK_EQ(input_ipc_dropped(), 0xFFFFFFFFu);
    CHECK_EQ(g_q.count, QCAP);

    drain_queue();
    input_ipc_test_set_counters(0, 0);
}

static void test_two_blocked_receivers(void)
{
    printf("[K09 dua receiver BLOCKED, dua publish dari ISR]\n");
    env_reset();
    task_test_set_block_stub(1);

    wos_task_id_t a = begin_task("k09-a");
    CHECK(a != 0);
    wos_msg_t out;
    CHECK_EQ(wos_ipc_receive(&g_q, &out), 0);
    task_test_end_run();

    wos_task_id_t b = begin_task("k09-b");
    CHECK(b != 0);
    CHECK_EQ(wos_ipc_receive(&g_q, &out), 0);
    CHECK_EQ(g_q.rx_wq.count, 2);
    task_test_end_run();

    g_in_isr = 1;
    kb_event_t e1 = ev_of(WOS_KEY_A, 'a', 0, 1);
    kb_event_t e2 = ev_of(WOS_KEY_B, 'b', 0, 1);
    CHECK_EQ(input_ipc_publish(&e1), 1);
    CHECK_EQ(input_ipc_publish(&e2), 1);
    g_in_isr = 0;

    CHECK_EQ(g_q.rx_wq.count, 0);
    CHECK_EQ(g_q.count, 2);

    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(task_get_info(b, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);

    /* FIFO: waiter head (a) menerima pesan pertama. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), a);
    CHECK_EQ(wos_ipc_receive(&g_q, &out), 1);
    wos_ipc_kbd_t k;
    memcpy(&k, out.data, sizeof(k));
    CHECK_EQ(k.key, WOS_KEY_A);
    end_current_task(a);

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), b);
    CHECK_EQ(wos_ipc_receive(&g_q, &out), 1);
    memcpy(&k, out.data, sizeof(k));
    CHECK_EQ(k.key, WOS_KEY_B);
    end_current_task(b);

    CHECK_EQ(g_q.count, 0);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(wos_ipc_audit(&g_q), 0);
    CHECK_EQ(g_live, 0);
}

static void test_task_alive_helper(void)
{
    printf("[K10 helper slot konsumen: hanya task hidup yang dihitung]\n");
    env_reset();

    CHECK_EQ(input_ipc_task_alive(0), 0);

    wos_task_id_t a = begin_task("k10-a");
    CHECK(a != 0);
    CHECK_EQ(input_ipc_task_alive(a), 1);

    wos_task_id_t stale = a;
    end_current_task(a);
    CHECK_EQ(input_ipc_task_alive(stale), 0); /* slot dapat dipakai ulang */

    /* Task baru di slot yang sama: ID lama (generation berbeda) tetap mati. */
    wos_task_id_t b = begin_task("k10-b");
    CHECK(b != 0);
    CHECK_EQ(input_ipc_task_alive(b), 1);
    CHECK_EQ(input_ipc_task_alive(stale), 0);

    end_current_task(b);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(task_check_invariants(), 0);
}

static void test_retired_attached_publication(void)
{
    printf("[K11 publikasi ke queue ter-attach yang pensiun (artifisial)]\n");
    env_reset();
    drain_queue();

    uint32_t pub0 = input_ipc_published();
    uint32_t drop0 = input_ipc_dropped();

    /*
     * ARTIFISIAL: kedua wait queue dipensiunkan langsung lewat serial MAX.
     * Ini BUKAN urutan yang didukung API normal (attach menolak queue
     * pensiun); dipakai hanya untuk mengunci perilaku fast path RETIRED.
     */
    g_q.rx_wq.serial = WOS_WAITQ_SERIAL_MAX;
    g_q.tx_wq.serial = WOS_WAITQ_SERIAL_MAX;
    CHECK_EQ(wos_waitq_init(&g_q.rx_wq), 0);
    CHECK_EQ(wos_waitq_init(&g_q.tx_wq), 0);
    CHECK_EQ(g_q.rx_wq.magic, WOS_WAITQ_DEAD);
    CHECK_EQ(g_q.tx_wq.magic, WOS_WAITQ_DEAD);

    /* Fast path RETIRED tetap menerima pesan. */
    kb_event_t e = ev_of(WOS_KEY_F3, 0, 0, 1);
    CHECK_EQ(input_ipc_publish(&e), 1);
    CHECK_EQ(input_ipc_published(), pub0 + 1);
    CHECK_EQ(g_q.count, 1);

    /* Wake pada queue DEAD adalah no-op: tidak ada waiter yang dibangunkan. */
    CHECK_EQ(task_wake_one(&g_q.rx_wq), 0);
    CHECK_EQ(g_q.rx_wq.count, 0);

    /* Penuhi sampai kapasitas, lalu drop dihitung seperti biasa. */
    for (int i = 1; i < QCAP; i++)
        CHECK_EQ(input_ipc_publish(&e), 1);
    CHECK_EQ(g_q.count, QCAP);
    CHECK_EQ(input_ipc_publish(&e), 0);
    CHECK_EQ(input_ipc_dropped(), drop0 + 1);
    CHECK_EQ(g_q.count, QCAP); /* isi queue tidak berubah */

    drain_queue();
    CHECK_EQ(g_q.count, 0);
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
    printf("WowokOS Next - unit test input -> ipc\n\n");

    /* Urutan penting: semua kasus "tanpa attachment" lebih dulu, karena
     * attachment bersifat permanen (tidak ada detach). */
    test_no_attach();
    test_attach_invalid();
    test_attach_and_deliver();
    test_copy_semantics();
    test_full_queue_drop();
    test_isr_context();
    test_wakes_blocked_receiver();
    test_two_blocked_receivers();
    test_saturation();
    test_task_alive_helper();
    test_retired_attached_publication();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
