/*
 * WowokOS Next - kernel main (N1/N3 verification + N4 terminal)
 *
 * Tujuan tahap ini: membuktikan bahwa kernel berjalan di higher-half
 * setelah ExitBootServices dengan BootInfo yang valid, lalu mengaktifkan
 * terminal teks di atas GOP.
 */
#include <stddef.h>
#include <stdint.h>

#include "wos/bootinfo.h"
#include "wos/console.h"
#include "wos/terminal.h"

extern uint8_t __kernel_start[];
extern uint8_t __kernel_end[];

static const char *mem_type_name(uint32_t t)
{
    switch (t) {
    case WOS_MEM_USABLE: return "usable";
    case WOS_MEM_RESERVED: return "reserved";
    case WOS_MEM_ACPI_RECLAIM: return "acpi-reclaim";
    case WOS_MEM_ACPI_NVS: return "acpi-nvs";
    case WOS_MEM_BAD: return "bad";
    case WOS_MEM_LOADER: return "loader";
    case WOS_MEM_KERNEL: return "kernel";
    case WOS_MEM_BOOTINFO: return "bootinfo";
    case WOS_MEM_FRAMEBUFFER: return "framebuffer";
    default: return "other";
    }
}

static const char *pixel_format_name(uint32_t f)
{
    switch (f) {
    case WOS_PIXEL_RGB_RESERVED_8BIT: return "rgb-reserved-8bit";
    case WOS_PIXEL_BGR_RESERVED_8BIT: return "bgr-reserved-8bit";
    case WOS_PIXEL_BIT_MASK: return "bit-mask";
    case WOS_PIXEL_BLT_ONLY: return "blt-only";
    default: return "unknown";
    }
}

static void dump_memmap(const wos_bootinfo_t *bi)
{
    const wos_memdesc_t *e = (const wos_memdesc_t *)(uintptr_t)bi->memmap_ptr;
    uint64_t usable = 0;
    uint64_t shown = 0;

    for (uint64_t i = 0; i < bi->memmap_count; i++) {
        if (e[i].type == WOS_MEM_USABLE)
            usable += e[i].length;
        if (shown < 8 && e[i].length != 0) {
            kputs("  [");
            kputdec(i);
            kputs("] base=");
            kputhex(e[i].base);
            kputs(" len=");
            kputdec(e[i].length);
            kputs(" type=");
            kputs(mem_type_name(e[i].type));
            kputs("\n");
            shown++;
        }
    }
    kputs("  (entri ditampilkan: ");
    kputdec(shown);
    kputs(" dari ");
    kputdec(bi->memmap_count);
    kputs(")\n");
    kprintf_kv("usable_bytes", usable);
}

static void dump_console(void)
{
    const wos_term_t *t = console_terminal();

    kputs("\n-- console --\n");
    kputs("  serial = ");
    kputs(console_has_serial() ? "aktif" : "tidak tersedia");
    if (console_has_serial()) {
        kputs(" base=");
        kputhex(console_serial_base());
        kputs(" spcr=");
        kputs(console_serial_from_spcr() ? "ya" : "tidak");
    }
    kputs("\n");

    kputs("  framebuffer = ");
    kputs(console_has_framebuffer() ? "aktif" : "tidak tersedia");
    kputs("\n");
    if (console_has_framebuffer()) {
        kprintf_kv("term_cols", t->cols);
        kprintf_kv("term_rows", t->rows);
        kprintf_kv("term_cells", (uint64_t)t->cols * t->rows);
    }
}

void kernel_main(const wos_bootinfo_t *bi)
{
    console_early_init();

    /* Validasi kontrak sebelum BootInfo dipakai untuk apa pun. */
    if (bi == NULL)
        kpanic("loader memberikan BootInfo NULL");
    if (bi->magic != WOS_BOOTINFO_MAGIC)
        kpanic("magic BootInfo tidak cocok");
    if ((bi->version >> 16) != WOS_BOOTINFO_VERSION_MAJOR)
        kpanic("major version BootInfo tidak didukung");
    if (bi->size < (uint32_t)sizeof(wos_bootinfo_t))
        kpanic("BootInfo lebih kecil dari yang diharapkan");
    if (wos_bootinfo_checksum(bi) != bi->checksum)
        kpanic("checksum BootInfo tidak valid");
    if (bi->memmap_desc_size != WOS_MEMDESC_SIZE)
        kpanic("ukuran descriptor memory map tidak dikenal");

    /* Baru setelah kontrak valid: aktifkan SPCR dan terminal. */
    console_platform_init(bi);

    console_set_color(WOS_COLOR_LIGHT_CYAN, WOS_COLOR_BLACK);
    kputs("\n");
    kputs("=================================================\n");
    kputs("  WowokOS Next  -  kernel N4 (TerminalWork)\n");
    kputs("=================================================\n");
    console_set_color(WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK);

    console_set_color(WOS_COLOR_LIGHT_GREEN, WOS_COLOR_BLACK);
    kputs("[ok] BootInfo tervalidasi (magic, version, size, checksum)\n");
    console_set_color(WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK);

    kputs("\n-- handoff --\n");
    kprintf_kh("bootinfo_ptr", (uint64_t)(uintptr_t)bi);
    kprintf_kh("kernel_entry_runtime", (uint64_t)(uintptr_t)&kernel_main);
    kprintf_kh("kernel_virt_base", bi->kernel_virt_base);
    kprintf_kh("kernel_phys_base", bi->kernel_phys_base);
    kprintf_kv("kernel_size", bi->kernel_size);
    kprintf_kh("page_table_root", bi->page_table_root);
    kprintf_kh("stack_phys", bi->stack_phys);
    kprintf_kv("stack_size", bi->stack_size);
    kprintf_kh("image_start", (uint64_t)(uintptr_t)__kernel_start);
    kprintf_kh("image_end", (uint64_t)(uintptr_t)__kernel_end);

    kputs("\n-- bootinfo --\n");
    kprintf_kh("version", bi->version);
    kprintf_kh("size", bi->size);
    kprintf_kh("flags", bi->flags);
    kputs("  loader_name = ");
    {
        char name[33];
        for (int i = 0; i < 32; i++)
            name[i] = bi->loader_name[i];
        name[32] = 0;
        kputs(name);
        kputs("\n");
    }
    kprintf_kh("loader_version", bi->loader_version);
    kprintf_kh("protocol_version", bi->protocol_version);

    kputs("\n-- memory map --\n");
    kprintf_kh("memmap_ptr", bi->memmap_ptr);
    kprintf_kv("memmap_count", bi->memmap_count);
    kprintf_kv("memmap_desc_size", bi->memmap_desc_size);
    kprintf_kv("src_desc_size", bi->memmap_src_desc_size);
    kprintf_kv("src_desc_version", bi->memmap_src_desc_version);
    dump_memmap(bi);

    kputs("\n-- acpi --\n");
    kprintf_kh("rsdp_phys", bi->rsdp_phys);

    kputs("\n-- framebuffer --\n");
    if (bi->flags & WOS_BI_FLAG_FRAMEBUFFER) {
        kprintf_kh("fb_phys", bi->fb.phys_base);
        kprintf_kh("fb_virt", bi->fb.virt_base);
        kprintf_kv("fb_size", bi->fb.size);
        kprintf_kv("width", bi->fb.width);
        kprintf_kv("height", bi->fb.height);
        kprintf_kv("pitch", bi->fb.pitch);
        kputs("  pixel_format = ");
        kputs(pixel_format_name(bi->fb.pixel_format));
        kputs("\n");
        if (bi->fb.pixel_format == WOS_PIXEL_BIT_MASK) {
            kprintf_kh("red_mask", bi->fb.red_mask);
            kprintf_kh("green_mask", bi->fb.green_mask);
            kprintf_kh("blue_mask", bi->fb.blue_mask);
        }
    } else {
        kputs("  tidak tersedia (headless)\n");
    }

    kputs("\n-- initrd --\n");
    if (bi->flags & WOS_BI_FLAG_INITRD) {
        kprintf_kh("initrd_phys", bi->initrd_phys);
        kprintf_kv("initrd_size", bi->initrd_size);
    } else {
        kputs("  tidak ada\n");
    }

    dump_console();

    kputs("\n-- warna terminal --\n");
    for (int c = 0; c < 16; c++) {
        console_set_color((uint8_t)c, WOS_COLOR_BLACK);
        kputs("##");
    }
    console_set_color(WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK);
    kputs("  palet 16 warna\n");

    console_set_color(WOS_COLOR_LIGHT_GREEN, WOS_COLOR_BLACK);
    kputs("\nBOOTOK\n");
    console_set_color(WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK);
    kputs("[wos] kernel mencapai titik henti; sistem idle.\n");

#ifdef WOS_TEST_EXIT
    /* Hook CI: isa-debug-exit QEMU. Exit code host = (0x10 << 1) | 1 = 33.
     * Pada perangkat keras asli port ini tidak dipakai sehingga aman. */
    __asm__ volatile("outb %0, %1" ::"a"((uint8_t)0x10), "Nd"((uint16_t)0x501));
#endif

    for (;;)
        __asm__ volatile("cli; hlt");
}
