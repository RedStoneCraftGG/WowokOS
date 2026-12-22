/*
 * WowokOS Next - registry address space (N8.4.3.3, N8.4.3.4.4).
 *
 * Hanya mengurus halaman root PML4 dan halaman tabel PRIVAT. Subtree bersama
 * (PML4[0], PML4[511]) dimiliki address space kernel dan tidak pernah
 * disentuh di sini. Halaman data fisik yang dipetakan leaf juga tidak
 * dimiliki modul ini.
 *
 * Registry adalah satu-satunya pemilik alamat root. Handle publik hanya
 * memuat {slot, gen}, sehingga root yang sudah RETIRED tidak dapat diperoleh
 * lagi lewat API.
 *
 * Modul ini tidak menulis CR3 dan tidak bergantung pada vmm.c, sehingga dapat
 * diuji di host dengan alokator, root, dan pemindai referensi yang
 * disuntikkan.
 */
#include "wos/aspace.h"

#include "wos/string.h"

#ifdef WOS_HOST_TEST
/* Shim yang sama dengan yang dipakai modul task; setiap suite host sudah
 * menyediakannya, sehingga aspace.c dapat ditautkan tanpa shim tambahan. */
extern uint64_t task_test_irq_save(void);
extern void task_test_irq_restore(uint64_t flags);
#define ASP_SAVE() task_test_irq_save()
#define ASP_RESTORE(f) task_test_irq_restore(f)
#else
#include "wos/io.h"
#define ASP_SAVE() irq_save()
#define ASP_RESTORE(f) irq_restore(f)
#endif

typedef struct {
    uint64_t root;
    uint32_t gen;
    uint8_t state;
    uint8_t exhausted; /* generation habis: slot tidak dipakai lagi */
    /*
     * N8.4.3.5.2: identitas pemilik. 0 = belum dimiliki process.
     * Tipe PID penuh (64 bit: generation << 8 | slot) supaya slot yang
     * dipakai ulang tidak dapat memiliki owner dari inkarnasi sebelumnya.
     * Belum ada jalur yang menulis nilai non-zero pada tahap ini; binding
     * adalah N8.4.3.5.4.
     */
    wos_task_id_t owner_pid;
} aslot_t;

static aslot_t g_slots[WOS_ASPACE_MAX];
static paging_alloc_t g_al;
static uint64_t g_kernel_root;
static aspace_stats_t g_stats;
static int g_ready;

static aspace_t g_kernel_handle;
static aspace_ref_fn g_task_ref;
static aspace_ref_fn g_proc_ref;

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

/* Pembungkus alokator halaman tabel di atas PMM. */
static uint64_t aspace_pmm_alloc(void *ctx)
{
    return pmm_alloc((pmm_t *)ctx);
}

static void aspace_pmm_release(void *ctx, uint64_t page)
{
    (void)pmm_free((pmm_t *)ctx, page, 1);
}
#endif

static int root_ok(uint64_t root)
{
    return (root != 0 && (root & 0xFFFULL) == 0) ? 1 : 0;
}

static int shared_flags_ok(uint64_t e)
{
    return ((e & PTE_P) != 0 && (e & PTE_US) == 0) ? 1 : 0;
}

/* --- registry --- */

static void bump_gen(aslot_t *s)
{
    s->gen++;
    if (s->gen == 0) {
        s->gen = 1;
        s->exhausted = 1;
    }
}

/* Slot LIVE dengan generation yang cocok; -1 bila tidak ada. IF=0. */
static int resolve_live(const aspace_t *a)
{
    if (a == 0 || a->slot >= WOS_ASPACE_MAX)
        return -1;
    const aslot_t *s = &g_slots[a->slot];
    if (s->state != WOS_ASPACE_LIVE || s->gen != a->gen || s->root == 0)
        return -1;
    return (int)a->slot;
}

static int alloc_slot(void)
{
    for (uint32_t i = 0; i < WOS_ASPACE_MAX; i++) {
        if (g_slots[i].state == WOS_ASPACE_FREE && !g_slots[i].exhausted)
            return (int)i;
    }
    return -1;
}

/* --- penelusuran subtree privat --- */

static int private_subtree_valid(uint64_t root)
{
    const uint64_t *l4 = paging_phys_to_ptr(root);
    if (l4 == 0)
        return 0;

    if ((l4[1] & PTE_P) != 0)
        return 0; /* PML4[1] dicadangkan */

    for (uint32_t i = 2; i < 511; i++) {
        uint64_t e = l4[i];
        if ((e & PTE_P) == 0)
            continue;
        if ((e & PTE_PS) != 0)
            return 0;
        uint64_t pdpt_pa = e & PTE_ADDR_MASK;
        if (pdpt_pa == 0 || (pdpt_pa & 0xFFFULL) != 0)
            return 0;
        const uint64_t *pdpt = paging_phys_to_ptr(pdpt_pa);
        if (pdpt == 0)
            return 0;

        for (uint32_t j = 0; j < 512; j++) {
            uint64_t pe = pdpt[j];
            if ((pe & PTE_P) == 0)
                continue;
            if ((pe & PTE_PS) != 0)
                continue; /* leaf 1 GiB */
            uint64_t pd_pa = pe & PTE_ADDR_MASK;
            if (pd_pa == 0 || (pd_pa & 0xFFFULL) != 0)
                return 0;
            const uint64_t *pd = paging_phys_to_ptr(pd_pa);
            if (pd == 0)
                return 0;

            for (uint32_t k = 0; k < 512; k++) {
                uint64_t de = pd[k];
                if ((de & PTE_P) == 0)
                    continue;
                if ((de & PTE_PS) != 0)
                    continue; /* leaf 2 MiB */
                uint64_t pt_pa = de & PTE_ADDR_MASK;
                if (pt_pa == 0 || (pt_pa & 0xFFFULL) != 0)
                    return 0;
            }
        }
    }
    return 1;
}

static void free_private_tables(uint64_t root, uint64_t *freed)
{
    uint64_t *l4 = paging_phys_to_ptr(root);
    if (l4 == 0)
        return;

    for (uint32_t i = 2; i < 511; i++) {
        uint64_t e = l4[i];
        if ((e & PTE_P) == 0)
            continue;
        uint64_t pdpt_pa = e & PTE_ADDR_MASK;
        uint64_t *pdpt = paging_phys_to_ptr(pdpt_pa);
        if (pdpt == 0)
            continue;

        for (uint32_t j = 0; j < 512; j++) {
            uint64_t pe = pdpt[j];
            if ((pe & PTE_P) == 0 || (pe & PTE_PS) != 0)
                continue;
            uint64_t pd_pa = pe & PTE_ADDR_MASK;
            uint64_t *pd = paging_phys_to_ptr(pd_pa);
            if (pd == 0)
                continue;

            for (uint32_t k = 0; k < 512; k++) {
                uint64_t de = pd[k];
                if ((de & PTE_P) == 0 || (de & PTE_PS) != 0)
                    continue;
                uint64_t pt_pa = de & PTE_ADDR_MASK;
                pd[k] = 0;
                g_al.release(g_al.ctx, pt_pa);
                (*freed)++;
            }
            pdpt[j] = 0;
            g_al.release(g_al.ctx, pd_pa);
            (*freed)++;
        }
        l4[i] = 0;
        g_al.release(g_al.ctx, pdpt_pa);
        (*freed)++;
    }
}

/* --- inisialisasi --- */

void aspace_init(pmm_t *pmm)
{
    memset(g_slots, 0, sizeof(g_slots));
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
    (void)pmm;
#endif

    g_stats = (aspace_stats_t){0};
    g_kernel_root = active_root();
    g_kernel_handle.slot = WOS_ASPACE_SLOT_KERNEL;
    g_kernel_handle.gen = 0;
    g_ready = (g_kernel_root != 0 && g_al.alloc != 0) ? 1 : 0;
}

void aspace_set_ref_scanners(aspace_ref_fn task_fn, aspace_ref_fn proc_fn)
{
    g_task_ref = task_fn;
    g_proc_ref = proc_fn;
}

uint64_t aspace_kernel_root(void)
{
    return g_kernel_root;
}

const aspace_t *aspace_kernel(void)
{
    return &g_kernel_handle;
}

int aspace_is_valid(const aspace_t *a)
{
    if (a == 0)
        return 0;
    if (a->slot == WOS_ASPACE_SLOT_KERNEL)
        return (g_kernel_root != 0) ? 1 : 0;
    uint64_t flags = ASP_SAVE();
    int idx = resolve_live(a);
    ASP_RESTORE(flags);
    return (idx >= 0) ? 1 : 0;
}

/*
 * N8.4.3.5.3.2: resolusi handle TANPA menyentuh IF. Pemanggil wajib sudah
 * memegang IF=0, sehingga resolusi dan penulisan yang mengikutinya berada
 * dalam satu region - destroy tidak dapat mengklaim slot di antaranya.
 */
int aspace_resolve_locked(const aspace_t *a, uint64_t *root_out)
{
    if (a == 0 || root_out == 0)
        return 0;
    if (a->slot == WOS_ASPACE_SLOT_KERNEL) {
        if (g_kernel_root == 0)
            return 0;
        *root_out = g_kernel_root;
        return 1;
    }
    int idx = resolve_live(a);
    if (idx < 0)
        return 0;
    *root_out = g_slots[idx].root;
    return 1;
}

int aspace_root_of(const aspace_t *a, uint64_t *root_out)
{
    uint64_t flags = ASP_SAVE();
    int ok = aspace_resolve_locked(a, root_out);
    ASP_RESTORE(flags);
    return ok;
}

int aspace_claim_owner(const aspace_t *a, wos_task_id_t owner,
                       uint64_t *root_out)
{
    if (a == 0 || owner == 0) {
        g_stats.rejected++;
        return 0;
    }
    uint64_t flags = ASP_SAVE();
    int idx = resolve_live(a);
    if (idx < 0) {
        ASP_RESTORE(flags);
        g_stats.rejected++;
        return 0;
    }
    uint64_t root = g_slots[idx].root;
    /* Root kernel tidak boleh dimiliki process (O7). */
    if (root == 0 || root == g_kernel_root) {
        ASP_RESTORE(flags);
        g_stats.rejected++;
        return 0;
    }
    /* Sudah dimiliki: tepat satu pemilik, tidak boleh diambil alih. */
    if (g_slots[idx].owner_pid != 0) {
        ASP_RESTORE(flags);
        g_stats.rejected++;
        return 0;
    }
    g_slots[idx].owner_pid = owner;
    if (root_out != 0)
        *root_out = root;
    ASP_RESTORE(flags);
    return 1;
}

int aspace_release_owner(const aspace_t *a, wos_task_id_t owner)
{
    if (a == 0 || owner == 0)
        return 0;
    uint64_t flags = ASP_SAVE();
    int idx = resolve_live(a);
    if (idx < 0 || g_slots[idx].owner_pid != owner) {
        ASP_RESTORE(flags);
        return 0;
    }
    g_slots[idx].owner_pid = 0;
    ASP_RESTORE(flags);
    return 1;
}

int aspace_bind_task(wos_task_id_t id, const aspace_t *a)
{
    /*
     * N8.4.3.5.3.2: wrapper tipis. Resolusi handle, critical section, dan
     * percabangan kernel-handle kini menjadi tanggung jawab setter, sehingga
     * tidak ada validasi ganda maupun nested critical section.
     */
    if (a == 0) {
        g_stats.rejected++;
        return 0;
    }
    int ok = task_set_aspace_root(id, a);
    if (!ok)
        g_stats.rejected++;
    return ok;
}

/* --- pembuatan --- */

int aspace_create(aspace_t *out)
{
    if (out == 0) {
        g_stats.rejected++;
        return 0;
    }
    out->slot = WOS_ASPACE_SLOT_NONE;
    out->gen = 0;
    if (!g_ready) {
        g_stats.rejected++;
        return 0;
    }

    uint64_t page = g_al.alloc(g_al.ctx);
    if (page == 0) {
        g_stats.rejected++;
        return 0;
    }
    if (!root_ok(page) || page == g_kernel_root) {
        g_al.release(g_al.ctx, page);
        g_stats.rejected++;
        return 0;
    }

    volatile uint8_t *z = (volatile uint8_t *)paging_phys_to_ptr(page);
    uint64_t *l4 = (uint64_t *)paging_phys_to_ptr(page);
    const uint64_t *kl4 = (const uint64_t *)paging_phys_to_ptr(g_kernel_root);
    if (z == 0 || l4 == 0 || kl4 == 0) {
        g_al.release(g_al.ctx, page);
        g_stats.rejected++;
        return 0;
    }
    for (uint64_t i = 0; i < WOS_PAGE_SIZE; i++)
        z[i] = 0;

    l4[0] = kl4[0];
    l4[511] = kl4[511];

    int ok = 1;
    if (!shared_flags_ok(l4[0]) || !shared_flags_ok(l4[511]))
        ok = 0;
    if ((l4[0] & PTE_ADDR_MASK) == 0 || (l4[511] & PTE_ADDR_MASK) == 0)
        ok = 0;
    if ((l4[1] & PTE_P) != 0)
        ok = 0;
    if (!ok) {
        g_al.release(g_al.ctx, page);
        g_stats.rejected++;
        return 0;
    }

    uint64_t flags = ASP_SAVE();
    int idx = alloc_slot();
    if (idx < 0) {
        ASP_RESTORE(flags);
        g_al.release(g_al.ctx, page);
        g_stats.rejected++;
        return 0;
    }
    aslot_t *s = &g_slots[idx];
    if (s->gen == 0)
        s->gen = 1;
    s->root = page;
    s->state = WOS_ASPACE_LIVE;
    s->owner_pid = 0;
    out->slot = (uint32_t)idx;
    out->gen = s->gen;
    g_stats.created++;
    ASP_RESTORE(flags);
    return 1;
}

/* --- klaim & pembebasan --- */

/*
 * Pemeriksaan pra-bebas bersama untuk destroy publik dan teardown internal.
 * IF=0. 1 = boleh dibebaskan.
 */
static int pre_free_ok(uint64_t root)
{
    if (root == 0 || root == g_kernel_root)
        return 0;
    if (root == active_root())
        return 0;
    /* Tanpa pemindai, "tidak ada referensi" tidak dapat dibuktikan. */
    if (g_task_ref == 0 || g_proc_ref == 0)
        return 0;
    if (g_task_ref(root))
        return 0;
    if (g_proc_ref(root))
        return 0;
    if (!root_ok(root))
        return 0;
    const uint64_t *l4 = paging_phys_to_ptr(root);
    if (l4 == 0)
        return 0;
    if ((l4[1] & PTE_P) != 0)
        return 0;
    return 1;
}

static void release_slot(uint32_t idx, uint64_t root, uint64_t freed)
{
    uint64_t flags = ASP_SAVE();
    aslot_t *s = &g_slots[idx];
    if (s->state == WOS_ASPACE_RETIRED && s->root == root) {
        s->state = WOS_ASPACE_FREE;
        s->root = 0;
        s->owner_pid = 0; /* O8: slot FREE tidak boleh menyimpan owner */
        bump_gen(s);
        g_stats.tables_freed += freed;
        g_stats.destroyed++;
    }
    ASP_RESTORE(flags);
}

int aspace_destroy(aspace_t *a)
{
    if (a == 0 || a->slot == WOS_ASPACE_SLOT_KERNEL || !g_ready) {
        g_stats.rejected++;
        return 0;
    }

    uint64_t flags = ASP_SAVE();
    int idx = resolve_live(a);
    if (idx < 0) {
        ASP_RESTORE(flags);
        g_stats.rejected++;
        return 0;
    }
    uint64_t root = g_slots[idx].root;
    /*
     * N8.4.3.5.3.2: address space yang dimiliki process tidak boleh
     * dihancurkan lewat API publik. Diperiksa di dalam region ASP_SAVE yang
     * sama dengan klaim LIVE -> RETIRED di bawah, sehingga tidak ada binding
     * yang dapat menyelip di antara pemeriksaan dan klaim.
     */
    if (g_slots[idx].owner_pid != 0) {
        ASP_RESTORE(flags);
        g_stats.rejected++;
        return 0;
    }
    if (!pre_free_ok(root)) {
        if (g_task_ref != 0 && g_proc_ref != 0 && root != 0 &&
            root != active_root() && root != g_kernel_root &&
            (g_task_ref(root) || g_proc_ref(root)))
            g_stats.ref_blocked++;
        ASP_RESTORE(flags);
        g_stats.rejected++;
        return 0;
    }
    /* Klaim: tidak ada binding/destroy lain yang dapat berhasil setelah ini. */
    g_slots[idx].state = WOS_ASPACE_RETIRED;
    ASP_RESTORE(flags);

    /*
     * Validasi subtree di LUAR IF=0. Aman karena klaim sudah memberi akses
     * eksklusif: tidak ada task yang memakainya, tidak ada handle yang dapat
     * menyelesaikannya, dan pemanggil adalah satu-satunya pemegang nilainya.
     */
    if (!private_subtree_valid(root)) {
        flags = ASP_SAVE();
        if (g_slots[idx].state == WOS_ASPACE_RETIRED && g_slots[idx].root == root)
            g_slots[idx].state = WOS_ASPACE_LIVE; /* rollback, generation tetap */
        ASP_RESTORE(flags);
        g_stats.rejected++;
        return 0;
    }

    uint64_t freed = 0;
    free_private_tables(root, &freed);
    g_al.release(g_al.ctx, root);
    freed++;

    release_slot((uint32_t)idx, root, freed);

    a->slot = WOS_ASPACE_SLOT_NONE;
    a->gen = 0;
    return 1;
}

int aspace_claim_teardown(uint32_t slot, uint64_t generation,
                          wos_task_id_t owner_pid, uint64_t expected_root,
                          aspace_t *out)
{
    if (out == 0 || owner_pid == 0 || expected_root == 0)
        return 0;
    out->slot = WOS_ASPACE_SLOT_NONE;
    out->gen = 0;
    if (slot >= WOS_ASPACE_MAX)
        return 0;

    uint64_t flags = ASP_SAVE();
    aslot_t *s = &g_slots[slot];
    /*
     * N8.4.3.5.4.2: identitas ditentukan handle, bukan pencarian root.
     * Semua validasi dan transisi berada dalam satu region IF=0.
     */
    if (s->state != WOS_ASPACE_LIVE || s->gen != (uint32_t)generation ||
        s->root == 0 || s->root != expected_root ||
        s->owner_pid != owner_pid || s->root == g_kernel_root) {
        ASP_RESTORE(flags);
        g_stats.retired_failed++;
        return 0;
    }
    /* LIVE -> RETIRED; owner_pid dipertahankan sebagai metadata diagnostik. */
    s->state = WOS_ASPACE_RETIRED;
    out->slot = slot;
    out->gen = s->gen;
    ASP_RESTORE(flags);
    return 1;
}

int aspace_free_retired(const aspace_t *a, wos_task_id_t owner_pid)
{
    if (a == 0 || owner_pid == 0)
        return 0;

    uint64_t flags = ASP_SAVE();
    if (a->slot >= WOS_ASPACE_MAX) {
        ASP_RESTORE(flags);
        return 0;
    }
    aslot_t *s = &g_slots[a->slot];
    /*
     * N8.4.3.5.4.2: hanya pemilik yang tercatat yang boleh membebaskan.
     * Generation, state, dan owner diperiksa dalam region IF=0 yang sama
     * dengan pengecekan pra-bebas.
     */
    if (s->gen != a->gen || s->state != WOS_ASPACE_RETIRED || s->root == 0 ||
        s->owner_pid != owner_pid) {
        ASP_RESTORE(flags);
        g_stats.retired_failed++;
        return 0;
    }
    uint64_t root = s->root;
    if (!pre_free_ok(root)) {
        /* Jangan membebaskan apa pun dan JANGAN kembalikan ke LIVE: proses
         * sudah DEAD, jadi rollback tidak mungkin. Leak yang tercatat. */
        ASP_RESTORE(flags);
        g_stats.retired_failed++;
        return 0;
    }
    ASP_RESTORE(flags);

    uint64_t freed = 0;
    free_private_tables(root, &freed);
    g_al.release(g_al.ctx, root);
    freed++;
    release_slot(a->slot, root, freed);
    return 1;
}

int aspace_peek(uint32_t slot, uint64_t *root, uint32_t *gen,
                uint8_t *state, wos_task_id_t *owner_pid)
{
    if (slot >= WOS_ASPACE_MAX)
        return 0;
    uint64_t flags = ASP_SAVE();
    const aslot_t *s = &g_slots[slot];
    /* Slot dianggap "berisi" bila ada metadata yang perlu diperiksa.
     * owner_pid ikut dihitung supaya slot FREE yang tercemar owner tetap
     * terlihat oleh invariant checker (O8). */
    int filled = (s->state != WOS_ASPACE_FREE || s->root != 0 ||
                  s->owner_pid != 0) ? 1 : 0;
    if (root != 0)
        *root = s->root;
    if (gen != 0)
        *gen = s->gen;
    if (state != 0)
        *state = s->state;
    if (owner_pid != 0)
        *owner_pid = s->owner_pid;
    ASP_RESTORE(flags);
    return filled;
}

uint32_t aspace_private_tables(uint64_t root_phys)
{
    if (!root_ok(root_phys))
        return 0;
    const uint64_t *l4 = paging_phys_to_ptr(root_phys);
    if (l4 == 0)
        return 0;
    uint32_t n = 1;

    for (uint32_t i = 2; i < 511; i++) {
        uint64_t e = l4[i];
        if ((e & PTE_P) == 0)
            continue;
        n++;
        const uint64_t *pdpt = paging_phys_to_ptr(e & PTE_ADDR_MASK);
        if (pdpt == 0)
            continue;
        for (uint32_t j = 0; j < 512; j++) {
            uint64_t pe = pdpt[j];
            if ((pe & PTE_P) == 0 || (pe & PTE_PS) != 0)
                continue;
            n++;
            const uint64_t *pd = paging_phys_to_ptr(pe & PTE_ADDR_MASK);
            if (pd == 0)
                continue;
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
    memset(g_slots, 0, sizeof(g_slots));
    g_al = *al;
    g_kernel_root = kernel_root;
    g_kernel_handle.slot = WOS_ASPACE_SLOT_KERNEL;
    g_kernel_handle.gen = 0;
    g_active_override = active_root_v;
    g_stats = (aspace_stats_t){0};
    g_ready = (kernel_root != 0 && al->alloc != 0) ? 1 : 0;
}

void aspace_test_set_active(uint64_t active_root_v)
{
    g_active_override = active_root_v;
}

int aspace_test_set_slot(uint32_t slot, uint64_t root, uint32_t gen,
                         uint8_t state, wos_task_id_t owner_pid)
{
    if (slot >= WOS_ASPACE_MAX)
        return 0;
    uint64_t flags = ASP_SAVE();
    g_slots[slot].root = root;
    g_slots[slot].gen = gen;
    g_slots[slot].state = state;
    g_slots[slot].owner_pid = owner_pid;
    ASP_RESTORE(flags);
    return 1;
}

void aspace_test_reset(void)
{
    memset(g_slots, 0, sizeof(g_slots));
    g_al = (paging_alloc_t){0};
    g_kernel_root = 0;
    g_kernel_handle = (aspace_t){0};
    g_active_override = 0;
    g_stats = (aspace_stats_t){0};
    g_ready = 0;
    g_task_ref = 0;
    g_proc_ref = 0;
}
#endif
