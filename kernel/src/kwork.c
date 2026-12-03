/*
 * WowokOS Next - work queue kernel generik (N7.5f)
 *
 * Queue FIFO statis berkapasitas 64. Produsen boleh ISR; konsumen hanya
 * konteks kernel normal. Semua operasi queue memakai critical section
 * irq_save()/irq_restore(); callback TIDAK pernah dieksekusi di dalamnya.
 *
 * Modul ini murni terhadap perangkat: tidak menyentuh port I/O maupun MMIO,
 * sehingga dapat diuji di host (tests/test_kwork.c) dengan shim untuk
 * irq_save/irq_restore dan penanda konteks.
 */
#include "wos/kwork.h"
#include "wos/irq.h"
#include "wos/irq_dispatch.h"
#include "wos/string.h"
#include "wos/task.h"

#ifdef WOS_HOST_TEST
/* Shim disediakan tests/test_kwork.c supaya perilaku IF/konteks dapat diuji
 * tanpa instruksi privileged. */
extern uint64_t kwork_test_irq_save(void);
extern void kwork_test_irq_restore(uint64_t flags);
extern int kwork_test_in_interrupt(void);
extern int kwork_test_if_enabled(void);

#define KWORK_SAVE() kwork_test_irq_save()
#define KWORK_RESTORE(f) kwork_test_irq_restore(f)
#define KWORK_IN_ISR() kwork_test_in_interrupt()
#define KWORK_IF_ENABLED() kwork_test_if_enabled()
#else
#include "wos/io.h"

#define KWORK_SAVE() irq_save()
#define KWORK_RESTORE(f) irq_restore(f)
#define KWORK_IN_ISR() irq_in_interrupt_context()
#define KWORK_IF_ENABLED() irq_interrupts_enabled()
#endif

typedef struct {
    kwork_callback_t callback;
    void *context;
} kwork_entry_t;

static kwork_entry_t g_queue[KWORK_QUEUE_CAPACITY];
static uint32_t g_head;
static uint32_t g_tail;
static uint32_t g_count;

static int g_ready;
static int g_worker_active;

static uint64_t g_scheduled;
static uint64_t g_executed;
static uint64_t g_rejected_full;
static uint64_t g_rejected_invalid;
static uint64_t g_run_calls;
static uint64_t g_context_rejected;
static uint32_t g_high_watermark;

#ifdef WOS_HOST_TEST
/* Reset penuh untuk host test. Di build kernel fungsi ini tidak ada. */
void kwork_test_reset(void)
{
    memset(g_queue, 0, sizeof(g_queue));
    g_head = 0;
    g_tail = 0;
    g_count = 0;
    g_scheduled = 0;
    g_executed = 0;
    g_rejected_full = 0;
    g_rejected_invalid = 0;
    g_run_calls = 0;
    g_context_rejected = 0;
    g_high_watermark = 0;
    g_worker_active = 0;
    g_ready = 0;
}
#endif

int kwork_init(void)
{
    uint64_t flags = KWORK_SAVE();

    /* Inisialisasi satu kali. Panggilan ulang tidak boleh mengosongkan queue
     * atau mereset statistik: pekerjaan yang sudah diterima tidak boleh
     * hilang diam-diam. */
    if (g_ready) {
        KWORK_RESTORE(flags);
        return 1;
    }

    memset(g_queue, 0, sizeof(g_queue));
    g_head = 0;
    g_tail = 0;
    g_count = 0;
    g_scheduled = 0;
    g_executed = 0;
    g_rejected_full = 0;
    g_rejected_invalid = 0;
    g_run_calls = 0;
    g_context_rejected = 0;
    g_high_watermark = 0;
    g_worker_active = 0;
    g_ready = 1;

    KWORK_RESTORE(flags);
    return 1;
}

int kwork_schedule(kwork_callback_t callback, void *context)
{
    uint64_t flags = KWORK_SAVE();

    if (callback == 0 || !g_ready) {
        g_rejected_invalid++;
        KWORK_RESTORE(flags);
        return 0;
    }
    if (g_count == KWORK_QUEUE_CAPACITY) {
        g_rejected_full++;
        KWORK_RESTORE(flags);
        return 0;
    }

    g_queue[g_tail].callback = callback;
    g_queue[g_tail].context = context;
    g_tail = (g_tail + 1u) % KWORK_QUEUE_CAPACITY;
    g_count++;
    g_scheduled++;
    if (g_count > g_high_watermark)
        g_high_watermark = g_count;

    KWORK_RESTORE(flags);
    return 1;
}

uint32_t kwork_run(uint32_t budget)
{
    /* Konteks wajib normal: bukan di dalam dispatch interrupt, dan interrupt
     * global memang aktif. IF=0 saja bukan bukti konteks interrupt, tetapi
     * tetap ditolak karena callback tidak boleh berjalan dengan interrupt
     * mati. */
    if (KWORK_IN_ISR() || !KWORK_IF_ENABLED()) {
        uint64_t flags = KWORK_SAVE();
        g_context_rejected++;
        KWORK_RESTORE(flags);
        return 0;
    }
    /*
     * Konteks task juga ditolak. Worker hanya milik bootstrap/normal context:
     * bila sebuah task menjalankan callback dan callback itu memblokir (API
     * blocking tidak menolak konteks callback), frame kwork_run() ikut beku di
     * stack task dan g_worker_active tertinggal 1. Akibatnya worker utama
     * berhenti melayani pekerjaan yang dijadwalkan ISR sampai task tersebut
     * bangun. Ditolak sebelum queue, statistik eksekusi, atau status worker
     * disentuh.
     */
    if (task_current_id() != 0) {
        uint64_t flags = KWORK_SAVE();
        g_context_rejected++;
        KWORK_RESTORE(flags);
        return 0;
    }

    uint64_t flags = KWORK_SAVE();
    if (!g_ready) {
        KWORK_RESTORE(flags);
        return 0;
    }
    if (g_worker_active) {
        /* Pemanggilan rekursif dari dalam callback: ditolak tanpa menyentuh
         * state worker yang sedang berjalan. */
        g_context_rejected++;
        KWORK_RESTORE(flags);
        return 0;
    }

    /* Dihitung untuk SETIAP pemanggilan API, termasuk saat queue kosong. */
    g_run_calls++;

    /*
     * Jalur kosong (dan budget 0): satu critical section saja. Worker tidak
     * diaktifkan karena tidak ada yang akan dijalankan — worker dipanggil
     * setiap iterasi loop, jadi membalik state di sini hanya menambah
     * cli/popfq tanpa manfaat.
     */
    if (g_count == 0 || budget == 0) {
        KWORK_RESTORE(flags);
        return 0;
    }

    g_worker_active = 1;
    KWORK_RESTORE(flags);

    uint32_t done = 0;
    while (done < budget) {
        kwork_callback_t callback;
        void *context;

        flags = KWORK_SAVE();
        if (g_count == 0) {
            KWORK_RESTORE(flags);
            break;
        }
        callback = g_queue[g_head].callback;
        context = g_queue[g_head].context;
        g_queue[g_head].callback = 0;
        g_queue[g_head].context = 0;
        g_head = (g_head + 1u) % KWORK_QUEUE_CAPACITY;
        g_count--;
        /*
         * Dihitung di sini, bukan setelah callback: dengan begitu
         * `scheduled == executed + pending` berlaku pada SETIAP snapshot,
         * termasuk saat callback sedang berjalan.
         */
        g_executed++;
        KWORK_RESTORE(flags);

        /* Di luar critical section: callback boleh menjadwalkan kerja baru. */
        callback(context);
        done++;
    }

    flags = KWORK_SAVE();
    g_worker_active = 0;
    KWORK_RESTORE(flags);

    return done;
}

int kwork_in_callback(void)
{
    /* g_worker_active diset sebelum loop callback dan dibersihkan setelahnya;
     * hanya ada satu worker (single-core, tanpa preemption). */
    return g_worker_active ? 1 : 0;
}

int kwork_pending(void)
{
    uint64_t flags = KWORK_SAVE();
    int pending = (g_ready && g_count != 0) ? 1 : 0;
    KWORK_RESTORE(flags);
    return pending;
}

void kwork_get_stats(kwork_stats_t *stats)
{
    if (stats == 0)
        return;

    uint64_t flags = KWORK_SAVE();
    stats->scheduled = g_scheduled;
    stats->executed = g_executed;
    stats->rejected_full = g_rejected_full;
    stats->rejected_invalid = g_rejected_invalid;
    stats->run_calls = g_run_calls;
    stats->context_rejected = g_context_rejected;
    stats->pending = g_count;
    stats->high_watermark = g_high_watermark;
    KWORK_RESTORE(flags);
}
