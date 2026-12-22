/*
 * WowokOS Next - CPUID dan deteksi fitur (N5)
 *
 * N5 hanya MENDETEKSI. Fitur yang mengubah semantik memori (NX, SMEP, SMAP,
 * PCID) sengaja tidak diaktifkan di sini: WOS-N0 bagian 12 menempatkannya
 * setelah page table kernel siap (N7). Yang dicetak adalah keadaan nyata
 * CR0/CR4/EFER, bukan asumsi.
 */
#include "wos/console.h"
#include "wos/cpu.h"
#include "wos/string.h"

#define CR0_MP (1ULL << 1)
#define CR0_EM (1ULL << 2)
#define CR0_TS (1ULL << 3)
#define CR0_WP (1ULL << 16)
#define CR4_FSGSBASE (1ULL << 16)
#define CR4_PSE (1ULL << 4)
#define CR4_PAE (1ULL << 5)
#define CR4_PGE (1ULL << 7)
#define CR4_OSFXSR (1ULL << 9)
#define CR4_OSXMMEXCPT (1ULL << 10)
#define CR4_UMIP (1ULL << 11)
#define CR4_LA57 (1ULL << 12)
#define CR4_PCIDE (1ULL << 17)
#define CR4_SMEP (1ULL << 20)
#define CR4_SMAP (1ULL << 21)
#define EFER_NXE (1ULL << 11)
#define EFER_SCE (1ULL << 0)

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c,
                  uint32_t *d)
{
    __asm__ volatile("cpuid"
                     : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                     : "a"(leaf), "c"(sub));
}

uint64_t cpu_read_cr0(void)
{
    uint64_t v;
    __asm__ volatile("mov %%cr0, %0" : "=r"(v));
    return v;
}

uint64_t cpu_read_cr3(void)
{
    uint64_t v;
    __asm__ volatile("mov %%cr3, %0" : "=r"(v));
    return v;
}

uint64_t cpu_read_cr4(void)
{
    uint64_t v;
    __asm__ volatile("mov %%cr4, %0" : "=r"(v));
    return v;
}

uint64_t cpu_read_msr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

void cpu_write_msr(uint32_t msr, uint64_t value)
{
    __asm__ volatile("wrmsr" ::"a"((uint32_t)value), "d"((uint32_t)(value >> 32)), "c"(msr));
}

void cpu_write_cr0(uint64_t value)
{
    __asm__ volatile("mov %0, %%cr0" ::"r"(value) : "memory");
}

uint64_t cpu_read_efer(void)
{
    return cpu_read_msr(0xC0000080u);
}

void cpu_detect(wos_cpu_t *c)
{
    uint32_t a, b, cc, d;

    for (int i = 0; i < WOS_CPU_VENDOR_LEN; i++)
        c->vendor[i] = 0;
    c->max_leaf = c->max_ext_leaf = 0;
    c->family = c->model = c->stepping = 0;
    c->f_ebx = c->f_edx = c->f_ecx = c->e_edx = c->e_ecx = 0;
    c->x_ebx = c->x_ecx = c->x_edx = 0;
    c->has_leaf1 = c->has_ext = c->has_leaf7 = 0;
    c->max_phyaddr = 36;
    c->max_phyaddr_valid = 1;

    cpuid(0, 0, &a, &b, &cc, &d);
    c->max_leaf = a;
    memcpy(&c->vendor[0], &b, 4);
    memcpy(&c->vendor[4], &d, 4);
    memcpy(&c->vendor[8], &cc, 4);
    c->vendor[12] = 0;

    if (c->max_leaf >= 1) {
        cpuid(1, 0, &a, &b, &cc, &d);
        c->f_ebx = b; /* [31:24] = initial APIC ID */
        c->f_ecx = cc;
        c->f_edx = d;
        c->stepping = a & 0xF;
        c->model = (a >> 4) & 0xF;
        c->family = (a >> 8) & 0xF;
        uint32_t ext_model = (a >> 16) & 0xF;
        uint32_t ext_family = (a >> 20) & 0xFF;
        if (c->family == 0xF)
            c->family += ext_family;
        if (c->family == 0x6 || c->family == 0xF)
            c->model += (ext_model << 4);
        c->has_leaf1 = 1;
    }

    cpuid(0x80000000u, 0, &a, &b, &cc, &d);
    if (a >= 0x80000001u) {
        c->max_ext_leaf = a;
        cpuid(0x80000001u, 0, &a, &b, &cc, &d);
        c->e_ecx = cc;
        c->e_edx = d;
        c->has_ext = 1;
    }

    if (c->max_leaf >= 7) {
        cpuid(7, 0, &a, &b, &cc, &d);
        c->x_ebx = b;
        c->x_ecx = cc;
        c->x_edx = d;
        c->has_leaf7 = 1;
    }

    /* N8.4.4.1: MAXPHYADDR. Leaf tidak tersedia -> fallback 36 (minimum
     * arsitektural x86-64). Leaf tersedia tetapi nilainya di luar 36..52 ->
     * malformed, ditandai tidak valid (tidak di-clamp, tidak dianggap 36). */
    if (c->has_ext && c->max_ext_leaf >= 0x80000008u) {
        cpuid(0x80000008u, 0, &a, &b, &cc, &d);
        uint32_t mp = a & 0xFFu;
        if (mp >= 36u && mp <= 52u) {
            c->max_phyaddr = mp;
            c->max_phyaddr_valid = 1;
        } else {
            c->max_phyaddr = 0;
            c->max_phyaddr_valid = 0;
        }
    }
}

int cpu_read_apic_base(const wos_cpu_t *c, uint64_t *out, int *valid)
{
    if (out)
        *out = 0;
    if (valid)
        *valid = 0;
    if (c == 0)
        return 0;
    if (!cpu_has(c, WOS_FEAT_APIC))
        return 0;
    if (!cpu_has(c, WOS_FEAT_MSR))
        return 0;
    uint64_t v = cpu_read_msr(0x1Bu);
    if (out)
        *out = v;
    if (valid)
        *valid = 1;
    return 1;
}

int cpu_has(const wos_cpu_t *c, int feat)
{
    switch (feat) {
    case WOS_FEAT_FPU: return c->has_leaf1 && (c->f_edx & (1u << 0));
    case WOS_FEAT_TSC: return c->has_leaf1 && (c->f_edx & (1u << 4));
    case WOS_FEAT_MSR: return c->has_leaf1 && (c->f_edx & (1u << 5));
    case WOS_FEAT_PAE: return c->has_leaf1 && (c->f_edx & (1u << 6));
    case WOS_FEAT_APIC: return c->has_leaf1 && (c->f_edx & (1u << 9));
    case WOS_FEAT_PGE: return c->has_leaf1 && (c->f_edx & (1u << 13));
    case WOS_FEAT_CLFSH: return c->has_leaf1 && (c->f_edx & (1u << 19));
    case WOS_FEAT_SSE: return c->has_leaf1 && (c->f_edx & (1u << 25));
    case WOS_FEAT_SSE2: return c->has_leaf1 && (c->f_edx & (1u << 26));
    case WOS_FEAT_PCID: return c->has_leaf1 && (c->f_ecx & (1u << 17));
    case WOS_FEAT_X2APIC: return c->has_leaf1 && (c->f_ecx & (1u << 21));
    case WOS_FEAT_TSC_DEADLINE: return c->has_leaf1 && (c->f_ecx & (1u << 24));
    case WOS_FEAT_FSGSBASE: return c->has_leaf1 && (c->f_ecx & (1u << 0));
    case WOS_FEAT_SMEP: return c->has_leaf7 && (c->x_ebx & (1u << 7));
    case WOS_FEAT_SMAP: return c->has_leaf7 && (c->x_ebx & (1u << 20));
    case WOS_FEAT_INVPCID: return c->has_leaf7 && (c->x_ebx & (1u << 10));
    case WOS_FEAT_UMIP: return c->has_leaf7 && (c->x_ecx & (1u << 2));
    case WOS_FEAT_RDRAND: return c->has_leaf7 && (c->x_ecx & (1u << 30));
    case WOS_FEAT_LA57: return c->has_leaf7 && (c->x_ecx & (1u << 16));
    case WOS_FEAT_NX: return c->has_ext && (c->e_edx & (1u << 20));
    case WOS_FEAT_SYSCALL: return c->has_ext && (c->e_edx & (1u << 11));
    case WOS_FEAT_1GB_PAGE: return c->has_ext && (c->e_edx & (1u << 26));
    default: return 0;
    }
}

const char *cpu_feature_name(int feat)
{
    switch (feat) {
    case WOS_FEAT_FPU: return "fpu";
    case WOS_FEAT_TSC: return "tsc";
    case WOS_FEAT_MSR: return "msr";
    case WOS_FEAT_PAE: return "pae";
    case WOS_FEAT_APIC: return "apic";
    case WOS_FEAT_PGE: return "pge";
    case WOS_FEAT_CLFSH: return "clflush";
    case WOS_FEAT_SSE: return "sse";
    case WOS_FEAT_SSE2: return "sse2";
    case WOS_FEAT_PCID: return "pcid";
    case WOS_FEAT_X2APIC: return "x2apic";
    case WOS_FEAT_TSC_DEADLINE: return "tsc-deadline";
    case WOS_FEAT_FSGSBASE: return "fsgsbase";
    case WOS_FEAT_SMEP: return "smep";
    case WOS_FEAT_SMAP: return "smap";
    case WOS_FEAT_INVPCID: return "invpcid";
    case WOS_FEAT_UMIP: return "umip";
    case WOS_FEAT_RDRAND: return "rdrand";
    case WOS_FEAT_LA57: return "la57";
    case WOS_FEAT_NX: return "nx";
    case WOS_FEAT_SYSCALL: return "syscall";
    case WOS_FEAT_1GB_PAGE: return "1gb-page";
    default: return "?";
    }
}

/*
 * Status fitur yang benar-benar dapat dipakai, dibaca dari register kontrol
 * dan MSR, bukan dari asumsi. Fitur tanpa bit pengaktif (tsc, msr, clflush,
 * rdrand, 1gb-page) dianggap tersedia bila terdeteksi.
 */
static int feature_active(int feat, uint64_t cr0, uint64_t cr4, uint64_t efer,
                          uint64_t apic_base)
{
    switch (feat) {
    case WOS_FEAT_FPU: return (cr0 & (CR0_EM | CR0_TS)) == 0;
    case WOS_FEAT_TSC: return 1;
    case WOS_FEAT_MSR: return 1;
    case WOS_FEAT_CLFSH: return 1;
    case WOS_FEAT_RDRAND: return 1;
    case WOS_FEAT_1GB_PAGE: return 1;
    case WOS_FEAT_APIC: return (apic_base & (1ULL << 11)) != 0;
    case WOS_FEAT_X2APIC: return (apic_base & (1ULL << 10)) != 0;
    case WOS_FEAT_SSE: return (cr4 & CR4_OSFXSR) != 0;
    case WOS_FEAT_SSE2: return (cr4 & (CR4_OSFXSR | CR4_OSXMMEXCPT)) ==
                                  (CR4_OSFXSR | CR4_OSXMMEXCPT);
    case WOS_FEAT_FSGSBASE: return (cr4 & CR4_FSGSBASE) != 0;
    case WOS_FEAT_SMEP: return (cr4 & CR4_SMEP) != 0;
    case WOS_FEAT_SMAP: return (cr4 & CR4_SMAP) != 0;
    case WOS_FEAT_PCID: return (cr4 & CR4_PCIDE) != 0;
    case WOS_FEAT_UMIP: return (cr4 & CR4_UMIP) != 0;
    case WOS_FEAT_LA57: return (cr4 & CR4_LA57) != 0;
    case WOS_FEAT_PGE: return (cr4 & CR4_PGE) != 0;
    case WOS_FEAT_PAE: return (cr4 & CR4_PAE) != 0;
    case WOS_FEAT_NX: return (efer & EFER_NXE) != 0;
    case WOS_FEAT_SYSCALL: return (efer & EFER_SCE) != 0;
    default: return 0;
    }
}

void cpu_dump(const wos_cpu_t *c)
{
    uint64_t cr0 = cpu_read_cr0();
    uint64_t cr4 = cpu_read_cr4();
    uint64_t efer = cpu_read_efer();
    uint64_t apic_base = (c->has_leaf1 && (c->f_edx & (1u << 5))) ? cpu_read_msr(0x1Bu) : 0;

    kputs("\n-- cpu --\n");
    kputs("  vendor = ");
    kputs(c->vendor);
    kputs("\n");
    kputs("  family/model/stepping = ");
    kputdec(c->family);
    kputs("/");
    kputdec(c->model);
    kputs("/");
    kputdec(c->stepping);
    kputs("\n");
    kprintf_kv("cpuid_max_leaf", c->max_leaf);
    kprintf_kh("cpuid_max_ext", c->max_ext_leaf);
    kprintf_kh("cr0", cr0);
    kprintf_kh("cr4", cr4);
    kprintf_kh("efer", efer);
    kprintf_kv("cr0_wp", (cr0 & CR0_WP) ? 1 : 0);

    kputs("  terdeteksi =");
    for (int f = 0; f < WOS_FEAT_COUNT; f++)
        if (cpu_has(c, f)) {
            kputs(" ");
            kputs(cpu_feature_name(f));
        }
    kputs("\n");

    kputs("  aktif      =");
    for (int f = 0; f < WOS_FEAT_COUNT; f++)
        if (cpu_has(c, f) && feature_active(f, cr0, cr4, efer, apic_base)) {
            kputs(" ");
            kputs(cpu_feature_name(f));
        }
    kputs("\n");

    kputs("  belum aktif =");
    for (int f = 0; f < WOS_FEAT_COUNT; f++)
        if (cpu_has(c, f) && !feature_active(f, cr0, cr4, efer, apic_base)) {
            kputs(" ");
            kputs(cpu_feature_name(f));
        }
    kputs("\n");
}
