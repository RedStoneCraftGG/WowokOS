/*
 * WowokOS Next - unit test rencana reservasi halaman MMIO (N8.4.4.1)
 *
 * Menguji mmio_add_page / mmio_add_range / mmio_collect_lapic /
 * mmio_collect_ioapic: batas alamat (1 MiB..8 GiB), alignment, dedupe,
 * kapasitas penuh, kandidat LAPIC independen (MSR, MADT, efektif),
 * dan IOAPIC hanya dari MADT.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../kernel/src/mmio_plan.h"
#include "wos/apic.h"
#include "wos/madt.h"

static int g_pass;
static int g_fail;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (cond)                                                            \
            g_pass++;                                                        \
        else {                                                               \
            g_fail++;                                                        \
            printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                    \
    } while (0)

#define CHECK_EQ(a, b) CHECK((unsigned long long)(a) == (unsigned long long)(b))

static int has_page(const mmio_page_t *l, int n, uint64_t p)
{
    for (int i = 0; i < n; i++)
        if (l[i].page == p)
            return 1;
    return 0;
}

static void test_add_page(void)
{
    printf("[mmio_add_page batas, dedupe, kapasitas]\n");
    mmio_page_t l[WOS_MMIO_PAGE_CAP];
    int n = 0;

    CHECK_EQ(mmio_add_page(l, &n, WOS_MMIO_PAGE_CAP, 0), 1);
    CHECK_EQ(n, 0);
    CHECK_EQ(mmio_add_page(l, &n, WOS_MMIO_PAGE_CAP, 0xFEE00800ULL), 1); /* tak selaras */
    CHECK_EQ(n, 0);
    CHECK_EQ(mmio_add_page(l, &n, WOS_MMIO_PAGE_CAP, 0x80000ULL), 1);   /* < 1 MiB */
    CHECK_EQ(n, 0);
    CHECK_EQ(mmio_add_page(l, &n, WOS_MMIO_PAGE_CAP, 8ULL << 30), 1);   /* di luar window */
    CHECK_EQ(n, 0);

    CHECK_EQ(mmio_add_page(l, &n, WOS_MMIO_PAGE_CAP, 0xFEE00000ULL), 1);
    CHECK_EQ(n, 1);
    CHECK_EQ(mmio_add_page(l, &n, WOS_MMIO_PAGE_CAP, 0xFEE00000ULL), 1); /* dedupe */
    CHECK_EQ(n, 1);

    /* > 4 GiB tetapi di dalam identity window 8 GiB */
    CHECK_EQ(mmio_add_page(l, &n, WOS_MMIO_PAGE_CAP, 0x140000000ULL), 1);
    CHECK_EQ(n, 2);
    CHECK(has_page(l, n, 0x140000000ULL));

    /* tepat satu halaman terakhir di dalam window */
    CHECK_EQ(mmio_add_page(l, &n, WOS_MMIO_PAGE_CAP, (8ULL << 30) - 4096), 1);
    CHECK_EQ(n, 3);
    CHECK_EQ(mmio_add_page(l, &n, WOS_MMIO_PAGE_CAP, (8ULL << 30)), 1);
    CHECK_EQ(n, 3);

    /* kapasitas penuh -> kegagalan eksplisit */
    mmio_page_t full[4];
    int fn = 0;
    for (int i = 0; i < 4; i++)
        CHECK_EQ(mmio_add_page(full, &fn, 4, 0x10000000ULL + (uint64_t)i * 4096), 1);
    CHECK_EQ(fn, 4);
    CHECK_EQ(mmio_add_page(full, &fn, 4, 0x20000000ULL), 0);
    CHECK_EQ(fn, 4);
    /* duplikat saat penuh tetap 1 (tidak butuh slot) */
    CHECK_EQ(mmio_add_page(full, &fn, 4, 0x10000000ULL), 1);
}

static void test_add_range(void)
{
    printf("[mmio_add_range lintas halaman]\n");
    mmio_page_t l[WOS_MMIO_PAGE_CAP];
    int n = 0;

    /* 6 byte mulai di 0x...FFC -> dua halaman */
    CHECK_EQ(mmio_add_range(l, &n, WOS_MMIO_PAGE_CAP, 0xFEE00FFCULL, 6), 1);
    CHECK_EQ(n, 2);
    CHECK(has_page(l, n, 0xFEE00000ULL));
    CHECK(has_page(l, n, 0xFEE01000ULL));

    /* sejajar satu halaman */
    CHECK_EQ(mmio_add_range(l, &n, WOS_MMIO_PAGE_CAP, 0xFEC00000ULL, 6), 1);
    CHECK_EQ(n, 3);

    /* overflow / kosong diabaikan */
    CHECK_EQ(mmio_add_range(l, &n, WOS_MMIO_PAGE_CAP, 0xFFFFFFFFFFFFF000ULL, 0x2000), 1);
    CHECK_EQ(mmio_add_range(l, &n, WOS_MMIO_PAGE_CAP, 0, 6), 1);
    CHECK_EQ(mmio_add_range(l, &n, WOS_MMIO_PAGE_CAP, 0xFEC00000ULL, 0), 1);
    CHECK_EQ(n, 3);
}

static void test_lapic(void)
{
    printf("[LAPIC: MSR, MADT, efektif independen]\n");
    mmio_page_t l[WOS_MMIO_PAGE_CAP];
    int n = 0;
    apic_platform_result_t pr;
    madt_info_t m;

    /* MSR 0xFEE00000, MADT override 0xFEE01000 -> kedua halaman */
    memset(&m, 0, sizeof(m));
    memset(&pr, 0, sizeof(pr));
    m.local_apic_address = 0xFEE01000ULL;
    m.address_overridden = 1;
    pr.status = WOS_APIC_OK;
    pr.phys = 0xFEE01000ULL;
    n = 0;
    CHECK_EQ(mmio_collect_lapic(l, &n, WOS_MMIO_PAGE_CAP, 0xFEE00000ULL | (1ULL << 11),
                                WOS_APIC_BASE_MASK, &pr, &m, 0, 0), 1);
    CHECK_EQ(n, 2);
    CHECK(has_page(l, n, 0xFEE00000ULL));
    CHECK(has_page(l, n, 0xFEE01000ULL));

    /* MSR == MADT -> satu halaman (dedupe) */
    m.local_apic_address = 0xFEE00000ULL;
    pr.phys = 0xFEE00000ULL;
    n = 0;
    CHECK_EQ(mmio_collect_lapic(l, &n, WOS_MMIO_PAGE_CAP, 0xFEE00000ULL | (1ULL << 11),
                                WOS_APIC_BASE_MASK, &pr, &m, 0, 0), 1);
    CHECK_EQ(n, 1);

    /* APIC disabled: MSR tetap direservasi, MADT tetap direservasi */
    pr.status = WOS_APIC_DISABLED;
    pr.phys = 0;
    m.local_apic_address = 0xFEE02000ULL;
    n = 0;
    CHECK_EQ(mmio_collect_lapic(l, &n, WOS_MMIO_PAGE_CAP, 0xFEE00000ULL,
                                WOS_APIC_BASE_MASK, &pr, &m, 0, 0), 1);
    CHECK_EQ(n, 2);
    CHECK(has_page(l, n, 0xFEE00000ULL));
    CHECK(has_page(l, n, 0xFEE02000ULL));

    /* bit reserved MSR aktif -> alamat MSR tidak dipakai, MADT tetap */
    n = 0;
    CHECK_EQ(mmio_collect_lapic(l, &n, WOS_MMIO_PAGE_CAP,
                                0xFEE00000ULL | (1ULL << 9) | (1ULL << 11),
                                WOS_APIC_BASE_MASK, &pr, &m, 0, 0), 1);
    CHECK_EQ(n, 1);
    CHECK(has_page(l, n, 0xFEE02000ULL));

    /* MADT di luar window / tidak selaras diabaikan */
    m.local_apic_address = 8ULL << 30;
    pr.status = WOS_APIC_OK;
    pr.phys = 0x140000000ULL; /* > 4 GiB, valid */
    n = 0;
    CHECK_EQ(mmio_collect_lapic(l, &n, WOS_MMIO_PAGE_CAP, 0,
                                WOS_APIC_BASE_MASK, &pr, &m, 0, 0), 1);
    CHECK_EQ(n, 1);
    CHECK(has_page(l, n, 0x140000000ULL));

    /* tanpa MADT dan tanpa pr OK: hanya MSR valid */
    n = 0;
    pr.status = WOS_APIC_NO_CPUID;
    CHECK_EQ(mmio_collect_lapic(l, &n, WOS_MMIO_PAGE_CAP, 0xFEE00000ULL | (1ULL << 11),
                                WOS_APIC_BASE_MASK, &pr, 0, 0, 0), 1);
    CHECK_EQ(n, 1);
    CHECK(has_page(l, n, 0xFEE00000ULL));
}

static void test_ioapic(void)
{
    printf("[IOAPIC hanya dari MADT]\n");
    mmio_page_t l[WOS_MMIO_PAGE_CAP];
    int n = 0;
    madt_info_t m;

    CHECK_EQ(mmio_collect_ioapic(l, &n, WOS_MMIO_PAGE_CAP, 0, 0, 0), 1);
    CHECK_EQ(n, 0);

    memset(&m, 0, sizeof(m));
    m.ioapic_count = 3;
    m.ioapic[0].address = 0xFEC00000u;
    m.ioapic[1].address = 0xFEC00000u; /* duplikat */
    m.ioapic[2].address = 0xFEC01000u;
    CHECK_EQ(mmio_collect_ioapic(l, &n, WOS_MMIO_PAGE_CAP, &m, 0, 0), 1);
    CHECK_EQ(n, 2);
    CHECK(has_page(l, n, 0xFEC00000ULL));
    CHECK(has_page(l, n, 0xFEC01000ULL));

    /* alamat tidak valid dilewati */
    m.ioapic_count = 3;
    m.ioapic[0].address = 0;
    m.ioapic[1].address = 0xFEC00800u; /* tak selaras */
    m.ioapic[2].address = 0x80000u;    /* < 1 MiB */
    n = 0;
    CHECK_EQ(mmio_collect_ioapic(l, &n, WOS_MMIO_PAGE_CAP, &m, 0, 0), 1);
    CHECK_EQ(n, 0);

    /* kapasitas penuh -> gagal */
    mmio_page_t small[2];
    int sn = 0;
    m.ioapic_count = 3;
    m.ioapic[0].address = 0xFEC00000u;
    m.ioapic[1].address = 0xFEC01000u;
    m.ioapic[2].address = 0xFEC02000u;
    CHECK_EQ(mmio_collect_ioapic(small, &sn, 2, &m, 0, 0), 0);
    CHECK_EQ(sn, 2);
}


/* --- R3: alamat perangkat tidak boleh tumpang tindih RAM usable (T5/T6) --- */

static const wos_memdesc_t g_mm[] = {
    { 0x0ULL, 0x9F000ULL, WOS_MEM_USABLE, 0 },
    { 0x100000ULL, 0x1000000ULL, WOS_MEM_USABLE, 0 }, /* 1 MiB..17 MiB usable */
    { 0x80000000ULL, 0x100000ULL, WOS_MEM_FRAMEBUFFER, 0 },
};

static void test_memmap_overlap(void)
{
    printf("[R3 memory map: usable RAM tidak boleh jadi kandidat perangkat]\n");
    mmio_page_t l[WOS_MMIO_PAGE_CAP];
    int n = 0;
    madt_info_t m;
    apic_platform_result_t pr;

    /* mmio_range_valid: batas, overflow, window, overlap */
    CHECK_EQ(mmio_range_valid(0xFEE00000ULL, 4096, g_mm, 3), 1);
    CHECK_EQ(mmio_range_valid(0x200000ULL, 4096, g_mm, 3), 0);   /* di dalam usable */
    CHECK_EQ(mmio_range_valid(0x1000000ULL, 4096, g_mm, 3), 0);  /* page terakhir usable */
    CHECK_EQ(mmio_range_valid(0x1100000ULL, 4096, g_mm, 3), 1);  /* tepat setelah usable */
    CHECK_EQ(mmio_range_valid(0xFFF000ULL, 4096, g_mm, 3), 0);   /* 0x1000000 overlap */
    CHECK_EQ(mmio_range_valid(0xFFFFFFFFFFFFF000ULL, 8192, g_mm, 3), 0);
    CHECK_EQ(mmio_range_valid(0, 4096, g_mm, 3), 0);
    CHECK_EQ(mmio_range_valid(8ULL << 30, 4096, g_mm, 3), 0);

    /* T5: IOAPIC di dalam RAM usable -> ditolak, tidak masuk daftar */
    memset(&m, 0, sizeof(m));
    m.ioapic_count = 2;
    m.ioapic[0].address = 0x200000u;    /* usable */
    m.ioapic[1].address = 0xFEC00000u;  /* valid */
    n = 0;
    CHECK_EQ(mmio_collect_ioapic(l, &n, WOS_MMIO_PAGE_CAP, &m, g_mm, 3), 1);
    CHECK_EQ(n, 1);
    CHECK(has_page(l, n, 0xFEC00000ULL));
    CHECK(!has_page(l, n, 0x200000ULL));

    madt_filter_devices(&m, g_mm, 3);
    CHECK_EQ(m.ioapic_count, 1);
    CHECK_EQ(m.ioapic[0].address, 0xFEC00000u);

    /* T6: LAPIC MSR/MADT/efektif di dalam RAM usable -> ditolak semua */
    memset(&m, 0, sizeof(m));
    memset(&pr, 0, sizeof(pr));
    m.local_apic_address = 0x300000ULL; /* usable */
    m.address_overridden = 1;
    pr.status = WOS_APIC_OK;
    pr.phys = 0x300000ULL; /* usable */
    n = 0;
    CHECK_EQ(mmio_collect_lapic(l, &n, WOS_MMIO_PAGE_CAP,
                                0x300000ULL | (1ULL << 11), WOS_APIC_BASE_MASK,
                                &pr, &m, g_mm, 3), 1);
    CHECK_EQ(n, 0);

    madt_filter_devices(&m, g_mm, 3);
    CHECK_EQ(m.local_apic_address, 0);
    CHECK_EQ(m.address_overridden, 0);

    /* LAPIC valid di luar usable tetap diterima */
    m.local_apic_address = 0xFEE00000ULL;
    m.address_overridden = 1;
    pr.phys = 0xFEE00000ULL;
    n = 0;
    CHECK_EQ(mmio_collect_lapic(l, &n, WOS_MMIO_PAGE_CAP, 0, WOS_APIC_BASE_MASK,
                                &pr, &m, g_mm, 3), 1);
    CHECK_EQ(n, 1);
    CHECK(has_page(l, n, 0xFEE00000ULL));
}


/* ACPI-04: satu IOAPIC valid + satu tidak valid -> topology tidak lengkap,
 * fallback PIC dipaksa sebelum APIC init (tidak ada inisialisasi parsial). */
static void test_partial_ioapic_topology(void)
{
    printf("[ACPI-04 topology IOAPIC parsial -> fallback PIC]\n");
    madt_info_t m;
    apic_platform_result_t pr;

    memset(&m, 0, sizeof(m));
    m.ioapic_count = 2;
    m.ioapic[0].address = 0xFEC00000u; /* valid */
    m.ioapic[1].address = 0x200000u;   /* tidak valid: overlap RAM usable */
    CHECK_EQ(madt_topology_usable(&m), 1); /* belum difilter */
    madt_filter_devices(&m, g_mm, 3);
    CHECK_EQ(m.ioapic_rejected, 1);
    CHECK_EQ(m.ioapic_count, 1); /* kandidat tidak valid dibuang, tanpa pengganti */
    CHECK_EQ(m.ioapic[0].address, 0xFEC00000u);
    CHECK_EQ(madt_topology_usable(&m), 0);

    /* keputusan platform: APIC OK dari MSR tetap dipaksa BAD_ADDRESS */
    memset(&pr, 0, sizeof(pr));
    apic_platform_check(1, 1, 0xFEE00000ULL | (1ULL << 11), 36, 1, 0, 0, &pr);
    CHECK_EQ(pr.status, WOS_APIC_OK);
    apic_platform_require_complete_topology(&pr, madt_topology_usable(&m));
    CHECK_EQ(pr.status, WOS_APIC_BAD_ADDRESS);
    CHECK_EQ(pr.phys, 0);

    /* semua valid -> topology lengkap, status OK dipertahankan */
    memset(&m, 0, sizeof(m));
    m.ioapic_count = 2;
    m.ioapic[0].address = 0xFEC00000u;
    m.ioapic[1].address = 0xFEC01000u;
    madt_filter_devices(&m, g_mm, 3);
    CHECK_EQ(m.ioapic_rejected, 0);
    CHECK_EQ(m.ioapic_count, 2);
    CHECK_EQ(madt_topology_usable(&m), 1);
    memset(&pr, 0, sizeof(pr));
    apic_platform_check(1, 1, 0xFEE00000ULL | (1ULL << 11), 36, 1, 0, 0, &pr);
    apic_platform_require_complete_topology(&pr, madt_topology_usable(&m));
    CHECK_EQ(pr.status, WOS_APIC_OK);
    CHECK_EQ(pr.phys, 0xFEE00000ULL);

    /* semua tidak valid -> count 0, rejected 1, tetap fallback */
    memset(&m, 0, sizeof(m));
    m.ioapic_count = 1;
    m.ioapic[0].address = 0x300000u;
    madt_filter_devices(&m, g_mm, 3);
    CHECK_EQ(m.ioapic_rejected, 1);
    CHECK_EQ(m.ioapic_count, 0);
    CHECK_EQ(madt_topology_usable(&m), 0);
}

int main(void)
{
    printf("WowokOS Next - unit test rencana MMIO\n\n");
    test_add_page();
    test_add_range();
    test_lapic();
    test_ioapic();
    test_memmap_overlap();
    test_partial_ioapic_topology();
    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
