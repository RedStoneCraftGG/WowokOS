/*
 * WowokOS Next - console multiplexer (N4)
 *
 * Satu API, dua sink: serial dan terminal framebuffer. Masing-masing
 * sink dapat absen tanpa menghentikan kernel:
 *   - tanpa GOP  -> hanya serial (mode headless)
 *   - tanpa UART -> hanya layar
 *   - tanpa keduanya -> kernel tetap boot, output dibuang
 */
#include "wos/acpi.h"
#include "wos/console.h"
#include "wos/framebuffer.h"
#include "wos/io.h"
#include "wos/serial.h"
#include "wos/string.h"
#include "wos/terminal.h"
#include "wos/vmm.h"
#include "wos/paging.h"
#include "wos/pat.h"

#include "console_spcr.h"
#include "spcr.h"

#define DEFAULT_COM1 0x3F8u

static wos_uart_t g_uart;
static wos_fb_t g_fb;
static wos_term_t g_term;

static int g_has_serial;
static int g_has_fb;
static int g_serial_from_spcr;

/* N8.4.4.1 revisi: kandidat SPCR ditahan sampai peta UC terverifikasi. */
static spcr_flow_t g_spcr_flow;
static wos_uart_t g_spcr_uart;

static int console_spcr_map_uc(void *ctx, uint64_t page_base, uint64_t page_len,
                               uint64_t *va_out)
{
    pmm_t *pmm = (pmm_t *)ctx;
    uint64_t va = 0;
    vmm_mmio_stat_t st;
    memset(&st, 0, sizeof(st));
    if (!vmm_map_mmio(pmm, page_base, page_len, &va, &st))
        return 0;
    if (va != page_base)
        return 0;
    if (va_out)
        *va_out = va;
    return 1;
}

/* Verifikasi nyata: walk page table aktif dan buktikan tiap halaman SPCR
 * memakai PTE 4 KiB dengan PCD|PWT dan tipe PAT UC (bukan sekadar map sukses). */
static int console_spcr_verify_uc(void *ctx, uint64_t page_base, uint64_t page_len)
{
    (void)ctx;
    uint64_t root = vmm_active_root();
    if (root == 0)
        return 0;
    if (page_base + page_len < page_base)
        return 0;
    pat_table_t pat;
    pat_decode(vmm_pat_read(), &pat);
    if (!pat_mmio_is_uc(&pat))
        return 0;
    for (uint64_t a = page_base; a < page_base + page_len; a += WOS_PAGE_SIZE) {
        uint64_t leaf = paging_walk_entry(root, a);
        if ((leaf & PTE_P) == 0 || (leaf & PTE_PS) != 0)
            return 0;
        if ((leaf & (PTE_PCD | PTE_PWT)) != (PTE_PCD | PTE_PWT))
            return 0;
        if ((leaf & PTE_ADDR_MASK) != a)
            return 0;
        if (pat_type_from_pte(&pat, leaf, 0) != WOS_PAT_TYPE_UC)
            return 0;
    }
    return 1;
}

static int console_spcr_uart_init(void *ctx, uint64_t base, int mmio, uint32_t baud,
                                  int *present)
{
    (void)ctx;
    wos_uart_t u;
    uart_init(&u, (uintptr_t)base, mmio, baud);
    if (present)
        *present = u.present;
    if (!u.present)
        return 0;
    g_spcr_uart = u;
    return 1;
}

int console_spcr_candidate(void)
{
    return (g_spcr_flow.state != SPCR_FLOW_NONE) ? 1 : 0;
}

int console_spcr_state(void)
{
    return g_spcr_flow.state;
}

int console_spcr_uc_verified(void)
{
    return spcr_flow_uc_verified(&g_spcr_flow);
}

const wos_spcr_t *console_spcr_info(void)
{
    return console_spcr_candidate() ? &g_spcr_flow.spcr : 0;
}

int console_spcr_offer_table(const uint8_t *t, uint32_t len,
                             const wos_memdesc_t *mm, uint64_t mm_count)
{
    return spcr_flow_offer_table(&g_spcr_flow, t, len, mm, mm_count);
}

int console_spcr_plan_mmio(mmio_page_t *list, int *n, int cap)
{
    if (g_spcr_flow.state == SPCR_FLOW_NONE)
        return 1;
    return spcr_flow_plan(&g_spcr_flow, list, n, cap);
}

int console_spcr_reserve(pmm_t *pmm)
{
    if (g_spcr_flow.state == SPCR_FLOW_NONE)
        return 1;
    return spcr_flow_reserve(&g_spcr_flow, pmm);
}

int console_spcr_activate(pmm_t *pmm)
{
    if (g_spcr_flow.state == SPCR_FLOW_NONE)
        return 0;
    spcr_backend_t b;
    b.map_uc = console_spcr_map_uc;
    b.verify_uc = console_spcr_verify_uc;
    b.uart_init = console_spcr_uart_init;
    b.ctx = pmm;
    if (!spcr_flow_map_uc(&g_spcr_flow, &b))
        return 0;
    if (!spcr_flow_activate(&g_spcr_flow, &b))
        return 0;
    g_uart = g_spcr_uart;
    g_has_serial = 1;
    g_serial_from_spcr = 1;
    return 1;
}

void console_early_init(void)
{
    uart_init(&g_uart, DEFAULT_COM1, 0, 115200);
    g_has_serial = g_uart.present;
    g_serial_from_spcr = 0;
}

void console_platform_init(const wos_bootinfo_t *bi, const wos_acpi_t *acpi)
{
    /* R4: parse metadata SPCR dan simpan kandidat; JANGAN sentuh register
     * UART SPCR di sini. COM1 tetap early console sampai pemetaan UC
     * terverifikasi setelah CR3 final. */
    spcr_flow_init(&g_spcr_flow);
    if (bi != NULL && acpi != NULL) {
        wos_spcr_t spcr;
        acpi_read_spcr(acpi, &spcr);
        if (spcr.present) {
            const wos_memdesc_t *mm = (const wos_memdesc_t *)(uintptr_t)bi->memmap_ptr;
            uint64_t cnt = bi->memmap_count;
            int ok = 1;
            if (spcr.mmio)
                ok = mmio_range_valid(spcr.page_base, spcr.page_len, mm, cnt);
            if (ok)
                (void)spcr_flow_load(&g_spcr_flow, &spcr);
        }
    }
    if (!g_has_serial) {
        uart_init(&g_uart, DEFAULT_COM1, 0, 115200);
        g_has_serial = g_uart.present;
    }
    g_serial_from_spcr = 0;

    /* --- framebuffer --- */
    g_has_fb = 0;
    if (bi != NULL && (bi->flags & WOS_BI_FLAG_FRAMEBUFFER) && bi->fb.virt_base != 0) {
        if (fb_init(&g_fb, (uint8_t *)(uintptr_t)bi->fb.virt_base, bi->fb.size, bi->fb.width,
                    bi->fb.height, bi->fb.pitch, bi->fb.pixel_format, bi->fb.red_mask,
                    bi->fb.green_mask, bi->fb.blue_mask)) {
            g_has_fb = term_init(&g_term, &g_fb, WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK);
        }
    }
}

int console_has_serial(void) { return g_has_serial; }
int console_has_framebuffer(void) { return g_has_fb; }
uintptr_t console_serial_base(void) { return g_uart.base; }
int console_serial_from_spcr(void) { return g_serial_from_spcr; }
const wos_term_t *console_terminal(void) { return &g_term; }

void console_set_color(uint8_t fg, uint8_t bg)
{
    if (g_has_fb)
        term_set_color(&g_term, fg, bg);
}

void console_clear(void)
{
    if (g_has_fb)
        term_clear(&g_term);
    else
        kputs("\n\n");
}

void kputc(char c)
{
    if (g_has_serial) {
        if (c == '\n')
            uart_putc(&g_uart, '\r');
        uart_putc(&g_uart, c);
    }
    if (g_has_fb)
        term_putc(&g_term, c);
}

void kputs(const char *s)
{
    while (*s)
        kputc(*s++);
}

void kputhex(uint64_t v)
{
    static const char digits[] = "0123456789abcdef";
    kputs("0x");
    for (int shift = 60; shift >= 0; shift -= 4)
        kputc(digits[(v >> shift) & 0xF]);
}

void kputdec(uint64_t v)
{
    char buf[21];
    int i = 0;
    if (v == 0) {
        kputc('0');
        return;
    }
    while (v > 0) {
        buf[i++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (i-- > 0)
        kputc(buf[i]);
}

void kprintf_kv(const char *key, uint64_t value)
{
    kputs("  ");
    kputs(key);
    kputs(" = ");
    kputdec(value);
    kputc('\n');
}

void kprintf_kh(const char *key, uint64_t value)
{
    kputs("  ");
    kputs(key);
    kputs(" = ");
    kputhex(value);
    kputc('\n');
}
