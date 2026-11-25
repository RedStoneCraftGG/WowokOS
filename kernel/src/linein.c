/*
 * WowokOS Next - editor baris terminal (N6-B)
 *
 * Menangani input karakter, backspace, Enter, Tab (completion), dan
 * panah atas/bawah (riwayat). Menulis langsung ke console sehingga
 * tampil di serial dan framebuffer sekaligus.
 */
#include "wos/console.h"
#include "wos/linein.h"
#include "wos/string.h"

#define LINEIN_PROMPT "wos> "

void linein_init(linein_t *li, linein_complete_fn complete)
{
    memset(li, 0, sizeof(*li));
    li->hist_pos = -1;
    li->complete = complete;
}

void linein_prompt(linein_t *li)
{
    (void)li;
    kputs(LINEIN_PROMPT);
}

/* Mengganti isi baris di layar dan di buffer sekaligus. */
static void set_line(linein_t *li, const char *text, uint32_t n)
{
    kputc('\r');
    for (uint32_t i = 0; i < li->len; i++)
        kputc(' ');
    kputc('\r');
    kputs(LINEIN_PROMPT);

    if (n > WOS_LINE_MAX - 1)
        n = WOS_LINE_MAX - 1;
    for (uint32_t i = 0; i < n; i++) {
        li->buf[i] = text[i];
        kputc(text[i]);
    }
    li->buf[n] = 0;
    li->len = n;
}

static void hist_add(linein_t *li, const char *s)
{
    if (li->hist_count == WOS_HIST_MAX) {
        memmove(li->hist[0], li->hist[1], (WOS_HIST_MAX - 1) * WOS_LINE_MAX);
        li->hist_count--;
    }
    uint32_t n = (uint32_t)strlen(s);
    if (n > WOS_LINE_MAX - 1)
        n = WOS_LINE_MAX - 1;
    memcpy(li->hist[li->hist_count], s, n);
    li->hist[li->hist_count][n] = 0;
    li->hist_count++;
}

static void hist_nav(linein_t *li, int dir)
{
    if (li->hist_count == 0)
        return;

    if (dir < 0) {
        if (li->hist_pos == -1)
            li->hist_pos = (int)li->hist_count - 1;
        else if (li->hist_pos > 0)
            li->hist_pos--;
        else
            return;
    } else {
        if (li->hist_pos == -1)
            return;
        li->hist_pos++;
        if (li->hist_pos >= (int)li->hist_count) {
            li->hist_pos = -1;
            set_line(li, "", 0);
            return;
        }
    }

    const char *s = li->hist[li->hist_pos];
    set_line(li, s, (uint32_t)strlen(s));
}

int linein_feed(linein_t *li, const kb_event_t *e, char *out, uint32_t cap)
{
    if (!e->pressed)
        return 0;

    switch (e->key) {
    case WOS_KEY_ENTER: {
        kputs("\n");
        li->buf[li->len] = 0;
        if (li->len > 0)
            hist_add(li, li->buf);

        uint32_t n = li->len;
        if (n > cap - 1)
            n = cap - 1;
        memcpy(out, li->buf, n);
        out[n] = 0;

        li->len = 0;
        li->buf[0] = 0;
        li->hist_pos = -1;
        li->overflow_warned = 0;
        return 1;
    }
    case WOS_KEY_BACKSPACE:
        if (li->len > 0) {
            li->len--;
            li->buf[li->len] = 0;
            kputs("\b \b");
            li->overflow_warned = 0;
        }
        return 0;
    case WOS_KEY_TAB:
        if (li->complete) {
            li->buf[li->len] = 0;
            const char *full = li->complete(li->buf);
            if (full)
                set_line(li, full, (uint32_t)strlen(full));
        }
        return 0;
    case WOS_KEY_UP:
        hist_nav(li, -1);
        return 0;
    case WOS_KEY_DOWN:
        hist_nav(li, 1);
        return 0;
    case WOS_KEY_LEFT:
    case WOS_KEY_RIGHT:
        /* kursor selalu di akhir baris (batasan N6) */
        return 0;
    default:
        break;
    }

    if (e->ch != 0) {
        if (li->len + 1 < WOS_LINE_MAX) {
            li->buf[li->len++] = e->ch;
            li->buf[li->len] = 0;
            kputc(e->ch);
            li->hist_pos = -1;
        } else if (!li->overflow_warned) {
            li->overflow_warned = 1;
            kputs("\n[input] buffer penuh (");
            kputdec(WOS_LINE_MAX - 1);
            kputs(" karakter); ketikan diabaikan sampai Enter\n");
            linein_prompt(li);
            kputs(li->buf);
        }
    }
    return 0;
}

uint32_t linein_history_count(const linein_t *li)
{
    return li->hist_count;
}

const char *linein_history(const linein_t *li, uint32_t index)
{
    if (index >= li->hist_count)
        return "";
    return li->hist[index];
}
