/*
 * WowokOS Next - validasi dan alur aktivasi SPCR (N8.4.4.1 revisi)
 */
#include "spcr.h"

#include "wos/string.h"
#include "wos/vmm.h"

static uint64_t rd64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = (v << 8) | p[i];
    return v;
}

static const uint32_t spcr_bauds[] = { 9600, 19200, 57600, 115200, 230400, 460800, 921600 };

int spcr_parse_table(const uint8_t *t, uint32_t len, wos_spcr_t *out)
{
    if (out == 0)
        return 0;
    memset(out, 0, sizeof(*out));
    if (t == 0 || len < 52)
        return 0;

    /* R6: hanya 16550-compatible penuh; driver memakai FCR/loopback 16550. */
    uint8_t iface = t[36];
    if (iface != 0x00u)
        return 0;

    /* R6: GAS 8-bit, offset 0, access size byte (akses register driver). */
    uint8_t space = t[40];
    if (space != 0x00u && space != 0x01u)
        return 0;
    if (t[41] != 8u || t[42] != 0u || t[43] != 1u)
        return 0;

    uint64_t addr = rd64(t + 44);
    if (addr == 0)
        return 0;
    if (addr + WOS_SPCR_REG_SPAN < addr)
        return 0; /* overflow */

    uint64_t page_base = 0, page_len = 0;
    if (space == 0x01u) {
        /* System I/O: alamat dan seluruh register harus muat port 16-bit. */
        if (addr > 0xFFFFULL)
            return 0;
        if (addr > 0x10000ULL - WOS_SPCR_REG_SPAN)
            return 0;
    } else {
        /* MMIO: seluruh register di dalam identity window, halaman dibulatkan
         * keluar (bisa 1 atau 2 halaman bila melintasi batas). */
        if (addr + WOS_SPCR_REG_SPAN > WOS_VMM_IDENTITY_BYTES)
            return 0;
        page_base = addr & ~0xFFFULL;
        uint64_t off = addr & 0xFFFULL;
        uint64_t pages = (off + WOS_SPCR_REG_SPAN + 0xFFFULL) / 4096ULL;
        page_len = pages * 4096ULL;
        if (page_base + page_len < page_base)
            return 0;
        if (page_base < 0x100000ULL)
            return 0; /* kebijakan area rendah, sama dengan mmio_plan */
        if (page_base + page_len > WOS_VMM_IDENTITY_BYTES)
            return 0;
    }

    out->present = 1;
    out->base = addr;
    out->mmio = (space == 0x00u) ? 1 : 0;
    out->interface_type = iface;
    out->space_id = space;
    out->access_size = t[43];
    out->reg_len = WOS_SPCR_REG_SPAN;
    out->page_base = page_base;
    out->page_len = page_len;
    out->irq = (len > 53) ? t[53] : 0;
    out->baud = 115200;
    if (len > 58) {
        uint8_t b = t[58];
        if (b < 7)
            out->baud = spcr_bauds[b];
    }
    return 1;
}

void spcr_flow_init(spcr_flow_t *f)
{
    if (f == 0)
        return;
    memset(f, 0, sizeof(*f));
    f->state = SPCR_FLOW_NONE;
}

int spcr_flow_load(spcr_flow_t *f, const wos_spcr_t *s)
{
    if (f == 0)
        return 0;
    spcr_flow_init(f);
    if (s == 0 || !s->present)
        return 0;
    f->spcr = *s;
    f->state = SPCR_FLOW_PARSED;
    return 1;
}

int spcr_flow_parse(spcr_flow_t *f, const uint8_t *t, uint32_t len)
{
    if (f == 0)
        return 0;
    spcr_flow_init(f);
    wos_spcr_t s;
    if (!spcr_parse_table(t, len, &s))
        return 0;
    return spcr_flow_load(f, &s);
}

int spcr_flow_offer_table(spcr_flow_t *f, const uint8_t *t, uint32_t len,
                          const wos_memdesc_t *mm, uint64_t mm_count)
{
    if (f == 0)
        return 0;
    spcr_flow_init(f);
    wos_spcr_t s;
    if (!spcr_parse_table(t, len, &s))
        return 0;
    if (s.mmio && !mmio_range_valid(s.page_base, s.page_len, mm, mm_count))
        return 0;
    return spcr_flow_load(f, &s);
}

int spcr_flow_plan(spcr_flow_t *f, mmio_page_t *list, int *n, int cap)
{
    if (f == 0 || f->state != SPCR_FLOW_PARSED)
        return 0;
    if (f->spcr.mmio) {
        if (list == 0 || n == 0)
            return 0;
        if (!mmio_add_range(list, n, cap, f->spcr.page_base, f->spcr.page_len))
            return 0;
    }
    f->state = SPCR_FLOW_PLANNED;
    return 1;
}

int spcr_flow_reserve(spcr_flow_t *f, pmm_t *pmm)
{
    if (f == 0 || f->state != SPCR_FLOW_PLANNED)
        return 0;
    if (f->spcr.mmio) {
        if (pmm == 0)
            return 0;
        for (uint64_t p = f->spcr.page_base; p < f->spcr.page_base + f->spcr.page_len;
             p += 4096ULL) {
            if (!pmm_reserve(pmm, p, 4096ULL))
                return 0;
        }
    }
    f->state = SPCR_FLOW_RESERVED;
    return 1;
}

int spcr_flow_map_uc(spcr_flow_t *f, const spcr_backend_t *b)
{
    if (f == 0 || f->state != SPCR_FLOW_RESERVED)
        return 0;
    if (f->spcr.mmio) {
        if (b == 0 || b->map_uc == 0 || b->verify_uc == 0)
            return 0;
        uint64_t va = 0;
        if (!b->map_uc(b->ctx, f->spcr.page_base, f->spcr.page_len, &va))
            return 0;
        if (va != f->spcr.page_base)
            return 0;
        if (!b->verify_uc(b->ctx, f->spcr.page_base, f->spcr.page_len))
            return 0;
        f->state = SPCR_FLOW_MAPPED_UC;
        return 1;
    }
    /* ACPI-05: System I/O tidak memakai pemetaan MMIO UC. Status siap
     * dipisahkan; tidak ada map/verify yang diklaim. */
    f->state = SPCR_FLOW_IO_READY;
    return 1;
}

int spcr_flow_uc_verified(const spcr_flow_t *f)
{
    if (f == 0 || !f->spcr.mmio)
        return 0;
    if (f->state == SPCR_FLOW_MAPPED_UC || f->state == SPCR_FLOW_ACTIVE)
        return 1;
    return 0;
}

int spcr_flow_activate(spcr_flow_t *f, const spcr_backend_t *b)
{
    /* T12: aktivasi UART ditolak bila kesiapan/UC verification belum ada. */
    if (f == 0)
        return 0;
    if (f->state != SPCR_FLOW_MAPPED_UC && f->state != SPCR_FLOW_IO_READY)
        return 0;
    if (b == 0 || b->uart_init == 0)
        return 0;
    if (f->spcr.mmio) {
        /* MMIO wajib masih MAPPED_UC dan verifikasi PTE diulang. */
        if (f->state != SPCR_FLOW_MAPPED_UC)
            return 0;
        if (b->verify_uc != 0) {
            if (!b->verify_uc(b->ctx, f->spcr.page_base, f->spcr.page_len))
                return 0;
        }
    }
    int present = 0;
    if (!b->uart_init(b->ctx, f->spcr.base, f->spcr.mmio, f->spcr.baud, &present))
        return 0;
    if (!present)
        return 0;
    f->activated = 1;
    f->state = SPCR_FLOW_ACTIVE;
    return 1;
}
