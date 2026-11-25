/*
 * WowokOS Next - input glue (N6)
 *
 * Urutan: controller i8042 -> byte -> decoder scancode -> event queue.
 * Tidak ada IRQ1: scanning diambil dengan polling karena interrupt
 * subsystem belum siap (N7). Bila controller tidak ada, seluruh fungsi
 * menjadi no-op dan kernel tetap berjalan.
 */
#include "wos/input.h"
#include "wos/kbqueue.h"
#include "wos/ps2.h"
#include "wos/string.h"

#define INPUT_QUEUE_CAPACITY 64
#define INPUT_POLL_BUDGET 64

static kb_state_t g_state;
static kb_event_t g_storage[INPUT_QUEUE_CAPACITY];
static kbq_t g_queue;

static int g_controller;
static int g_ready;
static uint8_t g_scancode_set;

int input_controller_present(void)
{
    return g_controller;
}

int input_ready(void)
{
    return g_ready;
}

uint8_t input_scancode_set(void)
{
    return g_scancode_set;
}

int input_init(void)
{
    g_controller = 0;
    g_ready = 0;
    g_scancode_set = 0;

    kbq_init(&g_queue, g_storage, INPUT_QUEUE_CAPACITY);
    kb_reset(&g_state);

    if (!ps2_init()) {
        /* Tidak ada i8042: bukan kondisi fatal (WOS-N6). */
        return 0;
    }
    g_controller = 1;

    ps2_flush();

    /*
     * Minta keyboard memakai scancode set 1. Bila gagal, aktifkan
     * translation pada controller sehingga keyboard boleh tetap di set 2
     * dan decoder tetap menerima kode set 1.
     */
    int set1 = ps2_kbd_set_scancode(1);
    if (!set1)
        ps2_set_translation(1);
    g_scancode_set = set1 ? 1 : 2;

    if (!ps2_kbd_enable())
        return 0;

    ps2_flush();
    g_ready = 1;
    return 1;
}

void input_poll(void)
{
    if (!g_ready)
        return;

    for (int i = 0; i < INPUT_POLL_BUDGET; i++) {
        uint8_t byte;
        if (!ps2_read(&byte))
            break;
        kb_event_t ev;
        if (kb_decode(&g_state, byte, &ev))
            kbq_push(&g_queue, &ev);
    }
}

int input_get(kb_event_t *e)
{
    return kbq_pop(&g_queue, e);
}

uint32_t input_received(void)
{
    return kbq_pushed(&g_queue);
}

uint32_t input_dropped(void)
{
    return kbq_dropped(&g_queue);
}
