#ifndef WOS_KBQUEUE_H
#define WOS_KBQUEUE_H

#include <stdint.h>

#include "wos/keyboard.h"

/*
 * Queue event keyboard (N6).
 *
 * Ring buffer dengan penghitung overflow eksplisit: bila penuh, event
 * dibuang dan dihitung, bukan menimpa data lama secara diam-diam.
 */
typedef struct {
    kb_event_t *buf;
    uint32_t cap;
    uint32_t head; /* indeks tulis */
    uint32_t tail; /* indeks baca */
    uint32_t count;
    uint32_t pushed;
    uint32_t dropped;
} kbq_t;

void kbq_init(kbq_t *q, kb_event_t *storage, uint32_t cap);

/* 0 bila queue penuh (event dibuang dan dihitung). */
int kbq_push(kbq_t *q, const kb_event_t *e);

/* 0 bila queue kosong. */
int kbq_pop(kbq_t *q, kb_event_t *e);

uint32_t kbq_count(const kbq_t *q);
uint32_t kbq_pushed(const kbq_t *q);
uint32_t kbq_dropped(const kbq_t *q);

#endif /* WOS_KBQUEUE_H */
