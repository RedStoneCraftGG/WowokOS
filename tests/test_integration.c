/*
 * WowokOS Next - unit test integrasi IPC + sinkronisasi (N7.7.6.2)
 *
 * X01 mutex + IPC, X02 semaphore bounded buffer + IPC, X03 event + IPC.
 *
 * Semua test di sini adalah HOST test. Host tidak menjalankan assembly
 * context switch, tidak mengirim interrupt, dan tidak mengeksekusi HLT.
 * Yang dibuktikan: bookkeeping state task, urutan operasi antar-subsistem,
 * konservasi pesan/token, dan invariant wait queue. Bukti runtime tetap
 * berasal dari QEMU.
 *
 * Model host (sama seperti test_ipc/test_sync): dengan
 * task_test_set_block_stub(1), panggilan blocking mengembalikan 0 dan task
 * tetap BLOCKED. Test kemudian menjalankan ulang body partisipan setelah
 * task di-wake; "resume" berarti state READY -> RUNNING, bukan lanjutan
 * instruksi di dalam fungsi.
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
static wos_ipc_t g_q;

static void env_reset(void)
{
    g_in_isr = 0;
    g_if = 1;
    g_depth = 0;
    g_used = 0;
    g_live = 0;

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

static void end_current_task(wos_task_id_t id)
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

/* ================================ X01 ================================ */

/*
 * Mutex melindungi bookkeeping produsen; produsen WAJIB unlock sebelum
 * blocking send. Queue kapasitas 2, 2 produsen x 3 pesan.
 *
 * Urutan per pesan: lock -> seq++ -> snapshot ke buffer -> unlock -> send.
 * Snapshot dilakukan sekali; setelah wake, pengiriman diulang dengan buffer
 * yang sama tanpa lock ulang. Itulah yang dibuktikan: lock tidak pernah
 * dipegang melewati titik blocking.
 */

static wos_mutex_t g_mu;
static uint32_t g_seq[2];
static wos_msg_t g_pend[2];

static void x01_snapshot(uint32_t prod)
{
    CHECK_EQ(wos_mutex_lock(&g_mu), 1);
    g_seq[prod]++;
    mk_msg(&g_pend[prod], 0x7000u + prod * 16u + g_seq[prod], 2,
           (uint8_t)prod, (uint8_t)g_seq[prod]);
    CHECK_EQ(wos_mutex_unlock(&g_mu), 1);
}

static void test_x01_mutex_ipc(void)
{
    printf("[X01 mutex + IPC: unlock sebelum blocking send]\n");
    env_reset();
    memset(&g_mu, 0, sizeof(g_mu));
    CHECK_EQ(wos_mutex_init(&g_mu), 1);
    CHECK_EQ(wos_ipc_init(&g_q, g_slots, 2), 1);
    memset(g_seq, 0, sizeof(g_seq));

    wos_msg_t out;

    for (uint32_t prod = 0; prod < 2; prod++) {
        wos_task_id_t id = begin_task(prod == 0 ? "x01-a" : "x01-b");
        CHECK(id != 0);

        /* Dua pesan pertama masuk tanpa menunggu. */
        x01_snapshot(prod);
        CHECK_EQ(wos_ipc_send(&g_q, &g_pend[prod]), 1);
        x01_snapshot(prod);
        CHECK_EQ(wos_ipc_send(&g_q, &g_pend[prod]), 1);
        CHECK_EQ(g_q.count, 2);

        /* Pesan ketiga memblokir: queue penuh. */
        x01_snapshot(prod);
        CHECK_EQ(wos_ipc_send(&g_q, &g_pend[prod]), 0);

        /* Inti X01: mutex sudah dilepas saat produsen BLOCKED di send. */
        CHECK_EQ(g_mu.owner, 0);
        CHECK_EQ(g_q.tx_wq.count, 1);
        CHECK_EQ(state_of(id), WOS_TASK_BLOCKED);
        task_test_end_run();

        /* Konsumen menerima pesan pertama -> produsen dibangunkan. */
        CHECK_EQ(wos_ipc_try_receive(&g_q, &out), 1);
        CHECK_EQ(out.type, 0x7000u + prod * 16u + 1u);
        CHECK_EQ(out.data[0], prod);
        CHECK_EQ(out.data[1], 1);
        CHECK_EQ(g_q.tx_wq.count, 0);
        CHECK_EQ(state_of(id), WOS_TASK_READY);

        /* Resume: kirim ulang pesan ketiga yang sudah di-snapshot. */
        CHECK_EQ(task_dispatch(), 1);
        CHECK_EQ(task_current_id(), id);
        CHECK_EQ(g_mu.owner, 0); /* masih tidak dipegang saat commit */
        CHECK_EQ(wos_ipc_send(&g_q, &g_pend[prod]), 1);
        CHECK_EQ(g_q.count, 2);
        end_current_task(id);

        /* Drain dua pesan tersisa: urutan per produsen 2 lalu 3. */
        CHECK_EQ(wos_ipc_try_receive(&g_q, &out), 1);
        CHECK_EQ(out.type, 0x7000u + prod * 16u + 2u);
        CHECK_EQ(out.data[1], 2);
        CHECK_EQ(wos_ipc_try_receive(&g_q, &out), 1);
        CHECK_EQ(out.type, 0x7000u + prod * 16u + 3u);
        CHECK_EQ(out.data[1], 3);
        CHECK_EQ(g_q.count, 0);
    }

    /* Konservasi dan diagnostik sinkronisasi. */
    CHECK_EQ(g_q.sent, 6);
    CHECK_EQ(g_q.received, 6);
    CHECK_EQ(g_q.count, 0);
    CHECK_EQ(g_q.tx_wq.count, 0);
    CHECK_EQ(g_q.rx_wq.count, 0);
    CHECK_EQ(g_q.waits_tx, 2); /* satu blocking send per produsen */
    CHECK_EQ(g_mu.owner, 0);
    CHECK_EQ(g_mu.acquisitions, 6); /* satu lock per pesan */
    CHECK_EQ(g_mu.contentions, 0);
    CHECK_EQ(wos_mutex_audit(&g_mu), 0);
    CHECK_EQ(wos_ipc_audit(&g_q), 0);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(g_live, 0);
}

/* ================================ X02 ================================ */

/*
 * Bounded buffer: free (init 2, max 2) dan filled (init 0, max 2) di atas
 * queue kapasitas 2. Producer: wait(free) -> send -> post(filled).
 * Consumer: wait(filled) -> receive -> post(free).
 *
 * PRECONDITION: tidak ada ISR yang menulis ke queue ini. ISR yang memanggil
 * wos_ipc_try_send() akan melewati semaphore, sehingga jaminan "slot sudah
 * dipesan" tidak berlaku. Kontrak ini dinyatakan di dokumentasi pengujian.
 *
 * Token filled adalah hint, bukan reservasi pesan: bila pesan diambil
 * konsumen lain, wait berikutnya mengevaluasi ulang predicate dan memblokir
 * lagi.
 */

#define X02_PROD 2u
#define X02_CONS 2u
#define X02_PER_PROD 4u
#define X02_TOTAL (X02_PROD * X02_PER_PROD)
#define X02_PER_CONS (X02_TOTAL / X02_CONS)

static wos_sem_t g_free;
static wos_sem_t g_filled;
static wos_task_id_t g_pid[X02_PROD];
static wos_task_id_t g_cid[X02_CONS];
static uint32_t g_pseq[X02_PROD];
static uint32_t g_psent[X02_PROD];
static uint32_t g_pphase[X02_PROD];
static wos_msg_t g_pmsg[X02_PROD];
static uint32_t g_cgot[X02_CONS];
static uint32_t g_cphase[X02_CONS];
static uint32_t g_seen_prod[X02_PROD];
static uint32_t g_dup;
static uint32_t g_bad;
static int g_x02_fail;

static void x02_producer_body(uint32_t p)
{
    for (;;) {
        if (g_psent[p] >= X02_PER_PROD)
            return;

        if (g_pphase[p] == 0) {
            if (!wos_sem_wait(&g_free))
                return; /* BLOCKED: tidak ada slot bebas */
            g_pseq[p]++;
            mk_msg(&g_pmsg[p], 0x7200u + p * 16u + g_pseq[p], 2, (uint8_t)p,
                   (uint8_t)g_pseq[p]);
            g_pphase[p] = 1;
        } else if (g_pphase[p] == 1) {
            /* Slot sudah dipesan token free: send TIDAK boleh memblokir. */
            if (!wos_ipc_send(&g_q, &g_pmsg[p])) {
                g_x02_fail = 1;
                return;
            }
            g_pphase[p] = 2;
        } else {
            if (!wos_sem_post(&g_filled))
                g_x02_fail = 1;
            g_psent[p]++;
            g_pphase[p] = 0;
        }
    }
}

static void x02_consumer_body(uint32_t c)
{
    for (;;) {
        /* Pemeriksaan kuota hanya di fase 0: setelah receive terakhir
         * (fase 2) token free WAJIB dikembalikan lebih dulu. */
        if (g_cphase[c] == 0 && g_cgot[c] >= X02_PER_CONS)
            return;

        if (g_cphase[c] == 0) {
            if (!wos_sem_wait(&g_filled))
                return; /* BLOCKED: belum ada pesan */
            g_cphase[c] = 1;
        } else if (g_cphase[c] == 1) {
            wos_msg_t out;
            if (!wos_ipc_receive(&g_q, &out)) {
                g_x02_fail = 1;
                return;
            }

            uint32_t prod = out.data[0];
            uint32_t seq = out.data[1];
            if (prod >= X02_PROD || seq < 1 || seq > X02_PER_PROD ||
                out.len != 2 || out.type != 0x7200u + prod * 16u + seq) {
                g_bad++;
            } else {
                uint32_t bit = 1u << seq;
                if (g_seen_prod[prod] & bit)
                    g_dup++;
                g_seen_prod[prod] |= bit;
            }
            g_cgot[c]++;
            g_cphase[c] = 2;
        } else {
            if (!wos_sem_post(&g_free))
                g_x02_fail = 1;
            g_cphase[c] = 0;
        }
    }
}

static int x02_all_done(void)
{
    for (uint32_t p = 0; p < X02_PROD; p++)
        if (g_psent[p] < X02_PER_PROD)
            return 0;
    for (uint32_t c = 0; c < X02_CONS; c++)
        if (g_cgot[c] < X02_PER_CONS)
            return 0;
    return 1;
}

static void test_x02_semaphore_ipc(void)
{
    printf("[X02 semaphore bounded buffer + IPC]\n");
    env_reset();
    memset(&g_free, 0, sizeof(g_free));
    memset(&g_filled, 0, sizeof(g_filled));
    CHECK_EQ(wos_sem_init(&g_free, 2, 2), 1);
    CHECK_EQ(wos_sem_init(&g_filled, 0, 2), 1);
    CHECK_EQ(wos_ipc_init(&g_q, g_slots, 2), 1);

    memset(g_pseq, 0, sizeof(g_pseq));
    memset(g_psent, 0, sizeof(g_psent));
    memset(g_pphase, 0, sizeof(g_pphase));
    memset(g_cgot, 0, sizeof(g_cgot));
    memset(g_cphase, 0, sizeof(g_cphase));
    memset(g_seen_prod, 0, sizeof(g_seen_prod));
    memset(g_pmsg, 0, sizeof(g_pmsg));
    g_dup = 0;
    g_bad = 0;
    g_x02_fail = 0;

    /* Semua partisipan dibuat serentak; driver memilih task secara eksplisit
     * lewat task_run_once() supaya urutan tidak bergantung pada isi ready
     * queue. */
    for (uint32_t p = 0; p < X02_PROD; p++) {
        g_pid[p] = task_create(p == 0 ? "x02-p0" : "x02-p1", entry_noop, 0, 0);
        CHECK(g_pid[p] != 0);
    }
    for (uint32_t c = 0; c < X02_CONS; c++) {
        g_cid[c] = task_create(c == 0 ? "x02-c0" : "x02-c1", entry_noop, 0, 0);
        CHECK(g_cid[c] != 0);
    }

    int stalled = 0;
    for (int round = 0; round < 400 && !x02_all_done(); round++) {
        int progress = 0;

        for (uint32_t p = 0; p < X02_PROD; p++) {
            if (g_psent[p] >= X02_PER_PROD)
                continue;
            if (state_of(g_pid[p]) == WOS_TASK_BLOCKED)
                continue;
            if (!task_run_once(g_pid[p]))
                continue;
            progress = 1;
            x02_producer_body(p);
            if (state_of(g_pid[p]) == WOS_TASK_RUNNING)
                end_current_task(g_pid[p]);
            else
                task_test_end_run();
        }

        for (uint32_t c = 0; c < X02_CONS; c++) {
            if (g_cgot[c] >= X02_PER_CONS)
                continue;
            if (state_of(g_cid[c]) == WOS_TASK_BLOCKED)
                continue;
            if (!task_run_once(g_cid[c]))
                continue;
            progress = 1;
            x02_consumer_body(c);
            if (state_of(g_cid[c]) == WOS_TASK_RUNNING)
                end_current_task(g_cid[c]);
            else
                task_test_end_run();
        }

        if (!progress)
            stalled = 1;
        if (stalled)
            break;
    }

    CHECK_EQ(stalled, 0);
    CHECK_EQ(x02_all_done(), 1);
    CHECK_EQ(g_x02_fail, 0);

    /* Delapan pesan utuh, tanpa duplikat/rusak. */
    CHECK_EQ(g_q.sent, X02_TOTAL);
    CHECK_EQ(g_q.received, X02_TOTAL);
    CHECK_EQ(g_q.count, 0);
    CHECK_EQ(g_dup, 0);
    CHECK_EQ(g_bad, 0);

    /* Inti X02: send dan receive tidak pernah memblokir karena slot/pesan
     * sudah dipesan token. */
    CHECK_EQ(g_q.waits_tx, 0);
    CHECK_EQ(g_q.waits_rx, 0);

    /* Konservasi token per objek: count = initial + posts - waits. */
    CHECK_EQ(g_free.count, 2);
    CHECK_EQ(g_free.max, 2);
    CHECK_EQ(g_free.overflows, 0);
    CHECK_EQ(g_free.count,
             (uint32_t)(2u + g_free.posts - g_free.waits));
    CHECK_EQ(g_filled.count, 0);
    CHECK_EQ(g_filled.max, 2);
    CHECK_EQ(g_filled.overflows, 0);
    CHECK_EQ(g_filled.count,
             (uint32_t)(0u + g_filled.posts - g_filled.waits));

    CHECK_EQ(wos_sem_audit(&g_free), 0);
    CHECK_EQ(wos_sem_audit(&g_filled), 0);
    CHECK_EQ(wos_ipc_audit(&g_q), 0);
    CHECK_EQ(task_check_invariants(), 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(g_live, 0);
}

/* ================================ X03 ================================ */

/*
 * Event manual-reset menandai selesainya BATCH: signal hanya setelah seluruh
 * pesan diproses (bukan sekadar diambil dari queue). Completion counter
 * dilindungi mutex.
 *
 * Level-triggered: signal tidak memberi ownership dan tidak mengonsumsi
 * level. Reset sebelum waiter berjalan akan membuat waiter memblokir lagi.
 */

#define X03_BATCH 4u
#define X03_PER_CONS (X03_BATCH / 2u)

static wos_event_t g_ev;
static wos_mutex_t g_cmu;
static uint32_t g_completed;
static uint32_t g_consumed[2];
static wos_task_id_t g_coord;

static void x03_process(uint32_t c)
{
    for (uint32_t i = 0; i < X03_PER_CONS; i++) {
        wos_msg_t out;
        CHECK_EQ(wos_ipc_receive(&g_q, &out), 1);
        CHECK_EQ(out.type, 0x7300u + g_consumed[0] + g_consumed[1] + 1u);
        CHECK_EQ(out.len, 2);

        /* "Proses" pesan: validasi payload sebelum menandai selesai. */
        CHECK_EQ(out.data[0], 0x5Au);

        CHECK_EQ(wos_mutex_lock(&g_cmu), 1);
        g_completed++;
        uint32_t snapshot = g_completed;
        CHECK_EQ(wos_mutex_unlock(&g_cmu), 1);

        g_consumed[c]++;

        /* Hanya konsumen yang mencapai target yang menandai event. */
        if (snapshot == X03_BATCH)
            CHECK_EQ(wos_event_signal(&g_ev), 1);
    }
}

static void test_x03_event_ipc(void)
{
    printf("[X03 event manual-reset + IPC batch]\n");
    env_reset();
    memset(&g_ev, 0, sizeof(g_ev));
    memset(&g_cmu, 0, sizeof(g_cmu));
    CHECK_EQ(wos_event_init(&g_ev), 1);
    CHECK_EQ(wos_mutex_init(&g_cmu), 1);
    CHECK_EQ(wos_ipc_init(&g_q, g_slots, X03_BATCH), 1);
    g_completed = 0;
    memset(g_consumed, 0, sizeof(g_consumed));

    /* 1. Koordinator menunggu event dan benar-benar BLOCKED. */
    g_coord = begin_task("x03-k");
    CHECK(g_coord != 0);
    CHECK_EQ(wos_event_wait(&g_ev), 0);
    CHECK_EQ(g_ev.wq.count, 1);
    CHECK_EQ(state_of(g_coord), WOS_TASK_BLOCKED);
    task_test_end_run();

    /* 2. Produsen mengirim batch lalu selesai (exit disimulasikan host). */
    wos_task_id_t prod = begin_task("x03-p");
    CHECK(prod != 0);
    for (uint32_t i = 0; i < X03_BATCH; i++) {
        wos_msg_t m;
        mk_msg(&m, 0x7300u + i + 1u, 2, 0x5Au, (uint8_t)(i + 1u));
        CHECK_EQ(wos_ipc_send(&g_q, &m), 1);
    }
    CHECK_EQ(g_q.count, X03_BATCH);
    CHECK_EQ(g_q.waits_tx, 0);
    end_current_task(prod);

    /* 3. Konsumen pertama memproses dua pesan: event BELUM boleh menyala. */
    wos_task_id_t c1 = begin_task("x03-c1");
    CHECK(c1 != 0);
    x03_process(0);
    CHECK_EQ(g_completed, 2);
    CHECK_EQ(g_ev.signals, 0);
    CHECK_EQ(g_ev.signaled, 0);
    CHECK_EQ(state_of(g_coord), WOS_TASK_BLOCKED);
    end_current_task(c1);

    /* 4. Konsumen kedua menyelesaikan batch: sekarang event menyala. */
    wos_task_id_t c2 = begin_task("x03-c2");
    CHECK(c2 != 0);
    x03_process(1);
    end_current_task(c2);

    CHECK_EQ(g_completed, X03_BATCH);
    CHECK_EQ(g_consumed[0], X03_PER_CONS);
    CHECK_EQ(g_consumed[1], X03_PER_CONS);
    CHECK_EQ(g_q.count, 0);
    CHECK_EQ(g_q.waits_rx, 0);
    CHECK_EQ(g_ev.signals, 1);
    CHECK_EQ(g_ev.wakes, 1);
    CHECK_EQ(g_ev.signaled, 1);
    CHECK_EQ(g_ev.wq.count, 0);
    CHECK_EQ(state_of(g_coord), WOS_TASK_READY);
    CHECK_EQ(wos_event_audit(&g_ev), 0);

    /* 5. Koordinator mengobservasi signal SEBELUM reset. */
    CHECK_EQ(task_run_once(g_coord), 1);
    CHECK_EQ(task_current_id(), g_coord);
    CHECK_EQ(wos_event_wait(&g_ev), 1);
    end_current_task(g_coord);

    /* 6. Setelah reset, waiter baru harus memblokir lagi (level-triggered). */
    CHECK_EQ(wos_event_reset(&g_ev), 1);
    CHECK_EQ(g_ev.signaled, 0);

    wos_task_id_t w = begin_task("x03-w");
    CHECK(w != 0);
    CHECK_EQ(wos_event_wait(&g_ev), 0);
    CHECK_EQ(g_ev.wq.count, 1);
    CHECK_EQ(state_of(w), WOS_TASK_BLOCKED);
    task_test_end_run();

    /* Signal membangunkan waiter; reset sesudahnya tidak menghapus fakta
     * bahwa waiter sudah di-wake (tetapi waiter akan re-block bila level
     * dimatikan sebelum ia berjalan). Di sini waiter dijalankan lebih dulu. */
    CHECK_EQ(wos_event_signal(&g_ev), 1);
    CHECK_EQ(state_of(w), WOS_TASK_READY);
    CHECK_EQ(task_run_once(w), 1);
    CHECK_EQ(wos_event_wait(&g_ev), 1);
    end_current_task(w);

    CHECK_EQ(g_ev.wq.count, 0);
    CHECK_EQ(wos_event_audit(&g_ev), 0);
    CHECK_EQ(wos_ipc_audit(&g_q), 0);
    CHECK_EQ(wos_mutex_audit(&g_cmu), 0);
    CHECK_EQ(task_check_invariants(), 0);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(g_live, 0);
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
    printf("WowokOS Next - unit test integrasi IPC + sinkronisasi\n\n");

    test_x01_mutex_ipc();
    test_x02_semaphore_ipc();
    test_x03_event_ipc();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
