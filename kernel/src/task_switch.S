/*
 * WowokOS Next - context switch x86-64 (N7.6b.2 / N7.6b.2.1)
 *
 *   void task_switch(wos_task_context_t *from, const wos_task_context_t *to);
 *
 * Menyimpan register callee-saved System V (r15, r14, r13, r12, rbx, rbp),
 * rsp, titik kelanjutan (rip), dan RFLAGS ke `from`; lalu memulihkan `to` dan
 * melompat ke rip-nya.
 *
 * Layout wos_task_context_t (lihat include/wos/task.h, dijaga
 * _Static_assert di kernel/src/task.c):
 *     0  r15     8  r14    16  r13    24  r12
 *    32  rbx    40  rbp    48  rsp    56  rip
 *    64  rflags 72  rdi
 *
 * URUTAN DAN ALASANNYA (N7.6b.2.1):
 *
 *   1. `cli` sebagai instruksi pertama. Seluruh operasi switch berjalan dengan
 *      interrupt maskable mati, jadi tidak ada handler yang dapat berjalan di
 *      atas context yang setengah dipulihkan.
 *   2. Simpan context asal (termasuk RFLAGS asli lewat pushfq).
 *   3. Pulihkan register callee-saved, lalu RFLAGS dengan bit IF DIBERSIHKAN
 *      (`btrq $9`). pushq/popfq di sini masih memakai stack LAMA yang valid,
 *      sehingga tidak ada penulisan ke red zone context tujuan.
 *   4. Tukar rsp dan ambil rip. Setelah titik ini register dan stack tujuan
 *      sudah lengkap.
 *   5. `sti` lalu `jmp *rip` berurutan. Jendela bayangan STI menunda pengenalan
 *      interrupt sampai setelah `jmp`, sehingga interrupt pertama yang masuk
 *      sudah berjalan di atas context tujuan yang utuh — bukan di tengah
 *      pemulihan.
 *
 * Konsekuensi: bit IF selalu 1 setelah switch. Invarian kernel: seluruh
 * context task dibuat dengan IF=1 (WOS_TASK_RFLAGS_INIT) dan switch hanya
 * dipanggil dari normal context dengan IF=1 (diperiksa task_run_once() dan
 * task_exit()).
 *
 * `task_switch_guard` dinaikkan tepat setelah cli dan diturunkan tepat sebelum
 * sti. ISR membacanya: bila pernah terlihat 1, berarti ada interrupt yang
 * masuk di tengah switch (harus tidak pernah terjadi). Dipakai uji runtime V01.
 *
 * Catatan red zone: satu-satunya push/pop terjadi sebelum rsp ditukar, pada
 * stack context asal. Pemanggil task_switch adalah fungsi C yang melakukan
 * call, jadi menurut ABI ia tidak boleh menyimpan data hidup di red zone-nya.
 */
    .text
    .code64

    .globl task_switch
    .type task_switch, @function
task_switch:
    cli
    movl $1, task_switch_guard(%rip)

    /* --- simpan context sekarang --- */
    movq %r15, 0(%rdi)
    movq %r14, 8(%rdi)
    movq %r13, 16(%rdi)
    movq %r12, 24(%rdi)
    movq %rbx, 32(%rdi)
    movq %rbp, 40(%rdi)
    movq %rsp, 48(%rdi)
    leaq .Lresume(%rip), %rax
    movq %rax, 56(%rdi)
    pushfq
    popq %rax
    movq %rax, 64(%rdi)
    /* rdi caller-saved: hanya bermakna pada context awal. Disimpan 0 supaya
     * context yang dilanjutkan tidak membawa nilai acak. */
    movq $0, 72(%rdi)

    /* --- pulihkan context tujuan --- */
    movq 0(%rsi), %r15
    movq 8(%rsi), %r14
    movq 16(%rsi), %r13
    movq 24(%rsi), %r12
    movq 32(%rsi), %rbx
    movq 40(%rsi), %rbp

    /* RFLAGS tujuan tanpa IF: interrupt baru dibuka di akhir, setelah rsp dan
     * rip tujuan terpasang. Masih memakai stack lama. */
    movq 64(%rsi), %rax
    btrq $9, %rax
    pushq %rax
    popfq

    movq 72(%rsi), %rdi
    movq 48(%rsi), %rsp
    movq 56(%rsi), %rax

    /* Jendela kritis berakhir di sini: register dan stack tujuan sudah utuh. */
    movl $0, task_switch_guard(%rip)
    sti
    jmp *%rax

    /* Dicapai ketika context ini dilanjutkan: rsp menunjuk return address
     * dari `call task_switch`. */
.Lresume:
    ret
    .size task_switch, .-task_switch

/*
 * uint64_t task_probe_rsp(void);
 *
 * Mengembalikan nilai rsp tepat di pintu masuk fungsi ini. Dipanggil dari
 * entry task: hasilnya % 16 == 8 membuktikan pemanggil memanggil fungsi C
 * dengan alignment ABI System V yang benar (uji V04).
 */
    .globl task_probe_rsp
    .type task_probe_rsp, @function
task_probe_rsp:
    movq %rsp, %rax
    ret
    .size task_probe_rsp, .-task_probe_rsp

/*
 * void task_entry_trampoline_entry(void *context);
 *
 * Titik masuk task baru. rip context awal menunjuk ke sini; rdi = context,
 * rsp = stack_top - 8. Nilai rsp dicatat SEBELUM instruksi apa pun menyentuh
 * stack, sehingga dapat dibuktikan % 16 == 8 (uji V03).
 */
    .globl task_entry_trampoline_entry
    .type task_entry_trampoline_entry, @function
task_entry_trampoline_entry:
    movq %rsp, task_trampoline_rsp(%rip)
    jmp task_entry_trampoline_body
    .size task_entry_trampoline_entry, .-task_entry_trampoline_entry

    .section .note.GNU-stack,"",@progbits
