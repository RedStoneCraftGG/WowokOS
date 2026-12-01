/*
 * WowokOS Next - IPC bounded message queue (N7.7.5.2 ... N7.7.5.3)
 *
 * Non-blocking (init, try_send, try_receive, audit) dan blocking (send,
 * receive). Blocking hanya dari task; ISR tetap hanya try_send.
 *
 * Semua mutasi state berada dalam satu critical section (IPC_SAVE/
 * IPC_RESTORE). Tidak ada alokasi dinamis dan tidak ada context switch.
 */
#include "wos/ipc.h"

#include "wos/kwork.h"
#include "wos/string.h"

#ifdef WOS_HOST_TEST
extern uint64_t task_test_irq_save(void);
extern void task_test_irq_restore(uint64_t flags);
extern int task_test_in_interrupt(void);
extern int task_test_if_enabled(void);

#define IPC_SAVE() task_test_irq_save()
#define IPC_RESTORE(f) task_test_irq_restore(f)
#define IPC_IN_ISR() task_test_in_interrupt()
#define IPC_IF_ENABLED() task_test_if_enabled()
#else
#include "wos/io.h"
#include "wos/irq.h"
#include "wos/irq_dispatch.h"
#include "wos/panic.h"
#include "wos/timer.h"

#define IPC_SAVE() irq_save()
#define IPC_RESTORE(f) irq_restore(f)
#define IPC_IN_ISR() irq_in_interrupt_context()
#define IPC_IF_ENABLED() irq_interrupts_enabled()
#endif

#ifdef WOS_HOST_TEST
static void (*g_ipc_corrupt_handler)(void);
void ipc_test_set_corrupt_handler(void (*fn)(void))
{
    g_ipc_corrupt_handler = fn;
}
#endif

static void ipc_corrupt(const char *why) __attribute__((noreturn));
static void ipc_corrupt(const char *why)
{
    (void)why;
#ifdef WOS_HOST_TEST
    if (g_ipc_corrupt_handler)
        g_ipc_corrupt_handler();
    for (;;) {
    }
#else
    kpanic("invariant ipc dilanggar");
    __builtin_unreachable();
#endif
}

static uint32_t sat_add(uint32_t v)
{
    return (v == 0xFFFFFFFFu) ? v : (v + 1u);
}

/* ---------------------------- readiness ------------------------------ */

enum { IPC_ST_NONE = 0, IPC_ST_READY = 1, IPC_ST_RETIRED = 2 };

/*
 * Kesiapan objek: storage lengkap DAN kedua wait queue berada pada keadaan
 * yang sama (aktif/aktif atau pensiun/pensiun). Keadaan campuran diperlakukan
 * sebagai tidak siap (fail closed).
 */
static int ipc_state(const wos_ipc_t *q)
{
    if (q->slots == 0)
        return IPC_ST_NONE;
    if (q->capacity == 0 || q->capacity > WOS_IPC_CAPACITY_MAX)
        return IPC_ST_NONE;

    uint16_t rx = q->rx_wq.magic;
    uint16_t tx = q->tx_wq.magic;
    if (rx == WOS_WAITQ_MAGIC && tx == WOS_WAITQ_MAGIC)
        return IPC_ST_READY;
    if (rx == WOS_WAITQ_DEAD && tx == WOS_WAITQ_DEAD)
        return IPC_ST_RETIRED;
    return IPC_ST_NONE;
}

/*
 * Kode temuan ring (0 = sehat). Dipakai audit dan, lewat ipc_validate_ring(),
 * untuk menghentikan akses storage bila state rusak.
 */
static int ipc_ring_error(const wos_ipc_t *q)
{
    if (q->capacity == 0 || q->capacity > WOS_IPC_CAPACITY_MAX)
        return 2;
    if (q->count > q->capacity)
        return 3;
    if (q->head >= q->capacity || q->tail >= q->capacity)
        return 4;
    if (q->count == q->capacity) {
        /* Penuh: head dan tail bertemu. */
        return (q->head == q->tail) ? 0 : 5;
    }
    /* Belum penuh: jarak head..tail harus sama dengan count. */
    uint32_t expect = (q->tail + q->capacity - q->head) % q->capacity;
    return (expect == q->count) ? 0 : 6;
}

/* IF=0. Akses storage hanya boleh setelah ini lolos. */
static void ipc_validate_ring(const wos_ipc_t *q)
{
    if (ipc_ring_error(q) != 0)
        ipc_corrupt("state ring tidak konsisten");
}

/* 1 = queue dapat di-init tanpa mengubah apa pun. IF=0. */
static int ipc_wq_can_init(const wos_waitq_t *wq)
{
    if (wq->magic == 0)
        return 1; /* fresh */
    if (wq->magic != WOS_WAITQ_MAGIC)
        return 0; /* pensiun atau magic asing */
    if (wq->count != 0)
        return 0; /* masih ada waiter */
    /* Serial tidak boleh wrap: sisa satu langkah masih boleh (MAX-1 -> MAX). */
    return wq->serial < WOS_WAITQ_SERIAL_MAX;
}

/* --------------------------- inisialisasi ---------------------------- */

int wos_ipc_init(wos_ipc_t *q, wos_msg_t *slots, uint32_t capacity)
{
    if (q == 0 || slots == 0)
        return 0;
    if (capacity == 0 || capacity > WOS_IPC_CAPACITY_MAX)
        return 0;
    if (IPC_IN_ISR() || kwork_in_callback())
        return 0;

    uint64_t flags = IPC_SAVE();

    /* Pre-flight kedua queue: tidak ada mutasi bila salah satu ditolak. */
    if (!ipc_wq_can_init(&q->rx_wq) || !ipc_wq_can_init(&q->tx_wq)) {
        IPC_RESTORE(flags);
        return 0;
    }

    /*
     * Kedua queue harus sejalan: keduanya fresh atau keduanya aktif.
     * Campuran (satu aktif, satu belum) hanya mungkin muncul dari penulisan
     * langsung ke struct -- API ini tidak pernah menghasilkannya. Menilainya
     * sebagai "fresh" akan membuang pesan yang masih tercatat, jadi tolak
     * tanpa mutasi. Pemeriksaan ini juga menutup celah `count != 0` yang dulu
     * hanya diperiksa ketika KEDUA queue aktif.
     */
    int rx_active = (q->rx_wq.magic == WOS_WAITQ_MAGIC);
    int tx_active = (q->tx_wq.magic == WOS_WAITQ_MAGIC);
    if (rx_active != tx_active) {
        IPC_RESTORE(flags);
        return 0;
    }

    /* Objek yang sudah aktif tidak boleh membuang pesan yang masih tersimpan. */
    if (rx_active && q->count != 0) {
        IPC_RESTORE(flags);
        return 0;
    }

    /* Setelah pre-flight, kedua init dijamin berhasil; kegagalan di sini
     * berarti kontrak internal bocor dan harus berhenti keras. */
    if (!wos_waitq_init(&q->rx_wq))
        ipc_corrupt("pre-flight rx_wq bocor");
    if (!wos_waitq_init(&q->tx_wq))
        ipc_corrupt("pre-flight tx_wq bocor");

    q->slots = slots;
    q->capacity = capacity;
    q->head = 0;
    q->tail = 0;
    q->count = 0;
    q->sent = 0;
    q->received = 0;
    q->waits_rx = 0;
    q->waits_tx = 0;

    IPC_RESTORE(flags);
    return 1;
}

/* ------------------------- helper commit (IF=0) ----------------------- */

/*
 * Satu-satunya jalur penulisan pesan ke ring. Prasyarat (dijamin pemanggil
 * di dalam critical section): state siap, ring valid, count < capacity,
 * msg->len <= WOS_IPC_PAYLOAD_MAX.
 */
static void ipc_put_locked(wos_ipc_t *q, const wos_msg_t *msg)
{
    wos_msg_t *slot = &q->slots[q->tail];
    slot->type = msg->type;
    slot->len = msg->len;
    if (msg->len > 0)
        memcpy(slot->data, msg->data, msg->len);

    q->tail++;
    if (q->tail == q->capacity)
        q->tail = 0;
    q->count++;
    q->sent = sat_add(q->sent);

    (void)task_wake_one(&q->rx_wq);
}

/*
 * Satu-satunya jalur pengambilan pesan dari ring. Prasyarat: state siap,
 * ring valid, count > 0.
 */
static void ipc_get_locked(wos_ipc_t *q, wos_msg_t *out)
{
    const wos_msg_t *slot = &q->slots[q->head];
    if (slot->len > WOS_IPC_PAYLOAD_MAX)
        ipc_corrupt("len pada slot rusak");

    out->type = slot->type;
    out->len = slot->len;
    if (slot->len > 0)
        memcpy(out->data, slot->data, slot->len);

    q->head++;
    if (q->head == q->capacity)
        q->head = 0;
    q->count--;
    q->received = sat_add(q->received);

    (void)task_wake_one(&q->tx_wq);
}

/* --------------------------- konteks task ----------------------------- */

/*
 * 1 = pemanggil adalah task RUNNING dengan IF=1, bukan ISR dan bukan
 * bootstrap. Blocking API hanya sah di konteks ini: bootstrap tidak punya
 * identitas task untuk ditautkan ke wait queue, dan ISR tidak boleh tidur.
 */
static int ipc_task_ctx(void)
{
    if (IPC_IN_ISR() || !IPC_IF_ENABLED())
        return 0;

    wos_task_id_t id = task_current_id();
    if (id == 0)
        return 0;

    wos_task_info_t info;
    if (!task_get_info(id, &info))
        return 0;
    return info.state == WOS_TASK_RUNNING;
}

/* Predikat wait queue: murni, O(1), dievaluasi dengan IF=0. */
static int ipc_has_space(void *arg)
{
    const wos_ipc_t *q = (const wos_ipc_t *)arg;
    return q->count < q->capacity;
}

static int ipc_has_msg(void *arg)
{
    const wos_ipc_t *q = (const wos_ipc_t *)arg;
    return q->count > 0;
}

/* ----------------------------- operasi ------------------------------- */

int wos_ipc_try_send(wos_ipc_t *q, const wos_msg_t *msg)
{
    if (q == 0 || msg == 0)
        return 0;

    uint64_t flags = IPC_SAVE();
    if (ipc_state(q) == IPC_ST_NONE) {
        IPC_RESTORE(flags);
        return 0;
    }
    ipc_validate_ring(q);

    uint32_t len = msg->len;
    if (len > WOS_IPC_PAYLOAD_MAX) {
        IPC_RESTORE(flags);
        return 0;
    }
    if (q->count == q->capacity) { /* penuh */
        IPC_RESTORE(flags);
        return 0;
    }

    ipc_put_locked(q, msg);
    IPC_RESTORE(flags);
    return 1;
}

int wos_ipc_try_receive(wos_ipc_t *q, wos_msg_t *out)
{
    if (q == 0 || out == 0)
        return 0;

    uint64_t flags = IPC_SAVE();
    if (ipc_state(q) == IPC_ST_NONE) {
        IPC_RESTORE(flags);
        return 0;
    }
    ipc_validate_ring(q);

    if (q->count == 0) { /* kosong */
        IPC_RESTORE(flags);
        return 0;
    }

    ipc_get_locked(q, out);
    IPC_RESTORE(flags);
    return 1;
}

/*
 * Blocking send. Task saja.
 *
 * 1 = pesan masuk antrean (langsung atau setelah menunggu).
 * 0 = argumen tidak sah, objek tidak siap, atau objek pensiun sehingga
 *     operasi tidak dapat ditunggu.
 *
 * `msg->len` divalidasi SEBELUM menunggu: pesan yang tidak sah tidak akan
 * pernah bisa diterima, jadi menunggu untuknya berarti menggantung selamanya.
 */
int wos_ipc_send(wos_ipc_t *q, const wos_msg_t *msg)
{
    if (q == 0 || msg == 0)
        return 0;
    if (msg->len > WOS_IPC_PAYLOAD_MAX)
        return 0;
    if (!ipc_task_ctx())
        return 0;

    for (;;) {
        uint64_t flags = IPC_SAVE();
        int st = ipc_state(q);
        if (st == IPC_ST_NONE) {
            IPC_RESTORE(flags);
            return 0;
        }
        ipc_validate_ring(q);

        if (q->count < q->capacity) { /* fast path / commit */
            ipc_put_locked(q, msg);
            IPC_RESTORE(flags);
            return 1;
        }
        /* Queue pensiun tidak dapat dibangunkan: jangan pernah menunggu. */
        if (st == IPC_ST_RETIRED) {
            IPC_RESTORE(flags);
            return 0;
        }

        q->waits_tx = sat_add(q->waits_tx);
        IPC_RESTORE(flags);

        /* Predikat dievaluasi di dalam CS yang sama dengan transisi BLOCKED;
         * wake berikutnya TIDAK dianggap sebagai penyerahan slot. */
        if (!task_wait_on(&q->tx_wq, ipc_has_space, q))
            return 0;
    }
}

/*
 * Blocking receive. Task saja.
 *
 * 1 = satu pesan disalin ke `out`.
 * 0 = argumen tidak sah, objek tidak siap, atau objek pensiun.
 */
int wos_ipc_receive(wos_ipc_t *q, wos_msg_t *out)
{
    if (q == 0 || out == 0)
        return 0;
    if (!ipc_task_ctx())
        return 0;

    for (;;) {
        uint64_t flags = IPC_SAVE();
        int st = ipc_state(q);
        if (st == IPC_ST_NONE) {
            IPC_RESTORE(flags);
            return 0;
        }
        ipc_validate_ring(q);

        if (q->count > 0) { /* fast path / commit */
            ipc_get_locked(q, out);
            IPC_RESTORE(flags);
            return 1;
        }
        if (st == IPC_ST_RETIRED) {
            IPC_RESTORE(flags);
            return 0;
        }

        q->waits_rx = sat_add(q->waits_rx);
        IPC_RESTORE(flags);

        if (!task_wait_on(&q->rx_wq, ipc_has_msg, q))
            return 0;
    }
}

/* ------------------------------ audit -------------------------------- */

int wos_ipc_audit(const wos_ipc_t *q)
{
    if (q == 0)
        return 1;
    if (IPC_IN_ISR())
        return WOS_IPC_AUDIT_CTX;

    uint64_t flags = IPC_SAVE();
    int err = 0;

    int st = ipc_state(q);
    if (st == IPC_ST_NONE)
        err = 1; /* belum siap / campuran / magic asing */
    else {
        err = ipc_ring_error(q);
        if (err == 0) {
            /* Setiap slot terisi harus memiliki len yang sah. */
            for (uint32_t i = 0; i < q->count; i++) {
                uint32_t idx = q->head + i;
                if (idx >= q->capacity)
                    idx -= q->capacity;
                if (q->slots[idx].len > WOS_IPC_PAYLOAD_MAX) {
                    err = 7;
                    break;
                }
            }
        }
    }
    IPC_RESTORE(flags);

    if (err != 0)
        return err;
    return (task_check_invariants() != 0) ? 8 : 0;
}

#ifndef WOS_HOST_TEST
/* --- demo/diagnostik: try_send dari ISR timer (N7.7.5.3) --- */

static wos_ipc_t *volatile g_demo_q;
static wos_msg_t g_demo_msg; /* salinan: ISR tidak menyentuh buffer pemanggil */
static volatile uint64_t g_demo_tick;
static volatile int g_demo_armed;
static volatile int g_demo_state;

void wos_ipc_demo_arm_isr_send(wos_ipc_t *q, const wos_msg_t *msg,
                               uint64_t tick)
{
    uint64_t flags = IPC_SAVE();
    if (q != 0 && msg != 0) {
        g_demo_q = q;
        g_demo_msg = *msg;
    } else {
        g_demo_q = 0;
    }
    g_demo_tick = tick ? tick : (timer_ticks() + 1u);
    g_demo_state = 0;
    g_demo_armed = (g_demo_q != 0);
    IPC_RESTORE(flags);
}

void wos_ipc_demo_isr_tick(void)
{
    if (!g_demo_armed)
        return;
    if (timer_ticks() < g_demo_tick)
        return;

    g_demo_armed = 0;
    /* try_send: O(1), tanpa alokasi, tanpa context switch, tanpa menunggu. */
    g_demo_state = wos_ipc_try_send(g_demo_q, &g_demo_msg) ? 1 : -1;
}

int wos_ipc_demo_isr_state(void)
{
    return g_demo_state;
}
#endif /* !WOS_HOST_TEST */
