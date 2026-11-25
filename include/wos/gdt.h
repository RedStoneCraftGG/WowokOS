#ifndef WOS_GDT_H
#define WOS_GDT_H

#include <stdint.h>

#define WOS_GDT_KERNEL_CODE 0x08
#define WOS_GDT_KERNEL_DATA 0x10
#define WOS_GDT_TSS 0x18

/* Memasang GDT 64-bit + TSS. Tidak mengaktifkan interrupt. */
void gdt_init(void);

/* RSP0 dipakai CPU saat terjadi perpindahan ke ring 0 (N8). */
void gdt_set_kernel_stack(uint64_t rsp0);

#endif /* WOS_GDT_H */
