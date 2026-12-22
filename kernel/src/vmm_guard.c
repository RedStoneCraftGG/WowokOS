/*
 * WowokOS Next - guard pemetaan VMM (N8.4.3.6)
 *
 * Semua fungsi di sini murni: hanya membaca tabel (bila perlu) dan tidak
 * pernah menulis. Dipanggil vmm.c SEBELUM satu tabel pun disentuh.
 */
#include "vmm_guard.h"

#include "wos/paging.h"

int vmm_child_shared(uint64_t root, uint64_t kernel_root, uint32_t idx)
{
    if (root == 0 || kernel_root == 0 || idx > 511)
        return 0;

    const uint64_t *l4 = paging_phys_to_ptr(root);
    const uint64_t *kl4 = paging_phys_to_ptr(kernel_root);
    if (l4 == 0 || kl4 == 0)
        return 0;
    if ((l4[idx] & PTE_P) == 0 || (kl4[idx] & PTE_P) == 0)
        return 0;
    return ((l4[idx] & PTE_ADDR_MASK) == (kl4[idx] & PTE_ADDR_MASK)) ? 1 : 0;
}

int vmm_slot_forbidden(uint64_t root, uint64_t kernel_root, uint32_t idx)
{
    if (idx > 511)
        return 1;
    if (root != 0 && root == kernel_root)
        return 0; /* kernel bebas memetakan slot bersama */
    if (idx == 511)
        return 1; /* hard rule: setengah kernel, tanpa syarat */
    if (idx == 0) {
        if (kernel_root == 0)
            return 1; /* belum tahu kernel root -> konservatif */
        return vmm_child_shared(root, kernel_root, 0);
    }
    return 0;
}

int vmm_va_range_ok(uint64_t root, uint64_t kernel_root, uint64_t va,
                    uint64_t bytes)
{
    if (bytes == 0 || (bytes & 0xFFFULL) != 0 || (va & 0xFFFULL) != 0)
        return 0;
    if (va + bytes < va) /* overflow VA */
        return 0;

    uint64_t last = va + bytes - 1;
    if (!paging_va_canonical(va) || !paging_va_canonical(last))
        return 0;
    if (((va >> 47) & 1u) != ((last >> 47) & 1u))
        return 0; /* tidak boleh melintasi canonical hole */

    uint32_t lo = (uint32_t)PML4_INDEX(va);
    uint32_t hi = (uint32_t)PML4_INDEX(last);
    if (hi < lo)
        return 0;
    for (uint32_t i = lo; i <= hi; i++) {
        if (vmm_slot_forbidden(root, kernel_root, i))
            return 0;
    }
    return 1;
}

int vmm_pa_range_ok(uint64_t pa, uint64_t bytes)
{
    if (bytes == 0 || (bytes & 0xFFFULL) != 0)
        return 0;
    if ((pa & 0xFFFULL) != 0)
        return 0;
    if (pa + bytes < pa) /* overflow PA */
        return 0;
    return 1;
}
