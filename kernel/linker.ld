/*
 * WowokOS Next - kernel linker script
 * WOS-N0 rev 0.2 bagian 3: higher-half, link base 0xFFFFFFFF80000000,
 * dimuat berdasarkan PT_LOAD + p_paddr.
 *
 * KERNEL_LMA sengaja 2 MiB-aligned supaya loader bisa memetakan
 * higher-half dengan 2 MiB pages dan offset VA/PA yang identik.
 */
OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)
ENTRY(_start)

KERNEL_VMA = 0xFFFFFFFF80000000;
KERNEL_LMA = 0x00200000;

PHDRS
{
  text   PT_LOAD FLAGS(5); /* R-X */
  rodata PT_LOAD FLAGS(4); /* R-- */
  data   PT_LOAD FLAGS(6); /* RW- */
}

SECTIONS
{
  . = KERNEL_VMA;
  __kernel_start = .;

  .text : AT(ADDR(.text) - KERNEL_VMA + KERNEL_LMA)
  {
    __kernel_text_start = .;
    KEEP(*(.text.entry))
    *(.text .text.*)
    __kernel_text_end = .;
  } :text

  . = ALIGN(4096);
  .rodata : AT(ADDR(.rodata) - KERNEL_VMA + KERNEL_LMA)
  {
    __kernel_rodata_start = .;
    *(.rodata .rodata.*)
    __kernel_rodata_end = .;
  } :rodata

  . = ALIGN(4096);
  .data : AT(ADDR(.data) - KERNEL_VMA + KERNEL_LMA)
  {
    __kernel_data_start = .;
    *(.data .data.*)
    __kernel_data_end = .;
  } :data

  . = ALIGN(4096);
  .bss : AT(ADDR(.bss) - KERNEL_VMA + KERNEL_LMA)
  {
    __kernel_bss_start = .;
    *(.bss .bss.*)
    *(COMMON)
    . = ALIGN(16);
    __kernel_bss_end = .;
  } :data

  . = ALIGN(4096);
  __kernel_end = .;
  __kernel_size = __kernel_end - __kernel_start;

  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
