#ifndef WOS_IRQROUTE_H
#define WOS_IRQROUTE_H

#include <stdint.h>

#include "wos/apic.h"
#include "wos/irq.h"
#include "wos/madt.h"

/*
 * Fondasi routing IRQ -> GSI -> vektor (N7.5b).
 *
 * Murni: tidak menyentuh MMIO maupun port I/O. Hasilnya hanya tabel yang
 * nanti dipakai N7.5c/d untuk memprogram redirection entry.
 *
 * Aturan:
 *   - IRQ ISA 0..15; GSI berasal dari Interrupt Source Override bila ada,
 *     kalau tidak identitas.
 *   - IRQ2 adalah jalur kaskade PIC; tidak dirutekan lewat I/O APIC kecuali
 *     MADT secara eksplisit memberi override untuknya.
 *   - Vektor perangkat harus berada pada 0x30..0x7F dan unik.
 *   - GSI harus berada dalam rentang salah satu I/O APIC dan unik.
 *
 * Konflik tidak "diperbaiki diam-diam": route ditandai konflik dan dihitung.
 */

#define WOS_IRQ_ROUTE_MAX 16

#define WOS_IRQ_ROUTE_OK 0
#define WOS_IRQ_ROUTE_CASCADE 1
#define WOS_IRQ_ROUTE_NO_GSI 2
#define WOS_IRQ_ROUTE_GSI_CONFLICT 3
#define WOS_IRQ_ROUTE_VECTOR_CONFLICT 4

typedef struct {
    uint8_t irq;
    uint32_t gsi;
    uint32_t vector;
    int polarity;
    int trigger;
    int ioapic;      /* indeks I/O APIC, -1 bila tidak ada */
    uint32_t redir;  /* indeks redirection entry */
    int status;
} irq_route_t;

typedef struct {
    irq_route_t route[WOS_IRQ_ROUTE_MAX];
    int valid_count;
    int cascade_count;
    int no_gsi_count;
    int gsi_conflicts;
    int vector_conflicts;
} irq_routing_t;

/* `vector_base` biasanya WOS_VEC_DEV_BASE; parameter eksplisit supaya batas
 * rentang vektor dapat diuji. */
int irq_routing_build(irq_routing_t *rt, const madt_info_t *madt,
                      const ioapic_state_t *ioapics, int ioapic_count,
                      uint32_t vector_base);

int irq_routing_conflicts(const irq_routing_t *rt);
const char *irq_route_status_name(int status);

#endif /* WOS_IRQROUTE_H */
