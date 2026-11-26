#ifndef WOS_IO_H
#define WOS_IO_H

#include <stdint.h>

static inline void outb(uint16_t port, uint8_t val)
{
    __asm__ volatile("outb %0, %1" ::"a"(val), "Nd"(port) : "memory");
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t r;
    __asm__ volatile("inb %1, %0" : "=a"(r) : "Nd"(port) : "memory");
    return r;
}

static inline void io_wait(void)
{
    outb(0x80, 0);
}

/*
 * Critical section singkat: simpan RFLAGS lalu matikan interrupt. Pemulihan
 * memakai nilai yang disimpan, bukan `sti` buta — kalau pemanggil berjalan
 * dengan IF=0, IF tetap 0 setelahnya.
 */
static inline uint64_t irq_save(void)
{
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static inline void irq_restore(uint64_t flags)
{
    __asm__ volatile("pushq %0; popfq" ::"r"(flags) : "memory", "cc");
}

static inline __attribute__((noreturn)) void cpu_halt_forever(void)
{
    for (;;) {
        __asm__ volatile("cli; hlt" ::: "memory");
    }
}

#endif /* WOS_IO_H */
