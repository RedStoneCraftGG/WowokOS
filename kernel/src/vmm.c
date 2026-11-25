/*
 * WowokOS Next - kernel-owned paging (N7.2)
 *
 * Urutan yang dipegang:
 *   1. bangun page table baru dari PMM
 *   2. validasi seluruh pemetaan penting SEBELUM CR3 dipindahkan
 *   3. pindahkan CR3
 *   4. verifikasi akses setelah migrasi
 *   5. baru setelah itu page table loader boleh dianggap tidak terpakai
 *
 * Langkah 5 tidak membebaskan apa pun di N7.2: PMM menandai halaman loader
 * sebagai WOS_MEM_LOADER (reserved), dan tidak ada jalur reclaim yang
 * terverifikasi. Halaman tersebut dilaporkan, bukan dibebaskan.
 */
#include "wos/console.h"
#include "wos/log.h"
#include "wos/paging.h"
#include "wos/string.h"
#include "wos/vmm.h"

#define LARGE_PAGE 0x200000ULL
#define PAGE_MASK_2M 0x1FFFFFULL

static volatile uint64_t g_probe;

/*
 * Halaman page table diakses lewat pointer volatile. Tanpa volatile, clang
 * menganggap penulisan melalui pointer yang berasal dari alamat fisik
 * (mis. 0x100000) sebagai undefined behavior dan menghapus sisa fungsi
 * setelah blok alokasi — pernah terjadi dan membuat vmm_build selalu
 * melaporkan gagal walau alokasi berhasil.
 */
/*
 * Penulisan entri page table dipisah ke fungsi noinline. Penulisan langsung
 * di dalam vmm_build pernah salah dikompilasi (alamat dan nilai memakai
 * register yang sama) sehingga tabel tidak pernah terisi.
 */
__attribute__((noinline)) static void pt_set(uint64_t *table, uint64_t index, uint64_t value)
{
    volatile uint64_t *e = &((volatile uint64_t *)table)[index];
    *e = value;
}

static uint64_t *alloc_table(pmm_t *pmm, uint64_t *count)
{
    uint64_t phys = pmm_alloc(pmm);
    if (phys == 0)
        return 0;
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)phys;
    for (uint64_t i = 0; i < WOS_PAGE_SIZE; i++)
        p[i] = 0;
    (*count)++;
    return (uint64_t *)(uintptr_t)phys;
}

int vmm_build(vmm_state_t *st, pmm_t *pmm, const wos_bootinfo_t *bi)
{
    memset(st, 0, sizeof(*st));

    __asm__ volatile("mov %%cr3, %0" : "=r"(st->old_cr3));
    st->old_cr3 &= PTE_ADDR_MASK;

    /* Identifikasi page table loader selagi masih menjadi CR3 aktif. */
    st->loader_tables = paging_collect_tables((const uint64_t *)(uintptr_t)st->old_cr3,
                                              st->loader_table_addrs, 16);
    st->loader_tables_freed = 0;

    uint64_t count = 0;

    uint64_t *pml4 = alloc_table(pmm, &count);
    if (pml4 == 0) {
        klog(WOS_LOG_ERROR, "vmm: gagal mengalokasikan PML4");
        return 0;
    }
    uint64_t *pdpt_low = alloc_table(pmm, &count);
    if (pdpt_low == 0) {
        klog(WOS_LOG_ERROR, "vmm: gagal mengalokasikan PDPT identitas");
        return 0;
    }
    uint64_t *pdpt_high = alloc_table(pmm, &count);
    if (pdpt_high == 0) {
        klog(WOS_LOG_ERROR, "vmm: gagal mengalokasikan PDPT higher-half");
        return 0;
    }
    uint64_t *pd_kernel = alloc_table(pmm, &count);
    if (pd_kernel == 0) {
        klog(WOS_LOG_ERROR, "vmm: gagal mengalokasikan PD kernel");
        return 0;
    }

    /* Identity 0..8 GiB, 2 MiB per halaman. */
    pt_set(pml4, PML4_INDEX(0), (uint64_t)(uintptr_t)pdpt_low | PTE_P | PTE_RW);
    for (uint64_t gb = 0; gb < (WOS_VMM_IDENTITY_BYTES >> 30); gb++) {
        uint64_t *pd = alloc_table(pmm, &count);
        if (pd == 0) {
            klog(WOS_LOG_ERROR, "vmm: gagal mengalokasikan page directory");
            return 0;
        }
        pt_set(pdpt_low, gb, (uint64_t)(uintptr_t)pd | PTE_P | PTE_RW);
        for (uint64_t j = 0; j < 512; j++)
            pt_set(pd, j, (gb << 30) + (j << 21) | PTE_P | PTE_RW | PTE_PS);
    }
    st->identity_kept = 1;
    st->identity_bytes = WOS_VMM_IDENTITY_BYTES;

    /* Higher-half: PML4[511] -> PDPT[510]. */
    pt_set(pml4, PML4_INDEX(WOS_VMM_KERNEL_VMA),
           (uint64_t)(uintptr_t)pdpt_high | PTE_P | PTE_RW);
    pt_set(pdpt_high, PDPT_INDEX(WOS_VMM_KERNEL_VMA),
           (uint64_t)(uintptr_t)pd_kernel | PTE_P | PTE_RW);

    /* Image kernel: VA dan PA sama-sama 2 MiB aligned, offset identik. */
    uint64_t kpages = (bi->kernel_size + LARGE_PAGE - 1) / LARGE_PAGE;
    if (kpages == 0)
        kpages = 1;
    if (kpages > 256) {
        klog(WOS_LOG_ERROR, "vmm: image kernel melebihi jendela 512 MiB");
        return 0;
    }
    for (uint64_t i = 0; i < kpages; i++)
        pt_set(pd_kernel, i,
               (bi->kernel_phys_base + i * LARGE_PAGE) | PTE_P | PTE_RW | PTE_PS);
    st->kernel_pages = kpages;

    /* Framebuffer pada VA tetap, dengan offset fisik yang sama. */
    if (bi->fb.virt_base != 0 && bi->fb.phys_base != 0 && bi->fb.size != 0) {
        uint64_t off = bi->fb.phys_base & PAGE_MASK_2M;
        uint64_t base = bi->fb.phys_base - off;
        uint64_t span = bi->fb.size + off;
        uint64_t npages = (span + LARGE_PAGE - 1) / LARGE_PAGE;
        uint64_t pd_index = (bi->fb.virt_base - WOS_VMM_KERNEL_VMA) >> 21;

        if (pd_index < kpages || pd_index + npages > 512) {
            klog(WOS_LOG_ERROR, "vmm: framebuffer bertabrakan dengan image kernel");
            return 0;
        }
        for (uint64_t i = 0; i < npages; i++)
            pt_set(pd_kernel, pd_index + i,
                   (base + i * LARGE_PAGE) | PTE_P | PTE_RW | PTE_PS | PTE_PCD);
        st->fb_pages = npages;
    }

    st->new_cr3 = (uint64_t)(uintptr_t)pml4;
    st->table_pages = count;
    return 1;
}

int vmm_validate(const vmm_state_t *st, pmm_t *pmm, const wos_bootinfo_t *bi)
{
    const uint64_t *l4 = (const uint64_t *)(uintptr_t)st->new_cr3;
    if (l4 == 0)
        return 0;

    /* Entry kernel harus menunjuk alamat fisik yang sama seperti sebelumnya. */
    uint64_t entry_pa = bi->kernel_phys_base + (bi->kernel_entry - bi->kernel_virt_base);
    if (paging_walk(l4, bi->kernel_entry) != entry_pa) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada entry kernel");
        return 0;
    }

    /* Stack saat ini harus tetap dapat diakses. */
    uint64_t sp;
    __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
    if (paging_walk(l4, sp) == 0) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada stack");
        return 0;
    }

    /* BootInfo, memory map, dan ACPI lewat identity mapping. */
    if (paging_walk(l4, (uint64_t)(uintptr_t)bi) != (uint64_t)(uintptr_t)bi) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada BootInfo");
        return 0;
    }
    if (paging_walk(l4, bi->memmap_ptr) != bi->memmap_ptr) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada memory map");
        return 0;
    }
    if (bi->rsdp_phys && paging_walk(l4, bi->rsdp_phys) != bi->rsdp_phys) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada ACPI");
        return 0;
    }

    /* Framebuffer tetap di VA yang sama. */
    if (bi->fb.virt_base && paging_walk(l4, bi->fb.virt_base) != bi->fb.phys_base) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada framebuffer");
        return 0;
    }

    /* Contoh identity pada RAM biasa. */
    if (paging_walk(l4, 0x100000) != 0x100000) {
        klog(WOS_LOG_ERROR, "vmm: validasi gagal pada identity");
        return 0;
    }

    /* Seluruh halaman page table baru harus tercatat ALLOCATED di PMM. */
    uint64_t tabs[32];
    uint64_t n = paging_collect_tables(l4, tabs, 32);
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

void vmm_switch(vmm_state_t *st)
{
    uint64_t cr3 = st->new_cr3;
    /* Instruksi berikut dieksekusi dari image kernel (higher-half) yang
     * dipetakan identik pada kedua page table, dan stack juga demikian. */
    __asm__ volatile("movq %0, %%cr3" ::"r"(cr3) : "memory");
    st->switched = 1;
}

int vmm_post_check(const vmm_state_t *st, const wos_bootinfo_t *bi)
{
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    if ((cr3 & PTE_ADDR_MASK) != st->new_cr3)
        return 0;

    /* Tulis dan baca variabel kernel (stack dan .data masih bekerja). */
    g_probe = 0x5A5A5A5A5A5A5A5AULL;
    if (g_probe != 0x5A5A5A5A5A5A5A5AULL)
        return 0;

    /* BootInfo dan memory map masih terbaca. */
    if (bi->magic != WOS_BOOTINFO_MAGIC || bi->memmap_count == 0)
        return 0;
    const wos_memdesc_t *d = (const wos_memdesc_t *)(uintptr_t)bi->memmap_ptr;
    if (d[0].length == 0 && d[1].length == 0)
        return 0;

    /* Framebuffer masih dapat dibaca pada VA lamanya. */
    if (bi->fb.virt_base) {
        volatile uint32_t *px = (volatile uint32_t *)(uintptr_t)bi->fb.virt_base;
        (void)*px;
    }
    return 1;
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
}
