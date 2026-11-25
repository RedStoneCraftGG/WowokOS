/*
 * WowokOS Next - decode IA32_PAT (N7.5b review)
 *
 * Murni: nilai MSR diberikan pemanggil. Dipakai kernel untuk memverifikasi
 * bahwa PCD=1 PWT=1 PAT=0 benar-benar berarti UC sebelum pemetaan MMIO
 * diklaim uncacheable.
 */
#include "wos/pat.h"

void pat_decode(uint64_t msr, pat_table_t *out)
{
    if (out == 0)
        return;
    out->msr = msr;
    for (int i = 0; i < WOS_PAT_ENTRIES; i++)
        out->type[i] = (uint8_t)((msr >> (i * 8)) & 0x7u);
}

const char *pat_type_name(int type)
{
    switch (type) {
    case WOS_PAT_TYPE_UC: return "UC";
    case WOS_PAT_TYPE_WC: return "WC";
    case WOS_PAT_TYPE_RESERVED2: return "reserved";
    case WOS_PAT_TYPE_RESERVED3: return "reserved";
    case WOS_PAT_TYPE_WT: return "WT";
    case WOS_PAT_TYPE_WP: return "WP";
    case WOS_PAT_TYPE_WB: return "WB";
    case WOS_PAT_TYPE_UC_MINUS: return "UC-";
    default: return "?";
    }
}

int pat_index(int pat_bit, int pcd, int pwt)
{
    return ((pwt & 1) | ((pcd & 1) << 1) | ((pat_bit & 1) << 2));
}

int pat_lookup(const pat_table_t *t, int pat_bit, int pcd, int pwt)
{
    if (t == 0)
        return -1;
    int idx = pat_index(pat_bit, pcd, pwt);
    return (int)t->type[idx];
}

int pat_index_from_pte(uint64_t pte, int large_page)
{
    int pcd = (pte & (1ULL << 4)) != 0;
    int pwt = (pte & (1ULL << 3)) != 0;
    int pat = large_page ? ((pte & (1ULL << 12)) != 0) : ((pte & (1ULL << 7)) != 0);
    return pat_index(pat, pcd, pwt);
}

int pat_type_from_pte(const pat_table_t *t, uint64_t pte, int large_page)
{
    if (t == 0)
        return -1;
    if ((pte & 1ULL) == 0)
        return -1;
    return (int)t->type[pat_index_from_pte(pte, large_page)];
}

int pat_mmio_is_uc(const pat_table_t *t)
{
    return pat_lookup(t, 0, 1, 1) == WOS_PAT_TYPE_UC;
}
