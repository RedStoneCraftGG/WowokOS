/*
 * WowokOS Next - kernel-owned paging + proteksi memori (N7.2, N7.3)
 *
 * Urutan yang dipegang:
 *   1. bangun page table baru dari PMM (permission per section)
 *   2. aktifkan EFER.NXE (bila didukung) dan CR0.WP
 *   3. validasi seluruh pemetaan penting SEBELUM CR3 dipindahkan
 *   4. pindahkan CR3
 *   5. verifikasi akses setelah migrasi
 *
 * Identity 0..8 GiB tetap dipetakan, tetapi NX dan permission-nya dibuat
 * mencerminkan pemetaan higher-half untuk jendela image kernel. Tanpa itu,
 * alias identity pada alamat fisik kernel akan tetap writable/executable
 * dan membatalkan seluruh tujuan proteksi.
 */
#include "wos/console.h"
#include "wos/cpu.h"
#include "wos/heap.h"
#include "wos/log.h"
#include "vmm_guard.h"

#include "wos/paging.h"
#include "wos/string.h"
#include "wos/vmm.h"

#define LARGE_PAGE 0x200000ULL
#define PAGE_MASK_2M 0x1FFFFFULL

#define CR0_WP_BIT (1ULL << 16)
#define EFER_NXE_BIT (1ULL << 11)
#define MSR_EFER 0xC0000080u

extern uint8_t __kernel_text_start[];
extern uint8_t __kernel_rodata_start[];
extern uint8_t __kernel_data_start[];
extern uint8_t __kernel_end[];

static volatile uint64_t g_probe;

/*
 * Penulisan entri page table dipisah ke fungsi noinline. Penulisan langsung
 * di dalam vmm_build pernah salah dikompilasi ketika makro indeks masih
 * mengandung undefined behavior; memisahkannya membuat penulisan eksplisit.
 */
__attribute__((noinline)) static void pt_set(uint64_t *table, uint64_t index, uint64_t value)
{
    volatile uint64_t *e = &((volatile uint64_t *)table)[index];
    *e = value;
}

static uint64_t alloc_table(pmm_t *pmm, uint64_t *count, uint64_t **ptr_out)
{
    uint64_t phys = pmm_alloc(pmm);
    if (phys == 0)
        return 0;
    uint8_t *p = (uint8_t *)paging_phys_to_ptr(phys);
    if (p == 0) {
        (void)pmm_free(pmm, phys, 1);
        return 0;
    }
    for (uint64_t i = 0; i < WOS_PAGE_SIZE; i++)
        p[i] = 0;
    (*count)++;
    if (ptr_out != 0)
        *ptr_out = (uint64_t *)p;
    return phys;
}

/* --- N8.4.4.1: resolver alamat fisik ---------------------------------- */

static pmm_t *g_physmap_pmm;

static int vmm_resolve_identity(void *ctx, uint64_t pa, void **out)
{
    (void)ctx;
    if (out == 0)
        return 0;
    if ((pa & 0xFFFULL) != 0)
        return 0;
    if (pa + WOS_PAGE_SIZE < pa)
        return 0;
    if (pa + WOS_PAGE_SIZE > WOS_VMM_IDENTITY_BYTES)
        return 0;
    *out = (void *)(uintptr_t)pa;
    return 1;
}

static int vmm_resolve_physmap(void *ctx, uint64_t pa, void **out)
{
    (void)ctx;
    if (out == 0 || g_physmap_pmm == 0)
        return 0;
    if ((pa & 0xFFFULL) != 0)
        return 0;
    if (pa >= WOS_PMM_MAX_BYTES)
        return 0;
    if (pa + WOS_PAGE_SIZE < pa)
        return 0;
    uint64_t pfn = pa / WOS_PAGE_SIZE;
    if (pfn >= g_physmap_pmm->pages)
        return 0;
    if (pmm_state(g_physmap_pmm, pfn) == WOS_PMM_RESERVED)
        return 0;
    *out = (void *)(uintptr_t)(WOS_PHYS_MAP_BASE + pa);
    return 1;
}

void vmm_resolver_bootstrap(void)
{
    paging_set_resolver(vmm_resolve_identity, 0);
}

/*
 * Membangun direct physical map di PML4[511] PDPT[0..7] (N8.4.4.1).
 * Hanya halaman dengan pmm_state != RESERVED yang dipetakan; bitmap PMM
 * final adalah sumber kebenaran. Head/tail 4 KiB, tengah 2 MiB.
 */
static int physmap_map_run(uint64_t *pdpt, uint64_t va, uint64_t pa, uint64_t len,
                           uint64_t flags, pmm_t *pmm, uint64_t *count)
{
    uint64_t end = va + len;
    while (va < end) {
        uint64_t pdpt_i = PDPT_INDEX(va);
        uint64_t pd_pa = pdpt[pdpt_i] & PTE_ADDR_MASK;
        uint64_t *pd = 0;
        if ((pdpt[pdpt_i] & PTE_P) == 0) {
            pd_pa = alloc_table(pmm, count, &pd);
            if (pd_pa == 0)
                return 0;
            pt_set(pdpt, pdpt_i, pd_pa | PTE_P | PTE_RW);
        } else {
            pd = (uint64_t *)paging_phys_to_ptr(pd_pa);
            if (pd == 0)
                return 0;
        }
        uint64_t pdi = PD_INDEX(va);

        if ((va & (LARGE_PAGE - 1)) == 0 && end - va >= LARGE_PAGE) {
            if ((pd[pdi] & PTE_P) != 0)
                return 0; /* konflik: tidak pernah menimpa */
            pt_set(pd, pdi, (pa & PTE_2M_MASK) | flags | PTE_PS);
            va += LARGE_PAGE;
            pa += LARGE_PAGE;
            continue;
        }

        uint64_t pt_pa = pd[pdi] & PTE_ADDR_MASK;
        uint64_t *pt = 0;
        if ((pd[pdi] & PTE_P) == 0) {
            pt_pa = alloc_table(pmm, count, &pt);
            if (pt_pa == 0)
                return 0;
            pt_set(pd, pdi, pt_pa | PTE_P | PTE_RW);
        } else if ((pd[pdi] & PTE_PS) != 0) {
            return 0; /* 2 MiB sudah terpasang: bukan jalur 4 KiB */
        } else {
            pt = (uint64_t *)paging_phys_to_ptr(pt_pa);
            if (pt == 0)
                return 0;
        }
        uint64_t pti = PT_INDEX(va);
        if ((pt[pti] & PTE_P) != 0)
            return 0;
        pt_set(pt, pti, (pa & PTE_ADDR_MASK) | flags);
        va += WOS_PAGE_SIZE;
        pa += WOS_PAGE_SIZE;
    }
    return 1;
}

static int physmap_build(uint64_t *pdpt, pmm_t *pmm, uint64_t flags, uint64_t *count)
{
    /* Memindai bitmap langsung (2 bit per halaman) dan melompati byte yang
     * seluruhnya RESERVED (0x55) agar tidak memanggil pmm_state per PFN. */
    const uint8_t *map = pmm->map;
    uint64_t pfn = 0;
    while (pfn < pmm->pages) {
        if ((pfn & 3u) == 0) {
            if (map[pfn >> 2] == 0x55) {
                pfn += 4;
                if (pfn > pmm->pages)
                    pfn = pmm->pages;
                continue;
            }
        }
        if (((map[pfn >> 2] >> ((pfn & 3u) * 2)) & 3u) == WOS_PMM_RESERVED) {
            pfn++;
            continue;
        }
        uint64_t start = pfn;
        while (pfn < pmm->pages) {
            if ((pfn & 3u) == 0 && map[pfn >> 2] == 0x55)
                break;
            if (((map[pfn >> 2] >> ((pfn & 3u) * 2)) & 3u) == WOS_PMM_RESERVED)
                break;
            pfn++;
        }
        uint64_t pa = start * WOS_PAGE_SIZE;
        uint64_t len = (pfn - start) * WOS_PAGE_SIZE;
        uint64_t va = WOS_PHYS_MAP_BASE + pa;
        if (!physmap_map_run(pdpt, va, pa, len, flags, pmm, count))
            return 0;
    }
    return 1;
}

int vmm_build(vmm_state_t *st, pmm_t *pmm, const wos_bootinfo_t *bi, int nx_supported)
{
    memset(st, 0, sizeof(*st));
    st->nx_supported = nx_supported ? 1 : 0;

    __asm__ volatile("mov %%cr3, %0" : "=r"(st->old_cr3));
    st->old_cr3 &= PTE_ADDR_MASK;

    st->loader_tables = paging_collect_tables(st->old_cr3,
                                              st->loader_table_addrs, 16);
    st->loader_tables_freed = 0;

    const uint64_t nx_bit = st->nx_supported ? PTE_NX : 0;
    uint64_t count = 0;

    uint64_t *pml4 = 0;
    uint64_t pml4_pa = alloc_table(pmm, &count, &pml4);
    if (pml4_pa == 0) {
        klog(WOS_LOG_ERROR, "vmm: gagal mengalokasikan PML4");
        return 0;
    }
    uint64_t *pdpt_low = 0;
    uint64_t pdpt_low_pa = alloc_table(pmm, &count, &pdpt_low);
    if (pdpt_low_pa == 0) {
        klog(WOS_LOG_ERROR, "vmm: gagal mengalokasikan PDPT identitas");
        return 0;
    }
    uint64_t *pdpt_high = 0;
    uint64_t pdpt_high_pa = alloc_table(pmm, &count, &pdpt_high);
    if (pdpt_high_pa == 0) {
        klog(WOS_LOG_ERROR, "vmm: gagal mengalokasikan PDPT higher-half");
        return 0;
    }
    uint64_t *pd_kernel = 0;
    uint64_t pd_kernel_pa = alloc_table(pmm, &count, &pd_kernel);
    if (pd_kernel_pa == 0) {
        klog(WOS_LOG_ERROR, "vmm: gagal mengalokasikan PD kernel");
        return 0;
    }

    /* --- identity 0..8 GiB, 2 MiB per halaman, NX --- */
    pt_set(pml4, PML4_INDEX(0), pdpt_low_pa | PTE_P | PTE_RW);

    uint64_t *pds[8];
    for (uint64_t gb = 0; gb < (WOS_VMM_IDENTITY_BYTES >> 30); gb++) {
        uint64_t pd_pa = alloc_table(pmm, &count, &pds[gb]);
        if (pd_pa == 0) {
            klog(WOS_LOG_ERROR, "vmm: gagal mengalokasikan page directory");
            return 0;
        }
        pt_set(pdpt_low, gb, pd_pa | PTE_P | PTE_RW);
        for (uint64_t j = 0; j < 512; j++)
            pt_set(pds[gb], j,
                   (gb << 30) + (j << 21) | PTE_P | PTE_RW | PTE_PS | nx_bit);
    }
    st->identity_kept = 1;
    st->identity_bytes = WOS_VMM_IDENTITY_BYTES;

    /* --- image kernel di higher-half: halaman 4 KiB dengan permission --- */
    uint64_t text_start = (uint64_t)(uintptr_t)__kernel_text_start;
    uint64_t rodata_start = (uint64_t)(uintptr_t)__kernel_rodata_start;
    uint64_t data_start = (uint64_t)(uintptr_t)__kernel_data_start;
    uint64_t image_end = WOS_VMM_KERNEL_VMA + bi->kernel_size;

    pt_set(pml4, PML4_INDEX(WOS_VMM_KERNEL_VMA), pdpt_high_pa | PTE_P | PTE_RW);
    pt_set(pdpt_high, PDPT_INDEX(WOS_VMM_KERNEL_VMA), pd_kernel_pa | PTE_P | PTE_RW);

    uint64_t windows = (bi->kernel_size + LARGE_PAGE - 1) / LARGE_PAGE;
    if (windows == 0)
        windows = 1;
    if (windows > 256) {
        klog(WOS_LOG_ERROR, "vmm: image kernel melebihi 512 MiB");
        return 0;
    }

    for (uint64_t w = 0; w < windows; w++) {
        uint64_t *pt = 0;
        uint64_t pt_pa = alloc_table(pmm, &count, &pt);
        if (pt_pa == 0) {
            klog(WOS_LOG_ERROR, "vmm: gagal mengalokasikan PT kernel");
            return 0;
        }
        pt_set(pd_kernel, w, pt_pa | PTE_P | PTE_RW);

        for (uint64_t j = 0; j < 512; j++) {
            uint64_t off = w * LARGE_PAGE + j * WOS_PAGE_SIZE;
            uint64_t pa = bi->kernel_phys_base + off;
            uint64_t va = WOS_VMM_KERNEL_VMA + off;

            if (off >= bi->kernel_size) {
                pt_set(pt, j, pa | PTE_P | PTE_RW | nx_bit);
                continue;
            }
            uint64_t flags =
                paging_kernel_flags(va, text_start, rodata_start, data_start, image_end,
                                    st->nx_supported);
            pt_set(pt, j, pa | flags);

            if (va < rodata_start)
                st->text_pages++;
            else if (va < data_start)
                st->rodata_pages++;
            else
                st->data_pages++;
        }
    }

    /* --- alias identity untuk jendela image kernel ---
     * Tanpa ini, alamat fisik kernel tetap RWX lewat identity mapping dan
     * proteksi di higher-half bisa dilewati. Permission dibuat sama,
     * tetapi selalu NX karena eksekusi hanya lewat higher-half. */
    for (uint64_t w = 0; w < windows; w++) {
        uint64_t pa_base = bi->kernel_phys_base + w * LARGE_PAGE;
        uint64_t gb = pa_base >> 30;
        uint64_t pd_index = PD_INDEX(pa_base);
        if (gb >= (WOS_VMM_IDENTITY_BYTES >> 30))
            return 0;

        uint64_t *pt = 0;
        uint64_t pt_pa = alloc_table(pmm, &count, &pt);
        if (pt_pa == 0) {
            klog(WOS_LOG_ERROR, "vmm: gagal mengalokasikan PT alias identity");
            return 0;
        }
        pt_set(pds[gb], pd_index, pt_pa | PTE_P | PTE_RW);

        for (uint64_t j = 0; j < 512; j++) {
            uint64_t pa = pa_base + j * WOS_PAGE_SIZE;
            uint64_t off = w * LARGE_PAGE + j * WOS_PAGE_SIZE;
            uint64_t flags;
            if (off >= bi->kernel_size) {
                flags = PTE_P | PTE_RW | nx_bit;
            } else {
                flags = paging_kernel_flags(WOS_VMM_KERNEL_VMA + off, text_start, rodata_start,
                                            data_start, image_end, 1);
                /* Alias identity tidak pernah executable: eksekusi hanya
                 * lewat higher-half. */
                if (st->nx_supported)
                    flags |= PTE_NX;
                else
                    flags &= ~PTE_NX;
            }
            pt_set(pt, j, pa | flags);
        }
    }

    /* --- framebuffer: writable, NX --- */
    if (bi->fb.virt_base != 0 && bi->fb.phys_base != 0 && bi->fb.size != 0) {
        uint64_t off = bi->fb.phys_base & PAGE_MASK_2M;
        uint64_t base = bi->fb.phys_base - off;
        uint64_t span = bi->fb.size + off;
        uint64_t npages = (span + LARGE_PAGE - 1) / LARGE_PAGE;
        uint64_t pd_index = (bi->fb.virt_base - WOS_VMM_KERNEL_VMA) >> 21;

        if (pd_index < windows || pd_index + npages > 512) {
            klog(WOS_LOG_ERROR, "vmm: framebuffer bertabrakan dengan image kernel");
            return 0;
        }
        for (uint64_t i = 0; i < npages; i++)
            pt_set(pd_kernel, pd_index + i,
                   (base + i * LARGE_PAGE) | PTE_P | PTE_RW | PTE_PS | PTE_PCD | nx_bit);
        st->fb_pages = npages;
    }

    st->kernel_pages = windows;

    /* --- N8.4.4.1: direct physical map di PML4[511] PDPT[0..7] --- */
    g_physmap_pmm = pmm;
    if (!physmap_build(pdpt_high, pmm, PTE_P | PTE_RW | nx_bit, &count)) {
        klog(WOS_LOG_ERROR, "vmm: gagal membangun physmap");
        return 0;
    }

    st->new_cr3 = pml4_pa;
    st->table_pages = count;
    return 1;
}

int vmm_enable_protection(vmm_state_t *st)
{
    /* NX: CPUID hanya menyatakan dukungan; keadaan sebenarnya dibaca dari
     * EFER setelah ditulis, bukan diasumsikan. */
    if (st->nx_supported) {
        uint64_t efer = cpu_read_msr(MSR_EFER);
        if ((efer & EFER_NXE_BIT) == 0) {
            cpu_write_msr(MSR_EFER, efer | EFER_NXE_BIT);
            st->nx_enabled_now = 1;
        }
    }

    uint64_t cr0 = cpu_read_cr0();
    if ((cr0 & CR0_WP_BIT) == 0) {
        cpu_write_cr0(cr0 | CR0_WP_BIT);
        st->wp_enabled_now = 1;
    }

    st->efer = cpu_read_efer();
    st->cr0 = cpu_read_cr0();
    st->nx_active = (st->efer & EFER_NXE_BIT) != 0;
    st->wp_active = (st->cr0 & CR0_WP_BIT) != 0;

    if (st->nx_supported && !st->nx_active) {
        klog(WOS_LOG_ERROR, "vmm: EFER.NXE gagal diaktifkan");
        return 0;
    }
    if (!st->wp_active) {
        klog(WOS_LOG_ERROR, "vmm: CR0.WP gagal diaktifkan");
        return 0;
    }
    return 1;
}

int vmm_validate(const vmm_state_t *st, pmm_t *pmm, const wos_bootinfo_t *bi)
{
    uint64_t root = st->new_cr3;
    if (root == 0)
        return 0;

    uint64_t entry_pa = bi->kernel_phys_base + (bi->kernel_entry - bi->kernel_virt_base);
    if (paging_walk(root, bi->kernel_entry) != entry_pa) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada entry kernel");
        return 0;
    }

    /* .text harus executable dan read-only. */
    uint64_t text_entry = paging_walk_entry(root, bi->kernel_entry);
    if ((text_entry & PTE_RW) || (text_entry & PTE_NX)) {
        klog(WOS_LOG_ERROR, "vmm: halaman .text tidak read-only/executable");
        return 0;
    }

    /* .rodata read-only dan NX. */
    uint64_t ro_entry = paging_walk_entry(root, (uint64_t)(uintptr_t)__kernel_rodata_start);
    if ((ro_entry & PTE_RW) || (st->nx_supported && !(ro_entry & PTE_NX))) {
        klog(WOS_LOG_ERROR, "vmm: halaman .rodata tidak read-only/NX");
        return 0;
    }

    /* .data writable dan NX. */
    uint64_t data_entry = paging_walk_entry(root, (uint64_t)(uintptr_t)__kernel_data_start);
    if (!(data_entry & PTE_RW) || (st->nx_supported && !(data_entry & PTE_NX))) {
        klog(WOS_LOG_ERROR, "vmm: halaman .data tidak writable/NX");
        return 0;
    }

    uint64_t sp;
    __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
    if (paging_walk(root, sp) == 0) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada stack");
        return 0;
    }

    if (paging_walk(root, (uint64_t)(uintptr_t)bi) != (uint64_t)(uintptr_t)bi) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada BootInfo");
        return 0;
    }
    if (paging_walk(root, bi->memmap_ptr) != bi->memmap_ptr) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada memory map");
        return 0;
    }
    if (bi->rsdp_phys && paging_walk(root, bi->rsdp_phys) != bi->rsdp_phys) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada ACPI");
        return 0;
    }
    if (bi->fb.virt_base && paging_walk(root, bi->fb.virt_base) != bi->fb.phys_base) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada framebuffer");
        return 0;
    }
    if (paging_walk(root, 0x100000) != 0x100000) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada identity");
        return 0;
    }

    /* Alias identity pada alamat fisik kernel tidak boleh writable untuk
     * .text, dan tidak boleh executable sama sekali. */
    uint64_t alias = paging_walk_entry(root, bi->kernel_phys_base);
    if (alias & PTE_RW) {
        klog(WOS_LOG_ERROR, "vmm: alias identity .text masih writable");
        return 0;
    }
    if (st->nx_supported && !(alias & PTE_NX)) {
        klog(WOS_LOG_ERROR, "vmm: alias identity masih executable");
        return 0;
    }

    uint64_t tabs[40];
    uint64_t n = paging_collect_tables(root, tabs, 40);
    if (n != st->table_pages) {
        klog(WOS_LOG_ERROR, "vmm: jumlah halaman tabel tidak cocok");
        return 0;
    }
    for (uint64_t i = 0; i < n; i++)
        if (pmm_state(pmm, tabs[i] / WOS_PAGE_SIZE) != WOS_PMM_ALLOCATED) {
            klog(WOS_LOG_ERROR, "vmm: halaman tabel tidak tercatat ALLOCATED");
            return 0;
        }

    return 1;
}

/* Root kernel yang sedang aktif; dipakai guard shared-slot (N8.4.3.6). */
static uint64_t g_kernel_root;

void vmm_switch(vmm_state_t *st)
{
    uint64_t cr3 = st->new_cr3;
    g_kernel_root = cr3;
    __asm__ volatile("movq %0, %%cr3" ::"r"(cr3) : "memory");
    /* Resolver physmap dipasang tepat setelah CR3 berpindah, tanpa
     * pemanggilan API paging di antaranya. */
    paging_set_resolver(vmm_resolve_physmap, 0);
    st->switched = 1;
}

int vmm_post_check(const vmm_state_t *st, const wos_bootinfo_t *bi)
{
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    if ((cr3 & PTE_ADDR_MASK) != st->new_cr3)
        return 0;

    g_probe = 0x5A5A5A5A5A5A5A5AULL;
    if (g_probe != 0x5A5A5A5A5A5A5A5AULL)
        return 0;

    if (bi->magic != WOS_BOOTINFO_MAGIC || bi->memmap_count == 0)
        return 0;
    const wos_memdesc_t *d = (const wos_memdesc_t *)(uintptr_t)bi->memmap_ptr;
    if (d[0].length == 0 && d[1].length == 0)
        return 0;

    if (bi->fb.virt_base) {
        volatile uint32_t *px = (volatile uint32_t *)(uintptr_t)bi->fb.virt_base;
        (void)*px;
    }
    return 1;
}

int vmm_read_check(void)
{
    /* Baca sah dari .text dan .rodata harus tetap berhasil di bawah proteksi. */
    const volatile uint8_t *text = (const volatile uint8_t *)__kernel_text_start;
    const volatile uint8_t *rodata = (const volatile uint8_t *)__kernel_rodata_start;

    g_probe = (uint64_t)text[0] + text[16] + rodata[0] + rodata[64];
    return 1;
}

/* --- N8.4.3.2: pemetaan berakar -------------------------------------- */

uint64_t vmm_active_root(void)
{
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    return cr3 & PTE_ADDR_MASK;
}

static uint64_t vmm_tbl_alloc(void *ctx)
{
    return pmm_alloc((pmm_t *)ctx);
}

static void vmm_tbl_release(void *ctx, uint64_t page)
{
    (void)pmm_free((pmm_t *)ctx, page, 1);
}

int vmm_map_phys_into(pmm_t *pmm, uint64_t root_phys, uint64_t va, uint64_t pa,
                      uint64_t bytes, uint64_t flags, uint64_t *pages_out,
                      uint64_t *tables_out)
{
    if (pages_out != 0)
        *pages_out = 0;
    if (tables_out != 0)
        *tables_out = 0;
    if (pmm == 0 || bytes == 0 || (bytes & 0xFFFULL) != 0)
        return 0;
    if (va + bytes < va || pa + bytes < pa)
        return 0; /* overflow */
    /* N8.4.3.6: guard shared-slot + validasi range sebelum tabel disentuh. */
    if (!vmm_pa_range_ok(pa, bytes))
        return 0;
    if (!vmm_va_range_ok(root_phys, g_kernel_root, va, bytes))
        return 0;

    paging_alloc_t al = {vmm_tbl_alloc, vmm_tbl_release, pmm};
    uint64_t pages = 0;
    uint64_t tables = 0;

    for (uint64_t off = 0; off < bytes; off += WOS_PAGE_SIZE) {
        uint64_t t = 0;
        if (!paging_map4k_into(root_phys, va + off, pa + off, flags, &al, &t)) {
            /* Berhenti pada kegagalan pertama. Halaman yang sudah terpetakan
             * dibiarkan, sama seperti perilaku vmm_map_range() sebelumnya;
             * subtree halaman yang gagal sudah di-rollback oleh
             * paging_map4k_into(). */
            if (pages_out != 0)
                *pages_out = pages;
            if (tables_out != 0)
                *tables_out = tables;
            return 0;
        }
        pages++;
        tables += t;
    }

    if (pages_out != 0)
        *pages_out = pages;
    if (tables_out != 0)
        *tables_out = tables;

    /* Hanya root aktif yang punya terjemahan di TLB perangkat keras ini. */
    if (root_phys == vmm_active_root()) {
        uint64_t self = vmm_active_root();
        __asm__ volatile("movq %0, %%cr3" ::"r"(self) : "memory");
    }
    return 1;
}

int vmm_map_range_into(pmm_t *pmm, uint64_t root_phys, uint64_t va, uint64_t bytes,
                       uint64_t *pages_out, uint64_t *tables_out)
{
    if (pages_out != 0)
        *pages_out = 0;
    if (tables_out != 0)
        *tables_out = 0;
    if (pmm == 0 || bytes == 0)
        return 0;
    if (!vmm_va_range_ok(root_phys, g_kernel_root, va, bytes))
        return 0;

    paging_alloc_t al = {vmm_tbl_alloc, vmm_tbl_release, pmm};
    uint64_t pages = 0;
    uint64_t tables = 0;
    uint64_t start = va & ~0xFFFULL;
    uint64_t end = va + bytes;

    for (uint64_t a = start; a < end; a += WOS_PAGE_SIZE) {
        uint64_t pa = pmm_alloc(pmm);
        if (pa == 0)
            return 0;

        volatile uint8_t *z = (volatile uint8_t *)paging_phys_to_ptr(pa);
        if (z == 0) {
            pmm_free(pmm, pa, 1);
            return 0;
        }
        for (uint64_t i = 0; i < WOS_PAGE_SIZE; i++)
            z[i] = 0;

        uint64_t t = 0;
        if (!paging_map4k_into(root_phys, a, pa, PTE_P | PTE_RW | PTE_NX, &al, &t)) {
            pmm_free(pmm, pa, 1);
            return 0;
        }
        pages++;
        tables += t;
    }

    if (pages_out != 0)
        *pages_out = pages;
    if (tables_out != 0)
        *tables_out = tables;

    if (root_phys == vmm_active_root()) {
        uint64_t self = vmm_active_root();
        __asm__ volatile("movq %0, %%cr3" ::"r"(self) : "memory");
    }
    return 1;
}

uint64_t vmm_unmap_into(uint64_t root_phys, uint64_t va, uint64_t pages)
{
    if (pages == 0 || pages > (UINT64_MAX / WOS_PAGE_SIZE))
        return 0;
    if (!vmm_va_range_ok(root_phys, g_kernel_root, va, pages * WOS_PAGE_SIZE))
        return 0;

    uint64_t done = 0;
    for (uint64_t i = 0; i < pages; i++) {
        if (!paging_unmap4k_into(root_phys, va + i * WOS_PAGE_SIZE))
            break;
        done++;
    }
    if (done != 0 && root_phys == vmm_active_root()) {
        uint64_t self = vmm_active_root();
        __asm__ volatile("movq %0, %%cr3" ::"r"(self) : "memory");
    }
    return done;
}

int vmm_walk_root(uint64_t root_phys, uint64_t va, uint64_t *pa_out,
                  uint64_t *flags_out)
{
    return paging_walk_root(root_phys, va, pa_out, flags_out);
}

int vmm_map_range(pmm_t *pmm, uint64_t va, uint64_t bytes, uint64_t *pages_out,
                  uint64_t *tables_out)
{
    /* Wrapper kompatibel: selalu menargetkan root aktif, sehingga flush TLB
     * tetap dilakukan seperti sebelumnya. */
    return vmm_map_range_into(pmm, vmm_active_root(), va, bytes, pages_out, tables_out);
}

uint64_t vmm_pat_read(void)
{
    uint64_t msr = cpu_read_msr(WOS_PAT_MSR);
#ifdef WOS_FAULT_PAT_NONUC
    /* Nilai sintetis: entri 3 (indeks MMIO) diubah menjadi WC. MSR asli
     * TIDAK ditulis — tujuannya hanya membuktikan bahwa kernel berhenti
     * mengklaim UC ketika tabel PAT tidak mendukungnya. */
    msr = (msr & ~(0xFFULL << 24)) | ((uint64_t)WOS_PAT_TYPE_WC << 24);
#endif
    return msr;
}

/* Membersihkan TLB dengan memuat ulang CR3. PGE tidak dipakai, jadi semua
 * entri non-global ikut terbuang. */
static void tlb_flush(void)
{
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    __asm__ volatile("movq %0, %%cr3" ::"r"(cr3) : "memory");
}

int vmm_map_mmio(pmm_t *pmm, uint64_t phys, uint64_t bytes, uint64_t *va_out,
                 vmm_mmio_stat_t *stat)
{
    if (pmm == 0 || bytes == 0)
        return 0;
    if ((phys & 0xFFFULL) != 0)
        return 0;
    if (phys + bytes < phys) /* overflow */
        return 0;
    if (phys + bytes > WOS_VMM_IDENTITY_BYTES)
        return 0; /* di luar jendela identitas yang dipetakan loader */

    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    uint64_t root = cr3 & PTE_ADDR_MASK;
    uint64_t *l4 = paging_phys_to_ptr(root);
    if (l4 == 0)
        return 0;

    const int nx = (cpu_read_efer() & EFER_NXE_BIT) != 0;
    const uint64_t mmio_flags = paging_mmio_flags(nx);

    /* PCD=1 PWT=1 PAT=0 hanya berarti UC bila entri PAT indeks 3 memang UC.
     * Tanpa pemeriksaan ini, "UC" hanyalah asumsi tentang nilai MSR. */
    pat_table_t pat;
    pat_decode(vmm_pat_read(), &pat);
    if (!pat_mmio_is_uc(&pat)) {
        klog(WOS_LOG_ERROR, "vmm: PAT indeks 3 bukan UC; pemetaan MMIO ditolak");
        return 0;
    }

    uint64_t pages = 0;
    uint64_t splits = 0;
    uint64_t tables = 0;
    int reused = 0;

    for (uint64_t a = phys; a < phys + bytes; a += WOS_PAGE_SIZE) {
        uint64_t e = l4[PML4_INDEX(a)];
        if ((e & PTE_P) == 0) {
            klog(WOS_LOG_ERROR, "vmm: MMIO di luar PML4 yang terpetakan");
            return 0;
        }
        uint64_t *pdpt = paging_phys_to_ptr(e & PTE_ADDR_MASK);
        if (pdpt == 0) {
            klog(WOS_LOG_ERROR, "vmm: tabel PDPT MMIO tidak dapat diakses");
            return 0;
        }
        e = pdpt[PDPT_INDEX(a)];
        if ((e & PTE_P) == 0 || (e & PTE_PS)) {
            klog(WOS_LOG_ERROR, "vmm: MMIO tidak dapat ditelusuri ke page directory");
            return 0;
        }
        uint64_t pd_pa = e & PTE_ADDR_MASK;
        uint64_t *pd = paging_phys_to_ptr(pd_pa);
        if (pd == 0) {
            klog(WOS_LOG_ERROR, "vmm: tabel PD MMIO tidak dapat diakses");
            return 0;
        }

        uint64_t pi = PD_INDEX(a);
        uint64_t pe = pd[pi];
        uint64_t *pt;

        if ((pe & PTE_P) == 0) {
            /* Jendela identitas seharusnya sudah memetakan seluruh 0..8 GiB.
             * Membuat pemetaan baru di sini berarti menebak, jadi ditolak. */
            klog(WOS_LOG_ERROR, "vmm: halaman MMIO belum dipetakan");
            return 0;
        }

        if (pe & PTE_PS) {
            uint64_t t = pmm_alloc(pmm);
            if (t == 0) {
                klog(WOS_LOG_ERROR, "vmm: PMM habis untuk memecah halaman MMIO");
                return 0;
            }
            volatile uint8_t *z = (volatile uint8_t *)paging_phys_to_ptr(t);
            if (z == 0) {
                pmm_free(pmm, t, 1);
                return 0;
            }
            for (uint64_t i = 0; i < WOS_PAGE_SIZE; i++)
                z[i] = 0;

            if (!paging_split_large(pd_pa, pi, t)) {
                klog(WOS_LOG_ERROR, "vmm: entri 2 MiB tidak dapat dipecah (PAT?)");
                pmm_free(pmm, t, 1);
                return 0;
            }
            /* Entri PD baru tidak butuh PCD: atribut cache ditentukan entri
             * leaf 4 KiB, bukan page directory. */
            pt_set(pd, pi, t | PTE_P | PTE_RW);
            tables++;
            splits++;
            pt = (uint64_t *)z;
        } else {
            pt = paging_phys_to_ptr(pe & PTE_ADDR_MASK);
            if (pt == 0)
                return 0;
            reused = 1;
        }

        uint64_t idx = PT_INDEX(a);
        uint64_t leaf = pt[idx];
        if (paging_leaf_mismatch(leaf, a)) {
            /* Alias fisik yang berbeda: menimpanya akan memetakan ulang
             * halaman lain secara diam-diam. */
            klog(WOS_LOG_ERROR, "vmm: entri leaf menunjuk alamat fisik lain");
            return 0;
        }
        if (leaf & PTE_PS) {
            klog(WOS_LOG_ERROR, "vmm: entri leaf 4 KiB tidak valid");
            return 0;
        }

        pt_set(pt, idx, a | mmio_flags);
        pages++;
    }

    tlb_flush();

    /* Validasi hasil: setiap halaman harus terbaca sebagai UC dan menunjuk
     * alamat fisik yang sama. */
    for (uint64_t a = phys; a < phys + bytes; a += WOS_PAGE_SIZE) {
        uint64_t leaf = paging_walk_entry(root, a);
        if ((leaf & PTE_P) == 0 || (leaf & PTE_PS) ||
            (leaf & (PTE_PCD | PTE_PWT)) != (PTE_PCD | PTE_PWT) ||
            (leaf & PTE_ADDR_MASK) != a) {
            klog(WOS_LOG_ERROR, "vmm: validasi atribut MMIO gagal");
            return 0;
        }
        /* Tipe yang dipilih PAT untuk entri ini, bukan hanya bit PCD/PWT.
         * Tipe efektif juga bergantung MTRR, yang tidak diaudit di sini. */
        if (pat_type_from_pte(&pat, leaf, 0) != WOS_PAT_TYPE_UC) {
            klog(WOS_LOG_ERROR, "vmm: tipe cache MMIO bukan UC setelah dipetakan");
            return 0;
        }
    }

    if (va_out)
        *va_out = phys; /* identity: VA == PA */
    if (stat) {
        stat->pages = pages;
        stat->split_pages = splits;
        stat->table_pages = tables;
        stat->reused_table = reused;
    }
    return 1;
}

static void audit_va(uint64_t root_phys, const pat_table_t *pat, uint64_t va,
                     int *index_out, int *type_out)
{
    uint64_t e = paging_walk_entry(root_phys, va);
    if (e == 0) {
        *index_out = -1;
        *type_out = -1;
        return;
    }
    int large = (e & PTE_PS) != 0;
    *index_out = pat_index_from_pte(e, large);
    *type_out = pat_type_from_pte(pat, e, large);
}

int vmm_cache_audit(vmm_cache_audit_t *out, const wos_bootinfo_t *bi)
{
    if (out == 0)
        return 0;
    memset(out, 0, sizeof(*out));

    out->pat_msr = vmm_pat_read();
#ifdef WOS_FAULT_PAT_NONUC
    out->pat_synthetic = 1;
#endif
    pat_decode(out->pat_msr, &out->pat);
    out->pat_default = (out->pat_msr == WOS_PAT_DEFAULT);

    out->mmio_index = pat_index(0, 1, 1);
    out->mmio_type = pat_lookup(&out->pat, 0, 1, 1);
    out->mmio_uc = (out->mmio_type == WOS_PAT_TYPE_UC);

    uint64_t root = cpu_read_cr3() & PTE_ADDR_MASK;

    audit_va(root, &out->pat, (uint64_t)(uintptr_t)__kernel_text_start, &out->kernel_index,
             &out->kernel_type);
    audit_va(root, &out->pat, WOS_HEAP_VMA, &out->heap_index, &out->heap_type);
    /* RAM identitas biasa: halaman 2 MiB di bawah image kernel. */
    audit_va(root, &out->pat, 0x100000ULL, &out->ram_index, &out->ram_type);

    if (bi != 0 && bi->fb.virt_base != 0)
        audit_va(root, &out->pat, bi->fb.virt_base, &out->fb_index, &out->fb_type);
    else {
        out->fb_index = -1;
        out->fb_type = -1;
    }

    /* Framebuffer boleh UC atau UC- (keduanya tidak menyimpan data di cache),
     * tetapi tidak boleh WB/WT/WC. */
    out->fb_ok = (out->fb_index < 0) || (out->fb_type == WOS_PAT_TYPE_UC) ||
                 (out->fb_type == WOS_PAT_TYPE_UC_MINUS);

    out->mtrr_audited = 0; /* belum ada pembacaan/validasi MTRR */
    out->ok = out->mmio_uc && out->kernel_type == WOS_PAT_TYPE_WB &&
              out->heap_type == WOS_PAT_TYPE_WB && out->ram_type == WOS_PAT_TYPE_WB &&
              out->fb_ok;
    return out->ok;
}

void vmm_cache_dump(const vmm_cache_audit_t *a)
{
    kputs("\n-- cache (PAT) --\n");
    kprintf_kh("pat_msr", a->pat_msr);
    kprintf_kv("pat_default_value", a->pat_default ? 1 : 0);
    kprintf_kv("pat_synthetic", a->pat_synthetic ? 1 : 0);

    for (int i = 0; i < WOS_PAT_ENTRIES; i++) {
        kputs("  pat[");
        kputdec((uint64_t)i);
        kputs("] = ");
        kputdec(a->pat.type[i]);
        kputs(" ");
        kputs(pat_type_name(a->pat.type[i]));
        kputs("\n");
    }

    kprintf_kv("pat_mmio_index", (uint64_t)a->mmio_index);
    kputs("  pat_mmio_type = ");
    kputs(pat_type_name(a->mmio_type));
    kputs("\n");
    kprintf_kv("pat_mmio_uc", a->mmio_uc ? 1 : 0);

    kprintf_kv("cache_kernel_index", (uint64_t)a->kernel_index);
    kputs("  cache_kernel_type = ");
    kputs(pat_type_name(a->kernel_type));
    kputs("\n");
    kprintf_kv("cache_heap_index", (uint64_t)a->heap_index);
    kputs("  cache_heap_type = ");
    kputs(pat_type_name(a->heap_type));
    kputs("\n");
    kprintf_kv("cache_ram_index", (uint64_t)a->ram_index);
    kputs("  cache_ram_type = ");
    kputs(pat_type_name(a->ram_type));
    kputs("\n");
    kprintf_kv("cache_fb_index", (uint64_t)a->fb_index);
    kputs("  cache_fb_type = ");
    kputs(pat_type_name(a->fb_type));
    kputs("\n");
    kprintf_kv("mtrr_audited", a->mtrr_audited ? 1 : 0);
    kprintf_kv("cache_audit_ok", a->ok ? 1 : 0);
}

void vmm_dump(const vmm_state_t *st)
{
    kputs("\n-- vmm --\n");
    kprintf_kh("vmm_old_cr3", st->old_cr3);
    kprintf_kh("vmm_new_cr3", st->new_cr3);
    kprintf_kv("vmm_table_pages", st->table_pages);
    kprintf_kv("vmm_kernel_pages", st->kernel_pages);
    kprintf_kv("vmm_fb_pages", st->fb_pages);
    kprintf_kv("vmm_identity_kept", st->identity_kept ? 1 : 0);
    kprintf_kv("vmm_identity_bytes", st->identity_bytes);
    kprintf_kv("vmm_switched", st->switched ? 1 : 0);
    kprintf_kv("vmm_loader_tables", st->loader_tables);
    kprintf_kv("vmm_loader_tables_freed", st->loader_tables_freed);

    for (uint64_t i = 0; i < st->loader_tables && i < 4; i++)
        kprintf_kh("vmm_loader_table_addr", st->loader_table_addrs[i]);

    kputs("\n-- proteksi --\n");
    kprintf_kv("prot_nx_supported", st->nx_supported);
    kprintf_kv("prot_nx_active", st->nx_active);
    kprintf_kv("prot_nxe_set_now", st->nx_enabled_now);
    kprintf_kh("prot_efer", st->efer);
    kprintf_kv("prot_cr0_wp", st->wp_active);
    kprintf_kv("prot_wp_set_now", st->wp_enabled_now);
    kprintf_kh("prot_cr0", st->cr0);
    kprintf_kv("prot_text_pages", st->text_pages);
    kprintf_kv("prot_rodata_pages", st->rodata_pages);
    kprintf_kv("prot_data_pages", st->data_pages);
}
