/*
 * WowokOS Next - glue PMM tingkat kernel (N7.1)
 *
 * Bitmap 2 bit per halaman untuk 8 GiB = 512 KiB, ditempatkan di .bss.
 * Karena berada di dalam image kernel, region ini otomatis termasuk
 * WOS_MEM_KERNEL dan tidak akan pernah diberikan oleh allocator.
 */
#include "wos/console.h"
#include "wos/mem.h"

static pmm_t g_pmm;
static uint8_t g_map[WOS_PMM_MAP_BYTES] __attribute__((aligned(16)));
static int g_ready;

int mem_init(const wos_bootinfo_t *bi)
{
    g_ready = 0;
    if (bi == 0)
        return 0;

    const wos_memdesc_t *d = (const wos_memdesc_t *)(uintptr_t)bi->memmap_ptr;
    if (!pmm_init(&g_pmm, d, bi->memmap_count, g_map, sizeof(g_map)))
        return 0;

    g_ready = 1;
    return 1;
}

const pmm_t *mem_pmm(void)
{
    return &g_pmm;
}

void mem_dump(void)
{
    if (!g_ready) {
        kputs("\n-- pmm --\n  tidak aktif\n");
        return;
    }
    kputs("\n-- pmm --\n");
    kprintf_kv("pmm_total_pages", g_pmm.pages);
    kprintf_kv("pmm_usable_pages", g_pmm.usable_pages);
    kprintf_kv("pmm_reserved_pages", g_pmm.reserved_pages);
    kprintf_kv("pmm_allocated_pages", g_pmm.allocated_pages);
    kprintf_kv("pmm_free_pages", g_pmm.free_pages);
    kprintf_kv("pmm_usable_bytes", g_pmm.usable_pages * WOS_PAGE_SIZE);
    kprintf_kv("pmm_usable_bytes", g_pmm.usable_pages * WOS_PAGE_SIZE);
    kprintf_kv("pmm_limit_bytes", g_pmm.limit_bytes);
    kprintf_kv("pmm_map_bytes", g_pmm.map_bytes);
}

int mem_selftest(void)
{
    if (!g_ready)
        return 0;

    int ok = 1;
    uint64_t base_alloc = g_pmm.allocated_pages;
    uint64_t base_free = g_pmm.free_pages;
    uint64_t pg[8];

    for (int i = 0; i < 8; i++)
        pg[i] = 0;

    for (int i = 0; i < 8; i++) {
        pg[i] = pmm_alloc(&g_pmm);
        if (pg[i] == 0) {
            ok = 0;
            break;
        }
        if ((pg[i] % WOS_PAGE_SIZE) != 0)
            ok = 0; /* alignment */
        if (pg[i] < WOS_PMM_LOW_RESERVE)
            ok = 0; /* area rendah tidak boleh diberikan */
    }

    for (int i = 0; ok && i < 8; i++)
        for (int j = i + 1; ok && j < 8; j++)
            if (pg[i] == pg[j])
                ok = 0; /* tidak boleh dobel */

    /* alokasi kontigu 4 halaman */
    uint64_t contig = pmm_alloc_contig(&g_pmm, 4);
    if (contig == 0 || (contig % WOS_PAGE_SIZE) != 0)
        ok = 0;
    for (int i = 1; ok && i < 4; i++)
        if (pmm_state(&g_pmm, contig / WOS_PAGE_SIZE + (uint64_t)i) != WOS_PMM_ALLOCATED)
            ok = 0;

    /* bebaskan semuanya */
    if (ok) {
        for (int i = 0; i < 8; i++)
            if (pmm_free(&g_pmm, pg[i], 1) != 0)
                ok = 0;
        if (pmm_free(&g_pmm, contig, 4) != 0)
            ok = 0;
    }

    /* double-free wajib ditolak */
    if (ok && pg[0] != 0 && pmm_free(&g_pmm, pg[0], 1) == 0)
        ok = 0;

    /* statistik harus kembali ke nilai awal */
    if (g_pmm.allocated_pages != base_alloc || g_pmm.free_pages != base_free)
        ok = 0;

    return ok;
}
