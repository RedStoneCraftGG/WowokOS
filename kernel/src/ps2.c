/*
 * WowokOS Next - controller i8042 (N6)
 *
 * Diinisialisasi dalam mode polling: IRQ1 dan IRQ12 dimatikan pada
 * configuration byte, karena interrupt subsystem belum siap (N7).
 * Translation dimatikan dan keyboard diminta memakai scancode set 1.
 * Bila permintaan itu gagal, translation diaktifkan sebagai fallback
 * sehingga decoder tetap menerima kode set 1.
 */
#include "wos/io.h"
#include "wos/ps2.h"

#define PS2_DATA 0x60
#define PS2_STATUS 0x64
#define PS2_CMD 0x64

#define ST_OBF 0x01
#define ST_IBF 0x02
#define ST_AUX 0x20

#define CFG_IRQ1 0x01
#define CFG_IRQ12 0x02
#define CFG_TRANSLATE 0x40

#define PS2_TIMEOUT 200000

#define KBD_ACK 0xFA
#define KBD_RESEND 0xFE

static int g_present;

static int wait_write(void)
{
    for (int i = 0; i < PS2_TIMEOUT; i++)
        if ((inb(PS2_STATUS) & ST_IBF) == 0)
            return 1;
    return 0;
}

static int wait_read(void)
{
    for (int i = 0; i < PS2_TIMEOUT; i++)
        if (inb(PS2_STATUS) & ST_OBF)
            return 1;
    return 0;
}

static int write_cmd(uint8_t c)
{
    if (!wait_write())
        return 0;
    outb(PS2_CMD, c);
    return 1;
}

static int write_data(uint8_t d)
{
    if (!wait_write())
        return 0;
    outb(PS2_DATA, d);
    return 1;
}

static int read_raw(uint8_t *out)
{
    if (!wait_read())
        return 0;
    *out = inb(PS2_DATA);
    return 1;
}

void ps2_flush(void)
{
    for (int i = 0; i < 64; i++) {
        if ((inb(PS2_STATUS) & ST_OBF) == 0)
            break;
        (void)inb(PS2_DATA);
    }
}

int ps2_present(void)
{
    return g_present;
}

int ps2_read(uint8_t *byte)
{
    if (!g_present)
        return 0;
    uint8_t st = inb(PS2_STATUS);
    if ((st & ST_OBF) == 0)
        return 0;
    uint8_t data = inb(PS2_DATA);
    if (st & ST_AUX)
        return 0; /* data mouse: dibuang */
    *byte = data;
    return 1;
}

int ps2_kbd_write(uint8_t byte)
{
    for (int attempt = 0; attempt < 3; attempt++) {
        if (!write_data(byte))
            return 0;
        uint8_t resp;
        if (!read_raw(&resp))
            return 0;
        if (resp == KBD_ACK)
            return 1;
        if (resp != KBD_RESEND)
            return 0;
    }
    return 0;
}

int ps2_kbd_set_scancode(uint8_t set)
{
    if (!ps2_kbd_write(0xF0))
        return 0;
    return ps2_kbd_write(set);
}

int ps2_kbd_enable(void)
{
    return ps2_kbd_write(0xF4);
}

int ps2_set_translation(int on)
{
    uint8_t cfg = 0;
    if (!g_present)
        return 0;
    if (!write_cmd(0x20))
        return 0;
    if (!read_raw(&cfg))
        return 0;
    if (on)
        cfg = (uint8_t)(cfg | CFG_TRANSLATE);
    else
        cfg = (uint8_t)(cfg & ~CFG_TRANSLATE);
    if (!write_cmd(0x60))
        return 0;
    return write_data(cfg);
}

int ps2_set_irq1(int on)
{
    uint8_t cfg = 0;
    uint8_t rb = 0;

    if (!g_present)
        return 0;

#ifdef WOS_FAULT_IRQ1
    /* Uji fallback CI: konfigurasi IRQ1 selalu gagal. */
    return 0;
#endif

    if (!write_cmd(0x20))
        return 0;
    if (!read_raw(&cfg))
        return 0;

    if (on)
        cfg = (uint8_t)(cfg | CFG_IRQ1);
    else
        cfg = (uint8_t)(cfg & ~CFG_IRQ1);
    /* IRQ12 tidak pernah diaktifkan, apa pun keadaan sebelumnya. */
    cfg = (uint8_t)(cfg & ~CFG_IRQ12);

    if (!write_cmd(0x60))
        return 0;
    if (!write_data(cfg))
        return 0;

    if (!write_cmd(0x20))
        return 0;
    if (!read_raw(&rb))
        return 0;

    int irq1_ok = on ? ((rb & CFG_IRQ1) != 0) : ((rb & CFG_IRQ1) == 0);
    int irq12_ok = (rb & CFG_IRQ12) == 0;
    return irq1_ok && irq12_ok;
}

int ps2_get_irq_bits(int *irq1, int *irq12)
{
    uint8_t cfg = 0;
    if (!g_present)
        return 0;
    if (!write_cmd(0x20))
        return 0;
    if (!read_raw(&cfg))
        return 0;
    if (irq1)
        *irq1 = (cfg & CFG_IRQ1) != 0;
    if (irq12)
        *irq12 = (cfg & CFG_IRQ12) != 0;
    return 1;
}

int ps2_init(void)
{
    uint8_t cfg = 0;
    uint8_t r = 0;

    g_present = 0;

#ifdef WOS_FAULT_NO_PS2
    /* Simulasi platform tanpa i8042, dipakai uji CI. */
    return 0;
#endif

    /* Port yang tidak ada mengembalikan 0xFF pada status. */
    if (inb(PS2_STATUS) == 0xFF)
        return 0;

    write_cmd(0xAD); /* disable keyboard */
    write_cmd(0xA7); /* disable aux */
    ps2_flush();

    if (!write_cmd(0xAA)) /* self-test controller */
        return 0;
    if (!read_raw(&r) || r != 0x55)
        return 0;

    if (!write_cmd(0x20)) /* baca configuration byte */
        return 0;
    if (!read_raw(&cfg))
        return 0;

    cfg = (uint8_t)(cfg & ~(CFG_IRQ1 | CFG_IRQ12 | CFG_TRANSLATE));
    if (!write_cmd(0x60))
        return 0;
    if (!write_data(cfg))
        return 0;

    if (!write_cmd(0xAB)) /* test port 1 */
        return 0;
    if (!read_raw(&r) || r != 0x00)
        return 0;

    if (!write_cmd(0xAE)) /* enable port 1 */
        return 0;
    ps2_flush();

    g_present = 1;
    return 1;
}
