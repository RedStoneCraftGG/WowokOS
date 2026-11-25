/*
 * WowokOS Next - GDT 64-bit dan TSS (N5)
 *
 * Lima entri: null, kernel code, kernel data, dan TSS (dua slot / 16 byte).
 * Segment user belum dibuat karena ring 3 baru ada di N8.
 */
#include "wos/gdt.h"
#include "wos/string.h"

typedef struct __attribute__((packed)) {
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} wos_tss_t;

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint64_t base;
} gdtr_t;

_Static_assert(sizeof(wos_tss_t) == 104, "TSS 64-bit harus 104 byte");

#define GDT_SLOTS 5

static uint64_t g_gdt[GDT_SLOTS];
static wos_tss_t g_tss;
static gdtr_t g_gdtr;

/* Stack ring 0 untuk TSS.RSP0; dipakai saat transisi dari user mode (N8). */
static uint8_t g_kernel_stack[16384] __attribute__((aligned(16)));

static uint64_t make_desc(uint32_t base, uint32_t limit, uint8_t access, uint8_t flags)
{
    uint64_t d = 0;
    d |= (uint64_t)(limit & 0xFFFF);
    d |= (uint64_t)(base & 0xFFFFFF) << 16;
    d |= (uint64_t)access << 40;
    d |= (uint64_t)((limit >> 16) & 0xF) << 48;
    d |= (uint64_t)(flags & 0xF) << 52;
    d |= (uint64_t)((base >> 24) & 0xFF) << 56;
    return d;
}

static void make_tss_desc(uint64_t *slot, uint64_t base, uint32_t limit)
{
    slot[0] = (uint64_t)(limit & 0xFFFF);
    slot[0] |= (base & 0xFFFFFF) << 16;
    slot[0] |= (uint64_t)0x89 << 40; /* present, DPL0, type = 64-bit TSS available */
    slot[0] |= (uint64_t)((limit >> 16) & 0xF) << 48;
    slot[0] |= (uint64_t)((base >> 24) & 0xFF) << 56;
    slot[1] = (base >> 32) & 0xFFFFFFFFu;
}

static void gdt_reload_segments(void)
{
    /* Muat ulang CS lewat far return; di long mode tidak ada far jump langsung. */
    __asm__ volatile("pushq $" "0x08" "\n"
                     "leaq 1f(%%rip), %%rax\n"
                     "pushq %%rax\n"
                     "lretq\n"
                     "1:\n" ::: "rax", "memory");

    __asm__ volatile("movw $0x10, %%ax\n"
                     "movw %%ax, %%ds\n"
                     "movw %%ax, %%es\n"
                     "movw %%ax, %%ss\n"
                     "movw %%ax, %%fs\n"
                     "movw %%ax, %%gs\n" ::: "rax", "memory");
}

void gdt_init(void)
{
    memset(g_gdt, 0, sizeof(g_gdt));
    memset(&g_tss, 0, sizeof(g_tss));

    g_gdt[0] = 0;
    /* kernel code: base 0, limit 0xFFFFF, P|DPL0|S|X|R, G=1 L=1 */
    g_gdt[1] = make_desc(0, 0xFFFFF, 0x9A, 0xA);
    /* kernel data: P|DPL0|S|W, G=1 D=1 */
    g_gdt[2] = make_desc(0, 0xFFFFF, 0x92, 0xC);

    g_tss.rsp0 = (uint64_t)(uintptr_t)(g_kernel_stack + sizeof(g_kernel_stack));
    g_tss.iomap_base = (uint16_t)sizeof(wos_tss_t); /* tanpa I/O bitmap */

    make_tss_desc(&g_gdt[3], (uint64_t)(uintptr_t)&g_tss, (uint32_t)sizeof(wos_tss_t) - 1);

    g_gdtr.limit = (uint16_t)(sizeof(g_gdt) - 1);
    g_gdtr.base = (uint64_t)(uintptr_t)g_gdt;
    __asm__ volatile("lgdt %0" ::"m"(g_gdtr) : "memory");

    gdt_reload_segments();

    /* Pilih TSS pada GDT; tidak mengaktifkan interrupt. */
    __asm__ volatile("movw $0x18, %%ax\n"
                     "ltr %%ax\n" ::: "rax", "memory");
}

void gdt_set_kernel_stack(uint64_t rsp0)
{
    g_tss.rsp0 = rsp0;
}
