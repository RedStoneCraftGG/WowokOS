/*
 * WowokOS Next - format dump exception (N5)
 *
 * Murni formatting: tidak menyentuh port I/O, heap, maupun console.
 * Kernel memanggilnya dengan kputs sebagai sink; unit test host memanggilnya
 * dengan penangkap buffer.
 */
#include "wos/exception.h"

static void put_str(wos_out_fn out, const char *s)
{
    out(s);
}

static void put_hex(wos_out_fn out, uint64_t v, int digits)
{
    static const char hexd[] = "0123456789abcdef";
    char buf[17];
    if (digits > 16)
        digits = 16;
    for (int i = 0; i < digits; i++)
        buf[i] = hexd[(v >> (4 * (digits - 1 - i))) & 0xF];
    buf[digits] = 0;
    put_str(out, "0x");
    put_str(out, buf);
}

static void put_pair(wos_out_fn out, const char *name, uint64_t v)
{
    put_str(out, "  ");
    put_str(out, name);
    put_str(out, " = ");
    put_hex(out, v, 16);
    put_str(out, "\n");
}

const char *exception_name(uint64_t vector)
{
    switch (vector) {
    case 0: return "#DE Divide Error";
    case 1: return "#DB Debug";
    case 2: return "NMI Interrupt";
    case 3: return "#BP Breakpoint";
    case 4: return "#OF Overflow";
    case 5: return "#BR BOUND Range Exceeded";
    case 6: return "#UD Invalid Opcode";
    case 7: return "#NM Device Not Available";
    case 8: return "#DF Double Fault";
    case 9: return "Coprocessor Segment Overrun";
    case 10: return "#TS Invalid TSS";
    case 11: return "#NP Segment Not Present";
    case 12: return "#SS Stack-Segment Fault";
    case 13: return "#GP General Protection";
    case 14: return "#PF Page Fault";
    case 15: return "Reserved";
    case 16: return "#MF x87 Floating-Point";
    case 17: return "#AC Alignment Check";
    case 18: return "#MC Machine Check";
    case 19: return "#XM SIMD Floating-Point";
    case 20: return "#VE Virtualization";
    case 21: return "#CP Control Protection";
    case 22: return "Reserved";
    case 23: return "Reserved";
    case 24: return "Reserved";
    case 25: return "Reserved";
    case 26: return "Reserved";
    case 27: return "Reserved";
    case 28: return "#HV Hypervisor Injection";
    case 29: return "#VC VMM Communication";
    case 30: return "#SX Security";
    case 31: return "Reserved";
    default: return "Interrupt tak terduga (di luar 0..31)";
    }
}

int exception_has_error_code(uint64_t vector)
{
    switch (vector) {
    case 8:
    case 10:
    case 11:
    case 12:
    case 13:
    case 14:
    case 17:
    case 21:
    case 29:
    case 30:
        return 1;
    default:
        return 0;
    }
}

static void put_page_fault_error(wos_out_fn out, uint64_t error)
{
    put_str(out, "  decode   =");
    put_str(out, (error & 1) ? " P=1" : " P=0");
    put_str(out, (error & 2) ? " W=1" : " W=0");
    put_str(out, (error & 4) ? " U=1" : " U=0");
    put_str(out, (error & 8) ? " RSVD=1" : " RSVD=0");
    put_str(out, (error & 16) ? " I=1" : " I=0");
    if (error & 32)
        put_str(out, " PK=1");
    if (error & 0x8000)
        put_str(out, " SGX=1");
    put_str(out, "\n");
}

void exception_dump(const wos_regs_t *r, uint64_t cr2, uint64_t cr3, wos_out_fn out)
{
    put_str(out, "\n==== EXCEPTION ====\n");

    put_str(out, "  vector   = ");
    put_hex(out, r->vector, 2);
    put_str(out, "  ");
    put_str(out, exception_name(r->vector));
    put_str(out, "\n");

    if (exception_has_error_code(r->vector)) {
        put_str(out, "  error    = ");
        put_hex(out, r->error, 16);
        put_str(out, "\n");
        if (r->vector == 14)
            put_page_fault_error(out, r->error);
    }

    put_pair(out, "rip", r->rip);
    put_pair(out, "cs", r->cs);
    put_pair(out, "rflags", r->rflags);

    if (r->vector == 14)
        put_pair(out, "cr2", cr2);
    put_pair(out, "cr3", cr3);

    /* RSP yang terinterupsi: pada ring 0 CPU tidak mendorong RSP/SS,
     * sehingga nilainya dihitung dari alamat frame. */
    uint64_t interrupted_rsp;
    if ((r->cs & 3) != 0)
        interrupted_rsp = r->rsp;
    else
        interrupted_rsp = (uint64_t)(uintptr_t)(&r->rip + 3);
    put_pair(out, "rsp", interrupted_rsp);

    put_str(out, "\n  register umum:\n");
    put_str(out, "    rax=");
    put_hex(out, r->rax, 16);
    put_str(out, "  rbx=");
    put_hex(out, r->rbx, 16);
    put_str(out, "\n    rcx=");
    put_hex(out, r->rcx, 16);
    put_str(out, "  rdx=");
    put_hex(out, r->rdx, 16);
    put_str(out, "\n    rsi=");
    put_hex(out, r->rsi, 16);
    put_str(out, "  rdi=");
    put_hex(out, r->rdi, 16);
    put_str(out, "\n    rbp=");
    put_hex(out, r->rbp, 16);
    put_str(out, "  r8 =");
    put_hex(out, r->r8, 16);
    put_str(out, "\n    r9 =");
    put_hex(out, r->r9, 16);
    put_str(out, "  r10=");
    put_hex(out, r->r10, 16);
    put_str(out, "\n    r11=");
    put_hex(out, r->r11, 16);
    put_str(out, "  r12=");
    put_hex(out, r->r12, 16);
    put_str(out, "\n    r13=");
    put_hex(out, r->r13, 16);
    put_str(out, "  r14=");
    put_hex(out, r->r14, 16);
    put_str(out, "\n    r15=");
    put_hex(out, r->r15, 16);
    put_str(out, "\n");

    put_str(out, "\n  stack trace = tidak tersedia (belum ada unwinder)\n");
    put_str(out, "===================\n");
}
