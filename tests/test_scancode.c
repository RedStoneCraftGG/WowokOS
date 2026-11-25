/*
 * WowokOS Next - unit test decoder scancode set 1 (N6)
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/keyboard.h"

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
            printf("  FAIL %s:%d  %s == %s (%llu != %llu)\n", __FILE__,  \
                   __LINE__, #a, #b, _a, _b);                           \
        }                                                               \
    } while (0)

/* Mengirim byte; mengembalikan 1 bila event dihasilkan. */
static int feed(kb_state_t *st, uint8_t byte, kb_event_t *ev)
{
    return kb_decode(st, byte, ev);
}

static void test_basic_make_break(void)
{
    printf("[make/break]\n");
    kb_state_t st;
    kb_event_t ev;
    kb_reset(&st);

    CHECK_EQ(feed(&st, 0x1E, &ev), 1);
    CHECK_EQ(ev.key, WOS_KEY_A);
    CHECK_EQ(ev.ch, 'a');
    CHECK_EQ(ev.pressed, 1);
    CHECK_EQ(ev.mods, 0);

    CHECK_EQ(feed(&st, 0x9E, &ev), 1); /* break */
    CHECK_EQ(ev.key, WOS_KEY_A);
    CHECK_EQ(ev.pressed, 0);
    CHECK_EQ(ev.ch, 0);

    CHECK_EQ(feed(&st, 0x39, &ev), 1);
    CHECK_EQ(ev.ch, ' ');

    CHECK_EQ(feed(&st, 0x1C, &ev), 1);
    CHECK_EQ(ev.key, WOS_KEY_ENTER);

    /* scancode di luar tabel */
    CHECK_EQ(feed(&st, 0x59, &ev), 0);
    /* ACK / resend / overrun diabaikan */
    CHECK_EQ(feed(&st, 0xFA, &ev), 0);
    CHECK_EQ(feed(&st, 0xFE, &ev), 0);
    CHECK_EQ(feed(&st, 0x00, &ev), 0);
}

static void test_shift(void)
{
    printf("[shift]\n");
    kb_state_t st;
    kb_event_t ev;
    kb_reset(&st);

    CHECK_EQ(feed(&st, 0x2A, &ev), 1);
    CHECK_EQ(ev.key, WOS_KEY_LSHIFT);
    CHECK_EQ(ev.mods & WOS_MOD_SHIFT, WOS_MOD_SHIFT);

    CHECK_EQ(feed(&st, 0x1E, &ev), 1);
    CHECK_EQ(ev.ch, 'A');
    CHECK_EQ(ev.mods & WOS_MOD_SHIFT, WOS_MOD_SHIFT);

    /* shift + digit */
    CHECK_EQ(feed(&st, 0x02, &ev), 1);
    CHECK_EQ(ev.ch, '!');

    /* shift + tanda baca */
    CHECK_EQ(feed(&st, 0x27, &ev), 1);
    CHECK_EQ(ev.ch, ':');

    CHECK_EQ(feed(&st, 0xAA, &ev), 1); /* lepas shift */
    CHECK_EQ(ev.mods & WOS_MOD_SHIFT, 0);
    CHECK_EQ(feed(&st, 0x1E, &ev), 1);
    CHECK_EQ(ev.ch, 'a');

    /* shift kanan juga dihitung */
    CHECK_EQ(feed(&st, 0x36, &ev), 1);
    CHECK_EQ(ev.mods & WOS_MOD_SHIFT, WOS_MOD_SHIFT);
    CHECK_EQ(feed(&st, 0x1E, &ev), 1);
    CHECK_EQ(ev.ch, 'A');
}

static void test_caps_lock(void)
{
    printf("[caps lock]\n");
    kb_state_t st;
    kb_event_t ev;
    kb_reset(&st);

    CHECK_EQ(feed(&st, 0x3A, &ev), 1);
    CHECK_EQ(ev.mods & WOS_MOD_CAPS, WOS_MOD_CAPS);
    CHECK_EQ(feed(&st, 0x1E, &ev), 1);
    CHECK_EQ(ev.ch, 'A');

    /* caps + shift = huruf kecil */
    CHECK_EQ(feed(&st, 0x2A, &ev), 1);
    CHECK_EQ(feed(&st, 0x1E, &ev), 1);
    CHECK_EQ(ev.ch, 'a');
    CHECK_EQ(feed(&st, 0xAA, &ev), 1);

    /* caps tidak mempengaruhi angka */
    CHECK_EQ(feed(&st, 0x02, &ev), 1);
    CHECK_EQ(ev.ch, '1');

    /* matikan caps */
    CHECK_EQ(feed(&st, 0x3A, &ev), 1);
    CHECK_EQ(ev.mods & WOS_MOD_CAPS, 0);
    CHECK_EQ(feed(&st, 0x1E, &ev), 1);
    CHECK_EQ(ev.ch, 'a');

    /* break code caps lock tidak mengubah status */
    CHECK_EQ(feed(&st, 0x3A, &ev), 1);
    CHECK_EQ(feed(&st, 0xBA, &ev), 1);
    CHECK_EQ(ev.mods & WOS_MOD_CAPS, WOS_MOD_CAPS);
}

static void test_ctrl_alt(void)
{
    printf("[ctrl dan alt]\n");
    kb_state_t st;
    kb_event_t ev;
    kb_reset(&st);

    CHECK_EQ(feed(&st, 0x1D, &ev), 1);
    CHECK_EQ(ev.mods & WOS_MOD_CTRL, WOS_MOD_CTRL);
    CHECK_EQ(feed(&st, 0x1E, &ev), 1);
    CHECK_EQ(ev.mods & WOS_MOD_CTRL, WOS_MOD_CTRL);

    CHECK_EQ(feed(&st, 0x9D, &ev), 1);
    CHECK_EQ(ev.mods & WOS_MOD_CTRL, 0);

    CHECK_EQ(feed(&st, 0x38, &ev), 1);
    CHECK_EQ(ev.mods & WOS_MOD_ALT, WOS_MOD_ALT);

    /* Ctrl kanan lewat prefix E0 */
    CHECK_EQ(feed(&st, 0xE0, &ev), 0);
    CHECK_EQ(feed(&st, 0x1D, &ev), 1);
    CHECK_EQ(ev.key, WOS_KEY_RCTRL);
    CHECK_EQ(ev.mods & WOS_MOD_CTRL, WOS_MOD_CTRL);
}

static void test_extended(void)
{
    printf("[prefix E0 dan panah]\n");
    kb_state_t st;
    kb_event_t ev;
    kb_reset(&st);

    CHECK_EQ(feed(&st, 0xE0, &ev), 0);
    CHECK_EQ(feed(&st, 0x48, &ev), 1);
    CHECK_EQ(ev.key, WOS_KEY_UP);
    CHECK_EQ(ev.pressed, 1);

    CHECK_EQ(feed(&st, 0xE0, &ev), 0);
    CHECK_EQ(feed(&st, 0xC8, &ev), 1);
    CHECK_EQ(ev.key, WOS_KEY_UP);
    CHECK_EQ(ev.pressed, 0);

    CHECK_EQ(feed(&st, 0xE0, &ev), 0);
    CHECK_EQ(feed(&st, 0x50, &ev), 1);
    CHECK_EQ(ev.key, WOS_KEY_DOWN);

    CHECK_EQ(feed(&st, 0xE0, &ev), 0);
    CHECK_EQ(feed(&st, 0x4B, &ev), 1);
    CHECK_EQ(ev.key, WOS_KEY_LEFT);

    CHECK_EQ(feed(&st, 0xE0, &ev), 0);
    CHECK_EQ(feed(&st, 0x4D, &ev), 1);
    CHECK_EQ(ev.key, WOS_KEY_RIGHT);

    /* E0 2A adalah fake shift (Print Screen): harus diabaikan */
    CHECK_EQ(feed(&st, 0xE0, &ev), 0);
    CHECK_EQ(feed(&st, 0x2A, &ev), 0);
    CHECK_EQ(st.mods & WOS_MOD_SHIFT, 0);

    /* setelah fake shift, shift asli tetap bekerja */
    CHECK_EQ(feed(&st, 0x2A, &ev), 1);
    CHECK_EQ(st.mods & WOS_MOD_SHIFT, WOS_MOD_SHIFT);
}

static void test_pause_sequence(void)
{
    printf("[urutan Pause E1]\n");
    kb_state_t st;
    kb_event_t ev;
    kb_reset(&st);

    /* E1 1D 45 E1 9D C5 harus diabaikan seluruhnya */
    CHECK_EQ(feed(&st, 0xE1, &ev), 0);
    for (int i = 0; i < 5; i++)
        CHECK_EQ(feed(&st, 0x45, &ev), 0);

    /* decoder kembali normal */
    CHECK_EQ(feed(&st, 0x1E, &ev), 1);
    CHECK_EQ(ev.ch, 'a');
    CHECK_EQ(st.mods, 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test decoder scancode\n\n");

    test_basic_make_break();
    test_shift();
    test_caps_lock();
    test_ctrl_alt();
    test_extended();
    test_pause_sequence();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
