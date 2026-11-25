#ifndef WOS_LINEIN_H
#define WOS_LINEIN_H

#include <stdint.h>

#include "wos/keyboard.h"

#define WOS_LINE_MAX 128
#define WOS_HIST_MAX 8

/*
 * Editor baris untuk TerminalWork (N6-B).
 *
 * Kursor selalu berada di akhir baris; tombol panah kiri/kanan belum
 * menggeser kursor (didokumentasikan sebagai batasan). Panah atas/bawah
 * menelusuri riwayat perintah.
 */
typedef const char *(*linein_complete_fn)(const char *prefix);

typedef struct {
    char buf[WOS_LINE_MAX];
    uint32_t len;
    int hist_pos; /* -1 = sedang mengetik baris baru */
    uint32_t hist_count;
    char hist[WOS_HIST_MAX][WOS_LINE_MAX];
    int overflow_warned;
    linein_complete_fn complete;
} linein_t;

void linein_init(linein_t *li, linein_complete_fn complete);
void linein_prompt(linein_t *li);

/*
 * Memproses satu event. Mengembalikan 1 bila satu baris selesai
 * (isi tanpa newline disalin ke `out`).
 */
int linein_feed(linein_t *li, const kb_event_t *e, char *out, uint32_t cap);

uint32_t linein_history_count(const linein_t *li);
const char *linein_history(const linein_t *li, uint32_t index);

#endif /* WOS_LINEIN_H */
