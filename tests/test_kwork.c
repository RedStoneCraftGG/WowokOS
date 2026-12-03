/*
 * WowokOS Next - unit test work queue kernel (N7.5f)
 *
 * Menguji queue FIFO statis: kapasitas, overflow, budget, reentrant
 * scheduling, penolakan worker rekursif, penolakan konteks, statistik,
 * high watermark, burst, dan beban berkelanjutan.
 *
 * irq_save/irq_restore dan penanda konteks disediakan sebagai shim karena
 * instruksi privileged tidak dapat dijalankan di host.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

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

/* ---------------- shim irq_save/irq_restore + konteks ---------------- */

static int g_test_in_isr;

/*
 * Simulasi RFLAGS.IF yang sebenarnya: save menyimpan kondisi saat ini lalu
 * memaksa IF=0, restore memulihkan IF dari flags yang disimpan. Dengan ini
 * pengujian membuktikan PERUBAHAN state, bukan hanya jumlah pemanggilan.
 */
static int g_test_if = 1;
static int g_test_depth;     /* kedalaman critical section bersarang */
static int g_test_max_depth;
static int g_test_underflow; /* restore tanpa save */
static uint32_t g_test_saves;
static uint32_t g_test_restores;

/*
 * Binary ini hanya menautkan kwork.c dan tidak pernah menjalankan task, jadi
 * model konteksnya selalu bootstrap: tidak ada slot RUNNING. Uji konteks task
 * yang sebenarnya ada di tests/test_kwork_task.c (menautkan task.c).
 */
wos_task_id_t task_current_id(void) { return 0; }

uint64_t kwork_test_irq_save(void)
{
    uint64_t flags = (uint64_t)(g_test_if & 1);
    g_test_saves++;
    g_test_if = 0;
    g_test_depth++;
    if (g_test_depth > g_test_max_depth)
        g_test_max_depth = g_test_depth;
    return flags;
}

void kwork_test_irq_restore(uint64_t flags)
{
    g_test_restores++;
    if (g_test_depth <= 0)
        g_test_underflow++;
    else
        g_test_depth--;
    /* Sama seperti popfq: IF mengikuti nilai yang disimpan, bukan selalu 1. */
    g_test_if = (int)(flags & 1u);
}

int kwork_test_in_interrupt(void)
{
    return g_test_in_isr;
}

int kwork_test_if_enabled(void)
{
    return g_test_if;
}

static void test_env_reset(void)
{
    g_test_in_isr = 0;
    g_test_if = 1;
    g_test_depth = 0;
    g_test_max_depth = 0;
    g_test_underflow = 0;
    g_test_saves = 0;
    g_test_restores = 0;
}

/* Semua critical section tertutup dan tidak ada restore berlebih. */
static int sections_balanced(void)
{
    return g_test_saves == g_test_restores && g_test_depth == 0 && g_test_underflow == 0;
}

/* Reset penuh state queue: HANYA tersedia untuk host test (bukan API kernel).
 * Diperlukan karena kwork_init() sekarang inisialisasi satu kali. */
static void fresh(void)
{
    test_env_reset();
    kwork_test_reset();
    kwork_init();
}

/* ---------------------------- helpers -------------------------------- */

#define TRACE_MAX 512
static int g_trace[TRACE_MAX];
static int g_trace_n;

static void trace_reset(void)
{
    g_trace_n = 0;
}

static void trace_push(int v)
{
    if (g_trace_n < TRACE_MAX)
        g_trace[g_trace_n++] = v;
}

static void cb_record(void *ctx)
{
    trace_push((int)(intptr_t)ctx);
}

static void cb_c(void *ctx);

static void cb_a(void *ctx)
{
    (void)ctx;
    trace_push(1);
    /* Reentrant scheduling: harus aman, tidak boleh dijalankan sekarang. */
    CHECK_EQ(kwork_schedule(cb_c, (void *)(intptr_t)3), 1);
}

static void cb_b(void *ctx)
{
    (void)ctx;
    trace_push(2);
}

static void cb_c(void *ctx)
{
    trace_push((int)(intptr_t)ctx);
}

static uint32_t g_nested_result = 99;
static int g_nested_calls;

static void cb_recursive_run(void *ctx)
{
    (void)ctx;
    g_nested_calls++;
    g_nested_result = kwork_run(1);
    trace_push(9);
}

static int g_snapshot_consistent;

/* Snapshot diambil DARI DALAM callback: identitas harus tetap berlaku. */
static void cb_snapshot(void *ctx)
{
    (void)ctx;
    kwork_stats_t st;
    kwork_get_stats(&st);
    if (st.scheduled == st.executed + st.pending)
        g_snapshot_consistent++;
}

static int g_self_schedule_left;

static void cb_self_schedule(void *ctx)
{
    (void)ctx;
    trace_push(7);
    if (g_self_schedule_left > 0) {
        g_self_schedule_left--;
        CHECK_EQ(kwork_schedule(cb_self_schedule, 0), 1);
    }
}

/* ------------------------------ tests -------------------------------- */

static void test_init(void)
{
    printf("[WK01 inisialisasi]\n");
    test_env_reset();
    memset(g_trace, 0, sizeof(g_trace));

    CHECK_EQ(kwork_init(), 1);
    CHECK_EQ(kwork_pending(), 0);

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.scheduled, 0);
    CHECK_EQ(st.executed, 0);
    CHECK_EQ(st.rejected_full, 0);
    CHECK_EQ(st.rejected_invalid, 0);
    CHECK_EQ(st.run_calls, 0);
    CHECK_EQ(st.context_rejected, 0);
    CHECK_EQ(st.pending, 0);
    CHECK_EQ(st.high_watermark, 0);

    /* NULL aman */
    kwork_get_stats(0);
    CHECK(1);

    /* queue kosong: worker tidak mengeksekusi apa pun */
    CHECK_EQ(kwork_run(8), 0);
}

static void test_basic_enqueue(void)
{
    printf("[WK02 enqueue dasar]\n");
    fresh();
    trace_reset();

    CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)11), 1);
    CHECK_EQ(kwork_pending(), 1);

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.scheduled, 1);
    CHECK_EQ(st.executed, 0);
    CHECK_EQ(st.pending, 1);
    CHECK_EQ(st.high_watermark, 1);
}

static void test_null_callback(void)
{
    printf("[WK06 callback NULL ditolak]\n");
    fresh();

    CHECK_EQ(kwork_schedule(0, (void *)(intptr_t)1), 0);
    CHECK_EQ(kwork_pending(), 0);

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.rejected_invalid, 1);
    CHECK_EQ(st.scheduled, 0);
    CHECK_EQ(st.pending, 0);
}

static void test_fifo(void)
{
    printf("[WK03 FIFO]\n");
    fresh();
    trace_reset();

    CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)1), 1);
    CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)2), 1);
    CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)3), 1);

    CHECK_EQ(kwork_run(8), 3);
    CHECK_EQ(g_trace_n, 3);
    CHECK_EQ(g_trace[0], 1);
    CHECK_EQ(g_trace[1], 2);
    CHECK_EQ(g_trace[2], 3);
}

static void test_capacity(void)
{
    printf("[WK04 kapasitas penuh]\n");
    fresh();
    trace_reset();

    int ok = 0;
    for (int i = 0; i < KWORK_QUEUE_CAPACITY; i++)
        ok += kwork_schedule(cb_record, (void *)(intptr_t)i);
    CHECK_EQ(ok, KWORK_QUEUE_CAPACITY);

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.pending, KWORK_QUEUE_CAPACITY);
    CHECK_EQ(st.high_watermark, KWORK_QUEUE_CAPACITY);
    CHECK_EQ(st.scheduled, KWORK_QUEUE_CAPACITY);
    CHECK_EQ(st.rejected_full, 0);
}

static void test_overflow(void)
{
    printf("[WK05 overflow 64+1]\n");
    fresh();
    trace_reset();

    for (int i = 0; i < KWORK_QUEUE_CAPACITY; i++)
        CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)i), 1);

    /* Entri ke-65 ditolak, bukan menimpa entri lama. */
    CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)999), 0);

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.rejected_full, 1);
    CHECK_EQ(st.pending, KWORK_QUEUE_CAPACITY);
    CHECK_EQ(st.scheduled, KWORK_QUEUE_CAPACITY);

    /* Seluruh 64 entri asli utuh dan tereksekusi tepat sekali, berurutan. */
    CHECK_EQ(kwork_run(KWORK_QUEUE_CAPACITY), KWORK_QUEUE_CAPACITY);
    CHECK_EQ(g_trace_n, KWORK_QUEUE_CAPACITY);
    int all_ok = 1;
    for (int i = 0; i < KWORK_QUEUE_CAPACITY; i++) {
        if (g_trace[i] != i)
            all_ok = 0;
    }
    CHECK_EQ(all_ok, 1);

    kwork_get_stats(&st);
    CHECK_EQ(st.executed, KWORK_QUEUE_CAPACITY);
    CHECK_EQ(st.pending, 0);
    CHECK_EQ(kwork_pending(), 0);
}

static void test_budget(void)
{
    printf("[WK07 budget 0/1/8/lebih]\n");
    fresh();
    trace_reset();

    for (int i = 0; i < 5; i++)
        CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)i), 1);

    CHECK_EQ(kwork_run(0), 0);
    CHECK_EQ(g_trace_n, 0);
    CHECK_EQ(kwork_pending(), 1);

    CHECK_EQ(kwork_run(1), 1);
    CHECK_EQ(g_trace_n, 1);
    CHECK_EQ(g_trace[0], 0);

    CHECK_EQ(kwork_run(KWORK_DEFAULT_BUDGET), 4);
    CHECK_EQ(g_trace_n, 5);

    /* budget melebihi isi queue */
    CHECK_EQ(kwork_run(100), 0);
}

static void test_reentrant_schedule(void)
{
    printf("[WK08 callback menjadwalkan kerja baru]\n");
    fresh();
    trace_reset();

    CHECK_EQ(kwork_schedule(cb_a, 0), 1);
    CHECK_EQ(kwork_schedule(cb_b, 0), 1);

    /* A -> B -> C, dengan C masuk dari dalam callback A. */
    CHECK_EQ(kwork_run(8), 3);
    CHECK_EQ(g_trace_n, 3);
    CHECK_EQ(g_trace[0], 1);
    CHECK_EQ(g_trace[1], 2);
    CHECK_EQ(g_trace[2], 3);

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.scheduled, 3);
    CHECK_EQ(st.executed, 3);
    CHECK_EQ(st.pending, 0);
    CHECK_EQ(st.rejected_full, 0);
}

static void test_recursive_run(void)
{
    printf("[worker rekursif ditolak]\n");
    fresh();
    trace_reset();

    g_nested_result = 99;
    g_nested_calls = 0;

    CHECK_EQ(kwork_schedule(cb_recursive_run, 0), 1);
    CHECK_EQ(kwork_schedule(cb_b, 0), 1);

    CHECK_EQ(kwork_run(8), 2);
    CHECK_EQ(g_nested_calls, 1);
    CHECK_EQ(g_nested_result, 0); /* panggilan rekursif ditolak */
    CHECK_EQ(g_trace_n, 2);
    CHECK_EQ(g_trace[0], 9);
    CHECK_EQ(g_trace[1], 2);

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.context_rejected, 1);
    CHECK_EQ(st.run_calls, 1); /* percobaan rekursif tidak dihitung sebagai run */
    CHECK_EQ(st.executed, 2);

    /* State worker tidak rusak: pemanggilan berikutnya tetap bekerja. */
    CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)5), 1);
    CHECK_EQ(kwork_run(8), 1);
    CHECK_EQ(g_trace[2], 5);

    kwork_get_stats(&st);
    CHECK_EQ(st.run_calls, 2);
}

static void test_context_rejected(void)
{
    printf("[WK09 konteks interrupt ditolak]\n");
    fresh();
    trace_reset();

    CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)1), 1);

    g_test_in_isr = 1;
    CHECK_EQ(kwork_run(8), 0);
    g_test_in_isr = 0;
    CHECK_EQ(g_trace_n, 0);
    CHECK_EQ(kwork_pending(), 1);

    /* IF=0 juga ditolak walau bukan konteks interrupt */
    g_test_if = 0;
    CHECK_EQ(kwork_run(8), 0);
    g_test_if = 1;
    CHECK_EQ(g_trace_n, 0);

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.context_rejected, 2);
    CHECK_EQ(st.executed, 0);

    /* Setelah konteks normal, pekerjaan tetap dapat dijalankan. */
    CHECK_EQ(kwork_run(8), 1);
    CHECK_EQ(g_trace_n, 1);
}

static void test_if_preservation(void)
{
    printf("[WK10 IF dipertahankan pada semua jalur]\n");
    fresh();

    /* --- shim itu sendiri: nested save/restore mengikuti urutan --- */
    test_env_reset();
    uint64_t outer = kwork_test_irq_save(); /* IF 1 -> 0 */
    CHECK_EQ(outer, 1);
    CHECK_EQ(g_test_if, 0);
    uint64_t inner = kwork_test_irq_save(); /* IF 0 -> 0 */
    CHECK_EQ(inner, 0);
    CHECK_EQ(g_test_if, 0);
    CHECK_EQ(g_test_max_depth, 2);
    kwork_test_irq_restore(inner);
    CHECK_EQ(g_test_if, 0); /* dalam masih IF=0 */
    kwork_test_irq_restore(outer);
    CHECK_EQ(g_test_if, 1); /* kembali ke kondisi awal */
    CHECK_EQ(g_test_depth, 0);

    /* --- IF awal 1: semua jalur keluar harus kembali 1 --- */
    test_env_reset();
    CHECK_EQ(kwork_schedule(cb_record, 0), 1);
    CHECK_EQ(g_test_if, 1);
    CHECK_EQ(sections_balanced(), 1);
    CHECK_EQ(g_test_max_depth, 1);

    test_env_reset();
    (void)kwork_pending();
    CHECK_EQ(g_test_if, 1);
    CHECK_EQ(sections_balanced(), 1);

    test_env_reset();
    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(g_test_if, 1);
    CHECK_EQ(sections_balanced(), 1);

    /* callback invalid */
    test_env_reset();
    CHECK_EQ(kwork_schedule(0, 0), 0);
    CHECK_EQ(g_test_if, 1);
    CHECK_EQ(sections_balanced(), 1);

    /* queue penuh */
    fresh();
    for (int i = 0; i < KWORK_QUEUE_CAPACITY; i++)
        (void)kwork_schedule(cb_record, 0);
    test_env_reset();
    CHECK_EQ(kwork_schedule(cb_record, 0), 0);
    CHECK_EQ(g_test_if, 1);
    CHECK_EQ(sections_balanced(), 1);

    /* queue kosong */
    fresh();
    test_env_reset();
    CHECK_EQ(kwork_run(8), 0);
    CHECK_EQ(g_test_if, 1);
    CHECK_EQ(sections_balanced(), 1);

    /* worker dengan pekerjaan */
    fresh();
    (void)kwork_schedule(cb_record, 0);
    test_env_reset();
    CHECK_EQ(kwork_run(8), 1);
    CHECK_EQ(g_test_if, 1);
    CHECK_EQ(sections_balanced(), 1);

    /* --- IF awal 0: tetap 0 setelah setiap jalur --- */
    fresh();
    test_env_reset();
    g_test_if = 0;

    CHECK_EQ(kwork_schedule(cb_record, 0), 1);
    CHECK_EQ(g_test_if, 0);
    CHECK_EQ(sections_balanced(), 1);

    CHECK_EQ(kwork_pending(), 1);
    CHECK_EQ(g_test_if, 0);

    kwork_get_stats(&st);
    CHECK_EQ(g_test_if, 0);

    /* run ditolak saat IF=0, dan IF tidak boleh berubah */
    CHECK_EQ(kwork_run(8), 0);
    CHECK_EQ(g_test_if, 0);
    CHECK_EQ(sections_balanced(), 1);

    /* pekerjaan tetap utuh; setelah IF dipulihkan, worker menjalankannya */
    g_test_if = 1;
    CHECK_EQ(kwork_run(8), 1);
    CHECK_EQ(g_test_if, 1);
}

static void test_empty_path_sections(void)
{
    printf("[jalur kosong: satu critical section]\n");
    fresh();
    trace_reset();
    test_env_reset();

    CHECK_EQ(kwork_run(8), 0);
    /* Satu-satunya critical section: pemeriksaan queue. Tidak ada
     * cli/popfq tambahan untuk mengaktifkan lalu menonaktifkan worker. */
    CHECK_EQ(g_test_saves, 1);
    CHECK_EQ(g_test_restores, 1);
    CHECK_EQ(g_test_if, 1);
    CHECK_EQ(g_test_max_depth, 1);

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.run_calls, 1); /* tetap dihitung walau queue kosong */
    CHECK_EQ(st.executed, 0);

    /* worker_active tidak tertinggal aktif: pekerjaan berikutnya tetap jalan */
    CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)42), 1);
    CHECK_EQ(kwork_run(8), 1);
    CHECK_EQ(g_trace_n, 1);
    CHECK_EQ(g_trace[0], 42);
    CHECK_EQ(g_test_if, 1);

    /* budget 0 dengan queue berisi: juga satu critical section, tanpa
     * mengaktifkan worker dan tanpa mengambil entri. */
    fresh();
    trace_reset();
    (void)kwork_schedule(cb_record, (void *)(intptr_t)7);
    test_env_reset();
    CHECK_EQ(kwork_run(0), 0);
    CHECK_EQ(g_test_saves, 1);
    CHECK_EQ(kwork_pending(), 1);
    CHECK_EQ(g_trace_n, 0);
    CHECK_EQ(g_test_if, 1);
}

static void test_init_idempotent(void)
{
    printf("[kwork_init idempoten: pekerjaan tidak dihapus]\n");
    fresh();
    trace_reset();

    CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)1), 1);
    CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)2), 1);

    kwork_stats_t before;
    kwork_get_stats(&before);

    /* Panggilan ulang tidak boleh mengosongkan queue atau mereset statistik. */
    CHECK_EQ(kwork_init(), 1);
    CHECK_EQ(kwork_pending(), 1);

    kwork_stats_t after;
    kwork_get_stats(&after);
    CHECK_EQ(after.pending, before.pending);
    CHECK_EQ(after.scheduled, before.scheduled);
    CHECK_EQ(after.high_watermark, before.high_watermark);

    /* Kedua pekerjaan awal tetap dieksekusi tepat sekali, berurutan. */
    CHECK_EQ(kwork_run(8), 2);
    CHECK_EQ(g_trace_n, 2);
    CHECK_EQ(g_trace[0], 1);
    CHECK_EQ(g_trace[1], 2);

    kwork_get_stats(&after);
    CHECK_EQ(after.executed, 2);
    CHECK_EQ(after.pending, 0);

    /* Panggilan ulang saat queue kosong juga tidak mereset statistik. */
    CHECK_EQ(kwork_init(), 1);
    kwork_get_stats(&after);
    CHECK_EQ(after.executed, 2);
    CHECK_EQ(after.scheduled, 2);
}

static int g_init_in_cb_result = 99;

static void cb_call_init(void *ctx)
{
    (void)ctx;
    g_init_in_cb_result = kwork_init();
    trace_push(5);
}

static void test_init_during_worker(void)
{
    printf("[kwork_init saat worker aktif]\n");
    fresh();
    trace_reset();
    g_init_in_cb_result = 99;

    CHECK_EQ(kwork_schedule(cb_call_init, 0), 1);
    CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)6), 1);

    CHECK_EQ(kwork_run(8), 2);
    CHECK_EQ(g_init_in_cb_result, 1); /* idempoten, sukses, tanpa reset */
    CHECK_EQ(g_trace_n, 2);
    CHECK_EQ(g_trace[0], 5);
    CHECK_EQ(g_trace[1], 6);
    CHECK_EQ(kwork_pending(), 0);
}

static void test_stats_consistency(void)
{
    printf("[WK11 snapshot konsisten saat callback berjalan]\n");
    fresh();
    g_snapshot_consistent = 0;

    for (int i = 0; i < 3; i++)
        CHECK_EQ(kwork_schedule(cb_snapshot, 0), 1);

    CHECK_EQ(kwork_run(8), 3);
    CHECK_EQ(g_snapshot_consistent, 3);

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.scheduled, 3);
    CHECK_EQ(st.executed, 3);
    CHECK_EQ(st.pending, 0);
    CHECK_EQ(st.scheduled, st.executed + st.pending);
}

static void test_high_watermark(void)
{
    printf("[WK14 high watermark]\n");
    fresh();

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.high_watermark, 0);

    for (int i = 0; i < 10; i++)
        (void)kwork_schedule(cb_record, 0);
    kwork_get_stats(&st);
    CHECK_EQ(st.high_watermark, 10);

    CHECK_EQ(kwork_run(10), 10);
    kwork_get_stats(&st);
    CHECK_EQ(st.high_watermark, 10); /* tidak turun saat drain */
    CHECK_EQ(st.pending, 0);

    for (int i = 0; i < KWORK_QUEUE_CAPACITY; i++)
        (void)kwork_schedule(cb_record, 0);
    kwork_get_stats(&st);
    CHECK_EQ(st.high_watermark, KWORK_QUEUE_CAPACITY);

    CHECK_EQ(kwork_run(KWORK_QUEUE_CAPACITY), KWORK_QUEUE_CAPACITY);
    kwork_get_stats(&st);
    CHECK_EQ(st.high_watermark, KWORK_QUEUE_CAPACITY);
}

static void test_burst(void)
{
    printf("[WK15 burst melebihi kapasitas]\n");
    fresh();
    trace_reset();

    const int burst = 100;
    int accepted = 0;
    int rejected = 0;
    for (int i = 0; i < burst; i++) {
        if (kwork_schedule(cb_record, (void *)(intptr_t)i))
            accepted++;
        else
            rejected++;
    }
    CHECK_EQ(accepted, KWORK_QUEUE_CAPACITY);
    CHECK_EQ(rejected, burst - KWORK_QUEUE_CAPACITY);

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.scheduled, accepted);
    CHECK_EQ(st.rejected_full, rejected);
    CHECK_EQ(st.pending, accepted);

    CHECK_EQ(kwork_run(KWORK_QUEUE_CAPACITY), accepted);
    CHECK_EQ(g_trace_n, accepted);

    /* Hanya job yang ditolak yang hilang; sisanya tepat sekali, berurutan. */
    int ordered = 1;
    for (int i = 0; i < accepted; i++) {
        if (g_trace[i] != i)
            ordered = 0;
    }
    CHECK_EQ(ordered, 1);
    CHECK_EQ(kwork_pending(), 0);

    kwork_get_stats(&st);
    CHECK_EQ(st.executed, accepted);
    /* scheduled hanya menghitung yang diterima; semua percobaan terhitung. */
    CHECK_EQ(st.scheduled, st.executed + st.pending);
    CHECK_EQ(st.scheduled + st.rejected_full, burst);
}

static void test_sustained(void)
{
    printf("[WK16 beban berkelanjutan]\n");
    fresh();
    trace_reset();

    /* Kapasitas layanan >= laju produksi: queue harus terkuras. */
    int produced = 0;
    int max_pending = 0;
    for (int round = 0; round < 20; round++) {
        for (int i = 0; i < 4; i++) {
            CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)(produced % 200)), 1);
            produced++;
        }
        (void)kwork_run(KWORK_DEFAULT_BUDGET);
        kwork_stats_t st;
        kwork_get_stats(&st);
        if ((int)st.pending > max_pending)
            max_pending = (int)st.pending;
    }
    CHECK_EQ(kwork_run(KWORK_DEFAULT_BUDGET), 0); /* sudah kosong */

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.scheduled, 80);
    CHECK_EQ(st.executed, 80);
    CHECK_EQ(st.pending, 0);
    CHECK_EQ(st.rejected_full, 0);
    CHECK(max_pending <= KWORK_QUEUE_CAPACITY);

    /* Beban yang sengaja overload: kelebihan harus tercatat, bukan hilang.
     * State direset lewat mekanisme host-test, bukan lewat kwork_init(). */
    fresh();
    int acc = 0;
    for (int i = 0; i < 200; i++)
        acc += kwork_schedule(cb_record, 0);
    kwork_get_stats(&st);
    CHECK_EQ(acc, KWORK_QUEUE_CAPACITY);
    CHECK_EQ(st.rejected_full, 200 - KWORK_QUEUE_CAPACITY);
    CHECK_EQ(st.scheduled, acc);
    CHECK_EQ(st.scheduled, st.executed + st.pending);
    CHECK_EQ(st.scheduled + st.rejected_full, 200);
}

static void test_budget_limits_self_scheduling(void)
{
    printf("[budget membatasi kerja yang menjadwalkan diri]\n");
    fresh();
    trace_reset();

    g_self_schedule_left = 100;
    CHECK_EQ(kwork_schedule(cb_self_schedule, 0), 1);

    /* Budget 3: hanya 3 callback, walau callback menambah kerja baru. */
    CHECK_EQ(kwork_run(3), 3);
    CHECK_EQ(g_trace_n, 3);
    CHECK_EQ(kwork_pending(), 1);

    /* Sisa kerja berlanjut pada pemanggilan berikutnya. */
    CHECK_EQ(kwork_run(1), 1);
    CHECK_EQ(g_trace_n, 4);
}

static void test_uninitialised(void)
{
    printf("[queue belum diinisialisasi]\n");
    test_env_reset();
    trace_reset();

    /* Sebelum kwork_init(): produsen dan worker harus menolak dengan aman. */
    CHECK_EQ(kwork_schedule(cb_record, (void *)(intptr_t)1), 0);
    CHECK_EQ(kwork_pending(), 0);
    CHECK_EQ(kwork_run(8), 0);
    CHECK_EQ(g_trace_n, 0);

    kwork_stats_t st;
    kwork_get_stats(&st);
    CHECK_EQ(st.rejected_invalid, 1);
    CHECK_EQ(st.scheduled, 0);

    CHECK_EQ(kwork_init(), 1);
    CHECK_EQ(kwork_init(), 1); /* idempoten */
    CHECK_EQ(kwork_pending(), 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test work queue kernel\n\n");

    /* Harus pertama: menguji queue sebelum pernah diinisialisasi. */
    test_uninitialised();

    test_init();
    test_basic_enqueue();
    test_null_callback();
    test_fifo();
    test_capacity();
    test_overflow();
    test_budget();
    test_reentrant_schedule();
    test_recursive_run();
    test_context_rejected();
    test_if_preservation();
    test_empty_path_sections();
    test_init_idempotent();
    test_init_during_worker();
    test_stats_consistency();
    test_high_watermark();
    test_burst();
    test_sustained();
    test_budget_limits_self_scheduling();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
