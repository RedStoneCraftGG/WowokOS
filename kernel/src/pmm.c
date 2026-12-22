/*
 * WowokOS Next - Physical Memory Manager (N7.1)
 *
 * Murni: hanya membaca array wos_memdesc_t dan bitmap yang diberikan
 * pemanggil, sehingga dapat diuji di host (tests/test_pmm.c).
 */
#include "wos/pmm.h"

static uint8_t state_get(const pmm_t *p, uint64_t pfn)
{
    return (uint8_t)((p->map[pfn >> 2] >> ((pfn & 3) * 2)) & 3u);
}

static void state_set(pmm_t *p, uint64_t pfn, uint8_t state)
{
    uint64_t idx = pfn >> 2;
    uint8_t shift = (uint8_t)((pfn & 3) * 2);
    p->map[idx] = (uint8_t)((p->map[idx] & ~(3u << shift)) | ((uint32_t)state << shift));
}

static void mark_range(pmm_t *p, uint64_t base, uint64_t length, uint8_t state)
{
    if (length == 0)
        return;
    if (base + length < base)
        return; /* overflow: descriptor invalid diabaikan */

    uint64_t end = base + length;
    uint64_t first = base / WOS_PAGE_SIZE;
    /* Pembulatan keluar tanpa penambahan yang bisa overflow. */
    uint64_t last = (end / WOS_PAGE_SIZE) + ((end % WOS_PAGE_SIZE) != 0 ? 1ULL : 0ULL);

    if (first >= p->pages)
        return;
    if (last > p->pages)
        last = p->pages;

    for (uint64_t pfn = first; pfn < last; pfn++)
        state_set(p, pfn, state);
}

int pmm_init(pmm_t *p, const wos_memdesc_t *desc, uint64_t count, uint8_t *map,
             uint64_t map_bytes)
{
    p->map = map;
    p->map_bytes = map_bytes;
    p->pages = 0;
    p->usable_pages = 0;
    p->reserved_pages = 0;
    p->allocated_pages = 0;
    p->free_pages = 0;
    p->limit_bytes = 0;
    p->next_hint = 0;
    p->invalid_desc = 0;

    if (map == 0 || map_bytes == 0 || desc == 0)
        return 0;

    /* Batas: alamat tertinggi pada memory map, dibatasi jendela identitas.
     * Descriptor yang base+length-nya overflow dilewati dan dicatat. */
    uint64_t limit = 0;
    for (uint64_t i = 0; i < count; i++) {
        if (desc[i].length == 0)
            continue;
        if (desc[i].base + desc[i].length < desc[i].base) {
            p->invalid_desc++;
            continue;
        }
        uint64_t end = desc[i].base + desc[i].length;
        if (end > limit)
            limit = end;
    }
    if (limit > WOS_PMM_MAX_BYTES)
        limit = WOS_PMM_MAX_BYTES;

    /* Pembulatan ke atas, overflow-safe. */
    uint64_t pages = (limit / WOS_PAGE_SIZE) + ((limit % WOS_PAGE_SIZE) != 0 ? 1ULL : 0ULL);
    uint64_t cap = (map_bytes > (UINT64_MAX / 4)) ? UINT64_MAX : map_bytes * 4;
    if (pages > cap)
        pages = cap;
    if (pages > WOS_PMM_MAX_PAGES)
        pages = WOS_PMM_MAX_PAGES;
    if (pages == 0)
        return 0;

    p->pages = pages;
    p->limit_bytes = pages * WOS_PAGE_SIZE;

    /* Awalnya seluruh halaman reserved. */
    for (uint64_t i = 0; i < map_bytes; i++)
        map[i] = 0x55; /* 01 01 01 01 = RESERVED untuk 4 halaman */

    /* Lalu buka hanya rentang usable. */
    for (uint64_t i = 0; i < count; i++) {
        if (desc[i].type == WOS_MEM_USABLE)
            mark_range(p, desc[i].base, desc[i].length, WOS_PMM_FREE);
    }

    /* Reserved menang atas usable bila entri bertumpang tindih. */
    for (uint64_t i = 0; i < count; i++) {
        if (desc[i].type != WOS_MEM_USABLE)
            mark_range(p, desc[i].base, desc[i].length, WOS_PMM_RESERVED);
    }

    /* Area rendah dan halaman nol tidak pernah diberikan. */
    mark_range(p, 0, WOS_PMM_LOW_RESERVE, WOS_PMM_RESERVED);

    for (uint64_t pfn = 0; pfn < pages; pfn++) {
        if (state_get(p, pfn) == WOS_PMM_FREE)
            p->usable_pages++;
        else
            p->reserved_pages++;
    }
    p->free_pages = p->usable_pages;
    p->allocated_pages = 0;
    return 1;
}

/* Mencari `n` halaman bebas berurutan di dalam [from, to). */
static uint64_t find_run(pmm_t *p, uint64_t from, uint64_t to, uint64_t n)
{
    uint64_t run = 0;
    for (uint64_t pfn = from; pfn < to; pfn++) {
        if (state_get(p, pfn) == WOS_PMM_FREE) {
            if (++run == n)
                return pfn + 1 - n;
        } else {
            run = 0;
        }
    }
    return ~0ULL;
}

uint64_t pmm_alloc_contig(pmm_t *p, uint64_t pages)
{
    if (pages == 0 || pages > p->free_pages)
        return 0;

    uint64_t start = p->next_hint < p->pages ? p->next_hint : 0;
    uint64_t first = find_run(p, start, p->pages, pages);
    if (first == ~0ULL)
        first = find_run(p, 0, start, pages);
    if (first == ~0ULL)
        return 0;

    for (uint64_t i = 0; i < pages; i++)
        state_set(p, first + i, WOS_PMM_ALLOCATED);

    p->allocated_pages += pages;
    p->free_pages -= pages;
    p->next_hint = (first + pages) % p->pages;
    return first * WOS_PAGE_SIZE;
}

uint64_t pmm_alloc(pmm_t *p)
{
    return pmm_alloc_contig(p, 1);
}

int pmm_free(pmm_t *p, uint64_t addr, uint64_t pages)
{
    if (pages == 0)
        return -1;
    if (addr == 0 || (addr % WOS_PAGE_SIZE) != 0)
        return -1;

    uint64_t pfn = addr / WOS_PAGE_SIZE;
    if (pfn >= p->pages || pfn + pages > p->pages)
        return -1;

    /* Validasi seluruh rentang lebih dulu: free sebagian lalu gagal
     * akan meninggalkan state yang tidak konsisten. */
    for (uint64_t i = 0; i < pages; i++) {
        if (state_get(p, pfn + i) != WOS_PMM_ALLOCATED)
            return -1; /* double-free atau bukan halaman milik allocator */
    }

    for (uint64_t i = 0; i < pages; i++)
        state_set(p, pfn + i, WOS_PMM_FREE);

    p->allocated_pages -= pages;
    p->free_pages += pages;
    if (pfn < p->next_hint)
        p->next_hint = pfn;
    return 0;
}

int pmm_state(const pmm_t *p, uint64_t pfn)
{
    if (pfn >= p->pages)
        return -1;
    return (int)state_get(p, pfn);
}

int pmm_reserve(pmm_t *p, uint64_t base, uint64_t length)
{
    if (p == 0 || p->map == 0 || p->pages == 0)
        return 0;
    if (length == 0)
        return 1;
    if (base + length < base)
        return 0; /* overflow */

    uint64_t end = base + length;
    uint64_t first = base / WOS_PAGE_SIZE;
    uint64_t last = (end / WOS_PAGE_SIZE) + ((end % WOS_PAGE_SIZE) != 0 ? 1ULL : 0ULL);

    if (first >= p->pages)
        return 1;
    if (last > p->pages)
        last = p->pages;

    /* Tahap 1: validasi seluruh halaman tanpa mutasi. */
    for (uint64_t pfn = first; pfn < last; pfn++) {
        uint8_t st = state_get(p, pfn);
        if (st != WOS_PMM_FREE && st != WOS_PMM_RESERVED)
            return 0; /* ALLOCATED atau state tidak valid */
    }

    /* Tahap 2: ubah hanya FREE -> RESERVED. */
    for (uint64_t pfn = first; pfn < last; pfn++) {
        if (state_get(p, pfn) != WOS_PMM_FREE)
            continue;
        state_set(p, pfn, WOS_PMM_RESERVED);
        p->free_pages--;
        p->usable_pages--;
        p->reserved_pages++;
    }
    return 1;
}
