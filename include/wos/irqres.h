#ifndef WOS_IRQRES_H
#define WOS_IRQRES_H

#include <stdint.h>

/*
 * Registry resource interrupt (N7.5e).
 *
 * Satu sumber interrupt = satu kepemilikan (GSI + vector). Registrasi kedua
 * untuk GSI atau vector yang sama ditolak, dan penolakan tidak mengubah
 * resource yang sudah ada.
 *
 * Modul ini murni: rentang I/O APIC diberikan pemanggil, tidak ada akses
 * MMIO/port, sehingga dapat diuji di host (tests/test_irqres.c).
 */

#define WOS_IRQRES_MAX 8
#define WOS_IRQRES_NO_GSI 0xFFFFFFFFu

/* Ambang deteksi storm: jumlah interrupt per jendela tick timer.
 * Mengetik cepat ~60 IRQ/detik; timer 100/detik. 2000 per 100 tick (1 detik)
 * jauh di atas aktivitas normal, jadi tidak salah menandai ketikan. */
#define WOS_IRQRES_STORM_WINDOW_TICKS 100u
#define WOS_IRQRES_STORM_THRESHOLD 2000u

typedef struct {
    int ioapic;
    uint32_t gsi_base;
    uint32_t redir_count;
} irqres_ioapic_t;

typedef struct {
    const char *owner;
    uint32_t gsi; /* WOS_IRQRES_NO_GSI untuk sumber lokal (LAPIC timer) */
    uint32_t vector;
    int polarity;
    int trigger;
    int ioapic; /* -1 untuk sumber lokal */
    uint32_t redir;
} irqres_request_t;

typedef struct {
    int used;
    const char *owner;
    uint32_t gsi;
    uint32_t vector;
    int polarity;
    int trigger;
    int ioapic;
    uint32_t redir;

    int handler_attached;
    int routed;

    uint64_t irqs;
    uint64_t eois;
    uint32_t window_irqs; /* saturating */
    uint32_t storm_windows;
} irqres_t;

/* Mengosongkan registry dan menyetel rentang I/O APIC yang valid. */
void irqres_reset(void);
int irqres_set_ioapics(const irqres_ioapic_t *list, int count);

/* Kebijakan vector: exception, PIC, timer, dan spurious tidak boleh dipakai
 * sebagai vector perangkat. */
int irq_vector_reserved(uint32_t vector);
int irq_vector_is_device(uint32_t vector);

/*
 * Mengklaim GSI + vector untuk satu owner. Gagal (0) bila vector reserved,
 * vector/GSI sudah dimiliki, GSI di luar rentang, polarity/trigger tidak
 * valid, atau GSI = WOS_IRQRES_NO_GSI. Pada kegagalan tidak ada state yang
 * berubah dan `*out` tidak ditulis.
 *
 * Sumber tanpa GSI (mis. LAPIC timer) WAJIB lewat irqres_claim_local();
 * jalur ini menolaknya supaya hanya ada satu kebijakan untuk sumber lokal.
 */
int irqres_claim(const irqres_request_t *req, irqres_t **out);

/*
 * Klaim untuk sumber lokal tanpa GSI (LAPIC timer). Hanya vector timer yang
 * diizinkan — vector reserved lain tetap ditolak. Vektor perangkat harus
 * lewat irqres_claim().
 */
int irqres_claim_local(const char *owner, uint32_t vector, irqres_t **out);

/* Menandai tahap aktivasi. `routed` hanya boleh diset setelah redirection
 * entry terprogram dan readback-nya cocok. */
int irqres_mark_handler(irqres_t *r);
int irqres_mark_routed(irqres_t *r);

/* Melepas kepemilikan (rollback). Aman untuk NULL. */
void irqres_release(irqres_t *r);

/* Dipanggil dari ISR: hanya increment, tanpa heap/log/loop. */
void irqres_count_irq(irqres_t *r);
void irqres_count_eoi(irqres_t *r);

/* Kegagalan routing (dihitung pemanggil saat apic_ioapic_route gagal). */
void irqres_count_route_failure(void);
uint64_t irqres_route_failures(void);

/*
 * Sampling storm, dipanggil dari konteks kernel (bukan ISR). Mengembalikan
 * jumlah sumber yang melewati ambang pada jendela terakhir.
 *
 * Baca-lalu-nolkan `window_irqs` dijalankan dalam critical section singkat
 * (simpan/pulihkan RFLAGS), sehingga increment dari ISR tidak hilang.
 */
int irqres_poll(uint64_t now_ticks);

/* Jumlah critical section sampling yang benar-benar dieksekusi. Bertambah
 * hanya bila interval jendela terpenuhi; early return tidak menambahnya. */
uint64_t irqres_poll_windows(void);

#ifndef WOS_HOST_TEST
/*
 * Hasil self-test critical section. `if1_tested`/`if0_tested` mencatat kasus
 * mana yang benar-benar dijalankan (kasus IF=1 hanya dapat diuji bila
 * pemanggil sudah berjalan dengan IF=1).
 */
typedef struct {
    int if1_tested;
    int if1_ok;
    int if0_tested;
    int if0_ok;
    int cs_runs; /* jumlah critical section yang dieksekusi uji ini */
    int ok;      /* gabungan kasus yang dijalankan */
} irqres_lock_report_t;

/*
 * Membuktikan bahwa critical section di irqres_poll() benar-benar dieksekusi
 * pada IF=1 dan IF=0, dan bahwa keadaan IF semula dipulihkan.
 * Hanya tersedia di build kernel (irq_save/irq_restore bersifat privileged).
 */
int irqres_lock_selftest(uint64_t now_ticks, irqres_lock_report_t *out);
#endif

int irqres_find_vector(uint32_t vector, irqres_t **out);
int irqres_find_gsi(uint32_t gsi, irqres_t **out);
const irqres_t *irqres_slot(int index);

#endif /* WOS_IRQRES_H */
