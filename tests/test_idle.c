/*
 * WowokOS Next - unit test loop idle (N7.6a)
 *
 * Yang diuji di host hanyalah tabel keputusan HLT (fungsi murni) dan
 * pengambil statistik. HLT sendiri bersifat privileged, jadi eksekusinya
 * diverifikasi di QEMU.
 */
#include <stdint.h>
#include <stdio.h>

#include "wos/idle.h"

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

static void test_decide_table(void)
{
    printf("[tabel keputusan HLT]\n");

    /* Seluruh 16 kombinasi: tidur hanya bila IF=1, timer ada, tidak ada
     * pekerjaan tertunda, dan bukan konteks interrupt. */
    for (int ife = 0; ife < 2; ife++) {
        for (int timer = 0; timer < 2; timer++) {
            for (int pending = 0; pending < 2; pending++) {
                for (int isr = 0; isr < 2; isr++) {
                    int want = ife && timer && !pending && !isr;
                    CHECK_EQ(idle_decide(ife, timer, pending, isr), want);
                }
            }
        }
    }
}

static void test_decide_cases(void)
{
    printf("[syarat tunggal yang melarang HLT]\n");

    /* A02: IF harus aktif. */
    CHECK_EQ(idle_decide(0, 1, 0, 0), 0);
    /* A08: tanpa timer tidak ada sumber wake-up periodik. */
    CHECK_EQ(idle_decide(1, 0, 0, 0), 0);
    /* A05: pekerjaan tertunda mencegah tidur. */
    CHECK_EQ(idle_decide(1, 1, 1, 0), 0);
    /* Tidak boleh tidur dari konteks interrupt. */
    CHECK_EQ(idle_decide(1, 1, 0, 1), 0);
    /* Semua syarat terpenuhi. */
    CHECK_EQ(idle_decide(1, 1, 0, 0), 1);

    /* Kombinasi dua dan tiga syarat yang gagal. */
    CHECK_EQ(idle_decide(0, 0, 0, 0), 0);
    CHECK_EQ(idle_decide(0, 0, 1, 1), 0);
    CHECK_EQ(idle_decide(1, 1, 1, 1), 0);
    CHECK_EQ(idle_decide(0, 1, 1, 0), 0);
    CHECK_EQ(idle_decide(1, 0, 1, 0), 0);
    CHECK_EQ(idle_decide(1, 0, 0, 1), 0);
}

static void test_stats(void)
{
    printf("[statistik idle]\n");

    idle_init();
    idle_stats_t st;
    idle_get_stats(&st);
    CHECK_EQ(st.hlt_count, 0);
    CHECK_EQ(st.wakeup_count, 0);
    CHECK_EQ(st.poll_fallback_count, 0);
    CHECK_EQ(st.if_invalid_count, 0);

    /* NULL aman. */
    idle_get_stats(0);
    CHECK(1);

    /* idle_init() idempoten dan hanya menyentuh penghitung. */
    idle_init();
    idle_get_stats(&st);
    CHECK_EQ(st.hlt_count, 0);
    CHECK_EQ(st.wakeup_count, 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test loop idle\n\n");

    test_decide_table();
    test_decide_cases();
    test_stats();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
