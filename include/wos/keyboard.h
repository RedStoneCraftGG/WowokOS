#ifndef WOS_KEYBOARD_H
#define WOS_KEYBOARD_H

#include <stdint.h>

/*
 * Decoder scancode set 1 (N6).
 *
 * Murni: tidak menyentuh port I/O, console, atau queue, sehingga dapat
 * diuji di host (tests/test_scancode.c).
 *
 * WOS_KEY_A..WOS_KEY_Z sengaja berurutan agar pemeriksaan "huruf" cukup
 * dengan perbandingan rentang. Tidak ada konstanta terpisah untuk baris
 * atas (Q/W/E/...) karena huruf yang sama sudah diwakili di A..Z.
 */
enum {
    WOS_KEY_NONE = 0,
    WOS_KEY_ESC,
    WOS_KEY_BACKSPACE,
    WOS_KEY_TAB,
    WOS_KEY_ENTER,
    WOS_KEY_SPACE,
    WOS_KEY_0, WOS_KEY_1, WOS_KEY_2, WOS_KEY_3, WOS_KEY_4,
    WOS_KEY_5, WOS_KEY_6, WOS_KEY_7, WOS_KEY_8, WOS_KEY_9,
    WOS_KEY_MINUS,
    WOS_KEY_EQUAL,
    WOS_KEY_LBRACKET,
    WOS_KEY_RBRACKET,
    /* huruf, harus berurutan */
    WOS_KEY_A, WOS_KEY_B, WOS_KEY_C, WOS_KEY_D, WOS_KEY_E, WOS_KEY_F,
    WOS_KEY_G, WOS_KEY_H, WOS_KEY_I, WOS_KEY_J, WOS_KEY_K, WOS_KEY_L,
    WOS_KEY_M, WOS_KEY_N, WOS_KEY_O, WOS_KEY_P, WOS_KEY_Q, WOS_KEY_R,
    WOS_KEY_S, WOS_KEY_T, WOS_KEY_U, WOS_KEY_V, WOS_KEY_W, WOS_KEY_X,
    WOS_KEY_Y, WOS_KEY_Z,
    WOS_KEY_SEMICOLON,
    WOS_KEY_APOSTROPHE,
    WOS_KEY_GRAVE,
    WOS_KEY_BACKSLASH,
    WOS_KEY_COMMA,
    WOS_KEY_PERIOD,
    WOS_KEY_SLASH,
    WOS_KEY_LSHIFT,
    WOS_KEY_RSHIFT,
    WOS_KEY_LCTRL,
    WOS_KEY_RCTRL,
    WOS_KEY_LALT,
    WOS_KEY_RALT,
    WOS_KEY_CAPSLOCK,
    WOS_KEY_NUMLOCK,
    WOS_KEY_SCROLLLOCK,
    WOS_KEY_F1, WOS_KEY_F2, WOS_KEY_F3, WOS_KEY_F4, WOS_KEY_F5, WOS_KEY_F6,
    WOS_KEY_F7, WOS_KEY_F8, WOS_KEY_F9, WOS_KEY_F10, WOS_KEY_F11, WOS_KEY_F12,
    WOS_KEY_UP,
    WOS_KEY_DOWN,
    WOS_KEY_LEFT,
    WOS_KEY_RIGHT,
    WOS_KEY_HOME,
    WOS_KEY_END,
    WOS_KEY_PGUP,
    WOS_KEY_PGDN,
    WOS_KEY_INSERT,
    WOS_KEY_DELETE,
    WOS_KEY_KP0, WOS_KEY_KP1, WOS_KEY_KP2, WOS_KEY_KP3, WOS_KEY_KP4,
    WOS_KEY_KP5, WOS_KEY_KP6, WOS_KEY_KP7, WOS_KEY_KP8, WOS_KEY_KP9,
    WOS_KEY_KP_ENTER,
    WOS_KEY_KP_SLASH,
    WOS_KEY_KP_STAR,
    WOS_KEY_KP_MINUS,
    WOS_KEY_KP_PLUS,
    WOS_KEY_KP_DOT,
    WOS_KEY_COUNT
};

#define WOS_MOD_SHIFT 0x01
#define WOS_MOD_CTRL 0x02
#define WOS_MOD_ALT 0x04
#define WOS_MOD_CAPS 0x08

typedef struct {
    uint16_t key;    /* WOS_KEY_* */
    char ch;         /* 0 bila tombol tidak menghasilkan karakter */
    uint8_t mods;    /* WOS_MOD_* saat event terjadi */
    uint8_t pressed; /* 1 = make, 0 = break */
} kb_event_t;

/* Bit tombol fisik yang sedang ditekan (field raw pada kb_state_t). */
#define WOS_RAW_LSHIFT 0x01
#define WOS_RAW_RSHIFT 0x02
#define WOS_RAW_LCTRL 0x04
#define WOS_RAW_RCTRL 0x08
#define WOS_RAW_LALT 0x10
#define WOS_RAW_RALT 0x20

typedef struct {
    uint8_t raw;  /* tombol fisik yang sedang ditekan */
    uint8_t mods; /* hasil turunan + caps lock */
    uint8_t caps; /* status caps lock */
    int extended; /* prefix 0xE0 sudah diterima */
    int skip;     /* sisa byte yang diabaikan (prefix 0xE1 / Pause) */
} kb_state_t;

void kb_reset(kb_state_t *st);

/* Mengembalikan 1 bila satu event lengkap dihasilkan. */
int kb_decode(kb_state_t *st, uint8_t byte, kb_event_t *ev);

#endif /* WOS_KEYBOARD_H */
