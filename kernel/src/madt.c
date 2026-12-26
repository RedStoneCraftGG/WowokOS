/*
 * WowokOS Next - parser MADT (N7.5a)
 *
 * Semua field dibaca byte-per-byte agar tidak bergantung pada alignment
 * buffer ACPI yang diberikan firmware.
 */
#include "wos/madt.h"
#include "wos/string.h"
#include "wos/vmm.h"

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

static int range_overlaps_usable(uint64_t addr, uint64_t len, const wos_memdesc_t *mm,
                                 uint64_t mm_count)
{
    if (len == 0 || mm == 0 || mm_count == 0)
        return 0;
    if (addr + len < addr)
        return 1; /* overflow: anggap tumpang tindih */
    uint64_t end = addr + len;
    for (uint64_t i = 0; i < mm_count; i++) {
        if (mm[i].type != WOS_MEM_USABLE || mm[i].length == 0)
            continue;
        uint64_t dbase = mm[i].base;
        uint64_t dend = dbase + mm[i].length;
        if (dend < dbase)
            dend = UINT64_MAX; /* descriptor malformed: konservatif */
        if (addr < dend && dbase < end)
            return 1;
    }
    return 0;
}

int madt_device_addr_ok(uint64_t addr, uint64_t len, const wos_memdesc_t *mm,
                        uint64_t mm_count)
{
    if (addr == 0 || len == 0)
        return 0;
    if ((addr & 0xFFFULL) != 0)
        return 0;
    if (addr < 0x100000ULL)
        return 0;
    if (addr + len < addr)
        return 0; /* overflow */
    if (addr + len > WOS_VMM_IDENTITY_BYTES)
        return 0; /* di luar identity window */
    if (range_overlaps_usable(addr, len, mm, mm_count))
        return 0;
    return 1;
}

void madt_filter_devices(madt_info_t *out, const wos_memdesc_t *mm, uint64_t mm_count)
{
    if (out == 0)
        return;

    if (out->local_apic_address != 0 &&
        !madt_device_addr_ok(out->local_apic_address, 4096ULL, mm, mm_count)) {
        out->local_apic_address = 0;
        out->address_overridden = 0;
    }

    int keep = 0;
    int rejected = out->ioapic_rejected;
    for (int i = 0; i < out->ioapic_count; i++) {
        uint64_t a = (uint64_t)out->ioapic[i].address;
        if (!madt_device_addr_ok(a, 4096ULL, mm, mm_count)) {
            rejected = 1; /* ACPI-04: kandidat ditolak -> topology tidak lengkap */
            continue;
        }
        if (keep != i)
            out->ioapic[keep] = out->ioapic[i];
        keep++;
    }
    out->ioapic_count = keep;
    out->ioapic_rejected = rejected;
}

int madt_topology_usable(const madt_info_t *m)
{
    if (m == 0)
        return 0;
    return m->ioapic_rejected ? 0 : 1;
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
    while (off < length) {
        /* Header entri harus lengkap (minimal type + length). */
        if (length - off < 2)
            return 0;
        uint8_t type = t[off];
        uint8_t elen = t[off + 1];

        /* Panjang sub-entri wajib masuk akal dan tidak melewati sisa tabel. */
        if (elen < 2 || (uint32_t)elen > length - off)
            return 0;

        switch (type) {
        case WOS_MADT_TYPE_LAPIC:
            if (elen < 8)
                return 0;
            if (out->lapic_count >= WOS_MADT_MAX_LAPIC)
                return 0; /* R2: kapasitas penuh menolak tabel, tanpa truncation */
            {
                madt_lapic_t *l = &out->lapic[out->lapic_count++];
                l->processor_id = t[off + 2];
                l->apic_id = t[off + 3];
                l->flags = rd32(t + off + 4);
            }
            break;

        case WOS_MADT_TYPE_IOAPIC:
            if (elen < 12)
                return 0;
            if (out->ioapic_count >= WOS_MADT_MAX_IOAPIC)
                return 0; /* R2 */
            {
                madt_ioapic_t *io = &out->ioapic[out->ioapic_count++];
                io->id = t[off + 2];
                io->address = rd32(t + off + 4);
                io->gsi_base = rd32(t + off + 8);
            }
            break;

        case WOS_MADT_TYPE_ISO:
            if (elen < 10)
                return 0;
            if (out->iso_count >= WOS_MADT_MAX_ISO)
                return 0; /* R2 */
            {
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
            out->local_apic_address = rd64(t + off + 4);
            out->address_overridden = 1;
            break;

        default:
            /* Entri tak dikenal: lewati berdasarkan panjangnya. */
            out->unknown_entries++;
            break;
        }

        off += elen;
    }

    /* R1: tidak boleh ada sisa byte (mis. trailing 1 byte) setelah entri. */
    if (off != length)
        return 0;

    return 1;
}
