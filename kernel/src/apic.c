/*
 * WowokOS Next - Local APIC dan I/O APIC (N7.5b)
 *
 * Bagian ini murni: seluruh akses register lewat `lapic_io_t`/`ioapic_io_t`
 * yang disediakan pemanggil, sehingga dapat diuji di host tanpa MMIO.
 *
 * Prinsip yang dipegang:
 *   - dukungan CPUID tidak sama dengan fitur aktif: keadaan sebenarnya
 *     dibaca dari IA32_APIC_BASE
 *   - x2APIC dilaporkan sebagai belum didukung, bukan diperlakukan sebagai
 *     xAPIC MMIO
 *   - APIC tidak diaktifkan secara software pada tahap ini; LVT dimask dan
 *     TPR diset 0xFF supaya tidak ada interrupt yang bisa terkirim
 */
#include "wos/apic.h"
#include "wos/irq.h"
#include "wos/string.h"
#include "wos/vmm.h"

const char *apic_status_name(apic_status_t s)
{
    switch (s) {
    case WOS_APIC_OK: return "ok";
    case WOS_APIC_NO_CPUID: return "cpuid-tidak-mendukung";
    case WOS_APIC_DISABLED: return "apic-disabled";
    case WOS_APIC_X2APIC: return "x2apic-belum-didukung";
    case WOS_APIC_BAD_ADDRESS: return "alamat-tidak-valid";
    case WOS_APIC_MSR_UNAVAILABLE: return "msr-tidak-tersedia";
    case WOS_APIC_MSR_RESERVED: return "msr-reserved";
    case WOS_APIC_BAD_MODE: return "mode-tidak-valid";
    case WOS_APIC_BAD_MAXPHYADDR: return "maxphyaddr-tidak-valid";
    default: return "tidak-dikenal";
    }
}

void apic_platform_check(int cpuid_apic, int msr_valid, uint64_t apic_base_msr,
                         uint32_t max_phyaddr, int max_phyaddr_valid,
                         uint64_t madt_addr, int madt_addr_overridden,
                         apic_platform_result_t *out)
{
    if (out == 0)
        return;

    memset(out, 0, sizeof(*out));

    if (!cpuid_apic) {
        out->status = WOS_APIC_NO_CPUID;
        return;
    }
    if (!msr_valid) {
        out->status = WOS_APIC_MSR_UNAVAILABLE;
        return;
    }
    if (!max_phyaddr_valid || max_phyaddr < 36u || max_phyaddr > 52u) {
        out->status = WOS_APIC_BAD_MAXPHYADDR;
        return;
    }

    uint64_t addr_mask = ((1ULL << max_phyaddr) - 1ULL) & ~0xFFFULL;
    uint64_t ctrl_mask = WOS_APIC_BASE_BSP | WOS_APIC_BASE_X2APIC | WOS_APIC_BASE_ENABLE;
    if ((apic_base_msr & ~(addr_mask | ctrl_mask)) != 0) {
        out->status = WOS_APIC_MSR_RESERVED;
        return;
    }

    int extd = (apic_base_msr & WOS_APIC_BASE_X2APIC) != 0;
    int en = (apic_base_msr & WOS_APIC_BASE_ENABLE) != 0;
    if (!en) {
        out->status = extd ? WOS_APIC_BAD_MODE : WOS_APIC_DISABLED;
        return;
    }
    if (extd) {
        out->status = WOS_APIC_X2APIC;
        return;
    }

    uint64_t base = apic_base_msr & addr_mask;

    if (madt_addr_overridden) {
        base = madt_addr;
        out->used_override = 1;
    } else if (madt_addr != 0 && base != madt_addr) {
        out->madt_mismatch = 1;
    }

    if (base == 0 && madt_addr != 0) {
        /* MSR tanpa alamat tapi MADT memberi alamat: pakai MADT. */
        base = madt_addr;
        out->madt_mismatch = 1;
    }

    if (base == 0 || (base & 0xFFFULL) != 0 || base < 0x100000ULL) {
        out->status = WOS_APIC_BAD_ADDRESS;
        return;
    }
    if ((base & ~addr_mask) != 0) {
        out->status = WOS_APIC_BAD_ADDRESS; /* melebihi MAXPHYADDR */
        return;
    }
    if (base > WOS_VMM_IDENTITY_BYTES - WOS_APIC_PAGE_SIZE) {
        out->status = WOS_APIC_BAD_ADDRESS; /* di luar identity window */
        return;
    }

    out->phys = base;
    out->status = WOS_APIC_OK;
}

void apic_platform_require_complete_topology(apic_platform_result_t *pr,
                                             int topology_complete)
{
    if (pr == 0)
        return;
    if (!topology_complete && pr->status == WOS_APIC_OK) {
        pr->status = WOS_APIC_BAD_ADDRESS;
        pr->phys = 0;
    }
}

int apic_ioapic_addr_valid(uint32_t addr)
{
    if (addr == 0)
        return 0;
    if ((addr & 0xFFFu) != 0)
        return 0;
    if (addr < 0x100000u)
        return 0;
    if (addr > 0xFFFFF000u) /* + 4 KiB tidak boleh melewati 4 GiB */
        return 0;
    return 1;
}

int apic_madt_validate(const madt_info_t *m, const char **why)
{
    if (m == 0) {
        if (why)
            *why = "MADT tidak ada";
        return 0;
    }
    if (m->lapic_count <= 0) {
        if (why)
            *why = "MADT tanpa Local APIC";
        return 0;
    }
    if (m->ioapic_count <= 0) {
        if (why)
            *why = "MADT tanpa I/O APIC";
        return 0;
    }
    if (why)
        *why = "ok";
    return 1;
}

int lapic_init(lapic_state_t *st, const lapic_io_t *io)
{
    if (st == 0 || io == 0 || io->read == 0 || io->write == 0)
        return 0;

    memset(st, 0, sizeof(*st));
    st->present = 1;

    uint32_t id = io->read(io->ctx, WOS_LAPIC_ID);
    uint32_t ver = io->read(io->ctx, WOS_LAPIC_VERSION);

    st->apic_id = (id >> 24) & 0xFFu;
    st->version = ver & 0xFFu;
    st->max_lvt = (ver >> 16) & 0xFFu;

    /* 0xFFFFFFFF berarti tidak ada perangkat (MMIO tidak menanggapi). */
    if (ver == 0xFFFFFFFFu)
        return 0;
    if (st->version < WOS_LAPIC_VERSION_MIN || st->version > WOS_LAPIC_VERSION_MAX)
        return 0;
    if (st->max_lvt < WOS_LAPIC_MAX_LVT_MIN || st->max_lvt > 15)
        return 0;

    /* Mask seluruh LVT SEBELUM apa pun yang bisa membuka jalur interrupt. */
    uint32_t masked = 0;
    for (uint32_t i = 0; i <= st->max_lvt; i++) {
        uint32_t off = WOS_LAPIC_LVT_BASE + i * WOS_LAPIC_LVT_STRIDE;
        io->write(io->ctx, off, WOS_LAPIC_LVT_MASK | WOS_VEC_SPURIOUS);
        if (io->read(io->ctx, off) & WOS_LAPIC_LVT_MASK)
            masked++;
    }
    st->lvt_masked = masked;
    if (masked != st->max_lvt + 1)
        return 0;

    /* TPR 0xFF: seluruh prioritas diblokir. */
    io->write(io->ctx, WOS_LAPIC_TPR, 0xFFu);

    /* Spurious vector 0xFF, tetapi bit enable TIDAK diset: APIC tetap
     * software-disabled sampai N7.5c siap menerima interrupt. */
    io->write(io->ctx, WOS_LAPIC_SVR, WOS_VEC_SPURIOUS);

    st->svr = io->read(io->ctx, WOS_LAPIC_SVR);
    st->tpr = io->read(io->ctx, WOS_LAPIC_TPR);
    st->enabled = (st->svr & WOS_LAPIC_SVR_ENABLE) != 0;

    if ((st->svr & 0xFFu) != WOS_VEC_SPURIOUS)
        return 0;
    if (st->enabled)
        return 0; /* tidak boleh aktif pada tahap ini */
    if ((st->tpr & 0xFFu) != 0xFFu)
        return 0;

    st->ready = 1;
    return 1;
}

int lapic_enable(lapic_state_t *st, const lapic_io_t *io)
{
    if (st == 0 || io == 0 || io->write == 0 || !st->ready)
        return 0;

    io->write(io->ctx, WOS_LAPIC_SVR, WOS_LAPIC_SVR_ENABLE | WOS_VEC_SPURIOUS);
    uint32_t svr = io->read(io->ctx, WOS_LAPIC_SVR);
    st->svr = svr;
    st->enabled = (svr & WOS_LAPIC_SVR_ENABLE) != 0;
    return st->enabled;
}

int ioapic_init(ioapic_state_t *st, const ioapic_io_t *io, uint32_t gsi_base)
{
    if (st == 0 || io == 0 || io->read_reg == 0 || io->write_reg == 0)
        return 0;

    memset(st, 0, sizeof(*st));
    st->present = 1;
    st->gsi_base = gsi_base;

    uint32_t id = io->read_reg(io->ctx, WOS_IOAPIC_REG_ID);
    uint32_t ver = io->read_reg(io->ctx, WOS_IOAPIC_REG_VER);

    if (ver == 0xFFFFFFFFu || id == 0xFFFFFFFFu)
        return 0; /* tidak ada perangkat */

    st->id = (id >> 24) & 0x0Fu;
    st->version = ver & 0xFFu;
    uint32_t max_redir = (ver >> 16) & 0xFFu;
    st->redir_count = max_redir + 1;

    if (st->version < WOS_IOAPIC_VER_MIN || st->version > WOS_IOAPIC_VER_MAX)
        return 0;
    if (st->redir_count == 0 || st->redir_count > WOS_IOAPIC_MAX_REDIR)
        return 0;

    /* Validasi jalur selector/window: pembacaan kedua harus identik. Kalau
     * tidak, MMIO tidak benar-benar menanggapi seperti I/O APIC. */
    if (io->read_reg(io->ctx, WOS_IOAPIC_REG_VER) != ver)
        return 0;
    if (io->read_reg(io->ctx, WOS_IOAPIC_REG_ID) != id)
        return 0;

    for (uint32_t i = 0; i < st->redir_count; i++) {
        uint8_t lo = (uint8_t)(WOS_IOAPIC_REG_REDTBL + i * 2);
        uint8_t hi = (uint8_t)(lo + 1);
        /* Vector 0xFF pada entry yang dimask: kalau nanti tidak sengaja
         * di-unmask, interrupt akan diperlakukan sebagai spurious, bukan
         * dikirim ke vektor yang belum punya handler. */
        io->write_reg(io->ctx, lo, WOS_IOAPIC_REDIR_MASK | WOS_VEC_SPURIOUS);
        io->write_reg(io->ctx, hi, 0);
    }

    uint32_t masked = 0;
    for (uint32_t i = 0; i < st->redir_count; i++) {
        uint8_t lo = (uint8_t)(WOS_IOAPIC_REG_REDTBL + i * 2);
        uint8_t hi = (uint8_t)(lo + 1);
        uint32_t vlo = io->read_reg(io->ctx, lo);
        uint32_t vhi = io->read_reg(io->ctx, hi);
        if ((vlo & WOS_IOAPIC_REDIR_MASK) == 0)
            return 0;
        if ((vlo & 0xFFu) != WOS_VEC_SPURIOUS)
            return 0;
        if ((vhi & 0x0000FF00u) != 0) /* destination harus 0 (physical) */
            return 0;
        masked++;
    }
    st->masked_count = masked;

    st->ready = 1;
    return 1;
}

uint32_t ioapic_count_masked(const ioapic_state_t *st, const ioapic_io_t *io)
{
    if (st == 0 || io == 0 || io->read_reg == 0)
        return 0;

    uint32_t masked = 0;
    for (uint32_t i = 0; i < st->redir_count; i++) {
        uint8_t lo = (uint8_t)(WOS_IOAPIC_REG_REDTBL + i * 2);
        if (io->read_reg(io->ctx, lo) & WOS_IOAPIC_REDIR_MASK)
            masked++;
    }
    return masked;
}

uint32_t ioapic_redir_low(uint32_t vector, int polarity, int trigger, int masked)
{
    uint32_t v = vector & 0xFFu;
    /* Bit 8..10 (delivery mode) dan 11 (dest mode) tetap 0: fixed, physical. */
    if (polarity == WOS_MADT_POLARITY_LOW)
        v |= (1u << 13);
    if (trigger == WOS_MADT_TRIGGER_LEVEL)
        v |= (1u << 15);
    if (masked)
        v |= WOS_IOAPIC_REDIR_MASK;
    return v;
}

uint32_t ioapic_redir_high(uint32_t dest_apic_id)
{
    return (dest_apic_id & 0xFFu) << 24;
}
