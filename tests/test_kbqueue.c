/*
 * WowokOS Next - unit test event queue keyboard (N6)
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/kbqueue.h"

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

static kb_event_t make(uint16_t key)
{
    kb_event_t e;
    memset(&e, 0, sizeof(e));
    e.key = key;
    e.pressed = 1;
    return e;
}

static void test_fifo(void)
{
    printf("[urutan FIFO]\n");
    kb_event_t store[4];
    kbq_t q;
    kbq_init(&q, store, 4);

    CHECK_EQ(kbq_count(&q), 0);
    for (uint16_t i = 0; i < 4; i++) {
        kb_event_t e = make((uint16_t)(WOS_KEY_A + i));
        CHECK_EQ(kbq_push(&q, &e), 1);
    }
    CHECK_EQ(kbq_count(&q), 4);

    for (uint16_t i = 0; i < 4; i++) {
        kb_event_t out;
        CHECK_EQ(kbq_pop(&q, &out), 1);
        CHECK_EQ(out.key, WOS_KEY_A + i);
    }
    CHECK_EQ(kbq_count(&q), 0);
    CHECK_EQ(kbq_pushed(&q), 4);
    CHECK_EQ(kbq_dropped(&q), 0);
}

static void test_overflow(void)
{
    printf("[overflow]\n");
    kb_event_t store[3];
    kbq_t q;
    kbq_init(&q, store, 3);

    for (int i = 0; i < 3; i++) {
        kb_event_t e = make(WOS_KEY_A);
        CHECK_EQ(kbq_push(&q, &e), 1);
    }
    for (int i = 0; i < 3; i++) {
        kb_event_t e = make(WOS_KEY_B);
        CHECK_EQ(kbq_push(&q, &e), 0); /* penuh: dibuang dan dihitung */
    }
    CHECK_EQ(kbq_count(&q), 3);
    CHECK_EQ(kbq_dropped(&q), 3);
    CHECK_EQ(kbq_pushed(&q), 3);

    /* isi lama tidak tertimpa */
    kb_event_t out;
    CHECK_EQ(kbq_pop(&q, &out), 1);
    CHECK_EQ(out.key, WOS_KEY_A);
}

static void test_wraparound(void)
{
    printf("[wraparound]\n");
    kb_event_t store[4];
    kbq_t q;
    kbq_init(&q, store, 4);

    /* isi 3, kosongkan 2, isi 3 lagi -> head berputar */
    for (int i = 0; i < 3; i++) {
        kb_event_t e = make((uint16_t)(WOS_KEY_A + i));
        kbq_push(&q, &e);
    }
    kb_event_t out;
    CHECK_EQ(kbq_pop(&q, &out), 1);
    CHECK_EQ(out.key, WOS_KEY_A);
    CHECK_EQ(kbq_pop(&q, &out), 1);
    CHECK_EQ(out.key, WOS_KEY_B);

    for (int i = 0; i < 3; i++) {
        kb_event_t e = make((uint16_t)(WOS_KEY_X + i));
        CHECK_EQ(kbq_push(&q, &e), 1);
    }
    CHECK_EQ(kbq_count(&q), 4);

    CHECK_EQ(kbq_pop(&q, &out), 1);
    CHECK_EQ(out.key, WOS_KEY_C); /* sisa isi lama */
    CHECK_EQ(kbq_pop(&q, &out), 1);
    CHECK_EQ(out.key, WOS_KEY_X);
    CHECK_EQ(kbq_pop(&q, &out), 1);
    CHECK_EQ(out.key, WOS_KEY_Y);
    CHECK_EQ(kbq_pop(&q, &out), 1);
    CHECK_EQ(out.key, WOS_KEY_Z);
    CHECK_EQ(kbq_pop(&q, &out), 0);
}

static void test_empty(void)
{
    printf("[queue kosong]\n");
    kb_event_t store[2];
    kbq_t q;
    kbq_init(&q, store, 2);

    kb_event_t out;
    CHECK_EQ(kbq_pop(&q, &out), 0);
    CHECK_EQ(kbq_count(&q), 0);
    CHECK_EQ(kbq_dropped(&q), 0);

    /* kapasitas nol tidak boleh crash */
    kbq_t z;
    kbq_init(&z, store, 0);
    kb_event_t e = make(WOS_KEY_A);
    CHECK_EQ(kbq_push(&z, &e), 0);
    CHECK_EQ(kbq_dropped(&z), 1);
    CHECK_EQ(kbq_pop(&z, &out), 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test queue keyboard\n\n");

    test_fifo();
    test_overflow();
    test_wraparound();
    test_empty();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
