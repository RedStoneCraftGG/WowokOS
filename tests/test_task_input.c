/*
 * WowokOS Next - unit test antrean input untuk task (N7.6c.4)
 *
 * Membuktikan API polling non-blocking milik subsistem task:
 *   task_input_push()  - produsen (ISR IRQ1 / polling), aman dari ISR
 *   task_poll_input()  - konsumen, hanya dari konteks task
 *
 * Shell tidak terlibat di sini: shell tetap mengonsumsi antrean input
 * aslinya. Test ini hanya menguji antrean tap milik task.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/paging.h"
#include "wos/keyboard.h"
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

/* kwork.c ikut di-link karena task.c memanggil kwork_in_callback(). */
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

static void env_reset(void)
{
    g_in_isr = 0;
    g_if = 1;
    g_depth = 0;
    g_used = 0;
    g_live = 0;

    task_test_reset();
    (void)task_init();
}

/* ----------------------------- helpers ------------------------------- */

static void entry_noop(void *ctx)
{
    (void)ctx;
}

static wos_task_input_t ev_of(uint16_t key, char ch, uint8_t mods, uint8_t pressed)
{
    wos_task_input_t e;
    e.key = key;
    e.ch = ch;
    e.mods = mods;
    e.pressed = pressed;
    return e;
}

/* Membuat task dan menandainya sedang berjalan (konteks task sah di host). */
static wos_task_id_t begin_task(const char *name)
{
    wos_task_id_t id = task_create(name, entry_noop, 0, 0);
    if (id == 0)
        return 0;
    if (!task_test_begin_run(id))
        return 0;
    return id;
}

static void end_task(wos_task_id_t id)
{
    task_test_end_run();
    (void)task_test_mark_terminated(id);
    (void)task_reap();
}

/* ------------------------------ tests -------------------------------- */

static void test_empty_poll(void)
{
    printf("[P01 polling tanpa event tidak blocking]\n");
    env_reset();

    wos_task_id_t id = begin_task("in-empty");
    CHECK(id != 0);
    CHECK_EQ(task_input_pending(), 0);

    wos_task_input_t ev = ev_of(0xFFFF, 'X', 0xFF, 0xFF);
    CHECK_EQ(task_poll_input(&ev), 0);
    /* Penolakan/ kosong tidak boleh menulis `out`. */
    CHECK_EQ(ev.key, 0xFFFF);
    CHECK_EQ(ev.ch, 'X');
    CHECK_EQ(task_input_delivered(), 0);

    end_task(id);
}

static void test_delivery_and_fidelity(void)
{
    printf("[P02 event diterima dengan data yang benar]\n");
    env_reset();

    wos_task_input_t a = ev_of(39, 't', 0, 1);         /* T ditekan */
    wos_task_input_t b = ev_of(39, 0, 0, 0);           /* T dilepas */
    wos_task_input_t c = ev_of(20, 'A', WOS_MOD_SHIFT, 1);

    task_input_push(&a);
    task_input_push(&b);
    task_input_push(&c);
    CHECK_EQ(task_input_pending(), 3);

    wos_task_id_t id = begin_task("in-data");
    CHECK(id != 0);

    wos_task_input_t out;
    CHECK_EQ(task_poll_input(&out), 1);
    CHECK_EQ(out.key, 39);
    CHECK_EQ(out.ch, 't');
    CHECK_EQ(out.mods, 0);
    CHECK_EQ(out.pressed, 1);

    CHECK_EQ(task_poll_input(&out), 1);
    CHECK_EQ(out.key, 39);
    CHECK_EQ(out.ch, 0); /* break tidak menghasilkan karakter */
    CHECK_EQ(out.pressed, 0);

    CHECK_EQ(task_poll_input(&out), 1);
    CHECK_EQ(out.key, 20);
    CHECK_EQ(out.ch, 'A');
    CHECK_EQ(out.mods, WOS_MOD_SHIFT);

    CHECK_EQ(task_poll_input(&out), 0); /* habis */
    CHECK_EQ(task_input_pending(), 0);
    CHECK_EQ(task_input_delivered(), 3);
    CHECK_EQ(task_input_dropped(), 0);

    end_task(id);
}

static void test_isr_rejected(void)
{
    printf("[P03 poll dari ISR ditolak tanpa mengonsumsi event]\n");
    env_reset();

    wos_task_input_t one = ev_of(4, 0, 0, 1); /* ENTER */
    task_input_push(&one);
    CHECK_EQ(task_input_pending(), 1);

    wos_task_id_t id = begin_task("in-isr");
    CHECK(id != 0);

    g_in_isr = 1;
    wos_task_input_t out;
    CHECK_EQ(task_poll_input(&out), 0);
    CHECK_EQ(task_input_pending(), 1);   /* tidak dikonsumsi */
    CHECK_EQ(task_input_delivered(), 0);
    g_in_isr = 0;

    /* Konteks normal kembali: event masih utuh. */
    CHECK_EQ(task_poll_input(&out), 1);
    CHECK_EQ(out.key, 4);
    CHECK_EQ(out.pressed, 1);

    end_task(id);
}

static void test_bootstrap_rejected(void)
{
    printf("[P04 poll dari bootstrap ditolak]\n");
    env_reset();

    task_input_push(&(wos_task_input_t){ 0 });
    CHECK_EQ(task_input_pending(), 1);
    CHECK_EQ(task_current_id(), 0);
    wos_task_input_t out;
    CHECK_EQ(task_poll_input(&out), 0); /* bukan konteks task */
    CHECK_EQ(task_input_pending(), 1);
    CHECK_EQ(task_input_delivered(), 0);

    CHECK_EQ(task_poll_input(0), 0); /* out NULL */
    CHECK_EQ(task_input_pending(), 1);
}

static void test_overflow(void)
{
    printf("[P05 overflow: event baru dibuang dan dihitung]\n");
    env_reset();

    wos_task_input_t e;
    for (uint32_t i = 0; i < WOS_TASK_INPUT_CAPACITY; i++) {
        e = ev_of((uint16_t)(100 + i), (char)('a' + (i % 26)), 0, 1);
        task_input_push(&e);
    }
    CHECK_EQ(task_input_pending(), WOS_TASK_INPUT_CAPACITY);
    CHECK_EQ(task_input_dropped(), 0);

    /* Satu event lagi: antrean penuh -> dibuang, bukan menimpa yang lama. */
    e = ev_of(999, 'Z', 0, 1);
    task_input_push(&e);
    CHECK_EQ(task_input_pending(), WOS_TASK_INPUT_CAPACITY);
    CHECK_EQ(task_input_dropped(), 1);

    wos_task_id_t id = begin_task("in-full");
    CHECK(id != 0);

    /* FIFO dipertahankan: yang pertama masuk adalah yang pertama keluar. */
    wos_task_input_t out;
    CHECK_EQ(task_poll_input(&out), 1);
    CHECK_EQ(out.key, 100);
    CHECK_EQ(out.ch, 'a');

    uint32_t n = 1;
    while (task_poll_input(&out))
        n++;
    CHECK_EQ(n, WOS_TASK_INPUT_CAPACITY);
    CHECK_EQ(task_input_pending(), 0);
    CHECK_EQ(task_input_delivered(), WOS_TASK_INPUT_CAPACITY);

    end_task(id);
}

static void test_push_from_isr(void)
{
    printf("[P06 produsen aman dipanggil dari ISR]\n");
    env_reset();

    g_in_isr = 1;
    wos_task_input_t e = ev_of(30, 'h', 0, 1);
    task_input_push(&e);
    task_input_push(&e);
    g_in_isr = 0;

    CHECK_EQ(task_input_pending(), 2); /* push tidak ditolak dari ISR */
    CHECK_EQ(task_input_dropped(), 0);
}

static void test_task_consumes_then_exits(void)
{
    printf("[P07 task memproses event lalu yield/exit dan direap]\n");
    env_reset();

    for (int i = 0; i < 4; i++) {
        wos_task_input_t e = ev_of((uint16_t)(20 + i), (char)('a' + i), 0, 1);
        task_input_push(&e);
    }

    /* Dua task: A pemroses event, B hanya agar A punya tujuan yield. */
    wos_task_id_t a = task_create("in-life", entry_noop, 0, 0);
    wos_task_id_t b = task_create("in-other", entry_noop, 0, 0);
    CHECK(a != 0 && b != 0 && a != b);
    CHECK_EQ(task_ready_count(), 2);

    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), a); /* FIFO: A dibuat lebih dulu */

    wos_task_input_t out;
    CHECK_EQ(task_poll_input(&out), 1);
    CHECK_EQ(out.ch, 'a');
    CHECK_EQ(task_input_pending(), 3);

    /* Yield di tengah pemrosesan: A kembali ke belakang queue, bukan keluar. */
    CHECK_EQ(task_yield(), 1);
    wos_task_info_t info;
    CHECK_EQ(task_get_info(a, &info), 1);
    CHECK_EQ(info.state, WOS_TASK_READY);
    CHECK_EQ(task_ready_count(), 2);
    task_test_end_run();

    /* B dijalankan lebih dulu, lalu B keluar dan direap. */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), b);
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(b), 1);
    CHECK_EQ(task_reap(), 1);

    /* A melanjutkan: sisa event masih miliknya (tidak ada consumer lain). */
    CHECK_EQ(task_dispatch(), 1);
    CHECK_EQ(task_current_id(), a);
    uint32_t rest = 0;
    while (task_poll_input(&out))
        rest++;
    CHECK_EQ(rest, 3);
    CHECK_EQ(task_input_pending(), 0);

    /* Exit + reap lewat bootstrap. */
    task_test_end_run();
    CHECK_EQ(task_test_mark_terminated(a), 1);
    CHECK_EQ(task_current_id(), 0);
    CHECK_EQ(task_reap(), 1);

    wos_task_stats_t st;
    task_get_stats(&st);
    CHECK_EQ(st.used, 0);
    CHECK_EQ(st.queued, 0);
    CHECK_EQ(st.stack_bytes, 0);
    CHECK_EQ(st.reaped, 2);
    CHECK_EQ(g_live, 0);
    CHECK_EQ(task_check_invariants(), 0);
    CHECK_EQ(task_input_pending(), 0);
}

static void test_two_tasks_do_not_share(void)
{
    printf("[P08 event tidak dikonsumsi task lain]\n");
    env_reset();

    /* Satu antrean tap bersama: task pertama yang polling menang, tetapi
     * event yang sudah diambil tidak dapat diambil task kedua. */
    wos_task_input_t e = ev_of(39, 't', 0, 1);
    task_input_push(&e);

    wos_task_id_t a = begin_task("in-a");
    CHECK(a != 0);
    wos_task_input_t out;
    CHECK_EQ(task_poll_input(&out), 1);
    end_task(a);

    wos_task_id_t b = begin_task("in-b");
    CHECK(b != 0);
    CHECK_EQ(task_poll_input(&out), 0); /* sudah diambil task A */
    CHECK_EQ(task_input_pending(), 0);
    end_task(b);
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
    printf("WowokOS Next - unit test antrean input task\n\n");

    test_empty_poll();
    test_delivery_and_fidelity();
    test_isr_rejected();
    test_bootstrap_rejected();
    test_overflow();
    test_push_from_isr();
    test_task_consumes_then_exits();
    test_two_tasks_do_not_share();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
