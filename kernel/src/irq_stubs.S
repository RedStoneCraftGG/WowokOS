/*
 * WowokOS Next - stub interrupt perangkat (N7.5c)
 *
 * Berbeda dari isr.S (exception), di sini tidak ada error code dari CPU.
 * Setiap stub mendorong dummy error lalu nomor vektor, sehingga layout frame
 * sama dengan wos_regs_t dan dispatcher C dapat membacanya.
 *
 * Hanya tiga stub yang ada:
 *   0x40  timer LAPIC
 *   0xFF  spurious LAPIC
 *   0x100 sentinel untuk vektor 32..255 yang tidak punya handler sendiri
 *
 * Stub generik memakai sentinel 0x100 — bukan 0xFF — supaya vektor spurious
 * yang sebenarnya tidak ambigu. Konsekuensinya nomor vektor asli untuk stray
 * tidak terbawa; dispatcher membaca LAPIC ISR untuk menebaknya.
 */
    .text
    .code64

    .macro IRQ_STUB name, vec
    .globl \name
\name:
    pushq $0
    pushq $\vec
    jmp irq_common
    .endm

    IRQ_STUB isr_stub_irq1, 0x31
    IRQ_STUB isr_stub_timer, 0x40
    IRQ_STUB isr_stub_spurious, 0xFF
    IRQ_STUB isr_stub_stray, 0x100

/* Sama dengan isr_common di isr.S: urutan push menentukan layout wos_regs_t. */
irq_common:
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movq %rsp, %rdi
    movq %rsp, %rbp
    andq $-16, %rsp
    cld
    call interrupt_dispatch
    movq %rbp, %rsp

    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax

    addq $16, %rsp
    iretq
