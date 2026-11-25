/*
 * WowokOS Next - kernel heap freestanding (N7.4)
 *
 * Tidak memakai libc, tidak memakai PMM, dan tidak menyentuh console.
 * Backing memory dipetakan oleh VMM sebelum heap_init dipanggil.
 */
#include "wos/heap.h"
#include "wos/string.h"

#define HEAP_HEADER 32ULL
#define HEAP_MIN_BLOCK (HEAP_HEADER + WOS_HEAP_ALIGN)
#define HEAP_MAGIC 0x574F53484D454D31ULL /* "WOSHMEM1" */

struct heap_block {
    uint64_t size;      /* total blok termasuk header, kelipatan 16 */
    uint64_t prev_size; /* total blok sebelumnya; 0 = blok pertama */
    uint64_t magic;
    uint64_t free;
};

typedef struct free_link {
    struct free_link *next;
} free_link_t;

_Static_assert(sizeof(heap_block_t) == HEAP_HEADER, "header blok harus 32 byte");

static free_link_t *link_of(heap_block_t *b)
{
    return (free_link_t *)((uint8_t *)b + HEAP_HEADER);
}

static heap_block_t *block_at(heap_t *h, uint64_t offset)
{
    return (heap_block_t *)(h->base + offset);
}

static uint64_t offset_of(const heap_t *h, const heap_block_t *b)
{
    return (uint64_t)((const uint8_t *)b - h->base);
}

static heap_block_t *block_next(heap_t *h, heap_block_t *b)
{
    uint64_t next = offset_of(h, b) + b->size;
    if (next >= h->size)
        return 0;
    return block_at(h, next);
}

static heap_block_t *block_prev(heap_t *h, heap_block_t *b)
{
    if (b->prev_size == 0)
        return 0;
    return (heap_block_t *)((uint8_t *)b - b->prev_size);
}

static void freelist_push(heap_t *h, heap_block_t *b)
{
    link_of(b)->next = (free_link_t *)h->freelist;
    h->freelist = b;
}

static int freelist_remove(heap_t *h, heap_block_t *b)
{
    heap_block_t *prev = 0;
    for (heap_block_t *cur = h->freelist; cur; cur = (heap_block_t *)link_of(cur)->next) {
        if (cur == b) {
            if (prev)
                link_of(prev)->next = link_of(cur)->next;
            else
                h->freelist = (heap_block_t *)link_of(cur)->next;
            link_of(b)->next = 0;
            return 1;
        }
        prev = cur;
    }
    return 0;
}

void heap_init(heap_t *h, void *base, uint64_t size)
{
    memset(h, 0, sizeof(*h));
    if (base == 0 || size < HEAP_MIN_BLOCK)
        return;

    uint64_t raw = (uint64_t)(uintptr_t)base;
    uint64_t aligned = (raw + WOS_HEAP_ALIGN - 1) & ~(WOS_HEAP_ALIGN - 1);
    uint64_t lost = aligned - raw;
    if (size <= lost + HEAP_MIN_BLOCK)
        return;

    h->base = (uint8_t *)(uintptr_t)aligned;
    h->size = (size - lost) & ~(WOS_HEAP_ALIGN - 1);
    if (h->size < HEAP_MIN_BLOCK) {
        h->base = 0;
        h->size = 0;
        return;
    }

    heap_block_t *first = (heap_block_t *)h->base;
    first->size = h->size;
    first->prev_size = 0;
    first->magic = HEAP_MAGIC;
    first->free = 1;

    h->freelist = 0;
    freelist_push(h, first);
    h->initialized = 1;
}

int heap_ready(const heap_t *h)
{
    return h != 0 && h->initialized;
}

/* Menggabungkan blok bebas di kanan lalu di kiri. */
static heap_block_t *coalesce(heap_t *h, heap_block_t *b)
{
    heap_block_t *next = block_next(h, b);
    if (next && next->magic == HEAP_MAGIC && next->free) {
        if (freelist_remove(h, next)) {
            b->size += next->size;
            heap_block_t *after = block_next(h, b);
            if (after)
                after->prev_size = b->size;
        }
    }

    heap_block_t *prev = block_prev(h, b);
    if (prev && prev->magic == HEAP_MAGIC && prev->free) {
        if (freelist_remove(h, prev)) {
            prev->size += b->size;
            heap_block_t *after = block_next(h, prev);
            if (after)
                after->prev_size = prev->size;
            b = prev;
        }
    }
    return b;
}

void *heap_alloc(heap_t *h, uint64_t size)
{
    if (!h || !h->initialized)
        return 0;
    h->alloc_calls++;

    /* Ukuran nol ditangani eksplisit: tidak ada blok yang dibuat. */
    if (size == 0) {
        h->fail_calls++;
        return 0;
    }

    uint64_t payload = (size + WOS_HEAP_ALIGN - 1) & ~(WOS_HEAP_ALIGN - 1);
    if (payload < size) { /* overflow pembulatan */
        h->fail_calls++;
        return 0;
    }
    uint64_t need = HEAP_HEADER + payload;
    if (need < payload) { /* overflow penambahan header */
        h->fail_calls++;
        return 0;
    }
    if (need < HEAP_MIN_BLOCK)
        need = HEAP_MIN_BLOCK;
    if (need > h->size) {
        h->fail_calls++;
        return 0;
    }

    heap_block_t *prev = 0;
    for (heap_block_t *b = h->freelist; b; b = (heap_block_t *)link_of(b)->next) {
        if (b->magic != HEAP_MAGIC || !b->free) {
            prev = b;
            continue;
        }
        if (b->size < need) {
            prev = b;
            continue;
        }

        /* Lepas dari free list. */
        if (prev)
            link_of(prev)->next = link_of(b)->next;
        else
            h->freelist = (heap_block_t *)link_of(b)->next;
        link_of(b)->next = 0;

        if (b->size >= need + HEAP_MIN_BLOCK) {
            heap_block_t *rest = (heap_block_t *)((uint8_t *)b + need);
            rest->size = b->size - need;
            rest->prev_size = need;
            rest->magic = HEAP_MAGIC;
            rest->free = 1;
            b->size = need;

            heap_block_t *after = block_next(h, rest);
            if (after)
                after->prev_size = rest->size;

            freelist_push(h, rest);
        }

        b->free = 0;
        return (void *)((uint8_t *)b + HEAP_HEADER);
    }

    h->fail_calls++;
    return 0;
}

void heap_free(heap_t *h, void *ptr)
{
    if (!h || !h->initialized || ptr == 0)
        return;
    h->free_calls++;

    uint64_t p = (uint64_t)(uintptr_t)ptr;
    uint64_t base = (uint64_t)(uintptr_t)h->base;

    if (p < base + HEAP_HEADER || p >= base + h->size ||
        ((p - HEAP_HEADER - base) % WOS_HEAP_ALIGN) != 0) {
        h->bad_free_calls++;
        return;
    }

    heap_block_t *b = (heap_block_t *)(uintptr_t)(p - HEAP_HEADER);
    if (b->magic != HEAP_MAGIC || b->free) {
        /* double-free atau pointer yang bukan hasil heap_alloc */
        h->bad_free_calls++;
        return;
    }

    b->free = 1;
    b = coalesce(h, b);
    freelist_push(h, b);
}

void *heap_calloc(heap_t *h, uint64_t count, uint64_t size)
{
    if (count != 0 && size > (~0ULL / count)) {
        if (h)
            h->fail_calls++;
        return 0; /* overflow perkalian */
    }
    uint64_t total = count * size;
    void *p = heap_alloc(h, total);
    if (p)
        memset(p, 0, total);
    return p;
}

int heap_check(const heap_t *h, uint64_t *used, uint64_t *free_bytes, uint64_t *blocks)
{
    if (!h || !h->initialized || h->base == 0)
        return 0;

    uint64_t total = 0;
    uint64_t u = 0;
    uint64_t f = 0;
    uint64_t n = 0;
    uint64_t prev_size = 0;
    int prev_free = 0;

    heap_block_t *b = (heap_block_t *)h->base;
    while ((uint8_t *)b < h->base + h->size) {
        if (b->magic != HEAP_MAGIC)
            return 0;
        if (b->size < HEAP_MIN_BLOCK || (b->size % WOS_HEAP_ALIGN) != 0)
            return 0;
        if (b->prev_size != prev_size)
            return 0;
        if ((uint8_t *)b + b->size > h->base + h->size)
            return 0;
        if (prev_free && b->free)
            return 0; /* dua blok bebas bersebelahan: coalesce gagal */

        if (b->free)
            f += b->size - HEAP_HEADER;
        else
            u += b->size - HEAP_HEADER;

        prev_free = (int)b->free;
        prev_size = b->size;
        total += b->size;
        n++;
        b = (heap_block_t *)((uint8_t *)b + b->size);
    }

    if (total != h->size)
        return 0;

    if (used)
        *used = u;
    if (free_bytes)
        *free_bytes = f;
    if (blocks)
        *blocks = n;
    return 1;
}
