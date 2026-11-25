#ifndef WOS_SHELL_H
#define WOS_SHELL_H

#include "wos/bootinfo.h"
#include "wos/cpu.h"

/* Menyiapkan editor baris; tidak mencetak apa pun. */
void shell_init(const wos_bootinfo_t *bi, const wos_cpu_t *cpu);

/* Mencetak header singkat dan prompt pertama. */
void shell_start(void);

/* Satu iterasi: polling keyboard, proses event, jalankan perintah. */
void shell_task(void);

#endif /* WOS_SHELL_H */
