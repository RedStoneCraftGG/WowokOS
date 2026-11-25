/*
 * WowokOS Next - walker page table (N7.2)
 *
 * Tidak mengalokasikan apa pun dan tidak menyentuh port I/O, sehingga dapat
 * diuji di host (tests/test_paging.c).
 */
#include "wos/paging.h"

uint64_t paging_walk(const uint64_t *pml4, uint64_t va)
{
    if (pml4 == 0)
        return 0;

    uint64_t e = pml4[PML4_INDEX(va)];
    if ((e & PTE_P) == 0 || (e & PTE_PS))
        return 0;

    const uint64_t *pdpt = (const uint64_t *)(uintptr_t)(e & PTE_ADDR_MASK);
    e = pdpt[PDPT_INDEX(va)];
    if ((e & PTE_P) == 0)
        return 0;
    if (e & PTE_PS) /* page 1 GiB */
        return (e & PTE_1G_MASK) | (va & 0x3FFFFFFFULL);

    const uint64_t *pd = (const uint64_t *)(uintptr_t)(e & PTE_ADDR_MASK);
    e = pd[PD_INDEX(va)];
    if ((e & PTE_P) == 0)
        return 0;
    if (e & PTE_PS) /* page 2 MiB */
        return (e & PTE_2M_MASK) | (va & 0x1FFFFFULL);

    const uint64_t *pt = (const uint64_t *)(uintptr_t)(e & PTE_ADDR_MASK);
    e = pt[PT_INDEX(va)];
    if ((e & PTE_P) == 0)
        return 0;
    return (e & PTE_ADDR_MASK) | (va & 0xFFFULL);
}

static int push_unique(uint64_t *out, uint64_t cap, uint64_t count, uint64_t value)
{
    if (out == 0)
        return 0;
    for (uint64_t i = 0; i < count && i < cap; i++)
        if (out[i] == value)
            return 0;
    if (count < cap)
        out[count] = value;
    return 1;
}

uint64_t paging_collect_tables(const uint64_t *pml4, uint64_t *out, uint64_t cap)
{
    if (pml4 == 0)
        return 0;

    uint64_t count = 0;
    count += (uint64_t)push_unique(out, cap, count, (uint64_t)(uintptr_t)pml4);

    for (uint64_t i = 0; i < 512; i++) {
        uint64_t e = pml4[i];
        if ((e & PTE_P) == 0 || (e & PTE_PS))
            continue;

        const uint64_t *pdpt = (const uint64_t *)(uintptr_t)(e & PTE_ADDR_MASK);
        count += (uint64_t)push_unique(out, cap, count, (uint64_t)(uintptr_t)pdpt);

        for (uint64_t j = 0; j < 512; j++) {
            uint64_t pe = pdpt[j];
            if ((pe & PTE_P) == 0 || (pe & PTE_PS))
                continue;

            const uint64_t *pd = (const uint64_t *)(uintptr_t)(pe & PTE_ADDR_MASK);
            count += (uint64_t)push_unique(out, cap, count, (uint64_t)(uintptr_t)pd);

            for (uint64_t k = 0; k < 512; k++) {
                uint64_t de = pd[k];
                if ((de & PTE_P) == 0 || (de & PTE_PS))
                    continue;
                const uint64_t *pt = (const uint64_t *)(uintptr_t)(de & PTE_ADDR_MASK);
                count += (uint64_t)push_unique(out, cap, count, (uint64_t)(uintptr_t)pt);
            }
        }
    }
    return count;
}

uint64_t paging_walk_entry(const uint64_t *pml4, uint64_t va)
{
    if (pml4 == 0)
        return 0;

    uint64_t e = pml4[PML4_INDEX(va)];
    if ((e & PTE_P) == 0 || (e & PTE_PS))
        return 0;

    const uint64_t *pdpt = (const uint64_t *)(uintptr_t)(e & PTE_ADDR_MASK);
    e = pdpt[PDPT_INDEX(va)];
    if ((e & PTE_P) == 0)
        return 0;
    if (e & PTE_PS)
        return e;

    const uint64_t *pd = (const uint64_t *)(uintptr_t)(e & PTE_ADDR_MASK);
    e = pd[PD_INDEX(va)];
    if ((e & PTE_P) == 0)
        return 0;
    if (e & PTE_PS)
        return e;

    const uint64_t *pt = (const uint64_t *)(uintptr_t)(e & PTE_ADDR_MASK);
    e = pt[PT_INDEX(va)];
    if ((e & PTE_P) == 0)
        return 0;
    return e;
}

uint64_t paging_kernel_flags(uint64_t va, uint64_t text_start, uint64_t rodata_start,
                             uint64_t data_start, uint64_t kernel_end, int nx)
{
    uint64_t nx_bit = nx ? PTE_NX : 0;

    if (va < text_start || va >= kernel_end)
        return PTE_P | PTE_RW | nx_bit; /* padding / di luar image */

    if (va < rodata_start)
        return PTE_P; /* .text: read-only, executable (tanpa NX) */

    if (va < data_start)
        return PTE_P | nx_bit; /* .rodata: read-only, NX */

    return PTE_P | PTE_RW | nx_bit; /* .data/.bss: writable, NX */
}

int paging_split_large(uint64_t *pd, uint64_t index, uint64_t *pt)
{
    if (pd == 0 || pt == 0)
        return 0;

    uint64_t e = pd[index];
    if ((e & PTE_P) == 0 || (e & PTE_PS) == 0)
        return 0;

    /* Tanpa dukungan PAT, bit 12 pada halaman 2 MiB berarti PAT dan tidak
     * dapat dipindahkan ke entri 4 KiB (di sana bit 12 adalah bagian
     * alamat). Menyalinnya akan menghasilkan alamat fisik yang salah,
     * jadi entri seperti ini ditolak alih-alih ditebak. */
    if (e & PTE_PAT_LARGE)
        return 0;

    uint64_t base = e & PTE_2M_MASK;
    uint64_t flags = e & ~(PTE_2M_MASK | PTE_PS | PTE_PAT_LARGE);

    for (uint64_t i = 0; i < 512; i++)
        pt[i] = (base + i * 0x1000ULL) | flags;

    return 1;
}

uint64_t paging_mmio_flags(int nx)
{
    return PTE_P | PTE_RW | PTE_PCD | PTE_PWT | (nx ? PTE_NX : 0);
}

int paging_leaf_mismatch(uint64_t leaf, uint64_t expect_pa)
{
    if ((leaf & PTE_P) == 0)
        return 0;
    return (leaf & PTE_ADDR_MASK) != (expect_pa & PTE_ADDR_MASK);
}
