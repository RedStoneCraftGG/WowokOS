/*
 * WowokOS Next - kernel entry (N1)
 * Kontrak handoff WOS-N0 rev 0.2 bagian 7:
 *   RDI = pointer virtual ke BootInfo
 *   RSP = stack handoff valid, 16-byte aligned
 *   CR3 = page table milik loader
 *   RFLAGS.IF = 0, RFLAGS.DF = 0
 *
 * Entry ini langsung memindahkan RSP ke stack milik kernel sendiri,
 * sehingga masa hidup stack loader tidak lagi menjadi ketergantungan.
 */
    .section .text.entry, "ax"
    .code64
    .globl _start
    .type _start, @function
_start:
    cli
    cld
    movq    %rdi, %r12                  /* simpan BootInfo* */
    leaq    __boot_stack_top(%rip), %rsp
    xorl    %ebp, %ebp
    movq    %r12, %rdi
    call    kernel_main

.Lhalt:
    cli
    hlt
    jmp     .Lhalt
    .size _start, . - _start

    .section .bss.boot_stack, "aw", @nobits
    .align 16
    .globl __boot_stack
__boot_stack:
    .space 16384
    .globl __boot_stack_top
__boot_stack_top:
