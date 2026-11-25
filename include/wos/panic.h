#ifndef WOS_PANIC_H
#define WOS_PANIC_H

/*
 * Panic framework (N5).
 *
 * Aturan:
 *  - tidak memakai heap
 *  - menulis ke serial dan framebuffer bila tersedia
 *  - berhenti permanen; tidak pernah kembali
 *  - BOOTOK tidak boleh diumumkan bila panic sudah terjadi, atau bila
 *    milestone boot belum ditandai selesai
 */

void kpanic(const char *msg);

int panic_occurred(void);

/* Ditandai setelah seluruh inisialisasi boot selesai, tepat sebelum BOOTOK. */
void boot_mark_ready(void);
int boot_can_announce(void);

#endif /* WOS_PANIC_H */
