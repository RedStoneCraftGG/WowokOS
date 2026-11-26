/*
 * WowokOS Next - panic framework (N5)
 *
 * Dipisahkan dari console agar jalur panic tetap sempit dan tidak
 * bergantung pada subsistem lain. Tidak ada alokasi memori di sini.
 */
#include "wos/console.h"
#include "wos/io.h"
#include "wos/panic.h"
#include "wos/terminal.h"

static volatile int g_panicking;
static volatile int g_boot_ready;

int panic_occurred(void)
{
    return g_panicking;
}

void boot_mark_ready(void)
{
    g_boot_ready = 1;
}

int boot_can_announce(void)
{
    return g_boot_ready && !g_panicking;
}

void kpanic(const char *msg)
{
    /* Sejak N7.5c interrupt global bisa aktif. Panic harus berjalan tanpa
     * diganggu timer supaya dump dan pesan tetap utuh. */
    __asm__ volatile("cli" ::: "memory");

    g_panicking = 1;

    console_set_color(WOS_COLOR_WHITE, WOS_COLOR_RED);
    kputs("\n[PANIC] ");
    kputs(msg);
    kputs("\n");
    kputs("[PANIC] sistem dihentikan; BOOTOK tidak akan diumumkan\n");
    console_set_color(WOS_COLOR_LIGHT_GRAY, WOS_COLOR_BLACK);

#ifdef WOS_TEST_EXIT
    /* Kode keluar berbeda dari sukses (0x10) agar CI dapat membedakan
     * panic dari boot normal. Host melihat (0x20 << 1) | 1 = 65. */
    outb(0x501, 0x20);
#endif
    cpu_halt_forever();
}
