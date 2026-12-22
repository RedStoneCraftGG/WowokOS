/*
 * WowokOS Next - rencana reservasi halaman MMIO (N8.4.4.1)
 */
#include "mmio_plan.h"

#include "wos/paging.h"
#include "wos/vmm.h"

static int overlaps_usable(uint64_t addr, uint64_t len, const wos_memdesc_t *mm,
                           uint64_t mm_count)
{
    if (len == 0 || mm == 0 || mm_count == 0)
        return 0;
    if (addr + len < addr)
        return 1;
    uint64_t end = addr + len;
    for (uint64_t i = 0; i < mm_count; i++) {
        if (mm[i].type != WOS_MEM_USABLE || mm[i].length == 0)
            continue;
        uint64_t dbase = mm[i].base;
        uint64_t dend = dbase + mm[i].length;
        if (dend < dbase)
            dend = UINT64_MAX;
        if (addr < dend && dbase < end)
            return 1;
    }
    return 0;
}

int mmio_range_valid(uint64_t addr, uint64_t len, const wos_memdesc_t *mm,
                     uint64_t mm_count)
{
    if (addr == 0 || len == 0)
        return 0;
    if (addr + len < addr)
        return 0;
    if (addr >= WOS_VMM_IDENTITY_BYTES)
        return 0;
    if (addr + len > WOS_VMM_IDENTITY_BYTES)
        return 0;
    if (overlaps_usable(addr, len, mm, mm_count))
        return 0;
    return 1;
}

int mmio_add_page(mmio_page_t *list, int *n, int cap, uint64_t addr)
{
    if (addr == 0)
        return 1;
    if ((addr & 0xFFFULL) != 0)
        return 1;
    if (addr < 0x100000ULL)
        return 1;
    if (addr > WOS_VMM_IDENTITY_BYTES - WOS_PAGE_SIZE)
        return 1;
    for (int i = 0; i < *n; i++)
        if (list[i].page == addr)
            return 1;
    if (*n >= cap)
        return 0;
    list[(*n)++] = (mmio_page_t){ addr };
    return 1;
}

int mmio_add_range(mmio_page_t *list, int *n, int cap, uint64_t base, uint64_t len)
{
    if (base == 0 || len == 0)
        return 1;
    if (base + len < base)
        return 1;
    uint64_t end = base + len;
    uint64_t pfn_first = base >> 12;
    uint64_t pfn_last = (end >> 12) + ((end & 0xFFFULL) != 0 ? 1ULL : 0ULL);
    for (uint64_t p = pfn_first; p < pfn_last; p++)
        if (!mmio_add_page(list, n, cap, p << 12))
            return 0;
    return 1;
}

static int lapic_candidate_ok(uint64_t addr, const wos_memdesc_t *mm, uint64_t mm_count)
{
    if (!madt_device_addr_ok(addr, 4096ULL, mm, mm_count))
        return 0;
    return 1;
}

int mmio_collect_lapic(mmio_page_t *list, int *n, int cap, uint64_t apic_msr,
                       uint64_t addr_mask, const apic_platform_result_t *pr,
                       const madt_info_t *madt, const wos_memdesc_t *mm,
                       uint64_t mm_count)
{
    uint64_t ctrl = WOS_APIC_BASE_BSP | WOS_APIC_BASE_X2APIC | WOS_APIC_BASE_ENABLE;
    if (addr_mask != 0 && (apic_msr & ~(addr_mask | ctrl)) == 0) {
        uint64_t a = apic_msr & addr_mask;
        if (lapic_candidate_ok(a, mm, mm_count)) {
            if (!mmio_add_page(list, n, cap, a))
                return 0;
        }
    }
    if (madt != 0) {
        uint64_t a = madt->local_apic_address;
        if (lapic_candidate_ok(a, mm, mm_count)) {
            if (!mmio_add_page(list, n, cap, a))
                return 0;
        }
    }
    if (pr != 0 && pr->status == WOS_APIC_OK) {
        if (lapic_candidate_ok(pr->phys, mm, mm_count)) {
            if (!mmio_add_page(list, n, cap, pr->phys))
                return 0;
        }
    }
    return 1;
}

int mmio_collect_ioapic(mmio_page_t *list, int *n, int cap, const madt_info_t *madt,
                        const wos_memdesc_t *mm, uint64_t mm_count)
{
    if (madt == 0)
        return 1;
    for (int i = 0; i < madt->ioapic_count; i++) {
        uint32_t a = madt->ioapic[i].address;
        if (!apic_ioapic_addr_valid(a))
            continue;
        if (!madt_device_addr_ok((uint64_t)a, 4096ULL, mm, mm_count))
            continue;
        if (!mmio_add_page(list, n, cap, (uint64_t)a))
            return 0;
    }
    return 1;
}
