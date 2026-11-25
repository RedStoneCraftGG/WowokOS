/*
 * WowokOS Next - unit test kernel heap (N7.4)
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/heap.h"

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

#define HEAP_BYTES (16u * 1024u)

static uint8_t g_arena[HEAP_BYTES] __attribute__((aligned(64)));
static heap_t g_heap;

static void reset(void)
{
    memset(g_arena, 0xAA, sizeof(g_arena));
    memset(&g_heap, 0, sizeof(g_heap));
    heap_init(&g_heap, g_arena, HEAP_BYTES);
    CHECK(heap_ready(&g_heap));
}

static void test_init(void)
{
    printf("[inisialisasi]\n");
    reset();

    CHECK_EQ(g_heap.size, (uint64_t)HEAP_BYTES);
    CHECK_EQ(g_heap.base, (uint8_t *)(uintptr_t)g_arena);

    uint64_t used = 0, freeb = 0, blocks = 0;
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    CHECK_EQ(used, 0u);
    CHECK_EQ(blocks, 1u);
    /* seluruh arena dikurangi satu header */
    CHECK_EQ(freeb, (uint64_t)HEAP_BYTES - 32u);

    /* heap yang belum diinisialisasi tidak boleh melayani alokasi */
    heap_t empty;
    memset(&empty, 0, sizeof(empty));
    CHECK(!heap_ready(&empty));
    CHECK_EQ(heap_alloc(&empty, 16), 0);
}

static void test_alignment(void)
{
    printf("[alignment]\n");
    reset();

    void *p[64];
    for (int i = 0; i < 64; i++) {
        p[i] = heap_alloc(&g_heap, (uint64_t)(i + 1));
        CHECK(p[i] != 0);
        if (p[i]) {
            CHECK_EQ((uint64_t)(uintptr_t)p[i] % WOS_HEAP_ALIGN, 0u);
            CHECK_EQ((uint64_t)(uintptr_t)p[i] % 8, 0u);
        }
    }
    for (int i = 0; i < 64; i++)
        heap_free(&g_heap, p[i]);

    uint64_t used = 0, freeb = 0, blocks = 0;
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    CHECK_EQ(used, 0u);
    CHECK_EQ(blocks, 1u);
}

static void test_zero_and_overflow(void)
{
    printf("[ukuran nol dan overflow]\n");
    reset();

    uint64_t fail0 = g_heap.fail_calls;
    CHECK_EQ(heap_alloc(&g_heap, 0), 0);
    CHECK_EQ(g_heap.fail_calls, fail0 + 1);

    /* lebih besar dari heap */
    CHECK_EQ(heap_alloc(&g_heap, (uint64_t)HEAP_BYTES * 4), 0);
    /* overflow pembulatan ukuran */
    CHECK_EQ(heap_alloc(&g_heap, ~0ULL), 0);
    CHECK_EQ(heap_alloc(&g_heap, ~0ULL - 8), 0);

    /* calloc overflow */
    CHECK_EQ(heap_calloc(&g_heap, 2, ~0ULL), 0);
    CHECK_EQ(heap_calloc(&g_heap, 0, 16), 0);

    uint64_t used = 0, freeb = 0, blocks = 0;
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    CHECK_EQ(blocks, 1u);
}

static void test_split_and_coalesce(void)
{
    printf("[split dan coalesce]\n");
    reset();

    uint64_t used = 0, freeb = 0, blocks = 0;

    void *a = heap_alloc(&g_heap, 16);
    CHECK(a != 0);
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    CHECK_EQ(blocks, 2u); /* satu terpakai + satu sisa */

    void *b = heap_alloc(&g_heap, 16);
    CHECK(b != 0);
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    CHECK_EQ(blocks, 3u);

    void *c = heap_alloc(&g_heap, 16);
    CHECK(c != 0);
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    CHECK_EQ(blocks, 4u);

    /* bebas yang tengah: tidak boleh coalesce dengan tetangga terpakai */
    heap_free(&g_heap, b);
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    CHECK_EQ(blocks, 4u);

    /* bebas a dan c: ketiganya harus menyatu kembali */
    heap_free(&g_heap, a);
    heap_free(&g_heap, c);
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    CHECK_EQ(blocks, 1u);
    CHECK_EQ(used, 0u);
}

static void test_double_free(void)
{
    printf("[double-free]\n");
    reset();

    void *a = heap_alloc(&g_heap, 64);
    CHECK(a != 0);
    heap_free(&g_heap, a);

    uint64_t bad0 = g_heap.bad_free_calls;
    heap_free(&g_heap, a);
    CHECK_EQ(g_heap.bad_free_calls, bad0 + 1);

    /* metadata tetap sehat setelah percobaan double-free */
    uint64_t used = 0, freeb = 0, blocks = 0;
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    CHECK_EQ(blocks, 1u);
    CHECK_EQ(used, 0u);
}

static void test_invalid_pointer(void)
{
    printf("[pointer tidak sah]\n");
    reset();

    void *a = heap_alloc(&g_heap, 32);
    CHECK(a != 0);

    uint64_t bad0 = g_heap.bad_free_calls;

    heap_free(&g_heap, 0);                                    /* NULL: diabaikan */
    CHECK_EQ(g_heap.bad_free_calls, bad0);

    heap_free(&g_heap, (void *)(uintptr_t)0x10);               /* di luar heap */
    heap_free(&g_heap, (void *)(uintptr_t)(g_arena + 1));      /* tidak selaras */
    heap_free(&g_heap, (void *)(uintptr_t)(g_arena + HEAP_BYTES + 64)); /* di luar */
    CHECK_EQ(g_heap.bad_free_calls, bad0 + 3);

    /* blok asli tetap utuh dan masih bisa dibebaskan */
    heap_free(&g_heap, a);
    uint64_t used = 0, freeb = 0, blocks = 0;
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    CHECK_EQ(blocks, 1u);
}

static void test_calloc(void)
{
    printf("[calloc]\n");
    reset();

    uint8_t *p = (uint8_t *)heap_calloc(&g_heap, 32, 8);
    CHECK(p != 0);
    if (p) {
        int zero = 1;
        for (int i = 0; i < 256; i++)
            if (p[i] != 0)
                zero = 0;
        CHECK(zero);
        heap_free(&g_heap, p);
    }
}

static void test_fragmentation(void)
{
    printf("[fragmentasi eksternal]\n");
    reset();

    /* Isi heap sampai nyaris penuh dengan blok 2048 byte. */
    void *blocks[32];
    int n = 0;
    while (n < 32) {
        void *p = heap_alloc(&g_heap, 2048);
        if (!p)
            break;
        blocks[n++] = p;
    }
    CHECK(n >= 3);

    /* Bebaskan satu blok di tengah: tersedia lubang 2048, bukan 4096. */
    heap_free(&g_heap, blocks[1]);
    CHECK_EQ(heap_alloc(&g_heap, 4096), 0);

    /* Permintaan kecil masih dapat memakai lubang itu. */
    void *small = heap_alloc(&g_heap, 1024);
    CHECK(small != 0);
    heap_free(&g_heap, small);

    for (int i = 0; i < n; i++)
        if (i != 1)
            heap_free(&g_heap, blocks[i]);

    uint64_t used = 0, freeb = 0, blocks_n = 0;
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks_n));
    CHECK_EQ(blocks_n, 1u);
    CHECK_EQ(used, 0u);
}

static void test_exhaustion(void)
{
    printf("[exhaustion dan pemulihan]\n");
    reset();

    static void *blocks_store[4096];
    uint64_t got = 0;
    while (got < 4096) {
        void *p = heap_alloc(&g_heap, 16);
        if (!p)
            break;
        blocks_store[got++] = p;
    }
    CHECK(got > 100);
    CHECK_EQ(heap_alloc(&g_heap, 16), 0);

    /* metadata tetap konsisten saat penuh */
    uint64_t used = 0, freeb = 0, blocks = 0;
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    CHECK(used > 0);
    CHECK_EQ(freeb, 0u);

    for (uint64_t i = 0; i < got; i++)
        heap_free(&g_heap, blocks_store[i]);

    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    CHECK_EQ(used, 0u);
    CHECK_EQ(blocks, 1u);
    CHECK_EQ(freeb, (uint64_t)HEAP_BYTES - 32u);
}

static void test_stats_consistency(void)
{
    printf("[konsistensi statistik]\n");
    reset();

    void *p = heap_alloc(&g_heap, 100);
    CHECK(p != 0);

    uint64_t used = 0, freeb = 0, blocks = 0;
    CHECK(heap_check(&g_heap, &used, &freeb, &blocks));
    /* used + free harus sama dengan total dikurangi header tiap blok */
    CHECK_EQ(used + freeb, (uint64_t)HEAP_BYTES - 32u * blocks);

    uint64_t alloc0 = g_heap.alloc_calls;
    uint64_t free0 = g_heap.free_calls;
    heap_free(&g_heap, p);
    CHECK_EQ(g_heap.alloc_calls, alloc0);
    CHECK_EQ(g_heap.free_calls, free0 + 1);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test heap\n\n");

    test_init();
    test_alignment();
    test_zero_and_overflow();
    test_split_and_coalesce();
    test_double_free();
    test_invalid_pointer();
    test_calloc();
    test_fragmentation();
    test_exhaustion();
    test_stats_consistency();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
