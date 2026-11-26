/*
 * WowokOS Next - IDT 64-bit dan dispatch exception (N5)
 *
 * IDT dipasang tetapi interrupt global tidak pernah diaktifkan: `sti` baru
 * boleh muncul setelah handler perangkat siap (N7). Karena itu semua entri
 * 32..255 menunjuk stub "tak terduga" — kalau salah satunya sampai terjadi,
 * kernel melaporkannya, bukan hang tanpa jejak.
 */
#include "wos/console.h"
#include "wos/cpu.h"
#include "wos/exception.h"
#include "wos/idt.h"
#include "wos/io.h"
#include "wos/panic.h"
#include "wos/string.h"

typedef struct __attribute__((packed)) {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
} idt_entry_t;

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint64_t base;
} idtr_t;

_Static_assert(sizeof(idt_entry_t) == 16, "entri IDT harus 16 byte");

#define IDT_ENTRIES 256
#define GATE_INTERRUPT 0x8E /* present, DPL0, interrupt gate (IF=0) */

extern void (*isr_stub_table[32])(void);
extern void isr_stub_unexpected(void);

static idt_entry_t g_idt[IDT_ENTRIES];
static idtr_t g_idtr;

static void set_gate(uint32_t vector, void (*handler)(void))
{
    uint64_t addr = (uint64_t)(uintptr_t)handler;
    idt_entry_t *e = &g_idt[vector];
    e->offset_low = (uint16_t)(addr & 0xFFFF);
    e->selector = 0x08;
    e->ist = 0;
    e->type_attr = GATE_INTERRUPT;
    e->offset_mid = (uint16_t)((addr >> 16) & 0xFFFF);
    e->offset_high = (uint32_t)((addr >> 32) & 0xFFFFFFFF);
    e->zero = 0;
}

void idt_init(void)
{
    memset(g_idt, 0, sizeof(g_idt));

    for (uint32_t v = 0; v < 32; v++)
        set_gate(v, isr_stub_table[v]);
    for (uint32_t v = 32; v < IDT_ENTRIES; v++)
        set_gate(v, isr_stub_unexpected);

    g_idtr.limit = (uint16_t)(sizeof(g_idt) - 1);
    g_idtr.base = (uint64_t)(uintptr_t)g_idt;
    __asm__ volatile("lidt %0" ::"m"(g_idtr) : "memory");
}

void idt_set_handler(uint32_t vector, void (*handler)(void))
{
    if (vector < IDT_ENTRIES && handler != 0)
        set_gate(vector, handler);
}

static volatile int g_in_exception;

/* Jalur darurat: dipakai bila handler itu sendiri fault. Tidak boleh
 * memanggil console (bisa rekursi), jadi menulis langsung ke UART. */
static __attribute__((noreturn)) void nested_fault_halt(void)
{
    static const char msg[] = "\n[NESTED EXCEPTION] handler gagal; sistem dihentikan\n";
    for (const char *p = msg; *p; p++) {
        for (int spin = 0; spin < 100000; spin++) {
            if (inb(0x3F8 + 5) & 0x20)
                break;
        }
        outb(0x3F8, (uint8_t)*p);
    }
#ifdef WOS_TEST_EXIT
    outb(0x501, 0x20);
#endif
    cpu_halt_forever();
}

void exception_dispatch(wos_regs_t *r)
{
    if (g_in_exception)
        nested_fault_halt();
    g_in_exception = 1;

    uint64_t cr2;
    __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
    uint64_t cr3 = cpu_read_cr3();

    exception_dump(r, cr2, cr3, kputs);
    kpanic("exception tidak tertangani (lihat dump di atas)");
}
