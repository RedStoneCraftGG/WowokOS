/*
 * WowokOS Next - parser MADT (N7.5a)
 *
 * Semua field dibaca byte-per-byte agar tidak bergantung pada alignment
 * buffer ACPI yang diberikan firmware.
 */
#include "wos/madt.h"
#include "wos/string.h"

#define MADT_HEADER 36u
#define MADT_MIN_LENGTH 44u /* header + local apic address + flags */
#define MADT_MAX_LENGTH 0x100000u

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static int checksum_ok(const uint8_t *p, uint32_t len)
{
    uint8_t sum = 0;
    for (uint32_t i = 0; i < len; i++)
        sum = (uint8_t)(sum + p[i]);
    return sum == 0;
}

const char *madt_polarity_name(int polarity)
{
    switch (polarity) {
    case WOS_MADT_POLARITY_HIGH: return "active-high";
    case WOS_MADT_POLARITY_LOW: return "active-low";
    default: return "default";
    }
}

const char *madt_trigger_name(int trigger)
{
    switch (trigger) {
    case WOS_MADT_TRIGGER_EDGE: return "edge";
    case WOS_MADT_TRIGGER_LEVEL: return "level";
    default: return "default";
    }
}

int madt_parse(madt_info_t *out, const void *table, uint32_t length)
{
    if (out == 0)
        return 0;
    memset(out, 0, sizeof(*out));

    if (table == 0)
        return 0;
    if (length < MADT_MIN_LENGTH || length > MADT_MAX_LENGTH)
        return 0;

    const uint8_t *t = (const uint8_t *)table;
    if (memcmp(t, "APIC", 4) != 0)
        return 0;

    uint32_t declared = rd32(t + 4);
    if (declared != length)
        return 0; /* panjang header tidak cocok dengan yang diberikan */
    if (!checksum_ok(t, length))
        return 0;

    out->local_apic_address = rd32(t + MADT_HEADER);
    out->flags = rd32(t + MADT_HEADER + 4);

    uint32_t off = MADT_MIN_LENGTH;
    while (off + 2 <= length) {
        uint8_t type = t[off];
        uint8_t elen = t[off + 1];

        /* Panjang sub-entri wajib masuk akal; kalau tidak, kita tidak bisa
         * melangkah dengan aman dan harus berhenti. */
        if (elen < 2 || (uint32_t)off + elen > length)
            return 0;

        switch (type) {
        case WOS_MADT_TYPE_LAPIC:
            if (elen < 8)
                return 0;
            if (out->lapic_count < WOS_MADT_MAX_LAPIC) {
                madt_lapic_t *l = &out->lapic[out->lapic_count++];
                l->processor_id = t[off + 2];
                l->apic_id = t[off + 3];
                l->flags = rd32(t + off + 4);
            }
            break;

        case WOS_MADT_TYPE_IOAPIC:
            if (elen < 12)
                return 0;
            if (out->ioapic_count < WOS_MADT_MAX_IOAPIC) {
                madt_ioapic_t *io = &out->ioapic[out->ioapic_count++];
                io->id = t[off + 2];
                io->address = rd32(t + off + 4);
                io->gsi_base = rd32(t + off + 8);
            }
            break;

        case WOS_MADT_TYPE_ISO:
            if (elen < 10)
                return 0;
            if (out->iso_count < WOS_MADT_MAX_ISO) {
                madt_iso_t *s = &out->iso[out->iso_count++];
                s->bus = t[off + 2];
                s->source = t[off + 3];
                s->gsi = rd32(t + off + 4);
                s->flags = rd16(t + off + 8);
                s->polarity = (int)(s->flags & 0x3);
                s->trigger = (int)((s->flags >> 2) & 0x3);
            }
            break;

        case WOS_MADT_TYPE_LAPIC_OVERRIDE:
            if (elen < 12)
                return 0;
            out->local_apic_address = (uint32_t)rd64(t + off + 4);
            out->address_overridden = 1;
            break;

        default:
            /* Entri tak dikenal: lewati berdasarkan panjangnya. */
            out->unknown_entries++;
            break;
        }

        off += elen;
    }

    return 1;
}
