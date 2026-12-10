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

/* --- N8.4.3.2: pemetaan berakar --------------------------------------- */

/* Berkas ini sengaja tidak menyertakan pmm.h (lihat catatan di kepala
 * berkas), jadi ukuran halaman ditulis lokal. Nilainya harus sama dengan
 * WOS_PAGE_SIZE. */
#define PAGE_BYTES 4096ULL

int paging_va_canonical(uint64_t va)
{
    /* Bit 63:47 harus seluruhnya sama dengan bit 47. */
    int64_t hi = (int64_t)va >> 47;
    return (hi == 0 || hi == -1) ? 1 : 0;
}

static int root_ok(uint64_t root_phys)
{
    return (root_phys != 0 && (root_phys & 0xFFFULL) == 0) ? 1 : 0;
}

int paging_walk_root(uint64_t root_phys, uint64_t va, uint64_t *pa_out,
                     uint64_t *flags_out)
{
    if (!root_ok(root_phys) || !paging_va_canonical(va))
        return 0;

    const uint64_t *l4 = (const uint64_t *)(uintptr_t)root_phys;
    uint64_t e = paging_walk_entry(l4, va);
    if ((e & PTE_P) == 0)
        return 0;
    if (pa_out != 0)
        *pa_out = e & PTE_ADDR_MASK;
    if (flags_out != 0)
        *flags_out = e & ~PTE_ADDR_MASK;
    return 1;
}

/* Satu halaman tabel yang dibuat oleh pemanggilan ini, untuk rollback. */
#define MAP_MAX_NEW_TABLES 3

/*
 * Mengembalikan tabel pada level berikutnya, mengalokasikannya bila perlu.
 * *created di-set 1 HANYA bila halaman baru benar-benar dibuat; pemanggil
 * memakai penanda itu untuk rollback. Tanpa pemisahan ini, level yang sudah
 * ada akan ikut terhitung dan rollback akan menyentuh slot yang tidak pernah
 * diisi.
 */
static uint64_t *map_next_level(uint64_t *entry, const paging_alloc_t *alloc,
                                uint64_t *made_page, uint64_t **made_slot,
                                int *created)
{
    *created = 0;
    if ((*entry & PTE_P) != 0) {
        if ((*entry & PTE_PS) != 0)
            return 0; /* halaman besar: tidak dipecah di jalur ini */
        return (uint64_t *)(uintptr_t)(*entry & PTE_ADDR_MASK);
    }

    uint64_t page = alloc->alloc(alloc->ctx);
    if (page == 0)
        return 0;
    if ((page & 0xFFFULL) != 0)
        return 0; /* alokator wajib memberi halaman selaras 4096 */

    volatile uint8_t *z = (volatile uint8_t *)(uintptr_t)page;
    for (uint64_t i = 0; i < PAGE_BYTES; i++)
        z[i] = 0;

    *entry = page | PTE_P | PTE_RW;
    *made_page = page;
    *made_slot = entry;
    *created = 1;
    return (uint64_t *)(uintptr_t)page;
}

int paging_map4k_into(uint64_t root_phys, uint64_t va, uint64_t pa, uint64_t flags,
                      const paging_alloc_t *alloc, uint64_t *tables_out)
{
    if (tables_out != 0)
        *tables_out = 0;
    if (!root_ok(root_phys) || !paging_va_canonical(va))
        return 0;
    if ((va & 0xFFFULL) != 0 || (pa & 0xFFFULL) != 0)
        return 0;
    if ((flags & PTE_P) == 0)
        return 0;
    /* N8.4.3.2 belum memiliki pemetaan user: US ditolak di sini, bukan
     * diam-diam dibuang. */
    if ((flags & PTE_US) != 0)
        return 0;
    if (alloc == 0 || alloc->alloc == 0 || alloc->release == 0)
        return 0;

    uint64_t *l4 = (uint64_t *)(uintptr_t)root_phys;

    uint64_t made_page[MAP_MAX_NEW_TABLES];
    uint64_t *made_slot[MAP_MAX_NEW_TABLES];
    uint64_t made = 0;
    uint64_t *pdpt = 0;
    uint64_t *pd = 0;
    uint64_t *pt = 0;

    int created = 0;

    pdpt = map_next_level(&l4[PML4_INDEX(va)], alloc, &made_page[made],
                          &made_slot[made], &created);
    if (pdpt == 0)
        goto fail;
    made += (uint64_t)created;

    pd = map_next_level(&pdpt[PDPT_INDEX(va)], alloc, &made_page[made],
                        &made_slot[made], &created);
    if (pd == 0)
        goto fail;
    made += (uint64_t)created;

    pt = map_next_level(&pd[PD_INDEX(va)], alloc, &made_page[made],
                        &made_slot[made], &created);
    if (pt == 0)
        goto fail;
    made += (uint64_t)created;

    {
        uint64_t idx = PT_INDEX(va);
        if ((pt[idx] & PTE_P) != 0)
            goto fail; /* konflik: tidak pernah menimpa pemetaan yang ada */
        pt[idx] = (pa & PTE_ADDR_MASK) | flags;
    }

    if (tables_out != 0)
        *tables_out = made;
    return 1;

fail:
    /* Lepas hanya halaman tabel yang dibuat oleh pemanggilan ini, dari yang
     * paling dalam, sehingga tidak ada subtree setengah jadi yang tertinggal
     * dan tidak ada halaman tabel yang bocor. */
    while (made > 0) {
        made--;
        *made_slot[made] = 0;
        alloc->release(alloc->ctx, made_page[made]);
    }
    return 0;
}

int paging_unmap4k_into(uint64_t root_phys, uint64_t va)
{
    if (!root_ok(root_phys) || !paging_va_canonical(va))
        return 0;
    if ((va & 0xFFFULL) != 0)
        return 0;

    uint64_t *l4 = (uint64_t *)(uintptr_t)root_phys;

    uint64_t e = l4[PML4_INDEX(va)];
    if ((e & PTE_P) == 0 || (e & PTE_PS) != 0)
        return 0;
    uint64_t *pdpt = (uint64_t *)(uintptr_t)(e & PTE_ADDR_MASK);

    e = pdpt[PDPT_INDEX(va)];
    if ((e & PTE_P) == 0 || (e & PTE_PS) != 0)
        return 0;
    uint64_t *pd = (uint64_t *)(uintptr_t)(e & PTE_ADDR_MASK);

    e = pd[PD_INDEX(va)];
    if ((e & PTE_P) == 0 || (e & PTE_PS) != 0)
        return 0;
    uint64_t *pt = (uint64_t *)(uintptr_t)(e & PTE_ADDR_MASK);

    uint64_t idx = PT_INDEX(va);
    if ((pt[idx] & PTE_P) == 0)
        return 0;

    /* Hanya entri leaf yang dikosongkan. Halaman data dan halaman tabel
     * TIDAK dibebaskan: struktur page table saja tidak membuktikan
     * kepemilikan, dan subtree bersama (PML4[0]/PML4[511]) tidak boleh
     * disentuh. Reklamasi halaman adalah tugas aspace_destroy (N8.4.3.3). */
    pt[idx] = 0;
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
