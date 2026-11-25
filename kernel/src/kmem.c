/*
 * WowokOS Next - API heap tingkat kernel (N7.4)
 *
 * Menyimpan satu instance heap global dan menyediakan self-test boot.
 * Tidak dipakai oleh exception handler, panic, maupun logging darurat.
 */
#include "wos/console.h"
#include "wos/kmem.h"
#include "wos/string.h"

#define SELFTEST_MAX_BLOCKS 2048

static heap_t g_heap;

/* Pointer hasil alokasi exhaustion disimpan statis: tidak boleh memakai
 * heap untuk mencatat dirinya sendiri. */
static void *g_selftest_blocks[SELFTEST_MAX_BLOCKS];

int kheap_init(void *base, uint64_t size)
{
    heap_init(&g_heap, base, size);
    return g_heap.initialized;
}

int kheap_ready(void)
{
    return heap_ready(&g_heap);
}

heap_t *kheap(void)
{
    return &g_heap;
}

void *kmalloc(uint64_t size)
{
    return heap_alloc(&g_heap, size);
}

void kfree(void *ptr)
{
    heap_free(&g_heap, ptr);
}

void *kcalloc(uint64_t count, uint64_t size)
{
    return heap_calloc(&g_heap, count, size);
}

static int all_zero(const void *p, uint64_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    for (uint64_t i = 0; i < n; i++)
        if (b[i] != 0)
            return 0;
    return 1;
}

int kheap_selftest(void)
{
    heap_t *h = &g_heap;
    if (!heap_ready(h))
        return 0;

    int ok = 1;
    uint64_t used0 = 0, free0 = 0, blocks0 = 0;
    if (!heap_check(h, &used0, &free0, &blocks0))
        return 0;
    if (used0 != 0 || blocks0 != 1)
        return 0;

    /* --- alignment dan keunikan --- */
    void *p[8];
    for (int i = 0; i < 8; i++) {
        p[i] = kmalloc((uint64_t)(i + 1) * 7);
        if (p[i] == 0) {
            ok = 0;
            break;
        }
        if (((uint64_t)(uintptr_t)p[i] % WOS_HEAP_ALIGN) != 0)
            ok = 0;
        if (((uint64_t)(uintptr_t)p[i] % 8) != 0)
            ok = 0;
    }
    for (int i = 0; ok && i < 8; i++)
        for (int j = i + 1; ok && j < 8; j++)
            if (p[i] == p[j])
                ok = 0;

    /* --- ukuran nol eksplisit --- */
    if (kmalloc(0) != 0)
        ok = 0;

    /* --- double free ditolak, statistik tidak berubah --- */
    uint64_t bad0 = h->bad_free_calls;
    kfree(p[0]);
    kfree(p[0]);
    if (h->bad_free_calls != bad0 + 1)
        ok = 0;

    for (int i = 1; i < 8; i++)
        kfree(p[i]);

    /* --- pointer asing dan tidak selaras ditolak --- */
    uint64_t bad1 = h->bad_free_calls;
    kfree((void *)(uintptr_t)0x10);
    kfree((void *)(uintptr_t)((uint64_t)(uintptr_t)h->base + 1));
    kfree((void *)(uintptr_t)((uint64_t)(uintptr_t)h->base + h->size + 4096));
    if (h->bad_free_calls != bad1 + 3)
        ok = 0;

    /* --- calloc: nol dan overflow --- */
    void *z = kcalloc(16, 8);
    if (z == 0) {
        ok = 0;
    } else {
        if (!all_zero(z, 128))
            ok = 0;
        kfree(z);
    }
    if (kcalloc(2, ~0ULL) != 0)
        ok = 0;

    /* --- split: satu blok besar menjadi dua --- */
    uint64_t u, f, b;
    void *split = kmalloc(16);
    if (!split)
        ok = 0;
    if (!heap_check(h, &u, &f, &b) || b != 2)
        ok = 0;
    kfree(split);
    if (!heap_check(h, &u, &f, &b) || b != 1)
        ok = 0;

    /* --- exhaustion: isi heap sampai benar-benar habis --- */
    uint64_t got = 0;
    while (got < SELFTEST_MAX_BLOCKS) {
        void *q = kmalloc(1024);
        if (q == 0)
            break;
        g_selftest_blocks[got++] = q;
    }
    if (got < 100)
        ok = 0; /* seharusnya ribuan blok */
    if (kmalloc(1024) != 0)
        ok = 0; /* benar-benar habis */

    /* --- fragmentasi: bebas selang-seling ---
     * Lubang terbesar menjadi satu blok 1024 byte, sehingga permintaan
     * 4096 harus gagal walau total bebas jauh lebih besar. */
    for (uint64_t i = 0; i < got; i += 2)
        kfree(g_selftest_blocks[i]);

    if (kmalloc(4096) != 0)
        ok = 0; /* seharusnya gagal: tidak ada lubang 4096 yang utuh */

    void *small = kmalloc(1024);
    if (small == 0)
        ok = 0; /* alokasi kecil masih muat */
    else
        kfree(small);

    /* --- pemulihan: bebas sisanya, seluruh heap harus menyatu kembali --- */
    for (uint64_t i = 1; i < got; i += 2)
        kfree(g_selftest_blocks[i]);

    uint64_t used1 = 0, free1 = 0, blocks1 = 0;
    if (!heap_check(h, &used1, &free1, &blocks1))
        ok = 0;
    if (used1 != 0 || blocks1 != 1 || free1 != free0)
        ok = 0;

    return ok;
}

void kheap_dump(void)
{
    heap_t *h = &g_heap;
    uint64_t used = 0, freeb = 0, blocks = 0;
    int healthy = heap_check(h, &used, &freeb, &blocks);

    kputs("\n-- heap --\n");
    kprintf_kh("heap_va_base", (uint64_t)(uintptr_t)h->base);
    kprintf_kh("heap_va_end", (uint64_t)(uintptr_t)h->base + h->size);
    kprintf_kv("heap_size", h->size);
    kprintf_kv("heap_used_bytes", used);
    kprintf_kv("heap_free_bytes", freeb);
    kprintf_kv("heap_blocks", blocks);
    kprintf_kv("heap_alloc_calls", h->alloc_calls);
    kprintf_kv("heap_free_calls", h->free_calls);
    kprintf_kv("heap_fail_calls", h->fail_calls);
    kprintf_kv("heap_bad_free_calls", h->bad_free_calls);
    kprintf_kv("heap_healthy", healthy);
}
