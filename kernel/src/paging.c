/*
 * WowokOS Next - walker page table (N7.2, N8.4.4.1)
 *
 * Seluruh API publik menerima ALAMAT FISIK. Akses ke halaman tabel lewat
 * resolver (paging_phys_to_ptr) yang dipasang pemanggil:
 *   - kernel: identity (bootstrap) lalu physmap (setelah CR3 berpindah)
 *   - host  : arena simulasi PA -> pointer host
 * Tidak ada dereference langsung alamat fisik di berkas ini.
 */
#include "wos/paging.h"

/* --- resolver ---------------------------------------------------------- */

static paging_phys_resolve_fn g_resolve;
static void *g_resolve_ctx;

void paging_set_resolver(paging_phys_resolve_fn fn, void *ctx)
{
    g_resolve = fn;
    g_resolve_ctx = ctx;
}

void *paging_phys_to_ptr(uint64_t pa)
{
    if (g_resolve == 0)
        return 0;
    void *out = 0;
    if (!g_resolve(g_resolve_ctx, pa, &out))
        return 0;
    return out;
}

static int root_ok(uint64_t root_phys)
{
    return (root_phys != 0 && (root_phys & 0xFFFULL) == 0) ? 1 : 0;
}

/* --- walk (PA) --------------------------------------------------------- */

static uint64_t walk_entry_pa(uint64_t root_phys, uint64_t va)
{
    const uint64_t *l4 = paging_phys_to_ptr(root_phys);
    if (l4 == 0)
        return 0;

    uint64_t e = l4[PML4_INDEX(va)];
    if ((e & PTE_P) == 0 || (e & PTE_PS))
        return 0;

    const uint64_t *pdpt = paging_phys_to_ptr(e & PTE_ADDR_MASK);
    if (pdpt == 0)
        return 0;
    e = pdpt[PDPT_INDEX(va)];
    if ((e & PTE_P) == 0)
        return 0;
    if (e & PTE_PS)
        return e;

    const uint64_t *pd = paging_phys_to_ptr(e & PTE_ADDR_MASK);
    if (pd == 0)
        return 0;
    e = pd[PD_INDEX(va)];
    if ((e & PTE_P) == 0)
        return 0;
    if (e & PTE_PS)
        return e;

    const uint64_t *pt = paging_phys_to_ptr(e & PTE_ADDR_MASK);
    if (pt == 0)
        return 0;
    e = pt[PT_INDEX(va)];
    if ((e & PTE_P) == 0)
        return 0;
    return e;
}

uint64_t paging_walk_entry(uint64_t root_phys, uint64_t va)
{
    if (!root_ok(root_phys))
        return 0;
    return walk_entry_pa(root_phys, va);
}

uint64_t paging_walk(uint64_t root_phys, uint64_t va)
{
    if (!root_ok(root_phys))
        return 0;

    const uint64_t *l4 = paging_phys_to_ptr(root_phys);
    if (l4 == 0)
        return 0;

    uint64_t e = l4[PML4_INDEX(va)];
    if ((e & PTE_P) == 0 || (e & PTE_PS))
        return 0;

    const uint64_t *pdpt = paging_phys_to_ptr(e & PTE_ADDR_MASK);
    if (pdpt == 0)
        return 0;
    e = pdpt[PDPT_INDEX(va)];
    if ((e & PTE_P) == 0)
        return 0;
    if (e & PTE_PS) /* page 1 GiB */
        return (e & PTE_1G_MASK) | (va & 0x3FFFFFFFULL);

    const uint64_t *pd = paging_phys_to_ptr(e & PTE_ADDR_MASK);
    if (pd == 0)
        return 0;
    e = pd[PD_INDEX(va)];
    if ((e & PTE_P) == 0)
        return 0;
    if (e & PTE_PS) /* page 2 MiB */
        return (e & PTE_2M_MASK) | (va & 0x1FFFFFULL);

    const uint64_t *pt = paging_phys_to_ptr(e & PTE_ADDR_MASK);
    if (pt == 0)
        return 0;
    e = pt[PT_INDEX(va)];
    if ((e & PTE_P) == 0)
        return 0;
    return (e & PTE_ADDR_MASK) | (va & 0xFFFULL);
}

/* --- collect ----------------------------------------------------------- */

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

uint64_t paging_collect_tables(uint64_t root_phys, uint64_t *out, uint64_t cap)
{
    if (!root_ok(root_phys))
        return 0;

    const uint64_t *l4 = paging_phys_to_ptr(root_phys);
    if (l4 == 0)
        return 0;

    uint64_t count = 0;
    count += (uint64_t)push_unique(out, cap, count, root_phys);

    for (uint64_t i = 0; i < 512; i++) {
        uint64_t e = l4[i];
        if ((e & PTE_P) == 0 || (e & PTE_PS))
            continue;

        uint64_t pdpt_pa = e & PTE_ADDR_MASK;
        count += (uint64_t)push_unique(out, cap, count, pdpt_pa);
        const uint64_t *pdpt = paging_phys_to_ptr(pdpt_pa);
        if (pdpt == 0)
            continue;

        for (uint64_t j = 0; j < 512; j++) {
            uint64_t pe = pdpt[j];
            if ((pe & PTE_P) == 0 || (pe & PTE_PS))
                continue;

            uint64_t pd_pa = pe & PTE_ADDR_MASK;
            count += (uint64_t)push_unique(out, cap, count, pd_pa);
            const uint64_t *pd = paging_phys_to_ptr(pd_pa);
            if (pd == 0)
                continue;

            for (uint64_t k = 0; k < 512; k++) {
                uint64_t de = pd[k];
                if ((de & PTE_P) == 0 || (de & PTE_PS))
                    continue;
                uint64_t pt_pa = de & PTE_ADDR_MASK;
                count += (uint64_t)push_unique(out, cap, count, pt_pa);
            }
        }
    }
    return count;
}

/* --- flags / split ----------------------------------------------------- */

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

int paging_split_large(uint64_t pd_phys, uint64_t index, uint64_t pt_phys)
{
    if (index > 511)
        return 0;

    uint64_t *pd = paging_phys_to_ptr(pd_phys);
    uint64_t *pt = paging_phys_to_ptr(pt_phys);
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

/* --- pemetaan berakar -------------------------------------------------- */

#define PAGE_BYTES 4096ULL

int paging_va_canonical(uint64_t va)
{
    /* Bit 63:47 harus seluruhnya sama dengan bit 47. */
    int64_t hi = (int64_t)va >> 47;
    return (hi == 0 || hi == -1) ? 1 : 0;
}

int paging_walk_root(uint64_t root_phys, uint64_t va, uint64_t *pa_out,
                     uint64_t *flags_out)
{
    if (!root_ok(root_phys) || !paging_va_canonical(va))
        return 0;

    uint64_t e = walk_entry_pa(root_phys, va);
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
 * Mengembalikan alamat fisik tabel pada level berikutnya, mengalokasikannya
 * bila perlu. *created di-set 1 HANYA bila halaman baru benar-benar dibuat.
 */
static int map_next_level(uint64_t *entry, const paging_alloc_t *alloc,
                          uint64_t *made_page, uint64_t **made_slot,
                          uint64_t *child_pa, int *created)
{
    *created = 0;
    if ((*entry & PTE_P) != 0) {
        if ((*entry & PTE_PS) != 0)
            return 0; /* halaman besar: tidak dipecah di jalur ini */
        *child_pa = *entry & PTE_ADDR_MASK;
        return 1;
    }

    uint64_t page = alloc->alloc(alloc->ctx);
    if (page == 0)
        return 0;
    if ((page & 0xFFFULL) != 0)
        return 0; /* alokator wajib memberi halaman selaras 4096 */

    uint8_t *z = paging_phys_to_ptr(page);
    if (z == 0) {
        alloc->release(alloc->ctx, page);
        return 0;
    }
    for (uint64_t i = 0; i < PAGE_BYTES; i++)
        z[i] = 0;

    *entry = page | PTE_P | PTE_RW;
    *made_page = page;
    *made_slot = entry;
    *created = 1;
    *child_pa = page;
    return 1;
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

    uint64_t *l4 = paging_phys_to_ptr(root_phys);
    if (l4 == 0)
        return 0;

    uint64_t made_page[MAP_MAX_NEW_TABLES];
    uint64_t *made_slot[MAP_MAX_NEW_TABLES];
    uint64_t made = 0;
    uint64_t pdpt_pa = 0, pd_pa = 0, pt_pa = 0;
    int created = 0;

    if (!map_next_level(&l4[PML4_INDEX(va)], alloc, &made_page[made],
                        &made_slot[made], &pdpt_pa, &created))
        goto fail;
    made += (uint64_t)created;

    uint64_t *pdpt = paging_phys_to_ptr(pdpt_pa);
    if (pdpt == 0)
        goto fail;
    if (!map_next_level(&pdpt[PDPT_INDEX(va)], alloc, &made_page[made],
                        &made_slot[made], &pd_pa, &created))
        goto fail;
    made += (uint64_t)created;

    uint64_t *pd = paging_phys_to_ptr(pd_pa);
    if (pd == 0)
        goto fail;
    if (!map_next_level(&pd[PD_INDEX(va)], alloc, &made_page[made],
                        &made_slot[made], &pt_pa, &created))
        goto fail;
    made += (uint64_t)created;

    uint64_t *pt = paging_phys_to_ptr(pt_pa);
    if (pt == 0)
        goto fail;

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

    uint64_t *l4 = paging_phys_to_ptr(root_phys);
    if (l4 == 0)
        return 0;

    uint64_t e = l4[PML4_INDEX(va)];
    if ((e & PTE_P) == 0 || (e & PTE_PS) != 0)
        return 0;
    uint64_t *pdpt = paging_phys_to_ptr(e & PTE_ADDR_MASK);
    if (pdpt == 0)
        return 0;

    e = pdpt[PDPT_INDEX(va)];
    if ((e & PTE_P) == 0 || (e & PTE_PS) != 0)
        return 0;
    uint64_t *pd = paging_phys_to_ptr(e & PTE_ADDR_MASK);
    if (pd == 0)
        return 0;

    e = pd[PD_INDEX(va)];
    if ((e & PTE_P) == 0 || (e & PTE_PS) != 0)
        return 0;
    uint64_t *pt = paging_phys_to_ptr(e & PTE_ADDR_MASK);
    if (pt == 0)
        return 0;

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
