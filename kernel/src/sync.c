/*
 * WowokOS Next - mutex dan counting semaphore (N7.7.3.2)
 *
 * Dibangun di atas wait queue N7.7.2 tanpa mengubahnya:
 *   - fast path: satu critical section (cli/popfq) untuk cek + klaim
 *   - jalur menunggu: task_wait_on() mengevaluasi predikat di dalam critical
 *     section yang sama dengan transisi BLOCKED
 *
 * Modul ini TIDAK menambah context switch, scheduler, atau mekanisme wake
 * baru. Semua aturan konteks mengikuti N7.7.2: block hanya dari task RUNNING
 * dengan IF=1, wake boleh dari mana saja.
 */
#include "wos/sync.h"

#include "wos/kwork.h"
#include "wos/task.h"

#ifdef WOS_HOST_TEST
extern uint64_t task_test_irq_save(void);
extern void task_test_irq_restore(uint64_t flags);
extern int task_test_in_interrupt(void);
extern int task_test_if_enabled(void);

#define SYNC_SAVE() task_test_irq_save()
#define SYNC_RESTORE(f) task_test_irq_restore(f)
#define SYNC_IN_ISR() task_test_in_interrupt()
#define SYNC_IF_ENABLED() task_test_if_enabled()
#else
#include "wos/io.h"
#include "wos/irq.h"
#include "wos/irq_dispatch.h"
#include "wos/timer.h"

#define SYNC_SAVE() irq_save()
#define SYNC_RESTORE(f) irq_restore(f)
#define SYNC_IN_ISR() irq_in_interrupt_context()
#define SYNC_IF_ENABLED() irq_interrupts_enabled()
#endif

/*
 * 1 = objek siap dipakai: queue aktif atau dipensiunkan (fast path tetap
 * boleh pada queue pensiun). 0 = belum diinisialisasi atau magic tidak
 * dikenal. Dipanggil dengan IF=0 supaya pembacaan magic tersinkronisasi
 * dengan wos_waitq_init().
 */
static int sync_obj_ready(const wos_waitq_t *wq)
{
    return wq->magic == WOS_WAITQ_MAGIC || wq->magic == WOS_WAITQ_DEAD;
}

/* Counter diagnostik saturasi: tidak pernah wrap, dan tidak pernah
 * memengaruhi ownership, token, wake-up, atau nilai balik API. */
static uint32_t sat_add(uint32_t v)
{
    return (v == 0xFFFFFFFFu) ? v : (v + 1u);
}

/* Saturasi penambahan n (dipakai untuk menghitung waiter yang dibangunkan). */
static uint32_t sat_add_n(uint32_t v, uint32_t n)
{
    return (v > (0xFFFFFFFFu - n)) ? 0xFFFFFFFFu : (v + n);
}

/*
 * ID task pemanggil yang benar-benar valid. task_current_id() saja tidak
 * cukup: nilainya dipakai sebagai owner, jadi harus dipastikan ID itu masih
 * menunjuk slot RUNNING yang hidup.
 */
static wos_task_id_t sync_current_task(void)
{
    wos_task_id_t id = task_current_id();
    if (id == 0)
        return 0;

    wos_task_info_t info;
    if (!task_get_info(id, &info))
        return 0;
    if (info.state != WOS_TASK_RUNNING)
        return 0;
    return id;
}

/* Konteks task yang sah untuk operasi blocking/ownership. */
static int sync_task_ctx(void)
{
    if (SYNC_IN_ISR() || !SYNC_IF_ENABLED())
        return 0;
    return sync_current_task() != 0;
}

/* ------------------------------- mutex ------------------------------- */

static int mutex_free(void *arg)
{
    return ((const wos_mutex_t *)arg)->owner == 0;
}

int wos_mutex_init(wos_mutex_t *mutex)
{
    if (mutex == 0)
        return 0;
    /* Init mengubah state objek: tidak sah dari callback yang berjalan di
     * tengah worker, dan tidak perlu dari ISR. */
    if (SYNC_IN_ISR() || kwork_in_callback())
        return 0;

    uint64_t flags = SYNC_SAVE();
    int fresh = (mutex->wq.magic == 0);
    /* Re-init hanya bila objek tidak sedang dipakai: jangan membuang owner
     * atau waiter yang masih aktif. */
    if (!fresh && (mutex->owner != 0 || mutex->wq.count != 0)) {
        SYNC_RESTORE(flags);
        return 0;
    }

    int ok = wos_waitq_init(&mutex->wq);
    if (ok) {
        mutex->owner = 0;
        mutex->acquisitions = 0;
        mutex->contentions = 0;
    }
    SYNC_RESTORE(flags);
    return ok;
}

int wos_mutex_try_lock(wos_mutex_t *mutex)
{
    if (mutex == 0 || !sync_task_ctx())
        return 0;

    wos_task_id_t me = sync_current_task();
    if (me == 0)
        return 0;

    uint64_t flags = SYNC_SAVE();
    if (!sync_obj_ready(&mutex->wq)) { /* objek belum diinisialisasi */
        SYNC_RESTORE(flags);
        return 0;
    }
    if (mutex->owner == me) { /* self-lock: tolak, jangan blokir */
        SYNC_RESTORE(flags);
        return 0;
    }
    if (mutex->owner != 0) {
        SYNC_RESTORE(flags);
        return 0;
    }
    mutex->owner = me;
    mutex->acquisitions++;
    SYNC_RESTORE(flags);
    return 1;
}

int wos_mutex_lock(wos_mutex_t *mutex)
{
    if (mutex == 0 || !sync_task_ctx())
        return 0;

    wos_task_id_t me = sync_current_task();
    if (me == 0)
        return 0;

    int counted = 0;
    for (;;) {
        uint64_t flags = SYNC_SAVE();
        if (!sync_obj_ready(&mutex->wq)) {
            SYNC_RESTORE(flags);
            return 0;
        }
        if (mutex->owner == me) { /* self-lock: gagal tanpa menunggu */
            SYNC_RESTORE(flags);
            return 0;
        }
        if (mutex->owner == 0) {
            mutex->owner = me;
            mutex->acquisitions = sat_add(mutex->acquisitions);
            SYNC_RESTORE(flags);
            return 1;
        }
        if (!counted) {
            mutex->contentions = sat_add(mutex->contentions);
            counted = 1;
        }
        SYNC_RESTORE(flags);

        /* Predikat dievaluasi di dalam CS yang sama dengan transisi BLOCKED. */
        if (!task_wait_on(&mutex->wq, mutex_free, mutex))
            return 0; /* queue pensiun / konteks berubah: tidak pernah menunggu */

        /* Kembali dengan predikat benar di dalam CS. Klaim segera; tidak ada
         * task lain yang dapat berjalan di antara keduanya. */
        flags = SYNC_SAVE();
        if (mutex->owner == 0) {
            mutex->owner = me;
            mutex->acquisitions = sat_add(mutex->acquisitions);
            SYNC_RESTORE(flags);
            return 1;
        }
        SYNC_RESTORE(flags); /* defensif: ulangi */
    }
}

int wos_mutex_unlock(wos_mutex_t *mutex)
{
    if (mutex == 0 || !sync_task_ctx())
        return 0;

    wos_task_id_t me = sync_current_task();
    if (me == 0)
        return 0;

    uint64_t flags = SYNC_SAVE();
    if (!sync_obj_ready(&mutex->wq)) {
        SYNC_RESTORE(flags);
        return 0;
    }
    if (mutex->owner != me) { /* bukan owner, termasuk double unlock */
        SYNC_RESTORE(flags);
        return 0;
    }
    mutex->owner = 0;
    /* Bangunkan satu waiter; tanpa handoff, ia bersaing lagi. */
    (void)task_wake_one(&mutex->wq);
    SYNC_RESTORE(flags);
    return 1;
}

/* ---------------------------- semaphore ------------------------------ */

static int sem_has_token(void *arg)
{
    return ((const wos_sem_t *)arg)->count > 0;
}

int wos_sem_init(wos_sem_t *sem, uint32_t initial, uint32_t max)
{
    if (sem == 0 || max == 0 || initial > max)
        return 0;
    if (SYNC_IN_ISR() || kwork_in_callback())
        return 0;

    uint64_t flags = SYNC_SAVE();
    int fresh = (sem->wq.magic == 0);
    /* Jangan membuang token atau waiter yang masih aktif. */
    if (!fresh && (sem->count != 0 || sem->wq.count != 0)) {
        SYNC_RESTORE(flags);
        return 0;
    }

    int ok = wos_waitq_init(&sem->wq);
    if (ok) {
        sem->count = initial;
        sem->max = max;
        sem->posts = 0;
        sem->waits = 0;
        sem->overflows = 0;
    }
    SYNC_RESTORE(flags);
    return ok;
}

int wos_sem_try_wait(wos_sem_t *sem)
{
    if (sem == 0 || !sync_task_ctx())
        return 0;

    uint64_t flags = SYNC_SAVE();
    if (!sync_obj_ready(&sem->wq)) {
        SYNC_RESTORE(flags);
        return 0;
    }
    if (sem->count == 0) {
        SYNC_RESTORE(flags);
        return 0;
    }
    sem->count--;
    sem->waits = sat_add(sem->waits);
    SYNC_RESTORE(flags);
    return 1;
}

int wos_sem_wait(wos_sem_t *sem)
{
    if (sem == 0 || !sync_task_ctx())
        return 0;

    for (;;) {
        uint64_t flags = SYNC_SAVE();
        if (!sync_obj_ready(&sem->wq)) {
            SYNC_RESTORE(flags);
            return 0;
        }
        if (sem->count > 0) { /* fast path: tanpa wait queue */
            sem->count--;
            sem->waits = sat_add(sem->waits);
            SYNC_RESTORE(flags);
            return 1;
        }
        SYNC_RESTORE(flags);

        if (!task_wait_on(&sem->wq, sem_has_token, sem))
            return 0;

        flags = SYNC_SAVE();
        if (sem->count == 0) { /* defensif: token diambil pihak lain */
            SYNC_RESTORE(flags);
            continue;
        }
        sem->count--;
        sem->waits = sat_add(sem->waits);
        SYNC_RESTORE(flags);
        return 1;
    }
}

int wos_sem_post(wos_sem_t *sem)
{
    if (sem == 0)
        return 0;

    uint64_t flags = SYNC_SAVE();
    if (!sync_obj_ready(&sem->wq)) {
        SYNC_RESTORE(flags);
        return 0;
    }
    if (sem->count >= sem->max) {
        sem->overflows = sat_add(sem->overflows);
        SYNC_RESTORE(flags);
        return 0;
    }
    sem->count++;
    sem->posts = sat_add(sem->posts);
    /* Setiap post yang berhasil membangunkan satu waiter, bukan hanya pada
     * transisi 0->1: dua post sebelum waiter pertama berjalan harus tetap
     * membangunkan dua waiter. */
    (void)task_wake_one(&sem->wq);
    SYNC_RESTORE(flags);
    return 1;
}

/* --------------------------- diagnostik ------------------------------ */

int wos_mutex_audit(const wos_mutex_t *mutex)
{
    if (mutex == 0)
        return 1;
    /* task_check_invariants() memindai 32 slot dengan interrupt mati dan
     * didokumentasikan tidak untuk ISR. Audit adalah diagnostik best-effort,
     * bukan snapshot atomik: bagian owner dibaca di dalam satu CS, bagian
     * queue diperiksa setelahnya. */
    if (SYNC_IN_ISR())
        return WOS_SYNC_AUDIT_CTX;

    uint64_t flags = SYNC_SAVE();
    int err = 0;
    if (mutex->owner != 0) {
        wos_task_info_t info;
        if (!task_get_info(mutex->owner, &info))
            err = 1; /* owner basi: mutex terkunci permanen */
        else if (info.state == WOS_TASK_UNUSED)
            err = 1;
    }
    SYNC_RESTORE(flags);

    if (err != 0)
        return err;
    return (task_check_invariants() != 0) ? 2 : 0;
}

int wos_sem_audit(const wos_sem_t *sem)
{
    if (sem == 0)
        return 1;
    if (SYNC_IN_ISR())
        return WOS_SYNC_AUDIT_CTX;

    uint64_t flags = SYNC_SAVE();
    int err = 0;
    if (sem->count > sem->max)
        err = 1;
    else if (sem->max == 0)
        err = 2; /* belum diinisialisasi atau rusak */
    SYNC_RESTORE(flags);

    if (err != 0)
        return err;
    return (task_check_invariants() != 0) ? 3 : 0;
}

/* --------------------------- manual-reset event ----------------------- */

static int event_is_set(void *arg)
{
    return ((const wos_event_t *)arg)->signaled != 0;
}

int wos_event_init(wos_event_t *ev)
{
    if (ev == 0)
        return 0;
    if (SYNC_IN_ISR() || kwork_in_callback())
        return 0;

    uint64_t flags = SYNC_SAVE();
    int fresh = (ev->wq.magic == 0);
    /* Jangan membuang level atau waiter yang masih aktif. */
    if (!fresh && (ev->signaled != 0 || ev->wq.count != 0)) {
        SYNC_RESTORE(flags);
        return 0;
    }

    int ok = wos_waitq_init(&ev->wq);
    if (ok) {
        ev->signaled = 0;
        ev->signals = 0;
        ev->resets = 0;
        ev->wakes = 0;
    }
    SYNC_RESTORE(flags);
    return ok;
}

int wos_event_signal(wos_event_t *ev)
{
    if (ev == 0)
        return 0;

    uint64_t flags = SYNC_SAVE();
    if (!sync_obj_ready(&ev->wq)) {
        SYNC_RESTORE(flags);
        return 0;
    }
    ev->signaled = 1;
    ev->signals = sat_add(ev->signals);
    /* Selalu wake-all, bukan hanya pada transisi 0->1: dua signal sebelum
     * waiter pertama berjalan tidak boleh meninggalkan waiter kedua tidur. */
    int n = task_wake_all(&ev->wq);
    if (n > 0)
        ev->wakes = sat_add_n(ev->wakes, (uint32_t)n);
    SYNC_RESTORE(flags);
    return 1;
}

int wos_event_reset(wos_event_t *ev)
{
    if (ev == 0)
        return 0;

    uint64_t flags = SYNC_SAVE();
    if (!sync_obj_ready(&ev->wq)) {
        SYNC_RESTORE(flags);
        return 0;
    }
    ev->signaled = 0;
    ev->resets = sat_add(ev->resets);
    /* Tidak membangunkan siapa pun: waiter tetap menunggu level berikutnya. */
    SYNC_RESTORE(flags);
    return 1;
}

int wos_event_try_wait(wos_event_t *ev)
{
    if (ev == 0 || !sync_task_ctx())
        return 0;

    uint64_t flags = SYNC_SAVE();
    if (!sync_obj_ready(&ev->wq)) {
        SYNC_RESTORE(flags);
        return 0;
    }
    int set = (ev->signaled != 0);
    SYNC_RESTORE(flags);
    return set; /* manual-reset: tidak mengonsumsi level */
}

int wos_event_wait(wos_event_t *ev)
{
    if (ev == 0 || !sync_task_ctx())
        return 0;

    /* Tolak objek belum diinisialisasi sebelum menyentuh wait queue. */
    uint64_t flags = SYNC_SAVE();
    int ready = sync_obj_ready(&ev->wq);
    SYNC_RESTORE(flags);
    if (!ready)
        return 0;

    /* Predikat dievaluasi ulang setelah resume (level-triggered). */
    return task_wait_on(&ev->wq, event_is_set, ev);
}

int wos_event_audit(const wos_event_t *ev)
{
    if (ev == 0)
        return 1;
    if (SYNC_IN_ISR())
        return WOS_SYNC_AUDIT_CTX;

    uint64_t flags = SYNC_SAVE();
    int err = 0;
    if (!sync_obj_ready(&ev->wq))
        err = 4; /* belum diinisialisasi / magic tidak dikenal: bukan "sehat" */
    else if (ev->signaled > 1)
        err = 1; /* level bukan boolean */
    else if (ev->signaled != 0 && ev->wq.count != 0)
        err = 2; /* level menyala tetapi masih ada waiter tertaut */
    SYNC_RESTORE(flags);

    if (err != 0)
        return err;
    return (task_check_invariants() != 0) ? 3 : 0;
}

#ifndef WOS_HOST_TEST
/* --- demo/diagnostik: signal dari ISR timer --- */

static wos_event_t *volatile g_demo_ev;
static volatile uint64_t g_demo_ev_tick;
static volatile int g_demo_ev_armed;
static volatile int g_demo_ev_state;

void wos_event_demo_arm_isr_signal(wos_event_t *ev, uint64_t tick)
{
    uint64_t flags = SYNC_SAVE();
    g_demo_ev = ev;
    g_demo_ev_tick = tick ? tick : (timer_ticks() + 1);
    g_demo_ev_state = 0;
    g_demo_ev_armed = 1;
    SYNC_RESTORE(flags);
}

void wos_event_demo_isr_tick(void)
{
    if (!g_demo_ev_armed)
        return;
    if (timer_ticks() < g_demo_ev_tick)
        return;

    g_demo_ev_armed = 0;
    /* Hanya set level + wake: tidak ada context switch di ISR. */
    g_demo_ev_state = wos_event_signal(g_demo_ev) ? 1 : -1;
}

int wos_event_demo_isr_state(void)
{
    return g_demo_ev_state;
}
#endif /* !WOS_HOST_TEST */

#ifndef WOS_HOST_TEST
/* --- demo/diagnostik: post dari ISR timer --- */

static wos_sem_t *volatile g_demo_sem;
static volatile uint64_t g_demo_tick;
static volatile int g_demo_armed;
static volatile int g_demo_state;

void wos_sem_demo_arm_isr_post(wos_sem_t *sem, uint64_t tick)
{
    uint64_t flags = SYNC_SAVE();
    g_demo_sem = sem;
    g_demo_tick = tick ? tick : (timer_ticks() + 1);
    g_demo_state = 0;
    g_demo_armed = 1;
    SYNC_RESTORE(flags);
}

void wos_sem_demo_isr_tick(void)
{
    if (!g_demo_armed)
        return;
    if (timer_ticks() < g_demo_tick)
        return;

    g_demo_armed = 0;
    /* Hanya menambah token + wake: tidak ada context switch di ISR. */
    g_demo_state = wos_sem_post(g_demo_sem) ? 1 : -1;
}

int wos_sem_demo_isr_state(void)
{
    return g_demo_state;
}
#endif /* !WOS_HOST_TEST */
