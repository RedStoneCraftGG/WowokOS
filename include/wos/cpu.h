#ifndef WOS_CPU_H
#define WOS_CPU_H

#include <stdint.h>

#define WOS_CPU_VENDOR_LEN 13

typedef struct wos_cpu {
    char vendor[WOS_CPU_VENDOR_LEN];
    uint32_t max_leaf;
    uint32_t max_ext_leaf;
    uint32_t family;
    uint32_t model;
    uint32_t stepping;

    uint32_t f_ebx; /* leaf 1 EBX (bit 31:24 = initial APIC ID) */
    uint32_t f_edx; /* leaf 1 EDX */
    uint32_t f_ecx; /* leaf 1 ECX */
    uint32_t e_edx; /* leaf 0x80000001 EDX */
    uint32_t e_ecx; /* leaf 0x80000001 ECX */
    uint32_t x_ebx; /* leaf 7 subleaf 0 EBX */
    uint32_t x_ecx; /* leaf 7 subleaf 0 ECX */
    uint32_t x_edx; /* leaf 7 subleaf 0 EDX */

    int has_leaf1;
    int has_ext;
    int has_leaf7;

    /* N8.4.4.1: MAXPHYADDR dari CPUID 0x80000008 EAX[7:0]. */
    uint32_t max_phyaddr;      /* 36..52 bila valid, 36 untuk leaf tidak tersedia */
    int max_phyaddr_valid;     /* 0 = CPUID malformed (di luar 36..52) */
} wos_cpu_t;

enum {
    WOS_FEAT_FPU = 0,
    WOS_FEAT_TSC,
    WOS_FEAT_MSR,
    WOS_FEAT_PAE,
    WOS_FEAT_APIC,
    WOS_FEAT_PGE,
    WOS_FEAT_CLFSH,
    WOS_FEAT_SSE,
    WOS_FEAT_SSE2,
    WOS_FEAT_PCID,
    WOS_FEAT_X2APIC,
    WOS_FEAT_TSC_DEADLINE,
    WOS_FEAT_FSGSBASE,
    WOS_FEAT_SMEP,
    WOS_FEAT_SMAP,
    WOS_FEAT_INVPCID,
    WOS_FEAT_UMIP,
    WOS_FEAT_RDRAND,
    WOS_FEAT_LA57,
    WOS_FEAT_NX,
    WOS_FEAT_SYSCALL,
    WOS_FEAT_1GB_PAGE,
    WOS_FEAT_COUNT
};

void cpu_detect(wos_cpu_t *c);
int cpu_has(const wos_cpu_t *c, int feat);
const char *cpu_feature_name(int feat);

/* Register kontrol, dipakai untuk melaporkan fitur yang benar-benar aktif. */
uint64_t cpu_read_cr0(void);
uint64_t cpu_read_cr3(void);
uint64_t cpu_read_cr4(void);
uint64_t cpu_read_efer(void);
uint64_t cpu_read_msr(uint32_t msr);

/* N8.4.4.1: baca IA32_APIC_BASE hanya bila CPUID APIC dan MSR tersedia.
 * 1 = berhasil (*valid=1), 0 = tidak tersedia/tidak didukung (*valid=0). */
int cpu_read_apic_base(const wos_cpu_t *c, uint64_t *out, int *valid);
void cpu_write_msr(uint32_t msr, uint64_t value);
void cpu_write_cr0(uint64_t value);

/* Mencetak hasil deteksi: terdeteksi, aktif, dan belum diaktifkan. */
void cpu_dump(const wos_cpu_t *c);

#endif /* WOS_CPU_H */
