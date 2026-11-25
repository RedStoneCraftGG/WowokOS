/*
 * WowokOS Next - queue event keyboard (N6)
 *
 * Murni: tidak menyentuh perangkat maupun console, sehingga dapat diuji
 * di host (tests/test_kbqueue.c).
 */
#include "wos/kbqueue.h"

void kbq_init(kbq_t *q, kb_event_t *storage, uint32_t cap)
{
    q->buf = storage;
    q->cap = cap;
    q->head = 0;
    q->tail = 0;
    q->count = 0;
    q->pushed = 0;
    q->dropped = 0;
}

int kbq_push(kbq_t *q, const kb_event_t *e)
{
    if (q->cap == 0 || q->count >= q->cap) {
        q->dropped++;
        return 0;
    }
    q->buf[q->head] = *e;
    q->head = (q->head + 1) % q->cap;
    q->count++;
    q->pushed++;
    return 1;
}

int kbq_pop(kbq_t *q, kb_event_t *e)
{
    if (q->count == 0)
        return 0;
    *e = q->buf[q->tail];
    q->tail = (q->tail + 1) % q->cap;
    q->count--;
    return 1;
}

uint32_t kbq_count(const kbq_t *q)
{
    return q->count;
}

uint32_t kbq_pushed(const kbq_t *q)
{
    return q->pushed;
}

uint32_t kbq_dropped(const kbq_t *q)
{
    return q->dropped;
}
