/*
 * WowokOS Next - IPC bounded message queue (N7.7.5.2)
 *
 * Non-blocking saja: init, try_send, try_receive, audit. Blocking send dan
 * receive ditambahkan pada N7.7.5.3; integrasi ISR pada N7.7.5.4.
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

#define IPC_SAVE() task_test_irq_save()
#define IPC_RESTORE(f) task_test_irq_restore(f)
#define IPC_IN_ISR() task_test_in_interrupt()
#else
#include "wos/io.h"
#include "wos/irq.h"
#include "wos/irq_dispatch.h"
#include "wos/panic.h"

#define IPC_SAVE() irq_save()
#define IPC_RESTORE(f) irq_restore(f)
#define IPC_IN_ISR() irq_in_interrupt_context()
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

    wos_msg_t *slot = &q->slots[q->tail];
    slot->type = msg->type;
    slot->len = len;
    if (len > 0)
        memcpy(slot->data, msg->data, len);

    q->tail++;
    if (q->tail == q->capacity)
        q->tail = 0;
    q->count++;
    q->sent = sat_add(q->sent);

    (void)task_wake_one(&q->rx_wq);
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
    IPC_RESTORE(flags);
    return 1;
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
