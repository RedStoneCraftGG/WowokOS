/*
 * WowokOS Next - tabel routing IRQ -> GSI -> vektor (N7.5b)
 *
 * Murni: hanya membaca madt_info_t dan daftar ioapic_state_t. Tidak ada
 * pemrograman perangkat di sini.
 */
#include "wos/irqroute.h"
#include "wos/string.h"

const char *irq_route_status_name(int status)
{
    switch (status) {
    case WOS_IRQ_ROUTE_OK: return "ok";
    case WOS_IRQ_ROUTE_CASCADE: return "cascade";
    case WOS_IRQ_ROUTE_NO_GSI: return "gsi-di-luar-rentang";
    case WOS_IRQ_ROUTE_GSI_CONFLICT: return "konflik-gsi";
    case WOS_IRQ_ROUTE_VECTOR_CONFLICT: return "konflik-vektor";
    default: return "tidak-dikenal";
    }
}

int irq_routing_conflicts(const irq_routing_t *rt)
{
    if (rt == 0)
        return 0;
    return rt->gsi_conflicts + rt->vector_conflicts;
}

int irq_routing_build(irq_routing_t *rt, const madt_info_t *madt,
                      const ioapic_state_t *ioapics, int ioapic_count,
                      uint32_t vector_base)
{
    if (rt == 0)
        return 0;

    memset(rt, 0, sizeof(*rt));

    for (int irq = 0; irq < WOS_IRQ_ROUTE_MAX; irq++) {
        irq_route_t *r = &rt->route[irq];
        r->irq = (uint8_t)irq;
        r->gsi = (uint32_t)irq;
        r->vector = vector_base + (uint32_t)irq;
        r->polarity = WOS_MADT_POLARITY_DEFAULT;
        r->trigger = WOS_MADT_TRIGGER_DEFAULT;
        r->ioapic = -1;
        r->redir = 0;

        int have_iso = 0;
        if (madt != 0) {
            for (int i = 0; i < madt->iso_count; i++) {
                if (madt->iso[i].source == (uint8_t)irq) {
                    r->gsi = madt->iso[i].gsi;
                    r->polarity = madt->iso[i].polarity;
                    r->trigger = madt->iso[i].trigger;
                    have_iso = 1;
                    break;
                }
            }
        }

        /* IRQ2 = kaskade PIC. Tanpa override eksplisit, pin ini bukan jalur
         * perangkat pada sistem APIC. */
        if (!have_iso && irq == 2) {
            r->status = WOS_IRQ_ROUTE_CASCADE;
            rt->cascade_count++;
            continue;
        }

        if (r->vector < WOS_VEC_DEV_BASE || r->vector > WOS_VEC_DEV_END) {
            r->status = WOS_IRQ_ROUTE_VECTOR_CONFLICT;
            rt->vector_conflicts++;
            continue;
        }

        int owner = -1;
        for (int i = 0; i < ioapic_count; i++) {
            if (ioapics[i].redir_count == 0)
                continue;
            uint64_t lo = ioapics[i].gsi_base;
            uint64_t hi = lo + ioapics[i].redir_count;
            if (r->gsi >= lo && r->gsi < hi) {
                owner = i;
                break;
            }
        }
        if (owner < 0) {
            r->status = WOS_IRQ_ROUTE_NO_GSI;
            rt->no_gsi_count++;
            continue;
        }

        int dup = 0;
        for (int j = 0; j < irq; j++) {
            if (rt->route[j].status != WOS_IRQ_ROUTE_OK)
                continue;
            if (rt->route[j].gsi == r->gsi) {
                dup = 1;
                break;
            }
        }
        if (dup) {
            r->status = WOS_IRQ_ROUTE_GSI_CONFLICT;
            rt->gsi_conflicts++;
            continue;
        }

        for (int j = 0; j < irq; j++) {
            if (rt->route[j].status != WOS_IRQ_ROUTE_OK)
                continue;
            if (rt->route[j].vector == r->vector) {
                dup = 1;
                break;
            }
        }
        if (dup) {
            r->status = WOS_IRQ_ROUTE_VECTOR_CONFLICT;
            rt->vector_conflicts++;
            continue;
        }

        r->ioapic = owner;
        r->redir = r->gsi - ioapics[owner].gsi_base;
        r->status = WOS_IRQ_ROUTE_OK;
        rt->valid_count++;
    }

    return 1;
}
