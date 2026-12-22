/*
 * WowokOS Next - ACPI minimal (N4)
 *
 * Hanya yang dibutuhkan terminal: validasi RSDP, jalan ke XSDT/RSDT,
 * dan pembacaan SPCR. Tabel diakses lewat jendela identitas 0..8 GiB
 * yang dibangun loader, jadi alamat fisik dapat dibaca langsung.
 */
#include "wos/string.h"

#include "wos/acpi.h"
#include "wos/vmm.h"

#define SDT_HEADER_SIZE 36u
#define ACPI_MAX_TABLE 0x100000u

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

/* N8.4.4.1: seluruh akses tabel ACPI harus berada dalam identity window
 * loader [0, 8 GiB) dan tidak boleh overflow. */
static int acpi_phys_ok(uint64_t phys, uint64_t len)
{
    if (len == 0)
        return 0;
    if (phys + len < phys)
        return 0;
    if (phys >= WOS_VMM_IDENTITY_BYTES)
        return 0;
    if (phys + len > WOS_VMM_IDENTITY_BYTES)
        return 0;
    return 1;
}

static int sdt_valid(uint64_t phys, int is_xsdt)
{
    if (!acpi_phys_ok(phys, SDT_HEADER_SIZE))
        return 0;
    const uint8_t *h = (const uint8_t *)(uintptr_t)phys;
    if (memcmp(h, is_xsdt ? "XSDT" : "RSDT", 4) != 0)
        return 0;
    uint32_t len = rd32(h + 4);
    if (len < SDT_HEADER_SIZE || len > ACPI_MAX_TABLE)
        return 0;
    if (!acpi_phys_ok(phys, len))
        return 0;
    if (!checksum_ok(h, len))
        return 0;
    uint32_t esz = is_xsdt ? 8u : 4u;
    if (((len - SDT_HEADER_SIZE) % esz) != 0)
        return 0;
    return 1;
}

int acpi_init(wos_acpi_t *a, uint64_t rsdp_phys)
{
    if (a == 0)
        return 0;
    memset(a, 0, sizeof(*a));
    a->rsdp_phys = rsdp_phys;
    if (rsdp_phys == 0 || !acpi_phys_ok(rsdp_phys, 20))
        return 0;

    const uint8_t *r = (const uint8_t *)(uintptr_t)rsdp_phys;
    if (memcmp(r, "RSD PTR ", 8) != 0)
        return 0;
    if (!checksum_ok(r, 20))
        return 0;

    uint64_t xsdt = 0;
    uint64_t rsdt = rd32(r + 16);

    uint8_t rev = r[15];
    if (rev >= 2 && acpi_phys_ok(rsdp_phys, 36)) {
        uint32_t len = rd32(r + 20);
        if (len >= SDT_HEADER_SIZE && len <= 4096 && acpi_phys_ok(rsdp_phys, len) &&
            checksum_ok(r, len)) {
            xsdt = rd64(r + 24);
        }
    }

    /* Kedua kandidat divalidasi independen; tidak ada early return. */
    if (xsdt != 0 && sdt_valid(xsdt, 1))
        a->xsdt_phys = xsdt;
    if (rsdt != 0 && sdt_valid(rsdt, 0))
        a->rsdt_phys = rsdt;

    if (a->xsdt_phys != 0) {
        a->sdt_phys = a->xsdt_phys;
        a->use_xsdt = 1;
        a->valid = 1;
        return 1;
    }
    if (a->rsdt_phys != 0) {
        a->sdt_phys = a->rsdt_phys;
        a->use_xsdt = 0;
        a->valid = 1;
        return 1;
    }
    return 0;
}

static const void *sdt_lookup(uint64_t phys, int is_xsdt, const char sig[4])
{
    if (!sdt_valid(phys, is_xsdt))
        return 0;
    const uint8_t *sdt = (const uint8_t *)(uintptr_t)phys;
    uint32_t len = rd32(sdt + 4);
    uint32_t esz = is_xsdt ? 8u : 4u;
    for (uint32_t off = SDT_HEADER_SIZE; off + esz <= len; off += esz) {
        uint64_t entry = is_xsdt ? rd64(sdt + off) : rd32(sdt + off);
        if (entry == 0)
            continue;
        if (!acpi_phys_ok(entry, SDT_HEADER_SIZE))
            continue;
        const uint8_t *h = (const uint8_t *)(uintptr_t)entry;
        if (memcmp(h, sig, 4) != 0)
            continue;
        uint32_t tlen = rd32(h + 4);
        if (tlen < SDT_HEADER_SIZE || tlen > ACPI_MAX_TABLE)
            continue;
        if (!acpi_phys_ok(entry, tlen))
            continue;
        if (!checksum_ok(h, tlen))
            continue;
        return h;
    }
    return 0;
}

const void *acpi_find(const wos_acpi_t *a, const char sig[4])
{
    if (a == 0 || !a->valid)
        return 0;
    if (a->xsdt_phys != 0) {
        const void *h = sdt_lookup(a->xsdt_phys, 1, sig);
        if (h != 0)
            return h;
    }
    if (a->rsdt_phys != 0) {
        const void *h = sdt_lookup(a->rsdt_phys, 0, sig);
        if (h != 0)
            return h;
    }
    return 0;
}

void acpi_read_spcr(const wos_acpi_t *a, wos_spcr_t *out)
{
    static const uint32_t bauds[] = { 9600, 19200, 57600, 115200, 230400, 460800, 921600 };

    memset(out, 0, sizeof(*out));
    const uint8_t *t = (const uint8_t *)acpi_find(a, "SPCR");
    if (t == NULL)
        return;

    uint32_t len = rd32(t + 4);
    if (len < 52)
        return;

    uint8_t space = t[40];
    uint64_t addr = rd64(t + 44);
    if (addr == 0)
        return;
    if (space != 0 && space != 1)
        return; /* alamat tidak dapat dipakai kernel saat ini */

    out->interface_type = t[36];
    out->base = addr;
    out->mmio = (space == 0);
    out->irq = (len > 53) ? t[53] : 0;
    out->baud = 115200;
    if (len > 58) {
        uint8_t b = t[58];
        if (b < 7)
            out->baud = bauds[b];
    }
    out->present = 1;
}
