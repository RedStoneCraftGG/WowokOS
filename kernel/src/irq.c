/*
 * WowokOS Next - fondasi interrupt (N7.5a)
 *
 * Remap PIC 8259 ke 0x20..0x2F lalu mask seluruh IRQ. Tidak ada `sti`
 * di sini; jalur EOI dan spurious disiapkan agar N7.5b/c bisa
 * mengaktifkan interrupt tanpa mengubah lapisan ini lagi.
 */
#include "wos/console.h"
#include "wos/io.h"
#include "wos/irq.h"

#define PIC1_CMD 0x20
#define PIC1_DATA 0x21
#define PIC2_CMD 0xA0
#define PIC2_DATA 0xA1

#define PIC_EOI 0x20
#define ICW1_INIT 0x11
#define ICW4_8086 0x01

static uint64_t g_eoi_count;
static uint64_t g_spurious_count;
static int g_pic_masked;
static int g_initialized;

static void pic_remap(void)
{
    /* ICW1: mulai inisialisasi, butuh ICW4 */
    outb(PIC1_CMD, ICW1_INIT);
    io_wait();
    outb(PIC2_CMD, ICW1_INIT);
    io_wait();

    /* ICW2: vektor dasar */
    outb(PIC1_DATA, WOS_VEC_PIC_BASE);
    io_wait();
    outb(PIC2_DATA, WOS_VEC_PIC_BASE + 8);
    io_wait();

    /* ICW3: kaskade master/slave pada IRQ2 */
    outb(PIC1_DATA, 0x04);
    io_wait();
    outb(PIC2_DATA, 0x02);
    io_wait();

    /* ICW4: mode 8086 */
    outb(PIC1_DATA, ICW4_8086);
    io_wait();
    outb(PIC2_DATA, ICW4_8086);
    io_wait();

    /* Mask seluruh IRQ sampai ada handler yang siap. */
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);
}

void irq_init(void)
{
    g_eoi_count = 0;
    g_spurious_count = 0;
    g_pic_masked = 0;

    pic_remap();
    g_pic_masked = (inb(PIC1_DATA) == 0xFF) && (inb(PIC2_DATA) == 0xFF);
    g_initialized = 1;
}

int irq_pic_masked(void)
{
    return g_pic_masked;
}

int irq_pic_vector_base(void)
{
    return WOS_VEC_PIC_BASE;
}

void irq_eoi(uint32_t vector)
{
    if (vector >= WOS_VEC_PIC_BASE && vector <= WOS_VEC_PIC_END) {
        if (vector >= WOS_VEC_PIC_BASE + 8)
            outb(PIC2_CMD, PIC_EOI); /* slave lebih dulu */
        outb(PIC1_CMD, PIC_EOI);
    }
    /* EOI LAPIC ditambahkan pada N7.5b. */
    g_eoi_count++;
}

void irq_spurious(uint32_t vector)
{
    (void)vector;
    /* Spurious interrupt tidak punya in-service bit, jadi TIDAK di-EOI. */
    g_spurious_count++;
}

uint64_t irq_eoi_count(void)
{
    return g_eoi_count;
}

uint64_t irq_spurious_count(void)
{
    return g_spurious_count;
}

/* Membaca RFLAGS.IF yang sebenarnya, bukan mengasumsikan nilainya. */
static int interrupts_enabled(void)
{
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0" : "=r"(flags));
    return (flags & (1ULL << 9)) != 0;
}

int irq_interrupts_enabled(void)
{
    return interrupts_enabled();
}

int irq_selftest(void)
{
    if (!g_initialized)
        return 0;

    int ok = 1;

    /* Kedua PIC harus benar-benar ter-mask setelah remap. */
    if (!g_pic_masked)
        ok = 0;
    if (inb(PIC1_DATA) != 0xFF || inb(PIC2_DATA) != 0xFF)
        ok = 0;

    /* Jalur EOI: master saja dan master+slave. */
    uint64_t e0 = g_eoi_count;
    irq_eoi(WOS_VEC_PIC_BASE);      /* IRQ0  */
    irq_eoi(WOS_VEC_PIC_BASE + 14); /* IRQ14 -> slave + master */
    if (g_eoi_count != e0 + 2)
        ok = 0;

    /* Interrupt global wajib masih nonaktif pada tahap ini. */
    if (interrupts_enabled())
        ok = 0;

    /* Spurious dihitung tanpa EOI. */
    uint64_t s0 = g_spurious_count;
    irq_spurious(WOS_VEC_SPURIOUS);
    if (g_spurious_count != s0 + 1)
        ok = 0;

    return ok;
}

void irq_dump(void)
{
    kputs("\n-- irq --\n");
    kprintf_kh("irq_pic_vector_base", (uint64_t)WOS_VEC_PIC_BASE);
    kprintf_kh("irq_pic_vector_end", (uint64_t)WOS_VEC_PIC_END);
    kprintf_kh("irq_dev_vector_base", (uint64_t)WOS_VEC_DEV_BASE);
    kprintf_kh("irq_dev_vector_end", (uint64_t)WOS_VEC_DEV_END);
    kprintf_kh("irq_spurious_vector", (uint64_t)WOS_VEC_SPURIOUS);
    kprintf_kv("irq_pic_masked", g_pic_masked ? 1 : 0);
    kprintf_kh("irq_pic1_imr", (uint64_t)inb(PIC1_DATA));
    kprintf_kh("irq_pic2_imr", (uint64_t)inb(PIC2_DATA));
    kprintf_kv("irq_eoi_count", g_eoi_count);
    kprintf_kv("irq_spurious_count", g_spurious_count);
    kprintf_kv("irq_global_enabled", interrupts_enabled() ? 1 : 0);
}
