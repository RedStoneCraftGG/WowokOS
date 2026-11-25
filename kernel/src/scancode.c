/*
 * WowokOS Next - decoder scancode set 1 (N6)
 *
 * Set 1 dipilih karena make code = 1 byte dan break code = make | 0x80,
 * sehingga decoder tetap sederhana. Controller dinonaktifkan translation-nya
 * dan keyboard diminta memakai set 1; bila permintaan itu gagal, translation
 * diaktifkan sehingga kode set 2 diterjemahkan controller menjadi set 1.
 */
#include "wos/keyboard.h"
#include "wos/string.h"

typedef struct {
    uint16_t key;
    char normal;
    char shifted;
} sc_entry_t;

#define SC_MAX 0x59

/* Set 1, tanpa prefix 0xE0. */
static const sc_entry_t g_sc1[SC_MAX] = {
    [0x01] = { WOS_KEY_ESC, 0, 0 },
    [0x02] = { WOS_KEY_1, '1', '!' },
    [0x03] = { WOS_KEY_2, '2', '@' },
    [0x04] = { WOS_KEY_3, '3', '#' },
    [0x05] = { WOS_KEY_4, '4', '$' },
    [0x06] = { WOS_KEY_5, '5', '%' },
    [0x07] = { WOS_KEY_6, '6', '^' },
    [0x08] = { WOS_KEY_7, '7', '&' },
    [0x09] = { WOS_KEY_8, '8', '*' },
    [0x0A] = { WOS_KEY_9, '9', '(' },
    [0x0B] = { WOS_KEY_0, '0', ')' },
    [0x0C] = { WOS_KEY_MINUS, '-', '_' },
    [0x0D] = { WOS_KEY_EQUAL, '=', '+' },
    [0x0E] = { WOS_KEY_BACKSPACE, 0, 0 },
    [0x0F] = { WOS_KEY_TAB, 0, 0 },
    [0x10] = { WOS_KEY_Q, 'q', 'Q' },
    [0x11] = { WOS_KEY_W, 'w', 'W' },
    [0x12] = { WOS_KEY_E, 'e', 'E' },
    [0x13] = { WOS_KEY_R, 'r', 'R' },
    [0x14] = { WOS_KEY_T, 't', 'T' },
    [0x15] = { WOS_KEY_Y, 'y', 'Y' },
    [0x16] = { WOS_KEY_U, 'u', 'U' },
    [0x17] = { WOS_KEY_I, 'i', 'I' },
    [0x18] = { WOS_KEY_O, 'o', 'O' },
    [0x19] = { WOS_KEY_P, 'p', 'P' },
    [0x1A] = { WOS_KEY_LBRACKET, '[', '{' },
    [0x1B] = { WOS_KEY_RBRACKET, ']', '}' },
    [0x1C] = { WOS_KEY_ENTER, 0, 0 },
    [0x1D] = { WOS_KEY_LCTRL, 0, 0 },
    [0x1E] = { WOS_KEY_A, 'a', 'A' },
    [0x1F] = { WOS_KEY_S, 's', 'S' },
    [0x20] = { WOS_KEY_D, 'd', 'D' },
    [0x21] = { WOS_KEY_F, 'f', 'F' },
    [0x22] = { WOS_KEY_G, 'g', 'G' },
    [0x23] = { WOS_KEY_H, 'h', 'H' },
    [0x24] = { WOS_KEY_J, 'j', 'J' },
    [0x25] = { WOS_KEY_K, 'k', 'K' },
    [0x26] = { WOS_KEY_L, 'l', 'L' },
    [0x27] = { WOS_KEY_SEMICOLON, ';', ':' },
    [0x28] = { WOS_KEY_APOSTROPHE, '\'', '"' },
    [0x29] = { WOS_KEY_GRAVE, '`', '~' },
    [0x2A] = { WOS_KEY_LSHIFT, 0, 0 },
    [0x2B] = { WOS_KEY_BACKSLASH, '\\', '|' },
    [0x2C] = { WOS_KEY_Z, 'z', 'Z' },
    [0x2D] = { WOS_KEY_X, 'x', 'X' },
    [0x2E] = { WOS_KEY_C, 'c', 'C' },
    [0x2F] = { WOS_KEY_V, 'v', 'V' },
    [0x30] = { WOS_KEY_B, 'b', 'B' },
    [0x31] = { WOS_KEY_N, 'n', 'N' },
    [0x32] = { WOS_KEY_M, 'm', 'M' },
    [0x33] = { WOS_KEY_COMMA, ',', '<' },
    [0x34] = { WOS_KEY_PERIOD, '.', '>' },
    [0x35] = { WOS_KEY_SLASH, '/', '?' },
    [0x36] = { WOS_KEY_RSHIFT, 0, 0 },
    [0x37] = { WOS_KEY_KP_STAR, 0, 0 },
    [0x38] = { WOS_KEY_LALT, 0, 0 },
    [0x39] = { WOS_KEY_SPACE, ' ', ' ' },
    [0x3A] = { WOS_KEY_CAPSLOCK, 0, 0 },
    [0x3B] = { WOS_KEY_F1, 0, 0 },
    [0x3C] = { WOS_KEY_F2, 0, 0 },
    [0x3D] = { WOS_KEY_F3, 0, 0 },
    [0x3E] = { WOS_KEY_F4, 0, 0 },
    [0x3F] = { WOS_KEY_F5, 0, 0 },
    [0x40] = { WOS_KEY_F6, 0, 0 },
    [0x41] = { WOS_KEY_F7, 0, 0 },
    [0x42] = { WOS_KEY_F8, 0, 0 },
    [0x43] = { WOS_KEY_F9, 0, 0 },
    [0x44] = { WOS_KEY_F10, 0, 0 },
    [0x45] = { WOS_KEY_NUMLOCK, 0, 0 },
    [0x46] = { WOS_KEY_SCROLLLOCK, 0, 0 },
    [0x47] = { WOS_KEY_KP7, 0, 0 },
    [0x48] = { WOS_KEY_KP8, 0, 0 },
    [0x49] = { WOS_KEY_KP9, 0, 0 },
    [0x4A] = { WOS_KEY_KP_MINUS, 0, 0 },
    [0x4B] = { WOS_KEY_KP4, 0, 0 },
    [0x4C] = { WOS_KEY_KP5, 0, 0 },
    [0x4D] = { WOS_KEY_KP6, 0, 0 },
    [0x4E] = { WOS_KEY_KP_PLUS, 0, 0 },
    [0x4F] = { WOS_KEY_KP1, 0, 0 },
    [0x50] = { WOS_KEY_KP2, 0, 0 },
    [0x51] = { WOS_KEY_KP3, 0, 0 },
    [0x52] = { WOS_KEY_KP0, 0, 0 },
    [0x53] = { WOS_KEY_KP_DOT, 0, 0 },
    [0x57] = { WOS_KEY_F11, 0, 0 },
    [0x58] = { WOS_KEY_F12, 0, 0 },
};

/* Set 1 dengan prefix 0xE0. */
static const sc_entry_t g_sc1_ext[SC_MAX] = {
    [0x1C] = { WOS_KEY_KP_ENTER, 0, 0 },
    [0x1D] = { WOS_KEY_RCTRL, 0, 0 },
    [0x35] = { WOS_KEY_KP_SLASH, 0, 0 },
    [0x38] = { WOS_KEY_RALT, 0, 0 },
    [0x47] = { WOS_KEY_HOME, 0, 0 },
    [0x48] = { WOS_KEY_UP, 0, 0 },
    [0x49] = { WOS_KEY_PGUP, 0, 0 },
    [0x4B] = { WOS_KEY_LEFT, 0, 0 },
    [0x4D] = { WOS_KEY_RIGHT, 0, 0 },
    [0x4F] = { WOS_KEY_END, 0, 0 },
    [0x50] = { WOS_KEY_DOWN, 0, 0 },
    [0x51] = { WOS_KEY_PGDN, 0, 0 },
    [0x52] = { WOS_KEY_INSERT, 0, 0 },
    [0x53] = { WOS_KEY_DELETE, 0, 0 },
};

void kb_reset(kb_state_t *st)
{
    memset(st, 0, sizeof(*st));
}

static void recompute_mods(kb_state_t *st)
{
    uint8_t m = 0;
    if (st->raw & (WOS_RAW_LSHIFT | WOS_RAW_RSHIFT))
        m |= WOS_MOD_SHIFT;
    if (st->raw & (WOS_RAW_LCTRL | WOS_RAW_RCTRL))
        m |= WOS_MOD_CTRL;
    if (st->raw & (WOS_RAW_LALT | WOS_RAW_RALT))
        m |= WOS_MOD_ALT;
    if (st->caps)
        m |= WOS_MOD_CAPS;
    st->mods = m;
}

static uint8_t raw_bit(uint16_t key)
{
    switch (key) {
    case WOS_KEY_LSHIFT: return WOS_RAW_LSHIFT;
    case WOS_KEY_RSHIFT: return WOS_RAW_RSHIFT;
    case WOS_KEY_LCTRL: return WOS_RAW_LCTRL;
    case WOS_KEY_RCTRL: return WOS_RAW_RCTRL;
    case WOS_KEY_LALT: return WOS_RAW_LALT;
    case WOS_KEY_RALT: return WOS_RAW_RALT;
    default: return 0;
    }
}

int kb_decode(kb_state_t *st, uint8_t byte, kb_event_t *ev)
{
    if (st->skip > 0) {
        st->skip--;
        return 0;
    }
    if (byte == 0xE0) {
        st->extended = 1;
        return 0;
    }
    if (byte == 0xE1) {
        /* Pause/Break: E1 1D 45 E1 9D C5 */
        st->extended = 0;
        st->skip = 5;
        return 0;
    }
    if (byte == 0xFA || byte == 0xFE || byte == 0xFF || byte == 0x00)
        return 0; /* ACK / resend / error / buffer overrun */

    int pressed = (byte & 0x80) == 0;
    uint8_t code = (uint8_t)(byte & 0x7F);
    int extended = st->extended;
    st->extended = 0;

    if (code >= SC_MAX)
        return 0;

    const sc_entry_t *e = extended ? &g_sc1_ext[code] : &g_sc1[code];
    if (e->key == WOS_KEY_NONE)
        return 0;

    uint8_t bit = raw_bit(e->key);
    if (bit) {
        if (pressed)
            st->raw |= bit;
        else
            st->raw &= (uint8_t)~bit;
    } else if (pressed && e->key == WOS_KEY_CAPSLOCK) {
        st->caps ^= 1;
    }
    recompute_mods(st);

    ev->key = e->key;
    ev->pressed = pressed ? 1 : 0;
    ev->mods = st->mods;
    ev->ch = 0;

    if (pressed && e->normal != 0) {
        int shift = (st->mods & WOS_MOD_SHIFT) != 0;
        int alpha = (e->key >= WOS_KEY_A && e->key <= WOS_KEY_Z);
        int upper = alpha ? (shift ^ ((st->mods & WOS_MOD_CAPS) != 0)) : shift;
        ev->ch = upper ? e->shifted : e->normal;
    }
    return 1;
}
