/*
 * WowokOS Next - stub exception (N5)
 *
 * Setiap vektor 0..31 punya stub sendiri. Vektor yang mendorong error code
 * (8,10,11,12,13,14,17,21,29,30) hanya mendorong nomor vektor; sisanya
 * mendorong dummy 0 lebih dulu agar layout frame seragam.
 *
 * Vektor 32..255 belum dipakai: interrupt hardware baru ada di N7. Semua
 * entri tersebut menunjuk satu stub yang melaporkan "vektor tak terduga"
 * supaya tidak pernah terjadi hang tanpa diagnostik.
 */
    .text
    .code64

    .macro ISR_NOERR vec
    .globl isr_stub_\vec
isr_stub_\vec:
    pushq $0
    pushq $\vec
    jmp isr_common
    .endm

    .macro ISR_ERR vec
    .globl isr_stub_\vec
isr_stub_\vec:
    pushq $\vec
    jmp isr_common
    .endm

    ISR_NOERR 0
    ISR_NOERR 1
    ISR_NOERR 2
    ISR_NOERR 3
    ISR_NOERR 4
    ISR_NOERR 5
    ISR_NOERR 6
    ISR_NOERR 7
    ISR_ERR   8
    ISR_NOERR 9
    ISR_ERR   10
    ISR_ERR   11
    ISR_ERR   12
    ISR_ERR   13
    ISR_ERR   14
    ISR_NOERR 15
    ISR_NOERR 16
    ISR_ERR   17
    ISR_NOERR 18
    ISR_NOERR 19
    ISR_NOERR 20
    ISR_ERR   21
    ISR_NOERR 22
    ISR_NOERR 23
    ISR_NOERR 24
    ISR_NOERR 25
    ISR_NOERR 26
    ISR_NOERR 27
    ISR_NOERR 28
    ISR_ERR   29
    ISR_ERR   30
    ISR_NOERR 31

    .globl isr_stub_unexpected
isr_stub_unexpected:
    pushq $0
    pushq $0xFF          /* sentinel: vektor di luar 0..31 */
    jmp isr_common

/*
 * Simpan seluruh register umum, lalu panggil exception_dispatch(frame).
 * Urutan push menentukan layout wos_regs_t: yang terakhir didorong berada
 * di alamat terendah, sehingga struct dimulai dari r15.
 */
isr_common:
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

    movq %rsp, %rdi          /* argumen 1: wos_regs_t* */
    movq %rsp, %rbp
    andq $-16, %rsp          /* patuhi alignment SysV sebelum call */
    cld
    call exception_dispatch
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

    addq $16, %rsp           /* buang vector + error */
    iretq

    .section .rodata
    .globl isr_stub_table
    .align 8
isr_stub_table:
    .quad isr_stub_0
    .quad isr_stub_1
    .quad isr_stub_2
    .quad isr_stub_3
    .quad isr_stub_4
    .quad isr_stub_5
    .quad isr_stub_6
    .quad isr_stub_7
    .quad isr_stub_8
    .quad isr_stub_9
    .quad isr_stub_10
    .quad isr_stub_11
    .quad isr_stub_12
    .quad isr_stub_13
    .quad isr_stub_14
    .quad isr_stub_15
    .quad isr_stub_16
    .quad isr_stub_17
    .quad isr_stub_18
    .quad isr_stub_19
    .quad isr_stub_20
    .quad isr_stub_21
    .quad isr_stub_22
    .quad isr_stub_23
    .quad isr_stub_24
    .quad isr_stub_25
    .quad isr_stub_26
    .quad isr_stub_27
    .quad isr_stub_28
    .quad isr_stub_29
    .quad isr_stub_30
    .quad isr_stub_31
