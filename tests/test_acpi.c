/*
 * WowokOS Next - unit test parsing ACPI/SPCR (N4)
 *
 * Membangun tabel ACPI palsu di memori dan memverifikasi jalur:
 *   RSDP -> XSDT/RSDT -> SPCR -> konfigurasi UART
 * termasuk jalur gagal (checksum rusak, SPCR tidak ada).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <windows.h>

#include "wos/acpi.h"

static int g_pass;
static int g_fail;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (cond) {                                                     \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);     \
        }                                                               \
    } while (0)

#define CHECK_EQ(a, b)                                                  \
    do {                                                                \
        unsigned long long _a = (unsigned long long)(a);                \
        unsigned long long _b = (unsigned long long)(b);                \
        if (_a == _b) {                                                 \
            g_pass++;                                                   \
        } else {                                                        \
            g_fail++;                                                   \
            printf("  FAIL %s:%d  %s == %s (%llu != %llu)\n", __FILE__,  \
                   __LINE__, #a, #b, _a, _b);                           \
        }                                                               \
    } while (0)

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

static void fix_checksum(uint8_t *p, uint32_t len)
{
    p[9] = 0;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < len; i++)
        sum = (uint8_t)(sum + p[i]);
    p[9] = (uint8_t)(0 - sum);
}

/* Checksum RSDP: byte 8 untuk 20 byte pertama, byte 32 untuk extended. */
static void fix_rsdp_checksum(uint8_t *r, uint32_t len)
{
    r[8] = 0;
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 20; i++)
        sum = (uint8_t)(sum + r[i]);
    r[8] = (uint8_t)(0 - sum);

    r[32] = 0;
    sum = 0;
    for (uint32_t i = 0; i < len; i++)
        sum = (uint8_t)(sum + r[i]);
    r[32] = (uint8_t)(0 - sum);
}

#define OFF_RSDP 0
#define OFF_XSDT 64
#define OFF_RSDT 128
#define OFF_SPCR 192
#define OFF_SPCR2 320
#define BUF_SIZE 512

/*
 * Tabel ACPI harus berada di alamat yang muat 32 bit, karena RSDT memakai
 * entri 32-bit. Heap default Windows berada di atas 4 GiB, jadi buffer
 * dialokasikan pada alamat rendah yang eksplisit.
 */
static uint8_t *g_buf;

static int alloc_tables(void)
{
    void *p = VirtualAlloc((void *)(uintptr_t)0x10000000, BUF_SIZE,
                           MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (p == NULL)
        return 0;
    g_buf = (uint8_t *)p;
    memset(g_buf, 0, BUF_SIZE);
    return 1;
}

static uint64_t build_rsdp(uint8_t *buf, uint64_t xsdt, uint32_t rsdt, uint8_t rev)
{
    uint8_t *r = buf + OFF_RSDP;
    memcpy(r, "RSD PTR ", 8);
    r[15] = rev;
    put32(r + 16, rsdt);
    put32(r + 20, 36);
    put64(r + 24, xsdt);
    fix_rsdp_checksum(r, 36);
    return (uint64_t)(uintptr_t)r;
}

static uint64_t build_xsdt(uint8_t *buf, uint64_t entry)
{
    uint8_t *t = buf + OFF_XSDT;
    memcpy(t, "XSDT", 4);
    put32(t + 4, 36 + 8);
    t[8] = 1;
    put64(t + 36, entry);
    fix_checksum(t, 36 + 8);
    return (uint64_t)(uintptr_t)t;
}

static uint64_t build_rsdt(uint8_t *buf, uint32_t entry)
{
    uint8_t *t = buf + OFF_RSDT;
    memcpy(t, "RSDT", 4);
    put32(t + 4, 36 + 4);
    t[8] = 1;
    put32(t + 36, entry);
    fix_checksum(t, 36 + 4);
    return (uint64_t)(uintptr_t)t;
}

static uint64_t build_spcr(uint8_t *buf, int off, uint8_t space, uint64_t addr, uint8_t baud)
{
    uint8_t *t = buf + off;
    memset(t, 0, 68);
    memcpy(t, "SPCR", 4);
    put32(t + 4, 68);
    t[8] = 2;
    t[36] = 0x00; /* 16550 compatible */
    t[40] = space; /* 0 = memory, 1 = I/O port */
    t[41] = 8;
    t[42] = 0;
    t[43] = 1;
    put64(t + 44, addr);
    t[53] = 4;
    t[58] = baud;
    fix_checksum(t, 68);
    return (uint64_t)(uintptr_t)t;
}

static void test_spcr_io_port(void)
{
    printf("[SPCR via XSDT, I/O port]\n");
    memset(g_buf, 0, BUF_SIZE);

    uint64_t spcr = build_spcr(g_buf, OFF_SPCR, 1, 0x3F8, 3);
    uint64_t xsdt = build_xsdt(g_buf, spcr);
    uint64_t rsdp = build_rsdp(g_buf, xsdt, 0, 2);

    wos_acpi_t a;
    CHECK_EQ(acpi_init(&a, rsdp), 1);
    CHECK_EQ(a.use_xsdt, 1);

    CHECK(acpi_find(&a, "SPCR") != NULL);
    CHECK(acpi_find(&a, "APIC") == NULL);

    wos_spcr_t s;
    acpi_read_spcr(&a, &s);
    CHECK_EQ(s.present, 1);
    CHECK_EQ(s.base, 0x3F8);
    CHECK_EQ(s.mmio, 0);
    CHECK_EQ(s.baud, 115200);
}

static void test_spcr_mmio(void)
{
    printf("[SPCR memory-mapped]\n");
    memset(g_buf, 0, BUF_SIZE);

    uint64_t spcr = build_spcr(g_buf, OFF_SPCR, 0, 0xFEDC0000, 6);
    uint64_t xsdt = build_xsdt(g_buf, spcr);
    uint64_t rsdp = build_rsdp(g_buf, xsdt, 0, 2);

    wos_acpi_t a;
    CHECK_EQ(acpi_init(&a, rsdp), 1);

    wos_spcr_t s;
    acpi_read_spcr(&a, &s);
    CHECK_EQ(s.present, 1);
    CHECK_EQ(s.base, 0xFEDC0000);
    CHECK_EQ(s.mmio, 1);
    CHECK_EQ(s.baud, 921600);
}

static void test_rsdt_fallback(void)
{
    printf("[fallback RSDT saat rev 1]\n");
    memset(g_buf, 0, BUF_SIZE);

    uint64_t spcr = build_spcr(g_buf, OFF_SPCR2, 1, 0x2F8, 1);
    uint64_t rsdt = build_rsdt(g_buf, (uint32_t)spcr);
    uint64_t rsdp = build_rsdp(g_buf, 0, (uint32_t)rsdt, 1);

    wos_acpi_t a;
    CHECK_EQ(acpi_init(&a, rsdp), 1);
    CHECK_EQ(a.use_xsdt, 0);

    wos_spcr_t s;
    acpi_read_spcr(&a, &s);
    CHECK_EQ(s.present, 1);
    CHECK_EQ(s.base, 0x2F8);
    CHECK_EQ(s.baud, 19200);
}

static void test_failures(void)
{
    printf("[jalur gagal]\n");
    memset(g_buf, 0, BUF_SIZE);

    /* SPCR tanpa checksum valid -> tidak boleh dikembalikan */
    uint64_t spcr = build_spcr(g_buf, OFF_SPCR, 1, 0x3F8, 3);
    g_buf[OFF_SPCR + 20] ^= 0xFF;
    uint64_t xsdt = build_xsdt(g_buf, spcr);
    uint64_t rsdp = build_rsdp(g_buf, xsdt, 0, 2);

    wos_acpi_t a;
    CHECK_EQ(acpi_init(&a, rsdp), 1);
    CHECK(acpi_find(&a, "SPCR") == NULL);

    wos_spcr_t s;
    acpi_read_spcr(&a, &s);
    CHECK_EQ(s.present, 0);

    /* RSDP dengan checksum rusak -> acpi_init menolak */
    g_buf[OFF_RSDP + 5] ^= 0xFF;
    CHECK_EQ(acpi_init(&a, (uint64_t)(uintptr_t)(g_buf + OFF_RSDP)), 0);

    /* pointer nol */
    CHECK_EQ(acpi_init(&a, 0), 0);
    CHECK(acpi_find(&a, "SPCR") == NULL);
}

static void test_no_spcr(void)
{
    printf("[XSDT valid tanpa SPCR]\n");
    memset(g_buf, 0, BUF_SIZE);

    uint64_t xsdt = build_xsdt(g_buf, 0);
    uint64_t rsdp = build_rsdp(g_buf, xsdt, 0, 2);

    wos_acpi_t a;
    CHECK_EQ(acpi_init(&a, rsdp), 1);

    wos_spcr_t s;
    acpi_read_spcr(&a, &s);
    CHECK_EQ(s.present, 0);
    CHECK_EQ(s.base, 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test ACPI/SPCR\n\n");

    if (!alloc_tables()) {
        printf("  FAIL tidak dapat mengalokasikan tabel uji\n");
        return 1;
    }

    test_spcr_io_port();
    test_spcr_mmio();
    test_rsdt_fallback();
    test_failures();
    test_no_spcr();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
