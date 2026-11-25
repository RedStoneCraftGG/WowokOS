/*
 * WowokOS Next - unit test formatter dump exception (N5)
 *
 * exception.c murni formatting, sehingga bisa diuji di host: dump
 * ditangkap lewat sink dan isinya diperiksa.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "wos/exception.h"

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

static char g_out[8192];
static size_t g_len;

static void sink(const char *s)
{
    while (*s && g_len < sizeof(g_out) - 1)
        g_out[g_len++] = *s++;
    g_out[g_len] = 0;
}

static void reset_out(void)
{
    g_len = 0;
    g_out[0] = 0;
}

static int contains(const char *needle)
{
    return strstr(g_out, needle) != NULL;
}

static wos_regs_t make_regs(uint64_t vector, uint64_t error)
{
    wos_regs_t r;
    memset(&r, 0, sizeof(r));
    for (int i = 0; i < 15; i++)
        ((uint64_t *)&r)[i] = 0x1111000000000000ULL + (uint64_t)i;
    r.vector = vector;
    r.error = error;
    r.rip = 0xffffffff80001234ULL;
    r.cs = 0x08;
    r.rflags = 0x10002;
    return r;
}

static void test_names(void)
{
    printf("[nama vektor]\n");
    CHECK(strcmp(exception_name(6), "#UD Invalid Opcode") == 0);
    CHECK(strstr(exception_name(13), "#GP") != NULL);
    CHECK(strstr(exception_name(14), "#PF") != NULL);
    CHECK(strstr(exception_name(8), "#DF") != NULL);
    CHECK(strstr(exception_name(255), "tak terduga") != NULL);

    CHECK(exception_has_error_code(8) == 1);
    CHECK(exception_has_error_code(14) == 1);
    CHECK(exception_has_error_code(13) == 1);
    CHECK(exception_has_error_code(6) == 0);
    CHECK(exception_has_error_code(3) == 0);
}

static void test_ud_dump(void)
{
    printf("[dump #UD]\n");
    wos_regs_t r = make_regs(6, 0);
    reset_out();
    exception_dump(&r, 0, 0x1e52f000ULL, sink);

    CHECK(contains("==== EXCEPTION ===="));
    CHECK(contains("vector   = 0x06"));
    CHECK(contains("#UD Invalid Opcode"));
    CHECK(contains("rip = 0xffffffff80001234"));
    CHECK(contains("cr3 = 0x000000001e52f000"));
    CHECK(contains("rax="));
    CHECK(contains("r15="));
    CHECK(contains("stack trace"));
    /* #UD tidak punya error code dan bukan #PF: tidak boleh ada CR2 */
    CHECK(!contains("error    ="));
    CHECK(!contains("cr2"));
}

static void test_pf_dump(void)
{
    printf("[dump #PF]\n");
    wos_regs_t r = make_regs(14, 0x2);
    reset_out();
    exception_dump(&r, 0x0000010000000000ULL, 0x1e52f000ULL, sink);

    CHECK(contains("vector   = 0x0e"));
    CHECK(contains("#PF Page Fault"));
    CHECK(contains("error    = 0x0000000000000002"));
    CHECK(contains("P=0 W=1 U=0"));
    CHECK(contains("cr2 = 0x0000010000000000"));
    CHECK(contains("rip = 0xffffffff80001234"));
}

static void test_rsp_ring0(void)
{
    printf("[RSP pada exception ring 0]\n");
    wos_regs_t r = make_regs(13, 0x30);
    reset_out();
    exception_dump(&r, 0, 0, sink);

    /* Pada ring 0 CPU tidak mendorong RSP/SS; dump menghitungnya dari
     * alamat frame, yaitu tepat setelah rflags. */
    uint64_t expected = (uint64_t)(uintptr_t)(&r.rip + 3);
    char needle[32];
    snprintf(needle, sizeof(needle), "rsp = 0x%016llx",
             (unsigned long long)expected);
    CHECK(contains(needle));
    CHECK(contains("error    = 0x0000000000000030"));
}

static void test_rsp_ring3(void)
{
    printf("[RSP pada frame ring 3]\n");
    wos_regs_t r = make_regs(14, 0x6);
    r.cs = 0x23; /* RPL=3 */
    r.rsp = 0x0000000000abcdefULL;
    reset_out();
    exception_dump(&r, 0, 0, sink);
    CHECK(contains("rsp = 0x0000000000abcdef"));
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("WowokOS Next - unit test dump exception\n\n");

    test_names();
    test_ud_dump();
    test_pf_dump();
    test_rsp_ring0();
    test_rsp_ring3();

    printf("\n%d lulus, %d gagal\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
