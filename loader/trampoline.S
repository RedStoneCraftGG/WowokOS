/*
 * WowokOS Next - trampoline handoff ke kernel
 *
 * ABI Microsoft x64 (ABI UEFI):
 *   rcx = entry point kernel (virtual, higher-half)
 *   rdx = nilai CR3 page table loader
 *   r8  = pointer virtual BootInfo
 *   r9  = RSP handoff (16-byte aligned)
 *
 * Setelah instruksi terakhir tidak ada lagi kode loader yang dijalankan,
 * sehingga tidak ada stack frame C yang perlu dipertahankan.
 */
    .text
    .globl wos_jump_to_kernel
wos_jump_to_kernel:
    movq    %rcx, %r11          /* simpan entry */
    movq    %r9, %rsp           /* stack handoff, sesuai kontrak */
    cli                         /* RFLAGS.IF = 0 */
    cld                         /* RFLAGS.DF = 0 */
    movq    %rdx, %cr3          /* aktifkan page table loader */
    movq    %r8, %rdi           /* argumen 1 SysV: BootInfo* */
    jmp     *%r11
