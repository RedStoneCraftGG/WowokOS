#ifndef WOS_KMEM_H
#define WOS_KMEM_H

#include <stdint.h>

#include "wos/heap.h"

/*
 * API heap tingkat kernel (N7.4).
 *
 * PENTING: jalur exception, panic, dan logging darurat TIDAK boleh memakai
 * fungsi di sini. Semuanya sudah dirancang tanpa alokasi; jangan menambah
 * kmalloc ke jalur tersebut.
 */

int kheap_init(void *base, uint64_t size);
int kheap_ready(void);
heap_t *kheap(void);

void *kmalloc(uint64_t size);
void kfree(void *ptr);
void *kcalloc(uint64_t count, uint64_t size);

/* 1 bila seluruh pemeriksaan self-test lulus. */
int kheap_selftest(void);

void kheap_dump(void);

#endif /* WOS_KMEM_H */
