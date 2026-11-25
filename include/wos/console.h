#ifndef WOS_CONSOLE_H
#define WOS_CONSOLE_H

#include <stdint.h>

void console_init(void);
void kputc(char c);
void kputs(const char *s);
void kputhex(uint64_t v);
void kputdec(uint64_t v);
void kprintf_kv(const char *key, uint64_t value);
void kprintf_kh(const char *key, uint64_t value);
void kpanic(const char *msg);

#endif /* WOS_CONSOLE_H */
