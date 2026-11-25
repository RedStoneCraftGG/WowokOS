#ifndef WOS_MEM_H
#define WOS_MEM_H

#include "wos/bootinfo.h"
#include "wos/pmm.h"

/*
 * Glue PMM tingkat kernel (N7.1): menyimpan bitmap statis dan instance pmm_t.
 * Dipisahkan dari pmm.c agar pmm.c tetap murni dan dapat diuji di host.
 */

int mem_init(const wos_bootinfo_t *bi);
const pmm_t *mem_pmm(void);
void mem_dump(void);

/* 1 bila seluruh pemeriksaan lulus. */
int mem_selftest(void);

#endif /* WOS_MEM_H */
