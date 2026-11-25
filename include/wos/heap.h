#ifndef WOS_HEAP_H
#define WOS_HEAP_H

#include <stdint.h>

/*
 * Kernel heap (N7.4).
 *
 * Allocator free-list first-fit dengan boundary tag:
 *   - setiap blok punya header 32 byte (size, prev_size, magic, free)
 *   - payload selalu selaras 16 byte
 *   - split ketika blok lebih besar dari kebutuhan
 *   - coalesce dengan blok bebas di kiri dan kanan
 *
 * Murni: hanya bekerja pada rentang memori yang diberikan pemanggil,
 * sehingga dapat diuji di host (tests/test_heap.c).
 */

#define WOS_HEAP_VMA 0xFFFFFFFF88000000ULL
#define WOS_HEAP_SIZE (2ULL << 20)
#define WOS_HEAP_ALIGN 16ULL

typedef struct heap_block heap_block_t;

typedef struct heap {
    uint8_t *base;
    uint64_t size;
    heap_block_t *freelist;
    uint64_t alloc_calls;
    uint64_t free_calls;
    uint64_t fail_calls;
    uint64_t bad_free_calls; /* double-free, pointer asing, pointer tidak selaras */
    int initialized;
} heap_t;

void heap_init(heap_t *h, void *base, uint64_t size);
int heap_ready(const heap_t *h);

/* Ukuran 0 mengembalikan NULL secara eksplisit. NULL bila gagal. */
void *heap_alloc(heap_t *h, uint64_t size);
void heap_free(heap_t *h, void *ptr);
void *heap_calloc(heap_t *h, uint64_t count, uint64_t size);

/*
 * Menelusuri seluruh blok dan memeriksa invarian: magic, ukuran kelipatan
 * alignment, rantai prev_size, total ukuran, dan tidak ada dua blok bebas
 * bersebelahan. Mengembalikan 1 bila sehat; statistik diisi bila pointer
 * tidak NULL.
 */
int heap_check(const heap_t *h, uint64_t *used, uint64_t *free_bytes, uint64_t *blocks);

#endif /* WOS_HEAP_H */
