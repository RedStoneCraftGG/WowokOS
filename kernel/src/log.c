/*
 * WowokOS Next - logging berlevel (N5)
 *
 * Level di bawah ambang dibuang sebelum menyentuh console, sehingga pesan
 * DEBUG tidak memperlambat jalur normal. Warna dikembalikan ke keadaan
 * sebelumnya setelah setiap pesan.
 */
#include "wos/console.h"
#include "wos/log.h"
#include "wos/terminal.h"

static int g_level = WOS_LOG_INFO;

void klog_set_level(int level)
{
    g_level = level;
}

int klog_level(void)
{
    return g_level;
}

static const char *level_tag(int level)
{
    switch (level) {
    case WOS_LOG_DEBUG: return "[debug] ";
    case WOS_LOG_INFO: return "[info]  ";
    case WOS_LOG_WARN: return "[warn]  ";
    case WOS_LOG_ERROR: return "[error] ";
    default: return "[log]   ";
    }
}

static uint8_t level_color(int level)
{
    switch (level) {
    case WOS_LOG_DEBUG: return WOS_COLOR_DARK_GRAY;
    case WOS_LOG_WARN: return WOS_COLOR_YELLOW;
    case WOS_LOG_ERROR: return WOS_COLOR_LIGHT_RED;
    default: return WOS_COLOR_LIGHT_GRAY;
    }
}

static void begin(int level, uint8_t *old_fg, uint8_t *old_bg)
{
    *old_fg = WOS_COLOR_LIGHT_GRAY;
    *old_bg = WOS_COLOR_BLACK;
    if (console_has_framebuffer()) {
        const wos_term_t *t = console_terminal();
        *old_fg = t->fg;
        *old_bg = t->bg;
    }
    console_set_color(level_color(level), *old_bg);
}

static void end(uint8_t old_fg, uint8_t old_bg)
{
    console_set_color(old_fg, old_bg);
}

void klog(int level, const char *msg)
{
    if (level < g_level)
        return;
    uint8_t fg, bg;
    begin(level, &fg, &bg);
    kputs(level_tag(level));
    kputs(msg);
    kputs("\n");
    end(fg, bg);
}

void klog_hex(int level, const char *key, uint64_t value)
{
    if (level < g_level)
        return;
    uint8_t fg, bg;
    begin(level, &fg, &bg);
    kputs(level_tag(level));
    kputs(key);
    kputs(" = ");
    kputhex(value);
    kputs("\n");
    end(fg, bg);
}

void klog_dec(int level, const char *key, uint64_t value)
{
    if (level < g_level)
        return;
    uint8_t fg, bg;
    begin(level, &fg, &bg);
    kputs(level_tag(level));
    kputs(key);
    kputs(" = ");
    kputdec(value);
    kputs("\n");
    end(fg, bg);
}
