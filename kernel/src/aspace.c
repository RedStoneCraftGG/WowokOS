/*
 * WowokOS Next - pembuatan dan penghancuran address space (N8.4.3.3).
 *
 * Hanya mengurus halaman root PML4 dan halaman tabel PRIVAT. Subtree bersama
 * (PML4[0], PML4[511]) dimiliki address space kernel dan tidak pernah
 * disentuh di sini. Halaman data fisik yang dipetakan leaf juga tidak
 * dimiliki modul ini.
 *
 * Modul ini tidak menulis CR3 dan tidak membutuhkan vmm.c, sehingga dapat
 * diuji di host dengan alokator dan root yang disuntikkan.
 */
#include "wos/aspace.h"

#include "wos/string.h"

#ifdef WOS_HOST_TEST
extern uint64_t aspace_test_irq_save(void);
extern void aspace_test_irq_restore(uint64_t flags);
#define ASP_SAVE() aspace_test_irq_save()
#define ASP_RESTORE(f) aspace_test_irq_restore(f)
#else
#include "wos/io.h"
#define ASP_SAVE() irq_save()
#define ASP_RESTORE(f) irq_restore(f)
#endif

static paging_alloc_t g_al;
static uint64_t g_kernel_root;
static aspace_stats_t g_stats;
static int g_ready;

static aspace_t g_kernel_aspace;

#ifdef WOS_HOST_TEST
static uint64_t g_active_override;

static uint64_t active_root(void)
{
    return g_active_override;
}
#else
static uint64_t active_root(void)
{
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    return cr3 & PTE_ADDR_MASK;
}
#endif

static int root_ok(uint64_t root)
{
    return (root != 0 && (root & 0xFFFULL) == 0) ? 1 : 0;
}

static int shared_flags_ok(uint64_t e)
{
    /* Subtree bersama wajib present dan tidak boleh user-accessible. */
    return ((e & PTE_P) != 0 && (e & PTE_US) == 0) ? 1 : 0;
}

#ifndef WOS_HOST_TEST
/* Pembungkus alokator halaman tabel di atas PMM. Tidak memakai vmm.c supaya
 * modul ini tetap dapat diuji di host. */
static uint64_t aspace_pmm_alloc(void *ctx)
{
    return pmm_alloc((pmm_t *)ctx);
}

static void aspace_pmm_release(void *ctx, uint64_t page)
{
    (void)pmm_free((pmm_t *)ctx, page, 1);
}
#endif

void aspace_init(pmm_t *pmm)
{
    g_al.alloc = 0;
    g_al.release = 0;
    g_al.ctx = 0;
#ifndef WOS_HOST_TEST
    if (pmm != 0) {
        g_al.alloc = aspace_pmm_alloc;
        g_al.release = aspace_pmm_release;
        g_al.ctx = pmm;
    }
#else
    (void)pmm; /* host memakai aspace_test_init() */
#endif

    g_kernel_root = active_root();
    g_kernel_aspace.root_phys = g_kernel_root;
    g_kernel_aspace.valid = (g_kernel_root != 0) ? 1u : 0u;
    g_kernel_aspace.permanent = 1;
    g_ready = (g_kernel_root != 0 && g_al.alloc != 0) ? 1 : 0;
}

uint64_t aspace_kernel_root(void)
{
    return g_kernel_root;
}

const aspace_t *aspace_kernel(void)
{
    return &g_kernel_aspace;
}

int aspace_is_valid(const aspace_t *a)
{
    if (a == 0 || a->valid == 0)
        return 0;
    if (!root_ok(a->root_phys))
        return 0;
    if (a->permanent && a->root_phys != g_kernel_root)
        return 0; /* klaim permanent dengan root lain: tidak sah */
    return 1;
}

/* --- penelusuran subtree privat --- */

/*
 * Validasi seluruh subtree privat tanpa membebaskan apa pun.
 * Malformed = entri present tetapi alamatnya nol/tidak selaras, atau entri
 * PML4 dengan bit PS (tidak mungkin di level itu).
 */
static int private_subtree_valid(uint64_t root)
{
    const uint64_t *l4 = (const uint64_t *)(uintptr_t)root;

    if ((l4[WOS_ASPACE_PML4_RESERVED] & PTE_P) != 0)
        return 0; /* PML4[1] dicadangkan */

    for (uint32_t i = 2; i < WOS_ASPACE_PML4_SHARED_HIGH; i++) {
        uint64_t e = l4[i];
        if ((e & PTE_P) == 0)
            continue;
        if ((e & PTE_PS) != 0)
            return 0; /* PML4 tidak punya halaman besar */
        uint64_t pdpt_pa = e & PTE_ADDR_MASK;
        if (pdpt_pa == 0 || (pdpt_pa & 0xFFFULL) != 0)
            return 0;
        const uint64_t *pdpt = (const uint64_t *)(uintptr_t)pdpt_pa;

        for (uint32_t j = 0; j < 512; j++) {
            uint64_t pe = pdpt[j];
            if ((pe & PTE_P) == 0)
                continue;
            if ((pe & PTE_PS) != 0)
                continue; /* leaf 1 GiB: bukan halaman tabel */
            uint64_t pd_pa = pe & PTE_ADDR_MASK;
            if (pd_pa == 0 || (pd_pa & 0xFFFULL) != 0)
                return 0;
            const uint64_t *pd = (const uint64_t *)(uintptr_t)pd_pa;

            for (uint32_t k = 0; k < 512; k++) {
                uint64_t de = pd[k];
                if ((de & PTE_P) == 0)
                    continue;
                if ((de & PTE_PS) != 0)
                    continue; /* leaf 2 MiB: bukan halaman tabel */
                uint64_t pt_pa = de & PTE_ADDR_MASK;
                if (pt_pa == 0 || (pt_pa & 0xFFFULL) != 0)
                    return 0;
            }
        }
    }
    return 1;
}

/*
 * Bebaskan halaman tabel privat. Pemanggil sudah memvalidasi seluruh
 * subtree, jadi tidak ada pemeriksaan ulang di sini.
 * Leaf PTE tidak pernah dibebaskan: halaman data bukan milik address space.
 */
static void free_private_tables(uint64_t root, uint64_t *freed)
{
    uint64_t *l4 = (uint64_t *)(uintptr_t)root;

    for (uint32_t i = 2; i < WOS_ASPACE_PML4_SHARED_HIGH; i++) {
        uint64_t e = l4[i];
        if ((e & PTE_P) == 0)
            continue;
        uint64_t *pdpt = (uint64_t *)(uintptr_t)(e & PTE_ADDR_MASK);

        for (uint32_t j = 0; j < 512; j++) {
            uint64_t pe = pdpt[j];
            if ((pe & PTE_P) == 0 || (pe & PTE_PS) != 0)
                continue;
            uint64_t *pd = (uint64_t *)(uintptr_t)(pe & PTE_ADDR_MASK);

            for (uint32_t k = 0; k < 512; k++) {
                uint64_t de = pd[k];
                if ((de & PTE_P) == 0 || (de & PTE_PS) != 0)
                    continue;
                uint64_t pt_pa = de & PTE_ADDR_MASK;
                pd[k] = 0;
                g_al.release(g_al.ctx, pt_pa);
                (*freed)++;
            }
            uint64_t pd_pa = (uint64_t)(uintptr_t)pd;
            pdpt[j] = 0;
            g_al.release(g_al.ctx, pd_pa);
            (*freed)++;
        }
        uint64_t pdpt_pa = (uint64_t)(uintptr_t)pdpt;
        l4[i] = 0;
        g_al.release(g_al.ctx, pdpt_pa);
        (*freed)++;
    }
}

/* --- pembuatan --- */

int aspace_create(aspace_t *out)
{
    if (out != 0)
        memset(out, 0, sizeof(*out)); /* reset: gagal berarti tetap tidak valid */
    if (out == 0 || !g_ready) {
        g_stats.rejected++;
        return 0;
    }

    uint64_t page = g_al.alloc(g_al.ctx);
    if (page == 0) {
        g_stats.rejected++;
        return 0;
    }

    /* 1. PML4 baru harus selaras dan bukan root kernel. */
    if (!root_ok(page) || page == g_kernel_root) {
        g_al.release(g_al.ctx, page);
        g_stats.rejected++;
        return 0;
    }

    /* 2. Nolkan seluruh halaman: semua entri privat mulai kosong. */
    volatile uint8_t *z = (volatile uint8_t *)(uintptr_t)page;
    for (uint64_t i = 0; i < WOS_PAGE_SIZE; i++)
        z[i] = 0;

    uint64_t *l4 = (uint64_t *)(uintptr_t)page;
    const uint64_t *kl4 = (const uint64_t *)(uintptr_t)g_kernel_root;

    /* 3. Salin entri bersama: referensi tabel yang sama, bukan deep copy. */
    l4[WOS_ASPACE_PML4_SHARED_LOW] = kl4[WOS_ASPACE_PML4_SHARED_LOW];
    l4[WOS_ASPACE_PML4_SHARED_HIGH] = kl4[WOS_ASPACE_PML4_SHARED_HIGH];

    /* 4. Verifikasi hasil sebelum dipublikasikan. */
    int ok = 1;
    if (!shared_flags_ok(l4[WOS_ASPACE_PML4_SHARED_LOW]))
        ok = 0; /* root kernel tanpa identity map: tidak boleh lanjut */
    if (!shared_flags_ok(l4[WOS_ASPACE_PML4_SHARED_HIGH]))
        ok = 0;
    if ((l4[WOS_ASPACE_PML4_SHARED_LOW] & PTE_ADDR_MASK) == 0 ||
        (l4[WOS_ASPACE_PML4_SHARED_HIGH] & PTE_ADDR_MASK) == 0)
        ok = 0;
    if ((l4[WOS_ASPACE_PML4_RESERVED] & PTE_P) != 0)
        ok = 0;

    if (!ok) {
        g_al.release(g_al.ctx, page);
        g_stats.rejected++;
        return 0;
    }

    out->root_phys = page;
    out->valid = 1;
    out->permanent = 0;
    g_stats.created++;
    return 1;
}

/* --- penghancuran --- */

int aspace_destroy(aspace_t *a)
{
    if (a == 0 || a->valid == 0) {
        g_stats.rejected++;
        return 0;
    }
    if (!aspace_is_valid(a)) {
        g_stats.rejected++;
        return 0;
    }
    if (a->permanent || a->root_phys == g_kernel_root) {
        g_stats.rejected++;
        return 0;
    }
    if (!g_ready) {
        g_stats.rejected++;
        return 0;
    }

    /*
     * Cek root aktif di dalam critical section. Satu-satunya cara CR3
     * berubah adalah context switch, dan itu belum ada di milestone ini;
     * dengan IF=0 pemeriksaan tidak dapat disela sebelum teardown dimulai.
     */
    uint64_t flags = ASP_SAVE();
    int is_active = (a->root_phys == active_root()) ? 1 : 0;
    ASP_RESTORE(flags);
    if (is_active) {
        g_stats.rejected++;
        return 0;
    }

    /* Fase 1: validasi. Tidak ada halaman yang dibebaskan bila gagal. */
    if (!private_subtree_valid(a->root_phys)) {
        g_stats.rejected++;
        return 0;
    }

    /* Fase 2: bebaskan tabel privat, lalu root. */
    uint64_t freed = 0;
    free_private_tables(a->root_phys, &freed);
    g_al.release(g_al.ctx, a->root_phys);
    freed++;

    g_stats.tables_freed += freed;
    g_stats.destroyed++;

    a->root_phys = 0;
    a->valid = 0;
    a->permanent = 0;
    return 1;
}

uint32_t aspace_private_tables(uint64_t root_phys)
{
    if (!root_ok(root_phys))
        return 0;
    const uint64_t *l4 = (const uint64_t *)(uintptr_t)root_phys;
    uint32_t n = 1; /* root itu sendiri */

    for (uint32_t i = 2; i < WOS_ASPACE_PML4_SHARED_HIGH; i++) {
        uint64_t e = l4[i];
        if ((e & PTE_P) == 0)
            continue;
        n++;
        const uint64_t *pdpt = (const uint64_t *)(uintptr_t)(e & PTE_ADDR_MASK);
        for (uint32_t j = 0; j < 512; j++) {
            uint64_t pe = pdpt[j];
            if ((pe & PTE_P) == 0 || (pe & PTE_PS) != 0)
                continue;
            n++;
            const uint64_t *pd = (const uint64_t *)(uintptr_t)(pe & PTE_ADDR_MASK);
            for (uint32_t k = 0; k < 512; k++) {
                uint64_t de = pd[k];
                if ((de & PTE_P) == 0 || (de & PTE_PS) != 0)
                    continue;
                n++;
            }
        }
    }
    return n;
}

void aspace_get_stats(aspace_stats_t *out)
{
    if (out == 0)
        return;
    uint64_t flags = ASP_SAVE();
    *out = g_stats;
    ASP_RESTORE(flags);
}

#ifdef WOS_HOST_TEST
void aspace_test_init(const paging_alloc_t *al, uint64_t kernel_root,
                      uint64_t active_root_v)
{
    g_al = *al;
    g_kernel_root = kernel_root;
    g_kernel_aspace.root_phys = kernel_root;
    g_kernel_aspace.valid = (kernel_root != 0) ? 1u : 0u;
    g_kernel_aspace.permanent = 1;
    g_active_override = active_root_v;
    g_stats = (aspace_stats_t){0};
    g_ready = (kernel_root != 0 && al->alloc != 0) ? 1 : 0;
}

void aspace_test_set_active(uint64_t active_root_v)
{
    g_active_override = active_root_v;
}

void aspace_test_reset(void)
{
    g_al = (paging_alloc_t){0};
    g_kernel_root = 0;
    g_kernel_aspace = (aspace_t){0};
    g_active_override = 0;
    g_stats = (aspace_stats_t){0};
    g_ready = 0;
}
#endif
