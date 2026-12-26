# Hasil pengujian — N1–N4

Baseline N1–N3: tag `wos-next-n1-n3-bootok`
Spesifikasi acuan: WOS-N0 rev 0.2

## Lingkungan uji

| Komponen | Versi |
|---|---|
| Host | Windows, Git Bash (MSYS) |
| Compiler | clang 18.1.8 (`llvm-mingw-20240619-ucrt-x86_64`) |
| Linker | LLD 18.1.8 (`ld.lld -flavor gnu` untuk kernel, `-flavor link` untuk PE) |
| Emulator | QEMU 11.1.0 (`qemu-system-x86_64`, mesin `q35`) |
| Firmware | OVMF `edk2-stable202605` (code.fd + salinan vars.fd per run) |
| RAM guest | 512 MiB, 1 vCPU |
| GOP | 1280×800, `PixelBlueGreenRedReserved8BitPerColor`, pitch 5120 |

## Cara menjalankan

```bash
bash scripts/ci.sh      # build + boot positif + boot negatif + assert
bash scripts/repro.sh   # dua clean build + dua boot, bandingkan artefak & log
```

## Hasil

### 1. Build bersih

```
bash scripts/ci.sh
  ok  build.sh
  ok  qemu exit code 33
  ok  BOOTOK muncul tepat satu kali
  ok  validasi BootInfo tercatat
  ok  kernel dieksekusi di higher-half
  ok  kernel dimuat di p_paddr (2 MiB)
  ok  DescriptorSize asli dipertahankan
  ok  format piksel GOP terbaca
  ok  urutan: validasi(22) < higher-half(26) < memmap(59) < BOOTOK(76)
  ok  panic exit code 65
  ok  panic tepat pada pelanggaran magic
  ok  BOOTOK tidak tercetak saat BootInfo rusak
semua assert lulus
```

### 2. Reproducibility

Dua clean build berturut-turut:

```
KERNEL.ELF   94671694906d85b48f9410e375b9f2f35d98c4093417500190f09502173597e0
BOOTX64.EFI  644123590c0ab137044f3c82d7188497ffb91db5d2273b1305a0c9cd320f1c1f
```

- Artefak **byte-identik** antar build.
- Log serial **identik** antar boot (termasuk alamat fisik yang dialokasikan).
- Sebelum baseline ini, `BOOTX64.EFI` tidak reproducible karena `lld-link`
  menanam `TimeDateStamp` PE. Diperbaiki dengan `-timestamp:0` pada `build.sh`.

Catatan: reproducibility ini berlaku untuk toolchain dan konfigurasi QEMU di
atas. Perubahan versi clang/lld/OVMF dapat mengubah hash artefak maupun layout
memori guest.

### 3. Audit: kapan `BOOTOK` boleh tercetak

`BOOTOK` hanya bisa tercapai lewat satu jalur di `kernel_main`:

1. `console_init()`
2. Enam pemeriksaan berurutan: `bi != NULL`, magic, major version, `size`,
   checksum, `memmap_desc_size`. Setiap kegagalan memanggil `kpanic()` yang
   mencetak `[PANIC]` lalu **berhenti permanen** (`cli; hlt`), sehingga alur
   tidak mungkin berlanjut ke `BOOTOK`.
3. Dump seluruh field BootInfo, termasuk konsumsi memory map (`usable_bytes`).
4. Baru setelah itu `BOOTOK` dicetak.

Bukti tambahan bahwa kernel benar-benar berjalan di higher-half: entry point
kernel berada di `0xFFFFFFFF80000000`, dan `kernel_entry_runtime` yang dicetak
adalah `0xffffffff80000020` — nilai tersebut hanya bisa dieksekusi jika
pemetaan higher-half dari loader bekerja.

**Uji negatif** membuktikan hal ini secara langsung, bukan hanya lewat inspeksi:
loader dibangun dengan `-DWOS_FAULT_BOOTINFO` yang merusak `bi->magic` tepat
sebelum handoff. Hasil: kernel panic `magic BootInfo tidak cocok`, `BOOTOK`
tidak tercetak, dan QEMU keluar dengan kode 65 (bukan 33). Uji ini otomatis
dijalankan `scripts/ci.sh` dan build normal dipulihkan di akhir.

Kode keluar QEMU:

| Kode | Arti |
|---|---|
| 33 | boot sukses sampai `BOOTOK` |
| 65 | kernel panic (kontrak dilanggar) |
| 124 | timeout, tidak ada `isa-debug-exit` |

## N4 — TerminalWork, font, SPCR

### Unit test host

`bash build.sh` mengompilasi `fb.c`, `terminal.c`, `font8x16.c`, dan `acpi.c`
untuk host lalu `scripts/ci.sh` menjalankannya:

```
ok  81 lulus, 0 gagal (renderer/terminal)
ok  27 lulus, 0 gagal (ACPI/SPCR)
```

| Area | Cakupan |
|---|---|
| format piksel | RGB, BGR, `PixelBitMask` (RGB565), mask nol, `PixelBltOnly`, base NULL |
| pitch | pitch berpadding (offset = y·pitch + x·4), pitch < width·4 ditolak |
| batas | koordinat negatif, x/y di luar dimensi, tulisan di luar `size`, guard byte |
| font | jumlah piksel glyph = popcount data font, spasi kosong, char di luar rentang |
| scroll | invariant: baris 0 setelah scroll == baris 1 sebelumnya, di grid **dan** di piksel |
| backspace | kursor mundur dan sel dikosongkan |
| headless | `fb` tidak ready → terminal nonaktif, `term_putc` tidak menyentuh memori |
| warna | atribut per sel tidak berubah oleh `set_color` berikutnya |
| ACPI | SPCR via XSDT (I/O port), SPCR MMIO, fallback RSDT rev 1, checksum rusak, tanpa SPCR |

### Matriks boot

| Konfigurasi | Hasil |
|---|---|
| QEMU q35 + OVMF, 1280×800 | BOOTOK, terminal 160×50, exit 33 |
| `-vga none` | BOOTOK, headless, serial tetap aktif, exit 33 |
| BootInfo dirusak (fault injection) | panic, tanpa BOOTOK, exit 65 |

Pada mode headless, loader mencetak `[warn] GOP tidak tersedia, boot headless`
dan kernel mencetak `framebuffer = tidak tersedia` sambil tetap mencapai
`BOOTOK` — bukti serial tidak bergantung pada GOP.

### Verifikasi visual

`bash scripts/screenshot.sh` menghasilkan `build/shot/screen.png` (1280×800)
lewat QMP `screendump`. Yang terlihat: banner, dump BootInfo, memory map,
palet 16 warna, dan `BOOTOK` — dengan warna cyan/hijau dan scroll yang benar
(konten awal sudah tergulir karena keluaran melebihi 50 baris).

### Catatan N4

- OVMF mengekspos GOP `bgr-reserved-8bit`. Jalur `PixelBitMask` dan
  `PixelBltOnly` tidak dapat dipicu di QEMU ini, jadi keduanya diverifikasi
  lewat unit test host.
- OVMF tidak menyediakan tabel SPCR, sehingga di QEMU yang terpakai adalah
  jalur fallback COM1 `0x3F8`. Jalur SPCR diverifikasi lewat unit test dengan
  tabel ACPI buatan.
- Bug yang ditemukan dan diperbaiki selama N4: indeks PDPT framebuffer
  semula 488, seharusnya `PD[256]` pada PDPT 510 — menyebabkan page fault
  saat piksel pertama ditulis. Ditemukan karena dump exception OVMF, bukan
  karena asumsi.

## N5 — CPU dan fondasi interrupt

### Unit test host

```
ok  29 lulus, 0 gagal (dump exception)
```

| Area | Cakupan |
|---|---|
| nama vektor | #UD, #GP, #PF, #DF, vektor di luar 0..31 |
| error code | vektor mana yang punya error code (8,13,14,... vs 6,3) |
| dump #UD | vektor, RIP, CR3, 15 register umum, tanpa baris error/CR2 |
| dump #PF | error code + decode P/W/U, CR2, RIP |
| RSP ring 0 | dihitung dari alamat frame karena CPU tidak mendorong RSP/SS |
| RSP ring 3 | memakai nilai dari frame (cs RPL=3) |

### Fault injection (boot nyata di QEMU)

Setiap kasus dibangun terpisah, dijalankan, lalu build normal dipulihkan.

| Kasus | Pemicu | Exit | Bukti di log |
|---|---|---|---|
| `#UD` | `ud2` | 65 | `vector = 0x06`, `#UD Invalid Opcode`, RIP, 15 register |
| `#GP` | muat `DS` dengan selector `0x30` (di luar limit GDT) | 65 | `vector = 0x0d`, `error = 0x...30` |
| `#PF` | tulis ke `0x0000010000000000` (kanonik, tidak dipetakan) | 65 | `vector = 0x0e`, `cr2 = 0x0000010000000000`, `P=0 W=1` |

Ketiga kasus memastikan: dump tercetak **sebelum** sistem berhenti, `BOOTOK`
tidak pernah muncul, dan QEMU keluar dengan kode yang dapat dibedakan (65),
bukan timeout 124.

Catatan: percobaan pertama untuk `#GP` memakai `mov %ax, %ss` dengan selector
nol, dan **tidak** memicu #GP di QEMU. Diganti dengan selector di luar limit
GDT yang dijamin gagal.

### Deteksi CPU

Dua model CPU diuji karena keduanya memberi gambaran berbeda:

| Model | terdeteksi | belum aktif |
|---|---|---|
| `default` (host passthrough, AMD) | fpu tsc msr pae apic pge clflush sse sse2 fsgsbase nx syscall | pge fsgsbase syscall |
| `-cpu max` | + x2apic smep smap umip la57 1gb-page | pge x2apic fsgsbase smep smap umip la57 syscall |

Fitur tanpa bit pengaktif (`tsc`, `msr`, `clflush`, `rdrand`, `1gb-page`)
dilaporkan sebagai aktif bila terdeteksi. Fitur yang punya bit pengaktif
dibaca dari CR0/CR4/EFER/MSR — misalnya `nx` aktif karena `EFER.NXE` memang
sudah diset, dan `pge` belum aktif karena `CR4.PGE` masih 0.

### Yang tidak dilakukan N5

- Tidak ada `sti` sama sekali; interrupt global tetap nonaktif.
- Tidak ada timer, LAPIC, PIC, keyboard, scheduler, atau syscall.
- IST tidak dipakai; TSS hanya mengisi RSP0.
- Belum ada unwinder, sehingga dump menyatakan stack trace tidak tersedia.

## N6 — keyboard dan input

### Unit test host

```
ok  95 lulus, 0 gagal (decoder scancode)
ok  51 lulus, 0 gagal (queue keyboard)
```

| Area | Cakupan |
|---|---|
| make/break | `0x1E` → `a` tekan, `0x9E` → lepas tanpa karakter |
| scancode asing | `0x59`, ACK `0xFA`, resend `0xFE`, overrun `0x00` diabaikan |
| shift | kiri dan kanan, huruf besar, digit (`!`), tanda baca (`:`) |
| caps lock | XOR terhadap shift; break code tidak mengubah status |
| ctrl/alt | kiri dan kanan (prefix `0xE0`), break membersihkan bit |
| extended | panah atas/bawah/kiri/kanan, fake shift `E0 2A` diabaikan |
| Pause | urutan `E1` + 5 byte diabaikan tanpa mengganggu state |
| queue FIFO | urutan keluar sama dengan masuk, penghitung `pushed` |
| overflow | push saat penuh → `dropped` bertambah, isi lama utuh |
| wraparound | head/tail berputar setelah pop lalu push lagi |
| kapasitas nol | tidak crash, push ditolak |

### Sesi keyboard di QEMU

`scripts/input-test.sh` membangun kernel tanpa hook `isa-debug-exit`, lalu
mengirim ketikan lewat QMP `send-key` (bukan `sendkey`; QEMU 11 memakai nama
berhyphen dengan entri QKeyValue). Hasil diperiksa dari log serial.

| Uji | Input | Bukti di log |
|---|---|---|
| karakter dasar | `echo halo dunia` + Enter | `halo dunia` |
| shift | `echo ` + Shift-a + `b` + Shift-c | `AbC` |
| caps lock | CapsLock + `caps` + CapsLock | `CAPS` |
| backspace | `echo abcX` + Backspace + `yz` | `abcyz` |
| tab completion | `he` + Tab + Enter | `perintah: help echo clear ...` |
| riwayat | `echo satu`, `echo dua`, Up, Up, Enter | `satu` muncul **dua kali** |
| buffer penuh | 140 karakter pada buffer 127 | `[input] buffer penuh (127 karakter)` |
| hist | `hist` | 8 entri, termasuk `echo dua` |

Semua 9 assert lulus. Log lengkap: `build/input/serial.log`.

### Tanpa i8042

Build `-DWOS_FAULT_NO_PS2` membuat `ps2_init()` gagal seolah platform tidak
punya controller. Hasil: `controller_i8042 = tidak ada`,
`keyboard = tidak tersedia`, kernel tetap mencapai `BOOTOK` dengan exit 33.

### Catatan N6

- **`sendkey` bukan nama perintah QMP yang benar.** QEMU 11 memakai
  `send-key` dengan `keys: [{type: "qcode", data: "a"}]`. Percobaan pertama
  gagal dengan `CommandNotFound`.
- **`hold-time` default 40 ms membuat ketikan cepat rusak.** Dengan jarak
  antar-tombol 35 ms, tombol berikutnya ditekan sebelum yang sebelumnya
  dilepas; sesi berhenti di tengah dan kernel tidak pernah menerima sisa
  ketikan. Turun ke 10 ms + jarak 50 ms membuat seluruh sesi andal.
- **`-display none` tidak bisa dipakai untuk uji input**: tidak ada console,
  sehingga `send-key` tidak punya tujuan. Uji memakai `-vnc` headless.
- Loop idle memakai `pause` + polling, bukan `hlt`: dengan `IF=0`, `hlt`
  tidak akan pernah dibangunkan.

## N7.1 — physical memory manager

### Unit test host

```
ok  461 lulus, 0 gagal (PMM)
```

| Area | Cakupan |
|---|---|
| init dan statistik | total 800 halaman, usable 512, reserved 288, allocated 0 |
| reserved | halaman 0, area <1 MiB, dan region kernel berstatus reserved |
| alokasi | alamat selaras 4096, halaman pertama `0x100000`, berurutan |
| lubang reserved | setelah 256 halaman pertama, alokasi melompat ke `0x210000` |
| free dan pakai ulang | halaman yang dibebaskan dikembalikan oleh alokasi berikutnya |
| double-free | `pmm_free` kedua mengembalikan -1, statistik tidak berubah |
| free tidak sah | alamat reserved, alamat 0, alamat tidak selaras, n = 0 → -1 |
| exhaustion | 512 alokasi sampai habis, alokasi berikutnya 0, free lalu alloc berhasil |
| kontigu | 4 halaman berurutan; kontigu tidak melewati batas region |
| konsistensi | usable + reserved = total; allocated + free = usable |
| bitmap kecil | jumlah halaman dipotong ke kapasitas bitmap, tanpa overflow |

### QEMU

Log boot memuat:

```
-- pmm --
  pmm_total_pages = 2097152
  pmm_usable_pages = 117594
  pmm_reserved_pages = 1979558
  pmm_allocated_pages = 0
  pmm_free_pages = 117594
  pmm_usable_bytes = 481665024
  pmm_limit_bytes = 8589934592
  pmm_map_bytes = 524288
```

`pmm_total_pages` adalah jumlah halaman yang **dicakup bitmap** (8 GiB alamat),
bukan jumlah RAM terpasang. RAM guest 512 MiB; usable 117594 halaman ≈ 459 MiB
setelah dikurangi area rendah, image kernel, dan region yang ditandai firmware.

Assert CI:

- `pmm_usable_pages` > 0
- `pmm_allocated_pages = 0` setelah self-test (tidak ada kebocoran)
- baris `self-test alokasi/free/double-free lulus`

Self-test di kernel mengalokasikan 8 halaman + 1 rentang kontigu 4 halaman,
memeriksa alignment, keunikan, dan bahwa alamatnya di atas 1 MiB, lalu
membebaskan semuanya dan memastikan double-free ditolak serta statistik
kembali ke nilai awal.

### Catatan N7.1

- Bitmap 2 bit per halaman dipilih agar double-free terdeteksi. Dengan 1 bit
  saja, `free` pada halaman reserved tidak dapat dibedakan dari `free` ganda.
- `WOS_MEM_LOADER` **tidak** dijadikan allocatable. Page table loader masih
  menjadi CR3 aktif, jadi membebaskannya di N7.1 akan merusak kernel.
- Bitmap 512 KiB menambah `.bss` kernel menjadi ~617 KiB. Image masih di bawah
  2 MiB sehingga tetap tercakup satu 2 MiB page dari loader.

## N7.2 — kernel-owned paging

### Unit test host

```
ok  23 lulus, 0 gagal (page table)
```

| Area | Cakupan |
|---|---|
| indeks | PML4/PDPT/PD/PT index untuk higher-half dan framebuffer |
| walk 2 MiB | offset VA ditambahkan ke basis fisik halaman besar |
| walk 4 KiB | halaman 4 KiB, termasuk alamat yang belum dipetakan |
| pemetaan hilang | PDPT tidak ada, PML4 tidak ada, root NULL |
| collect | 6 halaman teridentifikasi, kapasitas kecil tidak overflow |
| dedupe | page directory yang dirujuk dua kali hanya dihitung sekali |

### QEMU

```
-- vmm --
  vmm_old_cr3 = 0x000000001e52f000
  vmm_new_cr3 = 0x0000000000100000
  vmm_table_pages = 12
  vmm_kernel_pages = 1
  vmm_fb_pages = 2
  vmm_identity_kept = 1
  vmm_identity_bytes = 8589934592
  vmm_switched = 1
  vmm_loader_tables = 12
  vmm_loader_tables_freed = 0
```

Assert CI memeriksa: CR3 berubah, identity dipertahankan, 12 halaman tabel,
`loader_tables_freed = 0`, dan baris verifikasi pasca-migrasi.

### Fault injection setelah migrasi

`-DWOS_FAULT_VMM_UNMAP` mengakses `0xFFFFFFFF90000000` — VA di jendela
higher-half yang sengaja tidak dipetakan — setelah CR3 berpindah.

```
  vmm_switched = 1
==== EXCEPTION ====
  vector   = 0x0e  #PF Page Fault
  decode   = P=0 W=1 U=0 RSVD=0 I=0
  rip = 0xffffffff8000033c
  cr2 = 0xffffffff90000000
```

Exit 65, `BOOTOK` tidak tercetak, dan dump lengkap — membuktikan exception
handler N5 tetap berfungsi pada page table baru.

### Akar masalah yang ditemukan di N7.2

Migrasi gagal total pada percobaan pertama: `PML4[0]` tidak pernah tertulis,
sehingga identity mapping hilang dan validasi BootInfo gagal.

Penyebabnya **undefined behavior di makro**, bukan di logika paging:

```c
#define PML4_INDEX(va) (((va) >> 39) & 0x1FF)
...
pt_set(pml4, PML4_INDEX(0), ...);   /* 0 adalah int, digeser 39 bit */
```

`(int)0 >> 39` adalah UB di C. Clang memanfaatkannya dan membuang penulisan
tersebut; disassembly menunjukkan `movq %rax, (%rax)` — alamat dan nilai
berasal dari register yang sama. Perbaikannya: cast eksplisit ke `uint64_t`
di dalam makro. Setelah itu migrasi berhasil pada percobaan berikutnya.

Pelajaran: makro yang menggeser bit harus selalu memaksa tipe 64-bit, dan
kegagalan aneh pada kode yang "jelas benar" layak diperiksa di level
disassembly sebelum menuduh perangkat keras.

## N7.3 — memory protection

### Unit test host

```
ok  43 lulus, 0 gagal (page table)
```

Tambahan untuk N7.3:

| Area | Cakupan |
|---|---|
| kebijakan permission | `.text` = P tanpa RW/NX; `.rodata` = P+NX; `.data` = P+ RW+NX; padding = RW+NX |
| tanpa dukungan NX | seluruh rentang image tidak boleh mengandung bit NX |
| walk entry | entri leaf 2 MiB dan 4 KiB mengembalikan flag sebenarnya |
| NX terbaca | halaman 2 MiB dengan bit NX terdeteksi oleh `paging_walk_entry` |

### QEMU — keadaan register dan permission

```
-- proteksi --
  prot_nx_supported = 1
  prot_nx_active = 1
  prot_nxe_set_now = 0
  prot_efer = 0x0000000000000d00
  prot_cr0_wp = 1
  prot_wp_set_now = 0
  prot_cr0 = 0x0000000080010033
  prot_text_pages = 10
  prot_rodata_pages = 3
  prot_data_pages = 155
```

`prot_nxe_set_now = 0` dan `prot_wp_set_now = 0` berarti firmware sudah
menyalakan keduanya; kernel memverifikasi lewat `cpu_read_efer()` dan
`cpu_read_cr0()` alih-alih menganggap CPUID sebagai bukti.

### Fault injection

| Build | CR2 | Error code | Hasil |
|---|---|---|---|
| `WOS_FAULT_NX_EXEC` | `0xffffffff8000a000` | `P=1 W=0 U=0 RSVD=0 I=1` | #PF saat fetch `.rodata` |
| `WOS_FAULT_RO_WRITE` | `0xffffffff80000000` | `P=1 W=1 U=0 RSVD=0 I=0` | #PF saat menulis `.text` |
| `WOS_FAULT_VMM_UNMAP` | `0xffffffff90000000` | `P=0 W=1 U=0 RSVD=0 I=0` | #PF karena halaman tidak ada |

Ketiganya exit 65, dump lengkap di serial dan framebuffer, dan tidak diikuti
`BOOTOK`. Perbedaan `P=1` vs `P=0` membuktikan error code membedakan
pelanggaran proteksi dari halaman yang memang tidak dipetakan.

### Dua bug yang ditemukan di N7.3

1. **`.text` diberi NX.** `paging_kernel_flags()` mengembalikan
   `PTE_P | nx_bit` untuk `.text`, sehingga halaman kode menjadi
   non-executable dan validasi menolaknya. Seharusnya `PTE_P` saja.
2. **Alias identity masih executable.** Alias 4 KiB untuk jendela kernel
   memakai flag section apa adanya, sehingga `.text` di alamat fisik tetap
   executable — proteksi bisa dilewati. Diperbaiki dengan menambahkan NX
   tanpa kecuali pada alias, dan `vmm_validate()` sekarang menolak migrasi
   bila alias `.text` masih writable atau executable.

### Catatan

- Image kernel dipetakan dengan halaman 4 KiB (bukan 2 MiB seperti N7.2) agar
  permission bisa dibedakan per section. Jumlah halaman page table naik dari
  12 menjadi 14 (tambah PT kernel + PT alias identity).
- Baca sah dari `.text` dan `.rodata` diverifikasi tetap berhasil setelah
  proteksi aktif (`vmm_read_check`), jadi #PF di atas memang karena
  pelanggaran permission, bukan karena pemetaan rusak.

## N7.4 — kernel heap

### Unit test host

```
ok  268 lulus, 0 gagal (heap)
```

| Area | Cakupan |
|---|---|
| inisialisasi | satu blok, `free_bytes = size - 32`, heap belum siap menolak alokasi |
| alignment | 64 alokasi ukuran 1..64, semua selaras 16 dan 8 |
| ukuran nol | NULL dan `fail_calls` bertambah, metadata tidak berubah |
| overflow | `~0ULL`, `~0ULL-8`, dan `calloc(2, ~0ULL)` ditolak |
| split | 3 alokasi → 4 blok; bebaskan semuanya → 1 blok |
| coalesce | bebas blok tengah tidak menyatu dengan tetangga terpakai |
| double-free | ditolak, `bad_free_calls` bertambah, heap tetap sehat |
| pointer asing | NULL diabaikan; alamat luar, tidak selaras, dan di luar rentang ditolak |
| calloc | isi nol terbukti, `calloc(0,16)` → NULL |
| fragmentasi | heap diisi penuh, satu blok tengah dibebaskan, permintaan 4096 gagal walau 1024 berhasil |
| exhaustion | terisi sampai NULL, metadata tetap konsisten, free semua → 1 blok |
| statistik | `used + free = size - 32 * blocks` |

### QEMU — heap saat boot

```
  heap_pmm_pages = 512
  heap_table_pages = 1

-- heap --
  heap_va_base = 0xffffffff88000000
  heap_va_end = 0xffffffff88200000
  heap_size = 2097152
  heap_used_bytes = 0
  heap_free_bytes = 2097120
  heap_blocks = 1
  heap_alloc_calls = 2000
  heap_free_calls = 2000
  heap_fail_calls = 5
  heap_bad_free_calls = 4
  heap_healthy = 1
```

Self-test boot melakukan: 8 alokasi ukuran berbeda (alignment + keunikan),
`kmalloc(0)`, double-free, pointer asing, `calloc`, split/coalesce, isi heap
sampai habis dengan blok 1024 byte (±1985 blok), bebaskan selang-seling untuk
membuktikan fragmentasi (permintaan 4096 gagal, 1024 berhasil), lalu bebaskan
sisanya. Hasil akhir: `used = 0`, `blocks = 1`, `free = 2097120` — statistik
kembali ke kondisi awal persis.

`heap_fail_calls = 5` dan `heap_bad_free_calls = 4` adalah **hasil yang
diharapkan** dari kasus negatif yang sengaja dijalankan self-test, bukan
kebocoran.

### Catatan N7.4

- `heap_check()` sengaja menghitung ulang statistik dengan menelusuri seluruh
  blok, bukan memelihara penghitung yang bisa melenceng. Ini juga yang membuat
  assert `heap_healthy = 1` bermakna.
- Self-test menyimpan pointer hasil alokasi di array statis (16 KiB `.bss`),
  bukan di heap — memakai heap untuk mencatat dirinya sendiri akan membuat uji
  exhaustion tidak valid.
- Ditemukan saat integrasi: uji fragmentasi pertama memakai heap 2 MiB sehingga
  permintaan 4096 tetap berhasil dari sisa ruang di ujung heap. Uji diperbaiki
  dengan mengisi heap sampai penuh lebih dulu.
- Celah proses: unit test `test_paging` sudah ada sejak N7.2 tetapi belum
  pernah dijalankan `scripts/ci.sh`. Sekarang sudah ditambahkan bersama
  `test_heap`, sehingga CI menjalankan delapan suite.

## N7.5a — fondasi interrupt controller

### Unit test host

```
ok  58 lulus, 0 gagal (ACPI/SPCR)
```

`test_acpi` kini juga mencakup parser MADT (sebelumnya hanya RSDP/XSDT/SPCR):

| Area | Cakupan |
|---|---|
| MADT valid | 2 Local APIC, 1 I/O APIC, 2 ISO, 1 entri tak dikenal |
| ISO decode | `0x000D` → active-high + level; `0x0000` → default/default |
| signature salah | ditolak |
| checksum rusak | ditolak |
| panjang tidak cocok | header mengaku beda dengan panjang yang diberikan → ditolak |
| tabel terlalu pendek | ditolak |
| sub-entri panjang 0 | parsing berhenti, bukan melangkah ke memori acak |
| sub-entri melewati akhir | ditolak |
| tipe LAPIC dengan panjang 4 | ditolak (butuh 8) |
| Local APIC override (tipe 5) | alamat diperbarui, `address_overridden = 1` |

### QEMU — MADT dan PIC

```
-- madt --
  madt_lapic_address = 0x00000000fee00000
  madt_flags = 0x0000000000000001
  madt_lapic_count = 1
  madt_ioapic_count = 1
  madt_iso_count = 5
  madt_unknown_entries = 1
  madt_address_overridden = 0
  lapic[0] processor=0 apic_id=0 flags=0x1
  ioapic[0] id=0 addr=0xfec00000 gsi_base=0
  iso[0] irq=0  gsi=2  polarity=default     trigger=default
  iso[1] irq=5  gsi=5  polarity=active-high trigger=level
  iso[2] irq=9  gsi=9  polarity=active-high trigger=level
  iso[3] irq=10 gsi=10 polarity=active-high trigger=level
  iso[4] irq=11 gsi=11 polarity=active-high trigger=level

-- irq --
  irq_pic_vector_base = 0x20    irq_pic_vector_end = 0x2f
  irq_dev_vector_base = 0x30    irq_dev_vector_end = 0x7f
  irq_spurious_vector = 0xff
  irq_pic_masked = 1
  irq_pic1_imr = 0xff           irq_pic2_imr = 0xff
  irq_eoi_count = 2
  irq_spurious_count = 1
  irq_global_enabled = 0
```

`iso[0] irq=0 → gsi=2` adalah override yang khas: IRQ0 (timer ISA) dipetakan ke
GSI 2 pada mesin ini. Itu sebabnya routing tidak boleh diasumsikan `irq == gsi`.

### Catatan N7.5a

- `irq_global_enabled` dibaca dari **RFLAGS.IF**, bukan konstanta. Self-test
  gagal bila interrupt ternyata aktif.
- Jalur EOI diuji dengan memanggil `irq_eoi()` langsung untuk IRQ0 (master) dan
  IRQ14 (slave lalu master). Spurious dihitung tanpa EOI.
- PIC di-remap lalu **seluruh** IRQ dimask; IMR dibaca kembali dan harus `0xFF`.
  Tanpa mask, IRQ yang tertunda bisa langsung masuk begitu `sti` dijalankan.
- Belum ada `sti` di mana pun. LAPIC belum disentuh sama sekali (N7.5b).

## N7.5b — Local APIC dan I/O APIC

### Unit test host

```
ok  71 lulus, 0 gagal (page table)   ← naik dari 43
ok 433 lulus, 0 gagal (APIC/routing)
```

`test_paging` kini juga menguji operasi yang dipakai pemetaan MMIO:

| Area | Cakupan |
|---|---|
| pecah 2 MiB | 512 entri 4 KiB, atribut dipertahankan, PS dibuang, alamat naik 4 KiB |
| pecah ditolak | entri kosong, entri 4 KiB, argumen NULL, entri dengan PAT besar |
| atribut MMIO | `P\|RW\|PCD\|PWT\|NX`, tanpa `PS` |
| konflik leaf | entri menunjuk alamat fisik lain terdeteksi |
| jendela identitas | hanya satu halaman jadi UC; 511 lainnya tetap RW+NX tanpa PCD |
| tanpa alias | alamat fisik itu muncul tepat sekali di tabel |

`test_apic` menguji seluruh logika APIC lewat fake register (LAPIC array 4 KiB,
I/O APIC array per indeks):

| Area | Cakupan |
|---|---|
| CPUID tanpa APIC | `cpuid-tidak-mendukung` |
| APIC disabled | `IA32_APIC_BASE.EN = 0` → `apic-disabled` |
| x2APIC | bit 10 MSR → `x2apic-belum-didukung` |
| alamat tidak valid | nol, di atas 4 GiB, tidak selaras (dari override MADT) |
| bit rendah MSR | dimask, bukan dianggap tidak selaras |
| MADT berbeda | dilaporkan `madt_mismatch`, MSR tetap dipakai |
| override MADT | alamat override menang, `used_override = 1` |
| MADT tanpa LAPIC/IOAPIC | ditolak dengan alasan |
| LAPIC normal | ID, versi, max LVT, 6 LVT dimask, TPR 0xFF, SVR 0xFF tanpa EN |
| LAPIC gagal | MMIO 0xFFFFFFFF, versi 0, versi asing, max LVT < 5, readback tidak jujur |
| `lapic_enable` | jalur aktivasi terpisah bekerja (tidak dipanggil kernel) |
| IOAPIC normal | 24 entry dari register Version, semuanya dimask + readback |
| IOAPIC gagal | tidak ada perangkat, versi asing, 256 entry, selector tidak stabil, readback tidak jujur |
| routing ISO | IRQ0 → GSI2, IRQ5 level active-high |
| routing tanpa ISO | identitas IRQ → GSI |
| kaskade | IRQ2 tidak dirutekan, tidak dihitung konflik |
| GSI di luar rentang | `gsi-di-luar-rentang`, bukan dipaksa |
| konflik GSI | dua IRQ ke pin sama → ditandai, dihitung |
| batas vektor | basis 0x7E membuat IRQ3+ ditolak (di atas 0x7F) |
| tanpa I/O APIC | semua `gsi-di-luar-rentang`, tidak crash |

### QEMU — register APIC

```
-- apic --
  apic_cpuid_apic = 1              apic_cpuid_x2apic = 0
  apic_base_msr = 0x00000000fee00900
  apic_status = ok                 apic_madt_ok = 1
  apic_ready = 1                   apic_fallback_pic = 0
  apic_mmio_failed = 0             apic_eoi_count = 0
  apic_irq1_active = 0             apic_irq_global_enabled = 0

  apic_lapic_phys = 0xfee00000     apic_lapic_va = 0xfee00000
  apic_lapic_mmio_pages = 1        apic_lapic_mmio_split = 1
  apic_lapic_mmio_tables = 1
  apic_lapic_id = 0                apic_lapic_version = 0x14
  apic_lapic_max_lvt = 5           apic_lapic_lvt_masked = 6
  apic_lapic_svr = 0xff            apic_lapic_enabled = 0
  apic_lapic_tpr = 0xff
  apic_boot_apic_id = 0            apic_lapic_id_matches = 1
  apic_lapic_in_madt = 1           apic_lapic_processor_enabled = 1

  apic_ioapic_count = 1
  ioapic[0] id=0 madt_id=0 id_match=1 version=0x20 gsi_base=0
            redir=24 masked=24 phys=0xfec00000 mmio_split=1
```

I/O APIC QEMU q35 melaporkan versi `0x20` (bukan `0x11`), dan jumlah entry
diturunkan dari register Version — bukan diasumsikan 24.

### QEMU — routing

```
irq_route_valid = 15   irq_route_cascade = 1
irq_route_no_gsi = 0   irq_route_conflicts = 0

route[0]  irq=0  gsi=2  vector=0x30 ioapic=0 redir=2  polarity=default     trigger=default status=ok
route[1]  irq=1  gsi=1  vector=0x31 ioapic=0 redir=1  polarity=default     trigger=default status=ok
route[2]  irq=2  gsi=2  vector=0x32 ioapic=- redir=0  polarity=default     trigger=default status=cascade
route[5]  irq=5  gsi=5  vector=0x35 ioapic=0 redir=5  polarity=active-high trigger=level   status=ok
route[9]  irq=9  gsi=9  vector=0x39 ioapic=0 redir=9  polarity=active-high trigger=level   status=ok
```

### Fallback PIC

| Build | `apic_status` | `apic_ready` | `fallback_pic` | Exit | BOOTOK |
|---|---|---|---|---|---|
| normal | `ok` | 1 | 0 | 33 | ya |
| `WOS_FAULT_APIC_NONE` | `cpuid-tidak-mendukung` | 0 | 1 | 33 | ya |
| `WOS_FAULT_APIC_MMIO` | `ok` | 0 | 1 | 33 | ya |

Ketiga kasus mempertahankan `irq_pic_masked = 1` dan
`apic_irq_global_enabled = 0`.

### Catatan N7.5b

- **Alias cache adalah masalah nyata, bukan teoretis.** Memetakan APIC ke VA
  baru dengan UC sambil membiarkan identity WB menghasilkan dua pemetaan untuk
  satu alamat fisik. Karena itu halaman 2 MiB dipecah di tempat dan hanya
  halaman register yang diubah menjadi UC.
- **`vmm_map_mmio()` menolak menimpa entri yang menunjuk alamat fisik lain.**
  Menimpanya akan memetakan ulang halaman lain secara diam-diam.
- **IRQ2 harus dikecualikan dari routing.** Tanpa itu, IRQ2 (tanpa ISO)
  memetakan ke GSI2 dan berbenturan dengan IRQ0 yang di-override ke GSI2 —
  konflik palsu yang menyembunyikan masalah sebenarnya.
- **`SVR.EN` sengaja tidak diset.** Mengaktifkan LAPIC sebelum handler ada
  berarti membuka jalur interrupt yang belum siap; `lapic_enable()` disiapkan
  untuk N7.5c.
- **Entry yang dimask diberi vector 0xFF**, sehingga unmask tak sengaja
  berujung spurious, bukan vektor tanpa handler.


### Verifikasi PAT (review N7.5b)

```
ok  75 lulus, 0 gagal (PAT)
```

| Area | Cakupan |
|---|---|
| decode nilai reset | `0x0007040600070406` → WB, WT, UC-, UC, WB, WT, UC-, UC |
| decode ekstrem | MSR 0 → semua UC; MSR `~0` → semua UC- (hanya bit 0..2 dipakai) |
| pemilihan indeks | `PWT \| PCD<<1 \| PAT<<2` untuk kedelapan kombinasi |
| lookup | WB/WT/UC-/UC sesuai indeks; tabel NULL → -1 |
| MMIO UC | indeks 3 = UC pada PAT default; entri 3 = WC atau WB → bukan UC |
| indeks dari PTE | 4 KiB memakai bit 7 sebagai PAT, 2 MiB memakai bit 12 |
| tipe pilihan PAT | kernel/heap/RAM = WB, framebuffer = UC-, MMIO = UC |
| entri tidak present | -1, bukan ditebak |

Log boot:

```
-- cache (PAT) --
  pat_msr = 0x0007040600070406
  pat_default_value = 1        pat_synthetic = 0
  pat[0] = 6 WB    pat[1] = 4 WT    pat[2] = 7 UC-   pat[3] = 0 UC
  pat[4] = 6 WB    pat[5] = 4 WT    pat[6] = 7 UC-   pat[7] = 0 UC
  pat_mmio_index = 3           pat_mmio_type = UC    pat_mmio_uc = 1
  cache_kernel_index = 0       cache_kernel_type = WB
  cache_heap_index = 0         cache_heap_type = WB
  cache_ram_index = 0          cache_ram_type = WB
  cache_fb_index = 2           cache_fb_type = UC-
  mtrr_audited = 0
  cache_audit_ok = 1
```

`vmm_map_mmio()` memeriksa PAT **sebelum** menulis entri dan menghitung tipe
pilihan PAT dari entri hasil **sesudahnya**. `-DWOS_FAULT_PAT_NONUC` mensintesis
PAT dengan entri 3 = WC tanpa menulis MSR:

```
pat_synthetic = 1   pat[3] = 1 WC   pat_mmio_uc = 0   cache_audit_ok = 0
[error] vmm: PAT indeks 3 bukan UC; pemetaan MMIO ditolak
apic_mmio_failed = 1   apic_ready = 0   apic_fallback_pic = 1   BOOTOK
```

**Batas klaim.** Semua tipe di atas adalah **tipe yang dipilih PAT** (atribut
level halaman). Tipe memori **efektif** juga mempertimbangkan MTRR, dan MTRR
**belum dibaca maupun divalidasi** — karena itu log mencetak
`mtrr_audited = 0`. Tidak ada audit MTRR yang diklaim.

Untuk APIC, tipe pilihan PAT adalah UC. Menurut aturan kombinasi arsitektural
UC mendominasi MTRR, sehingga tipe efektif rentang itu tidak dapat menjadi
cacheable; itu sifat aturan kombinasi, bukan hasil pembacaan MTRR. Untuk
framebuffer (UC-), tipe efektif bergantung MTRR dan tidak diklaim.

**Temuan:** dokumentasi sebelumnya menyebut framebuffer "UC (PCD)". Dengan PAT
default `PCD=1 PWT=0` adalah indeks 2 = **UC-**. Klaim dikoreksi; pemetaan
tidak diubah karena tidak diperlukan.

## N7.5c — LAPIC timer

### Unit test host

```
ok  83 lulus, 0 gagal (timer)
```

| Area | Cakupan |
|---|---|
| encoding divide | 1→7, 2→0 … 128→6; 0/3/256 ditolak; delapan nilai unik |
| count PIT | 0→1, 1→2, 1 ms→1194, 20 ms→23864, 50 ms→59660, >54.9 ms dijepit |
| count → frekuensi | 125000/20 ms = 6.25 MHz; dua jendela berbeda memberi hasil sama |
| initial count | 6.25 MHz/100 Hz = 62500; clock 0, target 0, dan hasil >32-bit ditolak |
| konversi tick | 100 tick @100 Hz = 1 s; hz 0 aman |
| toleransi | batas inklusif, arah positif dan negatif |
| kalibrasi bolak-balik | count→Hz→initial→interval konsisten pada dua jendela |

### QEMU — timer berjalan

```
-- timer --
  timer_attempted = 1     timer_calibrated = 1   timer_ready = 1
  timer_verified = 1      timer_failed = 0       timer_failure = 0
  timer_target_hz = 100   timer_divide = 16      timer_vector = 0x40
  timer_if = 1            timer_eoi_matches = 1
  timer_spurious = 0      timer_stray = 0        timer_bad_frames = 0
  timer_pic_masked = 1
  timer_ioapic_masked = 24  timer_ioapic_total = 24
```

Build `-DWOS_TIMER_TRACE`:

```
  timer_clock_hz = 62520000      timer_initial = 625200
  timer_cal_counts_20ms = 1250000
  timer_cal_counts_40ms = 2500000
  timer_verify_delta = 31..51    timer_measured_hz = 62..100
  timer_rate_ok = 0/1            timer_ticks = 33..51
  timer_irq_count = 33..51       timer_eoi_count = 33..51
  timer_port61_before = 0x10     timer_port61_after = 0x30
  timer_port61_restored = 1
```

`timer_clock_hz` 62.5 MHz adalah hasil ukur (bus 1 GHz dengan divide 16),
bukan nilai yang ditanam di kode. Frekuensi yang dikonfigurasi tepat 100 Hz
(initial = clock/100). Laju **terkirim** yang terukur berkisar 62–100 Hz
karena di bawah TCG QEMU menunda timer periodik saat host sibuk; angka yang
sama berubah ketika beban host berubah, dengan kode yang identik.
`timer_rate_ok` (85–115 Hz) hanya diagnostik; gerbang boot memakai 25–400 Hz
supaya beban host tidak menggagalkan boot.

Angka-angka ini **tidak** dicetak pada build normal. Kalau dicetak, log serial
berubah antar-boot dan `scripts/repro.sh` tidak lagi bisa menuntut log identik.
Reproducibility tetap diuji pada build normal; bukti numerik diuji terpisah
lewat build trace.

### Fallback dan kegagalan

| Build | `timer_ready` | `timer_failure` | `timer_if` | Exit | BOOTOK |
|---|---|---|---|---|---|
| normal | 1 | 0 | 1 | 33 | ya |
| `WOS_FAULT_TIMER_CALIB` | 0 | 2 (PIT) | 0 | 33 | ya |
| `WOS_FAULT_APIC_NONE` | 0 | 1 (tanpa APIC) | 0 | 33 | ya |
| `WOS_FAULT_APIC_MMIO` | 0 | 1 | 0 | 33 | ya |
| `WOS_FAULT_PAT_NONUC` | 0 | 1 | 0 | 33 | ya |

Gerbang laju memakai **25–400 Hz**; di luar itu `timer_failure = 7` dan timer
dimask lagi. Kecocokan ketat 85–115 Hz hanya `timer_rate_ok` di build trace,
bukan gerbang — laju terukur 62–100 Hz di QEMU TCG tetap sehat dan timer terus
berjalan.

### Exception setelah IF=1

`-DWOS_FAULT_AFTER_TIMER` memicu `ud2` setelah timer berjalan:

```
  timer_if = 1
[warn]  fault injection: #UD setelah timer aktif (IF=1)
==== EXCEPTION ====
  vector   = 0x06  #UD Invalid Opcode
  rip = 0xffffffff80000819
[PANIC] exception tidak tertangani
```

Exit 65, `BOOTOK` tidak tercetak. `kpanic()` sekarang menjalankan `cli` lebih
dulu supaya dump tidak disela timer.

### Keyboard dengan timer berjalan

`scripts/input-test.sh` dijalankan dengan timer aktif (IF=1). Kesembilan assert
input N6 tetap lulus, termasuk karakter, shift, caps lock, backspace, tab,
riwayat, dan buffer penuh — membuktikan ISR timer tidak mengganggu polling PS/2.

### Tiga bug yang ditemukan

1. **Jendela 200 ms dijepit kapasitas 16-bit PIT.** `pit_count_for_us(200000)`
   mengembalikan 65535 (54.9 ms), sementara pengali tetap 5 → laju terbaca
   25 Hz dan verifikasi gagal. Diperbaiki dengan menunggu bertahap 50 ms.
2. **OUT PIT basi.** Setelah satu hitungan selesai, OUT tetap tinggi; tunggu
   berikutnya melihatnya seketika dan jendela menjadi jauh lebih pendek.
   Diperbaiki dengan menunggu OUT turun lebih dulu (dengan batas spin).
3. **Jendela 50 ms terlalu pendek.** Pada 100 Hz hanya 4–5 tick jatuh di
   dalamnya, sehingga laju terbaca 80–100 Hz karena kuantisasi fase. Jendela
   diperpanjang ke 500 ms dan hasilnya stabil 98–100 Hz.

### Audit port 0x61 (PIT)

| Pemeriksaan | Hasil |
|---|---|
| keadaan awal disimpan | `saved = inb(0x61)` di awal setiap jendela |
| hanya bit gate/speaker diubah | tulis `(saved & ~0x02) \| 0x01`; bit 2–3 tetap |
| dikembalikan setelah kalibrasi | tulis `saved & 0x0F` di akhir setiap jendela |
| jalur timeout | pemulihan ada di satu titik keluar, tetap dijalankan |
| bukti | `timer_port61_restored = 1` (membandingkan bit 0–3) |

Bit 4 (refresh toggle) dan bit 5 (OUT) bersifat read-only dan berubah sendiri
saat dibaca, sehingga perbandingan memakai mask `0x0F`. Pemulihan dilakukan
per jendela, bukan per potongan 50 ms: menutup gate di tengah jendela membuat
potongan berikutnya lebih pendek.

### Catatan N7.5c

- `sti` hanya ada satu, di `timer_init`, setelah handler, LVT, TPR, dan mask
  seluruh sumber lain selesai.
- Stub stray memakai sentinel `0x100` supaya vektor spurious `0xFF` tidak
  ambigu. Nomor vektor asli tidak terbawa; ISR membacanya dari LAPIC ISR pada
  stray pertama.
- ISR hanya menambah penghitung dan menulis EOI: tanpa heap, tanpa console,
  tanpa loop panjang.
- Pembacaan tick aman karena 64-bit aligned load/store atomik pada x86_64 dan
  ISR hanya menambah.
- Pesan status input diperbarui menjadi
  `mode = polling (IRQ1 nonaktif, LAPIC timer aktif, IF=1)` — pesan lama
  menyebut "tidak ada STI" yang sudah tidak benar sejak N7.5c. Mekanisme input
  tidak berubah.

## N7.5d — IRQ1 keyboard

### Unit test host

```
ok  26 lulus, 0 gagal (dispatcher IRQ)
ok 447 lulus, 0 gagal (APIC/routing)   ← +14 encoding redirection
```

| Area | Cakupan |
|---|---|
| handler pemilik EOI | handler dipanggil sekali; dispatcher TIDAK memanggil EOI |
| detach | setelah `irq_attach(v, 0)`, vektor kembali menjadi stray |
| spurious | dihitung, tanpa EOI, tanpa handler |
| stray | dihitung, EOI LAPIC + PIC sekali, probe hanya pada kejadian pertama |
| batas vektor | 0/255 diterima, 256 dan 0xFFFFFFFF ditolak |
| encoding redirection | vector, polarity bit 13, trigger bit 15, mask bit 16, dest bit 24 |
| unmask | hanya mengubah bit 16, field lain identik |

### QEMU — IRQ1 aktif

```
  mode = interrupt (IRQ1 -> vektor 0x0000000000000031, GSI 1, redirection 1)
  i8042_irq1 = 1      i8042_irq12 = 0      input_irq_lock_ok = 1
  irq_pic1_imr = 0xff irq_pic2_imr = 0xff
  timer_ioapic_masked = 24   timer_ioapic_total = 24   ← snapshot sebelum IRQ1
```

`timer_ioapic_masked = 24` berasal dari `timer_dump()` yang berjalan **sebelum**
`input_irq1_activate()`. Setelah aktivasi, keadaan sebenarnya: entry 1
unmasked, 23 entry lain masked, entry 12 (IRQ12) masked, PIC `IMR=0xFF`.
Entry 1 dibuka dengan `apic_ioapic_route(..., unmask=1)` yang memverifikasi
readback (bit mask harus 0, vektor/polarity/trigger/destination harus cocok).

Sesi keyboard nyata (QMP `send-key`, seluruh skenario N6 + perintah `irq`):

```
  input_mode = interrupt      input_irq_count = 462
  input_irq_eoi = 462         input_irq_matches = 1
  input_mouse_dropped = 0     input_overrun = 0
  timer_ticks = 1353
```

462 interrupt untuk 230+ tombol (make + break) dengan 462 EOI — satu EOI per
interrupt, tidak ada yang ganda. `timer_ticks` bertambah selama sesi,
membuktikan timer 0x40 tetap bekerja setelah dispatcher dipindahkan.

### Fallback

| Build | Mode | Keyboard | Timer | Exit |
|---|---|---|---|---|
| normal | interrupt | berfungsi | berjalan | 33 |
| `WOS_FAULT_IRQ1` | polling | berfungsi | berjalan | 33 |
| `WOS_FAULT_NO_PS2` | polling | tidak tersedia | berjalan | 33 |
| APIC gagal | polling | berfungsi | mati (IF=0) | 33 |

Fallback diuji dengan sesi keyboard penuh (`WOS_INPUT_EXPECT=polling`), bukan
hanya grep log: seluruh 10 assert input tetap lulus dalam mode polling.

### Temuan: respons perintah i8042 direbut ISR

Percobaan pertama membaca configuration byte untuk verifikasi **setelah**
IRQ1 di-unmask. Hasilnya `ps2_get_irq_bits()` gagal: respons `0x20` menempati
output buffer yang sama dengan scancode, memicu IRQ1, lalu dibaca ISR sebagai
data keyboard. Perbaikan: readback dilakukan selagi redirection entry masih
dimask, hasilnya di-cache, dan unmask tetap menjadi langkah terakhir.

### Catatan N7.5d

- `interrupt_dispatch()` pindah ke `irq_dispatch.c`; `timer_hw.c` tidak lagi
  mengetahui keyboard. Perilaku N7.5c dipertahankan (assert lama tetap lulus).
- Handler menerima `const wos_regs_t *`, sehingga pemeriksaan frame timer
  (`timer_bad_frames`) tetap berjalan.
- Budget ISR 16 byte; buffer i8042 hanya satu byte sehingga budget praktis
  tidak pernah habis. Jika habis, `input_overrun` bertambah dan ISR tidak
  melakukan loop tambahan.
- IRQ12 tidak pernah di-unmask: bit IRQ12 di configuration byte dipaksa 0 dan
  diverifikasi readback; redirection entry 12 tetap masked.

## N7.5e — manajemen resource IRQ

### Unit test host

```
ok  124 lulus, 0 gagal (registry IRQ)
ok   35 lulus, 0 gagal (dispatcher IRQ)   ← +9 konflik handler
```

| Area | Cakupan |
|---|---|
| kebijakan vector | 0x00/0x0E/0x1F/0x20/0x2F/0x40/0xFF/0x100 reserved; 0x30/0x31/0x41/0x7F boleh |
| registrasi valid | GSI, vector, ioapic, redir, polarity/trigger tercatat; find by vector/GSI |
| konflik GSI | GSI sama dengan vector berbeda ditolak, resource lama utuh |
| konflik vector | vector sama dengan GSI berbeda ditolak |
| vector reserved | semua ditolak, tidak ada slot terpakai |
| GSI di luar rentang | 24 dan 100 ditolak (rentang 0..23) |
| ioapic/redir salah | GSI 5 dengan redir 6 atau ioapic 1 ditolak |
| polarity/trigger | nilai 2 ditolak; 3 (low/level) diterima |
| sumber lokal | `claim_local` hanya untuk 0x40; 0x31 dan 0x0E ditolak |
| urutan aktivasi | `mark_routed` sebelum handler ditolak; sumber lokal tidak bisa routed |
| release | slot bebas, GSI/vector dapat diklaim ulang |
| tabel penuh | 8 klaim berhasil, klaim ke-9 ditolak |
| akuntansi | 3 irq / 2 eoi tercatat; NULL aman |
| saturasi counter | `window_irqs` 0xFFFFFFFF tetap, tidak wrap ke 0 |
| kegagalan routing | penghitung bertambah dan reset ke 0 |
| storm | 60 IRQ/jendela tidak ditandai; 2000 ditandai sekali, jendela berikutnya bersih |
| konflik handler | attach fungsi lain ke vector terpakai ditolak; detach lalu attach baru boleh |

### QEMU — registry

```
-- irq resources --
  irqres[0] owner=lapic-timer gsi=- vector=0x0000000000000040 handler=1 routed=0
  irqres[1] owner=i8042-kbd gsi=1 vector=0x0000000000000031 handler=1 routed=1
  irq_route_failures = 0
```

Timer `routed=0` memang benar: sumber lokal tidak punya redirection entry.

### QEMU — stress keyboard

Sesi QMP dengan 529 tombol (termasuk burst 300 karakter berturut-turut):

```
input_irq_count = 1064      input_irq_eoi = 1064
input_queue_pushed = 1060   input_queue_dropped = 0
input_overrun = 0           input_mouse_dropped = 0
irq_unhandled = 0           irq_spurious = 0
irqres[0] lapic-timer irq=1187 eoi=1187 storm=0
irqres[1] i8042-kbd   irq=1064 eoi=1064 storm=0
```

Perbandingan dikirim vs diterima: 529 tombol → 1064 interrupt (≈2×, satu
make + satu break per tombol), 1060 event masuk queue, 0 dibuang. Timer tetap
berjalan selama burst dan tidak ada sumber yang ditandai storm.

### Fault injection konflik

`-DWOS_FAULT_IRQ_CONFLICT` mencoba mendaftarkan ulang GSI 1/vector 0x31 milik
keyboard dan vector exception 0x0E:

```
  irq_conflict_rejected = 1
  irq_reserved_rejected = 1
  irqres[1] owner=i8042-kbd gsi=1 vector=0x0000000000000031 handler=1 routed=1
  mode = interrupt
```

Kedua percobaan ditolak, resource keyboard tetap utuh, dan keyboard tetap
berjalan — bukan hanya "tidak crash".

> Catatan N7.5e.1: penanda di atas diganti dan snapshot pasca-injeksi
> ditambahkan karena assert lama cocok dengan baris sebelum injeksi. Lihat
> bagian N7.5e.1.

### Catatan N7.5e

- `irq_attach()` sekarang menolak handler berbeda pada vector yang sudah
  terpakai; pelepasan (`NULL`) dan re-attach fungsi yang sama tetap boleh.
- `irqres_claim()` memvalidasi `ioapic`/`redir` yang disebut pemanggil
  terhadap rentang GSI sebenarnya, bukan mempercayainya.
- `irqres_mark_routed()` menolak sumber lokal, sehingga timer tidak pernah
  tercatat memiliki redirection entry.
- Deteksi storm hanya mencatat. Tidak ada masking otomatis atau auto-disable.

## N7.5e.1 — pengerasan registry IRQ

Perbaikan F1–F5 dan F7 dari review N7.5e. Vector (`0x31`, `0x40`), ambang storm
(2000 per 100 tick), kapasitas registry (8), dan mekanisme EOI tidak berubah.

### Unit test host

```
ok  131 lulus, 0 gagal (registry IRQ)   ← +7 assert
ok   35 lulus, 0 gagal (dispatcher IRQ)
```

Tambahan cakupan:

| Uji | Isi |
|---|---|
| `NO_GSI` lewat `irqres_claim` | ditolak untuk vector perangkat `0x41`, `out` tetap NULL, tabel tidak berubah, slot masih dapat dipakai klaim sah |
| `NO_GSI` dengan `ioapic=0` dan `ioapic=-1` | keduanya ditolak |
| sumber lokal | `claim_local(0x40)` tetap satu-satunya jalur; `mark_routed` tetap menolak |

### QEMU — fault injection konflik

`-DWOS_FAULT_IRQ_CONFLICT` kini memisahkan tiga kasus pada registry hidup:

```
  irq_conflict_gsi_rejected = 1      (GSI 1 milik keyboard, vector 0x32 bebas)
  irq_conflict_vector_rejected = 1   (vector 0x31 milik keyboard, GSI 3 bebas)
  irq_reserved_rejected = 1          (vector 0x0E, GSI 2 bebas)
  irq_conflict_out_null = 1          (out-pointer tidak ditulis saat ditolak)
  irq_conflict_done = 1
  irqres_post[0] owner=lapic-timer gsi=- vector=0x0000000000000040 handler=1 routed=0
  irqres_post[1] owner=i8042-kbd gsi=1 vector=0x0000000000000031 handler=1 routed=1
```

Snapshot `irqres_post[...]` diambil **setelah** injeksi; CI memeriksa nomor
baris `irq_conflict_done` lebih kecil dari `irqres_post[1]`, sehingga tidak
mungkin lagi lulus karena snapshot lama.

### QEMU — keyboard setelah penolakan (QMP)

Boot di atas keluar pada BOOTOK dan tidak bisa menerima tombol, jadi bukti
"keyboard masih melayani interrupt setelah penolakan" dijalankan sebagai sesi
QMP terpisah (`WOS_INPUT_FAULT_CONFLICT=1 scripts/input-test.sh`):

```
  irq_conflict_done = 1                  (baris 249)
  irqres_post[1] ... routed=1            (baris 253)
  ...
  irqres[1] owner=i8042-kbd ... irq=1064 eoi=1064 storm=0   (baris 372, setelah 529 tombol)
  input_irq_count = 1064   input_irq_eoi = 1064
```

### Rollback

| Jalur | Urutan |
|---|---|
| IRQ1 gagal | mask redirection → `ps2_set_irq1(0)` → `irq_attach(NULL)` → IDT ke `isr_stub_stray` → `irqres_release()` → mode polling |
| Timer gagal setelah klaim | `timer_rollback()`: `cli` + LVT mask + `initial=0` → `irq_attach(NULL)` → IDT ke `isr_stub_stray` → `irqres_release()` |
| Timer gagal saat klaim | IDT `0x40` dikembalikan ke `isr_stub_stray` |

Titik kegagalan timer yang memakai rollback: `apic_lapic_enable`, `apic_set_tpr`,
`NO_TICK`, `PIT`, `RATE`, serta `irq_attach` dan `mark_handler`.

### Critical section storm

`irqres_poll()` membungkus baca-lalu-nolkan `window_irqs` dengan
`irq_save`/`irq_restore`. `irqres_lock_selftest()` dijalankan setelah timer dan
mencetak `irqres_lock_ok = 1` pada kedua kondisi (IF=1 saat timer hidup, IF=0
saat kalibrasi gagal). Tidak ada `sti` buta.

## N7.5e.2 — self-test critical section

Self-test N7.5e.1 membungkus `irqres_poll()` dengan `cli`, sehingga poll selalu
berjalan pada IF=0 dan bisa keluar lewat early return. `irqres_lock_ok = 1`
karena itu tidak membuktikan eksekusi critical section. N7.5e.2 menggantinya.

### Mekanisme

| Langkah | Bukti |
|---|---|
| baseline `irqres_poll(now)` | `g_last_poll == now`, apa pun nilai sebelumnya |
| uji `irqres_poll(now + 100)` | selisih tepat satu jendela → early return tidak mungkin |
| `g_poll_windows++` di dalam bagian kritis | `cs_runs` bertambah tepat 1 per panggilan uji |
| `probe->window_irqs = 1` sebelum uji IF=0 | setelah poll bernilai 0 → baca-lalu-nolkan benar-benar jalan |
| cek `RFLAGS.IF` setelah kembali | IF=1 tetap 1, IF=0 tetap 0, kondisi awal dipulihkan |

`g_poll_windows` hanya bertambah saat jendela benar-benar dievaluasi, jadi
early return tidak dapat menghasilkan status sukses palsu. Biayanya satu
increment per jendela (maksimal 1/detik), bukan di ISR.

### Unit test host

```
ok  142 lulus, 0 gagal (registry IRQ)   ← +11 assert
```

Kasus baru `test_poll_window_counter`:

- baseline tidak menambah penghitung;
- `now + 99` (di bawah jendela) tidak menambah penghitung → early return;
- `now + 100` menambah tepat satu dan mengosongkan `window_irqs` (7 → 0);
- jendela berikutnya menambah tepat satu lagi.

### Boot normal

```
  timer_if = 1
  irqres_lock_if1_tested = 1
  irqres_lock_if1_ok = 1
  irqres_lock_if0_tested = 1
  irqres_lock_if0_ok = 1
  irqres_lock_cs_runs = 2
  irqres_lock_ok = 1
BOOTOK
```

### Boot `tcal` (IF=0)

```
  timer_ready = 0
  timer_if = 0
  irqres_lock_if1_tested = 0
  irqres_lock_if1_ok = 0
  irqres_lock_if0_tested = 1
  irqres_lock_if0_ok = 1
  irqres_lock_cs_runs = 1
  irqres_lock_ok = 1
BOOTOK
```

Kasus IF=1 tidak dijalankan karena kernel memang berjalan dengan IF=0 setelah
kalibrasi gagal; tidak ada `sti` yang ditambahkan untuk memaksanya. Registry
tetap kosong (tidak ada `irqres[` di log) — rollback timer N7.5e.1 tetap
bekerja.

### Catatan N7.5e.2

- **Bug yang ditemukan self-test baru**: `g_last_poll == 0` dipakai sebagai
  penanda "belum pernah sampling", padahal tick 0 adalah waktu yang sah saat
  timer tidak pernah berjalan. Di boot `tcal` poll karena itu selalu dianggap
  panggilan pertama dan tidak pernah masuk critical section
  (`cs_runs = 0`, `irqres_lock_ok = 0` → panic). Penanda sekarang
  `g_poll_started`, terpisah dari nilai waktu.
- **Race pada dump diagnostik** (ditemukan CI saat N7.5e.2, bukan regresi
  ISR): `input_irq_count` dan `input_irq_eoi` dibaca terpisah, sehingga satu
  IRQ1 yang masuk di antara keduanya membuat laporan tampak kehilangan EOI
  (`IRQ=1063 tetapi EOI=1064`). Perintah `irq` sekarang mengambil satu
  snapshot di dalam `irq_save`/`irq_restore`; handler dan urutan EOI tidak
  berubah.
- Ambang storm, algoritma deteksi, struktur registry, API klaim, dispatcher,
  EOI, routing, dan urutan aktivasi IRQ1 tidak berubah.

## N7.5f — work queue kernel generik

Queue FIFO statis 64 entri. Produsen boleh ISR, konsumen hanya konteks kernel
normal, callback tidak pernah dijalankan di dalam critical section.

### Unit test host

```
ok  380 lulus, 0 gagal (work queue)
```

| Uji | Isi |
|---|---|
| WK01 inisialisasi | queue kosong, seluruh statistik nol, `get_stats(NULL)` aman |
| WK02 enqueue | entri diterima, `pending=1`, `scheduled=1`, `high_watermark=1` |
| WK03 FIFO | tiga entri dieksekusi berurutan 1,2,3 |
| WK04 kapasitas | 64 entri diterima, `high_watermark=64` |
| WK05 overflow | entri ke-65 ditolak, 64 entri lama utuh dan tereksekusi tepat sekali |
| WK06 callback NULL | ditolak, `rejected_invalid=1`, queue tetap kosong |
| WK07 budget | 0 / 1 / 8 / 100: tidak pernah melebihi budget, sisa tetap tertunda |
| WK08 reentrant | callback A menjadwalkan C → urutan `A → B → C` |
| worker rekursif | `kwork_run()` dari callback ditolak, state worker utuh, kerja berikutnya tetap jalan |
| WK09 konteks | konteks interrupt dan IF=0 ditolak; kerja tetap tertunda lalu dieksekusi setelah konteks normal |
| WK10 flag | setiap critical section memulihkan nilai yang ia simpan (save/restore berpasangan) |
| WK11 snapshot | `scheduled == executed + pending` tetap berlaku saat snapshot diambil DARI DALAM callback |
| WK14 high watermark | 0 → 10 → 64, tidak turun saat drain |
| WK15 burst | 100 percobaan → 64 diterima, 36 ditolak; 64 tereksekusi berurutan |
| WK16 beban | 80 produksi/80 eksekusi, `pending=0`; overload 200 → 136 ditolak tercatat |
| budget vs self-scheduling | callback yang menjadwalkan diri tetap dibatasi budget, sisanya tertunda |

### CI

Seluruh matriks lulus: 14 suite host (total 2276 assert), boot positif,
`-cpu max`, headless, BootInfo rusak, `ud/gp/pf/vmm-unmap/nx-exec/ro-write`,
`no-ps2`, timer trace, `tcal`, `after-timer`, `apic-none`, `apic-mmio`,
`pat-nonuc`, input QMP, fallback IRQ1, konflik, sesi QMP konflik, rebuild.

### Boot normal

```
-- kwork --
  kwork_capacity = 64
  kwork_budget = 8
  kwork_scheduled = 0
  kwork_executed = 0
  kwork_pending = 0
  kwork_high_watermark = 0
  kwork_rejected_full = 0
  kwork_rejected_invalid = 0
  kwork_in_interrupt = 0
```

Queue siap sebelum produsen mana pun, dan belum ada callback yang berjalan
sebelum loop utama.

### Handoff ISR → worker (sesi QMP)

```
  kwork_scheduled = 1
  kwork_executed = 1
  kwork_pending = 0
  kwork_high_watermark = 1
  kwork_in_interrupt = 0
  kwork_demo_scheduled = 1
  kwork_demo_sched_tick = 300
  kwork_demo_runs = 1
  kwork_demo_in_interrupt = 0
  kwork_demo_if = 1
  kwork_demo_run_tick = 300
```

ISR timer menjadwalkan pada tick 300, callback berjalan pada tick yang sama
tetapi setelah ISR keluar: `in_interrupt = 0`, `IF = 1`, dan hanya satu kali.
Timer tetap melayani 100 Hz dan EOI tetap seimbang; sesi yang sama mencatat
1074 interrupt / 1074 EOI untuk 534 tombol, queue input 1070, 0 dibuang.

### Catatan N7.5f

- Konteks interrupt dideteksi dengan kedalaman `interrupt_dispatch()`
  (`irq_in_interrupt_context()`), bukan dari IF. Exception tidak diubah.
- `kwork_run()` menolak IF=0 sebagai pagar tambahan meski IF=0 bukan bukti
  konteks interrupt.
- N7.7.6.4.2: `kwork_run()` juga menolak konteks task (`task_current_id() !=
  0`); worker hanya milik bootstrap/normal context.
- Worker dipanggil setiap iterasi loop idle dengan budget 8; tidak ada `hlt`
  di loop, jadi tidak ada pekerjaan yang tertahan saat CPU tidur.
- `scheduled` menghitung entri yang diterima; percobaan yang ditolak tercatat
  di `rejected_full`/`rejected_invalid`.

## N7.5f.1 — pengerasan work queue

Tiga temuan review N7.5f, tanpa perubahan arsitektur.

### A. Shim IF pada host test

Shim lama hanya menghitung pemanggilan; flags-nya sintetis. Sekarang:

```
save:    flags = IF saat ini; IF = 0; depth++
restore: IF = flags & 1;      depth--
```

`kwork_test_if_enabled()` mengembalikan IF simulasi, sehingga `kwork_run()`
benar-benar melihat keadaan IF. Yang diuji:

- IF awal 1 → setelah setiap jalur (schedule sukses, queue penuh, callback
  NULL, queue kosong, worker berjalan) kembali 1;
- IF awal 0 → tetap 0, dan `kwork_run()` ditolak tanpa mengubah state;
- save/restore bersarang: `save(IF=1) → save(IF=0) → restore → IF=0 →
  restore → IF=1`, kedalaman maksimum 2, tanpa underflow;
- setiap pemanggilan berakhir dengan `depth == 0` dan jumlah save == restore.

### B. Jalur kosong

| Kondisi | Sebelum | Sesudah |
|---|---|---|
| `kwork_run()` queue kosong | 3 critical section | **1** |
| `kwork_run(0)` queue berisi | 3 | **1** (tidak mengambil entri) |
| `kwork_run()` queue berisi | 1 + N + 1 | 1 + N + 1 (tidak berubah) |

`worker_active` tidak lagi dibalik ketika tidak ada pekerjaan. `run_calls` tetap
menghitung setiap pemanggilan API, termasuk saat queue kosong.

### C. `kwork_init()` satu kali

Panggilan pertama menginisialisasi; panggilan berikutnya mengembalikan 1 tanpa
menyentuh queue, statistik, atau worker. Diuji:

- 2 pekerjaan dijadwalkan → snapshot → `kwork_init()` → pending dan statistik
  tidak berubah → kedua pekerjaan tetap dieksekusi tepat sekali, berurutan;
- `kwork_init()` saat queue kosong tidak mereset `executed`/`scheduled`;
- `kwork_init()` dari dalam callback mengembalikan 1 dan tidak mengganggu
  pekerjaan berikutnya.

Reset antar-test memakai `kwork_test_reset()` yang hanya ada di build host.

### Hasil

```
380 lulus, 0 gagal (work queue)     ← +74 assert
```

Seluruh suite host lain dan CI tidak berubah. Boot normal, `tcal`, dan sesi QMP
tetap lulus dengan angka yang sama seperti N7.5f.

## N7.6a — loop idle dan HLT

### Unit test host

```
ok  34 lulus, 0 gagal (loop idle)
```

| Uji | Isi |
|---|---|
| tabel keputusan | 16 kombinasi `if_enabled × timer × pending × in_interrupt`; HLT hanya bila keempatnya mengizinkan |
| syarat tunggal | IF=0, timer mati, pekerjaan tertunda, dan konteks interrupt masing-masing melarang HLT |
| statistik | `idle_get_stats(NULL)` aman; `idle_init()` mengosongkan penghitung |

HLT bersifat privileged, jadi eksekusinya tidak diuji di host — diverifikasi di
QEMU (lihat bawah).

### CI

15 suite host (total 2310 assert), seluruh matriks boot dan fault injection
lulus, plus dua sesi QMP keyboard: sesi normal (dengan HLT) dan sesi `tcal`
(tanpa timer, tanpa HLT).

### Boot normal

```
-- idle --
  idle_if_enabled = 1
  idle_timer_running = 1
  idle_work_pending = 0
  idle_in_interrupt = 0
  idle_can_hlt = 1
  idle_hlt_count = 0
  idle_wakeup_count = 0
  idle_poll_fallback_count = 0
  idle_if_invalid_count = 0
```

Syarat HLT terpenuhi, dan belum ada HLT sebelum loop utama berjalan.

### Sesi QMP dengan HLT (timer + keyboard)

```
  idle_hlt_count = 2342
  idle_wakeup_count = 2342
  idle_poll_fallback_count = 0
  idle_if_invalid_count = 0
  idle_tick = 2281
  idle_can_hlt = 1
  input_irq_count = 1084      input_irq_eoi = 1084
  input_queue_pushed = 1080   input_queue_dropped = 0
```

CPU tidur ~2342 kali untuk 2281 tick dan bangun tepat sebanyak itu. Keyboard
tetap menghasilkan 1084 interrupt selama sesi, jadi IRQ1 membangunkan CPU dari
HLT; `idle_if_invalid_count = 0` menunjukkan tidak ada percobaan tidur dengan
IF=0.

### Sesi QMP tanpa timer (`tcal`)

```
  idle_timer_running = 0      idle_if_enabled = 0
  idle_can_hlt = 0            idle_hlt_count = 0
  idle_poll_fallback_count = 27996384
  idle_if_invalid_count = 0
  input_mode = polling
```

Timer gagal → IF=0 → HLT tidak pernah dieksekusi; loop memakai fallback
`pause` dan keyboard tetap berfungsi lewat polling.

### Pemenuhan acceptance criteria

| ID | Bukti |
|---|---|
| A01 tidak busy-wait | `idle_hlt_count = 2342` pada sesi QMP |
| A02 HLT hanya saat IF=1 | `idle_step()` memeriksa IF di critical section; `if_invalid = 0` |
| A03 timer membangunkan | `hlt_count ≈ tick`, `wakeup_count == hlt_count` |
| A04 keyboard membangunkan | 1084 IRQ1 diterima saat CPU tidur; input tetap responsif |
| A05 pending mencegah tidur | tabel keputusan (host) + `idle_work_pending` dicetak sebelum HLT |
| A06 tidak ada lost wakeup | `cli → periksa → sti; hlt` (lihat README); handoff kwork tetap pada tick 300 |
| A07 fallback polling | sesi `tcal`: `input_mode = polling`, 539 tombol terkirim, input berfungsi |
| A08 tanpa wake-up tidak HLT | sesi `tcal`: `hlt_count = 0`, `can_hlt = 0` |
| A09 callback di konteks normal | `kwork_demo_in_interrupt = 0`, `kwork_demo_if = 1` |
| A10 EOI timer | 51 tick / 51 interrupt / 51 EOI pada build trace; `timer_eoi_matches = 1` |
| A11 EOI keyboard | 1084 IRQ / 1084 EOI |
| A12 registry IRQ | `irqres[0]`/`irqres[1]` tidak berubah |
| A13 IF dipertahankan | `irq_save`/`irq_restore` di `idle_step`; `idle_if_invalid_count = 0` |
| A14 regresi | seluruh suite host dan matriks CI lulus |

### Catatan N7.6a

- Satu-satunya `hlt` di kernel ada di `idle_step()`. `sti` di sana adalah
  bagian dari pasangan `sti; hlt`, bukan pembukaan interrupt secara buta.
- `idle_wakeup_count` selalu sama dengan `idle_hlt_count` karena setiap HLT
  berakhir dengan interrupt; kesamaan itu sendiri adalah bukti CPU benar-benar
  bangun, bukan hang.
- Jumlah HLT dapat melebihi jumlah tick: setelah bangun karena keyboard, loop
  dapat tidur lagi sebelum tick berikutnya.

## N7.6b.1 — model task, stack, dan initial context

Task belum dijalankan pada milestone ini: tidak ada scheduler, ready queue,
context switch, yield, atau eksekusi.

### Unit test host

```
ok  5208 lulus, 0 gagal (model task)
```

| Uji | Isi |
|---|---|
| T01 inisialisasi | kapasitas 32, seluruh statistik nol, `task_current_id() == 0` |
| T02 init ulang | `task_init()` kedua tidak menghapus task, statistik dan stack utuh |
| T03 kapasitas | 32 task dibuat, `used = 32` |
| T04 penolakan ke-33 | ditolak, `rejected_no_slot = 1`, stack yang terlanjur dialokasikan dibebaskan |
| T05 ID unik | dua task berbeda punya ID berbeda; slot berbeda pun ID berbeda |
| T06 reuse slot | release lalu create: ID baru berbeda, ID lama tidak valid, canary lama tidak dapat diperiksa |
| T07 default stack | 16384 byte |
| T08 custom stack | 8192 byte sesuai permintaan |
| T09 minimum | `MIN-1` ditolak, `MIN` diterima |
| T10 maksimum | `MAX+1` ditolak, `MAX` diterima |
| T11 entry NULL | ditolak, `rejected_invalid` bertambah |
| T12 context NULL | diterima, `ctx.rdi == 0` |
| T13 nama | disalin ke buffer internal; buffer pemanggil diubah, nama task tidak berubah; nama panjang dipotong ke 15 karakter + NUL |
| T14 alokasi gagal | tidak ada task tersisa, `rejected_alloc = 1`, `live_bytes` tidak berubah |
| T15 alignment | `stack_alloc` dan `stack_top` 16-aligned, `rsp % 16 == 8` |
| T16 canary valid | `task_stack_ok() == 1` |
| T17 canary rusak | korupsi word pertama/kedua terdeteksi, pemulihan mengembalikan 1; ID asing ditolak |
| T18 context | `r15..rbp = 0`, `rip = entry`, `rdi = context`, `rflags = 0x202`, deterministik antar task |
| T19 layout ABI | `[rsp] == 0` (placeholder), `rsp` di dalam area stack, `top - alloc == canary + stack_size` |
| T20 overflow | `0xFFFFFFFF` dan `MAX*2` ditolak sebelum penambahan apa pun |
| T21 konteks ISR | pembuatan task ditolak, jumlah task tidak berubah |
| T22 IF | IF awal 1 dan IF awal 0 sama-sama dipertahankan pada create/stats/info/stack_ok/release |
| T23 pembulatan stack | 4096→4096, 4097→4112, 4100→4112, 16001→16016, 32767→32768, 32768→32768; 32769 dan 4095 ditolak; ukuran efektif selalu kelipatan 16 dan `top - alloc == canary + efektif` |
| T24 generation maksimum | generation 56 bit tidak wrap (MAX-1 → MAX); slot yang dilepas pada MAX dipensiunkan; slot pensiun tidak dipilih lagi, tidak dihidupkan `task_init()`, ID lamanya tetap tidak valid; slot lain tetap dapat dipakai ulang |

### CI

16 suite host, seluruh matriks boot dan fault injection, dua sesi QMP keyboard
(normal dan `tcal`), serta langkah konflik registry.

### Boot normal

```
-- task --
  task_capacity = 32
  task_used = 0
  task_ready = 0
  task_running = 0
  task_stack_default = 16384
  task_stack_min = 4096
  task_stack_max = 32768
  task_retired = 0
  task_created = 0
  task_rejected_invalid = 0
  task_rejected_no_slot = 0
  task_rejected_alloc = 0
  task_stack_bytes = 0
  task_current_id = 0
```

Model task siap sebelum loop, dan belum ada task yang dibuat maupun dijalankan.

### Catatan N7.6b.1

- `task_init()` inisialisasi satu kali; reset antar-test memakai
  `task_test_reset()` yang hanya ada di build host.
- Alokasi heap dilakukan di luar critical section; slot dipublikasikan
  (`UNUSED` → `READY`) setelah seluruh field, canary, dan context siap.
- Generation tidak direset saat release, sehingga ID lama tetap tidak valid.
- Generation 56 bit dan slot yang mencapai maksimum dipensiunkan permanen;
  tidak ada wraparound yang dapat membuat ID lama valid kembali.
- Ukuran stack yang diminta dibulatkan ke atas ke kelipatan 16; TCB dan
  `task_get_info()` melaporkan ukuran efektif.
- Yang **belum** diuji dan memang belum ada: context switch, eksekusi task,
  ready queue, `task_yield`, dan `task_exit`.

## N7.6b.2 — context switch, entry trampoline, task exit

Task benar-benar berjalan di stack-nya sendiri lalu kembali ke bootstrap.
Belum ada scheduler: satu task pada satu waktu, tanpa pemilihan berikutnya.

### Unit test host

```
ok  5208 lulus, 0 gagal (model task)
```

Tambahan untuk milestone ini:

| Uji | Isi |
|---|---|
| C20 konteks ISR | `task_run_once()` ditolak saat `task_test_in_interrupt()` aktif; state tetap READY |
| C21 IF=0 | `task_run_once()` ditolak saat IF=0; state tetap READY |
| T25 reclamation | task TERMINATED → `task_reap()` membebaskan tepat satu kali, `stack_bytes` 0, slot UNUSED, ID lama tidak valid |
| T26 reap berulang | `task_reap()` kedua tidak membebaskan apa pun |
| T27 reuse setelah reap | slot dipakai ulang dengan ID baru |
| T28 canary rusak | reclamation tetap berjalan sekali, `canary_failures` bertambah |

`task_switch` di build host hanya stub: jalur yang lolos validasi tidak
dijalankan di test, sehingga pemanggilan assembly tidak diuji di host.

### Boot QEMU (runtime)

```
-- task --
  task_created = 4          task_exited = 2           task_reaped = 2
  task_canary_failures = 0  task_used = 0             task_stack_bytes = 0
  task_selftest_ran = 1     task_selftest_ok = 1      task_selftest_runs = 2
  task_selftest_ctx_ok = 1  task_selftest_in_task_stack = 1
  task_selftest_boot_intact = 1   task_selftest_canary_ok = 1
  task_selftest_terminated = 1    task_selftest_stack_at_exit = 4112
  task_selftest_reaped = 2  task_selftest_id_changed = 1
  task_selftest_callee_saved = 1
  task_selftest_stack_addr = 0xffffffff88000ff8   (heap, stack task)
  task_selftest_boot_addr  = 0xffffffff800b7cf8   (stack kernel)
```

Dua task 4 KiB dijalankan berurutan; masing-masing masuk trampoline, memanggil
entry (yang memanggil helper C), lalu `task_exit()` dan di-reap bootstrap.

### Pemenuhan acceptance criteria

| ID | Status | Bukti |
|---|---|---|
| C01 callee-saved | PASS | magic r12–r15 di bootstrap selamat melewati dua switch (`callee_saved = 1`) |
| C02 rsp context lama | PASS | switch menyimpan `%rsp` ke `from`; bootstrap melanjutkan eksekusi setelah `task_run_once` |
| C03 context tujuan | PASS | task berjalan dengan rip/rsp/rdi dari context-nya |
| C04 kembali ke titik tepat | PASS | `task_run_once` kembali setelah `task_exit`, dua kali berturut-turut |
| C05 alignment ABI | PASS (struktural) | host test: `rsp % 16 == 8`; runtime: task berjalan normal. Tidak ada probe alignment langsung di runtime |
| C06 stack bootstrap utuh | PASS | `boot_intact = 1` (variabel lokal bootstrap tidak berubah) |
| C07 stack sendiri | PASS | `in_task_stack = 1`, alamat di heap vs stack kernel |
| C08 context pointer | PASS | `ctx_ok = 1` |
| C09 panggil fungsi C | PASS | `task_probe_helper()` dipanggil dari entry |
| C10 entry return → exit | PASS | `terminated = 1`, kontrol kembali ke bootstrap |
| C11 tidak ret ke 0 | PASS | entry tidak pernah di-`ret`; rip = trampoline |
| C12 bukan stack bootstrap | PASS | lihat C07 |
| C13 TERMINATED | PASS | `task_selftest_terminated = 1` |
| C14 kembali ke bootstrap | PASS | `task_run_once` melanjutkan |
| C15 stack belum dibebaskan saat exit | PASS | `stack_at_exit = 4112` (masih teralokasi) |
| C16 cleanup dari bootstrap | PASS | `task_reap()` hanya berjalan saat `task_current_id() == 0` |
| C17 dibebaskan sekali | PASS | `reaped = 2` untuk dua task; host test memverifikasi satu free per task |
| C18 slot reusable, ID baru | PASS | `id_changed = 1` |
| C19 canary rusak aman | PASS (host) | T28: tetap dibebaskan sekali, dihitung di `canary_failures` |
| C20 tolak dari ISR | PASS (host) | jalur penolakan diuji; tidak dapat dipicu dari ISR sungguhan di QEMU |
| C21 tolak IF=0 | PASS (host) | idem |
| C22 task_exit dari bootstrap | PASS (inspeksi) | `task_current_id() == 0` → `kpanic`; tidak diuji runtime (akan menghentikan boot) |
| C23 tanpa double free | PASS | slot menjadi UNUSED sebelum free; host test reap berulang |
| C24 work queue tidak berubah | PASS | CI: handoff kwork tetap pada tick 300 |
| C25 idle loop tetap berfungsi | PASS | CI: HLT/wakeup seimbang pada sesi QMP |

## N7.6b.2.1 — interrupt safety context switch

Urutan switch diubah: `cli` di awal, RFLAGS tujuan dipulihkan tanpa IF
sebelum rsp ditukar, dan `sti; jmp` di akhir. Lihat README untuk urutan
lengkap dan alasannya.

### Boot normal

```
  task_selftest_task_if = 1
  task_selftest_boot_if = 1
  task_switch_count = 28
  task_switch_violations = 0
  task_switch_trampoline_rsp = 0xffffffff88001028   (%16 == 8)
  task_switch_entry_rsp = 0xffffffff88000fe8        (%16 == 8)
```

### Build fault injection

| Build | Hasil |
|---|---|
| `-DWOS_FAULT_SWITCH_WINDOW` | jendela IF=1 dibuka di tengah jalur switch; `task_switch_violations = 2` → detektor benar-benar menangkap interrupt di tengah switch |
| `-DWOS_FAULT_TASK_EXIT_BOOT` | `task_exit()` dari bootstrap → `[PANIC] task_exit dari konteks tidak valid`, exit 65, tanpa BOOTOK |

### Pemenuhan V01–V08

| ID | Status | Bukti |
|---|---|---|
| V01 tidak ada interrupt di tengah pemulihan | PASS | `task_switch_violations = 0` pada 28 switch nyata (4 self-test + 24 demo); detektor dibuktikan bekerja lewat build `WOS_FAULT_SWITCH_WINDOW` |
| V02 interrupt aktif setelah switch | PASS | `task_selftest_task_if = 1` dan `task_selftest_boot_if = 1` |
| V03 alignment di pintu trampoline | PASS | `task_switch_trampoline_rsp` dicatat asm sebelum instruksi apa pun menyentuh stack; nilainya %16 == 8 |
| V04 alignment saat entry memanggil C | PASS | `task_probe_rsp()` mengembalikan rsp di pintu masuk fungsi C; nilainya %16 == 8 |
| V05 bootstrap kembali dengan stack/register benar | PASS | `boot_intact = 1` dan `callee_saved = 1` |
| V06 exit dari bootstrap ditolak | PASS | build `WOS_FAULT_TASK_EXIT_BOOT`: panic yang jelas, exit 65 |
| V07 dua task self-test berjalan dan di-reap | PASS | `runs = 2`, `reaped = 2`, `stack_bytes = 0` |
| V08 work queue dan idle loop | PASS | CI: handoff kwork tetap pada tick 300; HLT/wakeup seimbang di sesi QMP |

### Catatan N7.6b.2.1

- `task_switch_guard` hanya satu word yang dibaca ISR timer; biayanya satu
  load + cabang per tick. Observer ini **timer-only by design**: jendela
  switch berjalan dengan IF=0, jadi IRQ1 tidak dapat melihat guard lebih baik
  daripada timer. V01 dibuktikan lewat build `WOS_FAULT_SWITCH_WINDOW`.
- Bit IF tidak dipulihkan dari context tujuan melainkan dipaksa 1 lewat `sti`
  di akhir; invariannya adalah seluruh context task berjalan dengan IF=1 dan
  switch hanya dari normal context IF=1.
- Satu-satunya `pushq/popfq` terjadi sebelum rsp ditukar, pada stack context
  asal — tidak ada penulisan ke red zone context tujuan.

## N7.6b.3 — scheduler cooperative round-robin

Ready queue statis 32 entri, FIFO; bootstrap menjadi titik koordinasi tunggal.
Task tidak pernah berpindah langsung ke task lain.

### Unit test host

```
ok  5208 lulus, 0 gagal (model task)
```

Tambahan untuk milestone ini:

| Uji | Isi |
|---|---|
| S01 FIFO | tiga task masuk queue, keluar dalam urutan yang sama |
| S02 queue kosong | `rq_pop` mengembalikan 0 tanpa panic |
| S03 queue penuh | 32 task terisi, task ke-33 ditolak, queue tidak berubah |
| S04 tanpa duplikat | task yang sedang RUNNING keluar dari queue; setelah yield hanya masuk satu kali |
| S05 TERMINATED | entri basi dilewati, tidak ada task yang dijalankan |
| S06 reuse slot | slot dipakai ulang tanpa merusak queue |
| S07/S08 urutan | A yield → B, C, A; B yield → C, A, B (FIFO) |
| S10 no-op | yield tanpa task READY lain: sukses, state tetap RUNNING |
| S11 IF=0 | yield ditolak |
| S12 ISR | yield ditolak |

### Boot QEMU

```
[task] A1
[task] B1
[task] C1
[task] A2
[task] B2
[task] C2
[task] A3
[task] B3
[task] C3
```

```
task_created = 7        task_exited = 5           task_reaped = 5
task_queued = 0         task_yields = 9
task_demo_ok = 1        task_demo_slices = 12
task_demo_ran_a = 3     task_demo_ran_b = 3       task_demo_ran_c = 3
task_demo_callee_saved = 1
```

Baris `[task]` berasal dari task yang benar-benar dieksekusi, bukan dari log
yang dicetak manual: setiap task mencetak dari dalam dirinya lalu memanggil
`task_yield()`.

### Pemenuhan S01–S25

| ID | Status | Bukti |
|---|---|---|
| S01 FIFO | PASS | host test urutan pop; runtime A1 B1 C1 A2 … |
| S02 queue kosong | PASS | host: pop 0 tanpa panic; runtime `queued = 0` |
| S03 queue penuh | PASS | host: 32 terisi, ke-33 ditolak |
| S04 tanpa duplikat | PASS | host: flag `queued` + yield tunggal |
| S05 TERMINATED | PASS | host: entri basi dilewati |
| S06 reuse slot | PASS | host: create setelah reap, queue tetap benar |
| S07 dua task bergantian | PASS | host urutan A/B; runtime 3 task |
| S08 tiga task FIFO | PASS | runtime A1 B1 C1 A2 B2 C2 A3 B3 C3 |
| S09 lanjut setelah yield | PASS | runtime A1 → A2 → A3 (task melanjutkan loop yang sama) |
| S10 no-op | PASS | host: yield tanpa READY lain, state tetap RUNNING |
| S11 IF=0 | PASS | host: ditolak |
| S12 ISR | PASS | host: ditolak |
| S13 callee-saved setelah banyak yield | PASS | runtime `task_demo_callee_saved = 1` (12 switch) |
| S14 return → exit | PASS | `task_exited = 5` (2 selftest + 3 demo) |
| S15 terminated tidak dijalankan lagi | PASS | trace demo tidak berulang; entri queue divalidasi |
| S16 bootstrap reap | PASS | `task_reaped = 5`, `queued = 0` |
| S17 stack dibebaskan hanya dari bootstrap | PASS | `task_reap()` menolak saat ada task berjalan; `stack_at_exit = 4112` |
| S18 slot reusable | PASS | runtime `id_changed = 1`; host reuse |
| S19 ID lama tidak valid | PASS | host T06 + `slot_by_id` membandingkan ID penuh |
| S20 work queue | PASS | CI: handoff kwork tetap pada tick 300 |
| S21 idle/HLT | PASS | CI: HLT/wakeup seimbang di sesi QMP |
| S22 timer | PASS | CI: 33–51 tick/EOI konsisten |
| S23 keyboard | PASS | CI: 1084 IRQ / 1084 EOI |
| S24 bootstrap tidak rusak | PASS | `boot_intact = 1` |
| S25 scheduler berhenti tanpa panic | PASS | demo selesai 12 slice, `queued = 0`, BOOTOK |

### Catatan N7.6b.3

- Task dibuat langsung masuk ready queue; bila queue penuh (tidak mungkin
  dengan 32 slot) pembuatan dibatalkan seluruhnya.
- `task_release()` menghapus ID dari queue sebelum membebaskan slot.
- Satu slice per iterasi loop: work queue dan input tetap mendapat giliran, dan
  HLT hanya dipakai ketika tidak ada task siap.

## N7.6b.4 — hardening lifecycle dan queue

### Unit test host

```
ok  5208 lulus, 0 gagal (model task)
```

Lonjakan jumlah assertion berasal dari stress test: 40 siklus × 8 task × 3
putaran, dengan `task_check_invariants()` dipanggil 960 kali.

| Uji baru | Isi |
|---|---|
| H07/H08 create saat aktif | task baru masuk belakang FIFO saat task lain READY |
| H07b create dari task | task RUNNING dapat membuat task; anak antre, induk tetap RUNNING |
| H15 exit posisi FIFO | task di tengah urutan exit tanpa mengganggu task lain di queue |
| H10/H11/H17 batas | queue kosong, satu task, seluruh slot terpakai, semua TERMINATED menunggu reap |
| H13/H21 stress | 40 siklus penuh; heap dan queue kembali konsisten tiap siklus |

### Perubahan dari audit

`rq_pop()` kini menandai task `RUNNING` bersamaan dengan pengeluaran dari
queue. Sebelumnya ada jendela singkat "READY tetapi tidak antre" antara pop dan
`task_run_once()`. Jendela itu tidak berbahaya (single-core, tanpa ISR yang
menyentuh task) tetapi melanggar invariant, sehingga transisinya dibuat atomik.

### Pemenuhan H01–H26

| ID | Status | Bukti |
|---|---|---|
| H01 transisi valid | PASS | jalur tunggal per transisi + `task_check_invariants()` |
| H02 TERMINATED tidak dijalankan | PASS | host: entri basi dilewati; trace demo tidak berulang |
| H03 RUNNING tidak di queue | PASS | invariant kode 13; host setelah `begin_run` |
| H04 READY punya stack/context | PASS | invariant kode 11/12 |
| H05 reuse tidak menghidupkan ID lama | PASS | host T06; `slot_by_id` membandingkan ID penuh |
| H06 slot retired tidak dipakai | PASS | host T24; `task_create` melewati `retired` |
| H07 create saat ada READY | PASS | `test_create_while_ready`, `test_create_from_task` |
| H08 task baru di belakang FIFO | PASS | urutan pop A, B, C |
| H09 gagal tanpa kebocoran | PASS | T14 + queue tidak berubah |
| H10 queue penuh aman | PASS | 32 task, ke-33 ditolak, queue tetap |
| H11 queue kosong aman | PASS | pop 0, `task_reap()` 0, tanpa panic |
| H12 tanpa duplikat/stale | PASS | `test_queue_dedup`, `test_queue_terminated` |
| H13 yield berulang | PASS | stress: 2 putaran yield × 40 siklus |
| H14 yield tanpa task lain | PASS | no-op, state tetap RUNNING |
| H15 exit posisi berbeda | PASS | `test_exit_positions` |
| H16 exit tidak kembali READY | PASS | state TERMINATED; tidak pernah di-enqueue |
| H17 semua selesai → bootstrap | PASS | boot: `queued = 0`, BOOTOK |
| H18 reap hanya dari bootstrap | PASS | `task_reap()` menolak saat `task_current_id() != 0` |
| H19 tanpa double free | PASS | reap kedua = 0; host menghitung free |
| H20 canary sebelum free | PASS | T28: canary rusak tetap dibebaskan sekali, tercatat |
| H21 heap konsisten | PASS | `live_bytes` kembali ke baseline tiap siklus |
| H22 work queue | PASS | CI: handoff kwork tetap tick 300 |
| H23 idle/HLT | PASS | CI: HLT/wakeup seimbang |
| H24 timer & keyboard | PASS | CI: tick/EOI dan 1084 IRQ/EOI |
| H25 fault injection context switch | PASS | build `WOS_FAULT_SWITCH_WINDOW` menangkap pelanggaran |
| H26 berhenti aman tanpa task | PASS | batas: pop 0, reap 0, bootstrap lanjut |

### Catatan N7.6b.4

- Invariant "paling banyak satu task RUNNING" tidak diperiksa checker karena
  test harness memakai beberapa task RUNNING sekaligus; jalur runtime
  menjaganya lewat `g_in_task` dan dispatch yang hanya dari bootstrap.
- Tidak ada perubahan pada allocator kernel; hanya shim host yang kini memakai
  free list agar siklus create/reap berulang realistis.

## N7.6b.4.1 — perbaikan invariant self-test

### Unit test host

```
ok  5208 lulus, 0 gagal (model task)
```

| Uji baru | Isi |
|---|---|
| F01/F02 | `task_run_once()` mengeluarkan task dari queue; invariant checker 0 setelah RUNNING dan setelah TERMINATED |
| F04 | mengeluarkan task dari antrean tidak mengubah urutan FIFO task lain |
| F05/F06 | reap tepat sekali, queue kosong setelah selesai |
| F07 | jalur dispatch normal (`rq_pop` → RUNNING → yield → belakang FIFO) tetap bekerja |
| F08 | slot dipakai ulang, ID lama tetap tidak valid |

### Boot QEMU

```
task_created = 9     task_exited = 7      task_reaped = 7
task_queued = 0      task_invariants = 0  task_switch_count = 34
task_selftest_ok = 1 task_selftest_yield_ok = 1
```

`task_selftest_yield_ok = 1` membuktikan task yang dimulai lewat
`task_run_once()` benar-benar berpindah di `task_yield()` (kembali `READY`
dan antre), lalu dilanjutkan dispatcher tepat setelah yield sampai
`task_exit()`.

### Pemenuhan F01–F08

| ID | Status | Bukti |
|---|---|---|
| F01 tidak antre saat dijalankan | PASS | host: `ready_count == 0` setelah run_once; runtime: task READY setelah yield |
| F02 invariant bersih | PASS | `task_check_invariants() == 0` di host dan `task_invariants = 0` saat boot |
| F03 yield dari task run_once | PASS | `task_selftest_yield_ok = 1` (switch nyata, dilanjutkan dispatch) |
| F04 FIFO task lain | PASS | `test_run_once_fifo`: pop B lalu C setelah A keluar |
| F05 reap sekali | PASS | `task_reap()` = 1 lalu 0 |
| F06 queue kosong | PASS | `ready_count == 0`; boot `task_queued = 0` |
| F07 dispatch normal | PASS | `test_dispatch_path`; demo A1 B1 C1 A2 B2 C2 A3 B3 C3 |
| F08 slot reuse | PASS | ID baru berbeda; `task_get_info(id lama)` = 0 |

## N7.6c.2 — guard callback work queue (diperluas di N7.6c.2.1)

### Unit test host

```
ok  84 lulus, 0 gagal (guard callback)
```

Test ini me-link `task.c` + `kwork.c` sekaligus, jadi `kwork_in_callback()`
yang diuji adalah implementasi sebenarnya dan callback dijalankan oleh
`kwork_run()` yang sebenarnya.

| Uji | Isi |
|---|---|
| G01 accessor | 0 di luar callback, 1 di dalam, 0 lagi setelah `kwork_run()` selesai |
| G02/G03 dispatch ditolak | `task_dispatch()` dari callback = 0; queue, state task, dan `switches` tidak berubah |
| G02/G03 run_once ditolak | `task_run_once(id)` dari callback = 0; task tetap READY dan tetap antre |
| G04 create diizinkan | callback membuat task; task masuk queue dan dijalankan dispatch normal |
| G05 callback biasa | dua callback tanpa operasi task tetap berjalan normal |
| G06/G07 reap ditolak (N7.6c.2.1) | `task_reap()` dari callback = 0; `reaped`, `stack_bytes`, `used`, dan jumlah alokasi heap hidup tidak berubah; slot tetap TERMINATED dengan `stack_alloc`/`stack_top`/`stack_size`/`canary`/context identik; setelah callback `task_reap()` = 1 lalu 0 |

Kontrak yang ditegakkan (bukan konvensi):

| Operasi | Dari callback |
|---|---|
| `task_create()` | boleh |
| `task_dispatch()` | ditolak |
| `task_run_once()` | ditolak |
| `task_yield()` | ditolak |
| `task_exit()` | panic |
| `task_reap()` | ditolak |

### Sensitivitas test

Build pembanding tanpa guard pada `task_reap()` menghasilkan **12 kegagalan**
(`reap_ret = 1`, `stack_bytes` 0x4010 → 0, `live` 1 → 0, slot kembali UNUSED),
jadi test G06/G07 benar-benar menguji guard dan bukan sekadar jalur kebetulan.

### Perubahan perilaku

`task_dispatch()` sekarang tersedia di build host (sebelumnya kernel-only)
supaya guard dapat diuji; ia hanya memanggil `task_run_once()` yang tetap
build-specific.

## N7.6c.3 — integrasi deferred work → task

### Unit test host

```
ok  150 lulus, 0 gagal (deferred work -> task)
```

`tests/test_kwork_task.c` me-link `task.c` + `kwork.c`, jadi callback dijalankan
oleh `kwork_run()` yang sebenarnya. Host tidak menjalankan assembly, sehingga
entry task tidak dieksekusi: yang diuji adalah bookkeeping scheduler. Urutan
eksekusi nyata dibuktikan di QEMU.

| Uji | Isi |
|---|---|
| I01 callback membuat task | `kwork_schedule()` + `kwork_run(1)`; `kwork_in_callback() == 1` di dalam, task READY dan antre, `entry_calls == 0`; setelah callback accessor 0 dan queue kerja kosong |
| I02 dispatch bootstrap | callback sudah selesai sebelum `task_dispatch()`; task menjadi RUNNING, queue 0; setelah exit + reap: `used`/`queued`/`stack_bytes` 0, `reaped` 1, heap live 0, invariant 0 |
| I03 dua task, FIFO + yield | dua task dari satu callback; A yield kembali ke belakang queue sehingga B dijalankan lebih dulu; keduanya exit dan direap, queue kosong |
| I04 8 siklus berulang | `created == reaped == 8`, `stack_bytes` 0, heap live 0, invariant 0 — tidak ada kebocoran |
| I05 tidak ada task aktif di callback | setelah `kwork_run(8)`: `task_current_id() == 0`, `running == 0`, `ready == 2` |

### Bukti runtime QEMU

```
[kwork] deferred: callback mulai
[kwork] deferred: callback selesai, 2 task READY
[task] D1
[task] E1
[task] D2
[task] E2
```

| Field | Nilai | Arti |
|---|---|---|
| `def_callback_in_callback` | 1 | callback benar-benar di dalam worker |
| `def_callback_after_in_callback` | 0 | konteks worker dilepas setelah callback |
| `def_callback_ready_at_end` | 2 | dua task READY saat callback selesai |
| `def_callback_ran_at_end` | 0 | tidak ada task dieksekusi di dalam callback |
| `def_ran_before_callback_done` | 0 | dispatch tidak pernah berjalan sebelum callback selesai |
| `def_slices` | 6 | 2 yield + 1 exit per task, satu slice per dispatch |
| `def_bootstrap_after_dispatch` | 1 | setiap dispatch kembali ke bootstrap (tidak bersarang) |
| `def_reaped` | 2 | keduanya direap bootstrap |
| `def_queued_after` / `def_used_after` | 0 / 0 | ready queue kosong, slot kembali UNUSED |
| `def_stack_bytes_after` | 0 | tidak ada stack tertahan |
| `def_invariants` | 0 | lifecycle + queue konsisten |
| `def_heap_before` / `def_heap_peak` / `def_heap_after` | 0 / 0x2020 / 0 | 2 × 4112 byte saat callback, 0 setelah reclamation |

CI juga memeriksa urutan baris: `[kwork] deferred: callback selesai` harus
berada sebelum `[task] D1`.

Demo dijalankan **setelah** dump boot, sehingga snapshot N7.5f
(`kwork_executed = 0`, `task_created = 9`) tetap sah pada titik cetaknya.

### Total host test

19 suite, 7839 assertion, 0 gagal.

## N7.6c.4 — antrean input untuk task

### Unit test host

```
ok  87 lulus, 0 gagal (antrean input task)
```

`tests/test_task_input.c` me-link `task.c` + `kwork.c`; antrean tap global
milik subsistem task diuji langsung, tanpa shell.

| Uji | Isi |
|---|---|
| P01 polling kosong | `task_poll_input()` = 0 tanpa blocking dan tanpa menulis `out` |
| P02 data event | FIFO; `key`, `ch`, `mods`, `pressed` benar untuk make, break, dan shift |
| P03 tolak dari ISR | `g_in_isr = 1` → 0, `pending` dan `delivered` tidak berubah |
| P04 tolak dari bootstrap | tanpa task aktif → 0; `out` NULL → 0 |
| P05 overflow | 32 event masuk; ke-33 dibuang (`dropped = 1`), FIFO 32 event lama utuh |
| P06 push dari ISR | produsen menerima event meski dipanggil dari konteks interrupt |
| P07 lifecycle + backlog | 4 event di-push **sebelum** task dibuat; task menerima keempatnya, yield, dilanjutkan, exit, direap; `stack_bytes` 0, heap 0, invariant 0 |
| P08 tanpa broadcast | event yang sudah diambil task A tidak dapat diambil task B (antrean global, konsumsi sekali) |

Kepemilikan: satu antrean global, bukan per-task. `task_poll_input()`
mengambil satu event FIFO; setiap event dikonsumsi tepat satu task, dan task
yang lebih dahulu pop yang mendapatkannya. Antrean tidak di-reset saat task
dibuat, jadi task baru mewarisi isi antrean saat itu (hingga 32 event yang
masih tersimpan).

### Bukti runtime QEMU (QMP send-key)

Sesi keyboard yang sama dengan baseline (echo, shift, caps, backspace, tab,
riwayat, buffer penuh, hist) tetap lulus, ditambah:

| Bukti | Nilai |
|---|---|
| Shell tetap berfungsi | `halo dunia`, `AbC`, `CAPS`, `abcyz`, tab → help, riwayat, buffer penuh, hist |
| Event sampai ke task | 20 event untuk `inputtask` + Enter (make + break) |
| Backlog sebelum task dibuat | `stat ... pending=19 dropped=0` dicetak **sebelum** `task_create()`; task lalu menerima 20 event (19 backlog + break Enter yang masuk saat drain) |
| Data event benar | `#1 key=28 ch=i down=1`, `#2 key=28 ch=. down=0`, `#7 key=40 ch=u down=1` |
| IRQ1 | 1124 interrupt / 1124 EOI untuk 559 tombol; queue 1120, dibuang 0 |
| Idle/HLT | 4232 HLT / 4232 wakeup untuk 3557 tick (tidak busy-wait) |
| Reclamation | pemanggilan kedua: `used=0 stack_bytes=0 reaped 9 -> 10` |
| Overflow nyata | sesi panjang: `pending=32 dropped=1039`, shell tetap melayani perintah |
| Fallback polling | sesi `WOS_INPUT_EXPECT=poll` tetap lulus; `inputtask` menolak saat IF=0 |

`ch=.` adalah event break (tombol dilepas). Perintah `inputtask` adalah
demo/diagnostik untuk menguji API input task, bukan mekanisme input utama
kernel; shell tetap konsumen utama lewat `input_get()`.

## N7.7.2 — wait queue dan blocking

### Unit test host

```
ok  268 lulus, 0 gagal (wait queue + blocking)
```

`tests/test_waitq.c` me-link `task.c` + `kwork.c`. Host tidak menjalankan
assembly: stub `task_switch_blocked()` mensimulasikan bootstrap (default:
langsung membangunkan; mode `task_test_set_block_stub(1)` membiarkan BLOCKED
agar test dapat memeriksa state). Karena itu test ini membuktikan
**bookkeeping**, bukan perilaku context switch.

| Uji | Isi |
|---|---|
| W01 lifecycle | zero-init → aktif (serial 1) → re-init (serial 2); `init(NULL)` = 0 |
| W02 init dengan waiter | ditolak, `count`/`serial` tidak berubah |
| W03 pensiun | serial naik tepat ke MAX, init berikutnya memensiunkan permanen; block/wake pada queue pensiun = 0 |
| W04 FIFO | tiga waiter; `wake_one` membangunkan A, lalu B, lalu C |
| W05 block→wake | BLOCKED tidak di ready queue; wake → READY+antre; dispatch → RUNNING |
| W06 wake ganda | wake kedua = 0; wake pada READY = 0; ID basi = 0 |
| W07 wake_all | 4 waiter bangun, queue kosong, invariant 0 |
| W08 pred true | `task_wait_on` = 1 tanpa transisi BLOCKED |
| W09 pred berulang | predikat dievaluasi 3×, dua kali block, lalu return 1 |
| W10 release BLOCKED | unlink, slot UNUSED, queue tetap dapat dipakai |
| W11 konteks | bootstrap/ISR/IF=0/NULL ditolak; wake dari ISR dan IF=0 tetap boleh |
| W12 serial mismatch | jalur korupsi, state tidak berubah |
| W13 rantai rusak | `count` salah dan `head` di luar rentang → korupsi |
| W14 kebocoran | 8 siklus: `created == reaped == 8`, `blocks == 8`, stack 0, heap live 0 |
| W15 batas append | `tail`/`head` queue di luar rentang → korupsi **sebelum** `g_tasks[]` disentuh; task tetap RUNNING, `count` tetap 0 |
| W16 batas unlink | `head` di luar rentang saat `task_release()` → korupsi; slot belum dilepas |
| W17 indeks nol | `tail = 0` dan `head = 0` pada queue non-kosong, serta `count` tidak cocok dengan rantai → korupsi sebelum mutasi; task tetap RUNNING dan queue kembali sehat setelah dipulihkan |

### Bukti runtime QEMU

| Field | Nilai | Arti |
|---|---|---|
| `blk_simple_blocks` / `blk_simple_wakes` / `blk_simple_ran` | 1 / 1 / 1 | block, wake_all, lanjut |
| `blk_simple_if_before` / `blk_simple_if_after` | 1 / 1 | IF aktif sebelum block dan setelah resume |
| `blk_reblock_ran` | 1 | wake pertama dengan predikat false → block lagi |
| `blk_isr_blocks` / `blk_isr_wake_state` / `blk_isr_ran` | 1 / 1 / 1 | wake dari ISR timer, task lanjut |
| `blk_isr_if_after` | 1 | IF aktif setelah wake ISR |
| `blk_blocks_total` | 4 | 1 + 2 + 1 transisi BLOCKED |
| `blk_hlt_during_block` / `blk_hlt_ok` | 1 / 1 | CPU HLT saat semua task BLOCKED |
| `blk_queued_after` / `blk_used_after` / `blk_stack_bytes_after` | 0 / 0 / 0 | tidak ada sisa task/stack |
| `blk_invariants` | 0 | invariant 1–20 |
| `blk_wq_corruption` | 0 | tidak ada pelanggaran wait queue |
| `blk_switch_contract_errors` | 0 | `task_switch_blocked` selalu masuk IF=0 |
| `blk_switch_violations` | 0 | tidak ada interrupt di tengah switch |

### Total host test

20 suite, 8107 assertion, 0 gagal.

## N7.7.3.2 — mutex dan counting semaphore

### Unit test host

```
ok  354 lulus, 0 gagal (mutex + semaphore)
```

`tests/test_sync.c` me-link `sync.c` + `task.c` + `kwork.c`. Host tidak
menjalankan assembly; stub `task_switch_blocked()` mensimulasikan bootstrap
dan `task_test_set_block_stub(1)` membiarkan task BLOCKED agar state dapat
diperiksa. Test ini membuktikan **bookkeeping**, bukan context switch.

| Uji | Isi |
|---|---|
| S01 init mutex | NULL ditolak; re-init bersih boleh; re-init saat dimiliki ditolak tanpa membuang owner |
| S02 try_lock | bebas → 1; self-lock → 0; task lain → 0 dengan owner tetap |
| S03 lock/unlock | happy path; double unlock → 0; non-owner unlock → 0 |
| S04 self-lock | `lock` → 0 tanpa transisi BLOCKED (`blocks` tidak berubah) |
| S05 kontensi | A memegang, B menunggu; unlock membangunkan tepat satu; B mengambil sendiri |
| S06 dua waiter | unlock hanya membangunkan head; waiter kedua tetap BLOCKED |
| S07 konteks | bootstrap, ISR, dan IF=0 ditolak untuk lock/try/unlock |
| S08 callback | `lock` dari callback work queue → 0 |
| S09 init sem | `max == 0`, `initial > max` ditolak; re-init saat ada token ditolak |
| S10 fast path | `try_wait`/`wait` tanpa block; `waits` bertambah |
| S11 overflow | `post` saat penuh → 0, `count` tetap, `overflows` bertambah |
| S12 wait memblokir | BLOCKED + terdaftar; `post` dari bootstrap membangunkan |
| **S13 CE1** | dua waiter, dua `post` sebelum keduanya berjalan → keduanya READY, queue kosong |
| S14 ISR | `post` dari ISR → 1 dan membangunkan; `wait`/`try_wait` dari ISR → 0 |
| S15 queue pensiun | fast path berhasil; jalur blocking → 0 tanpa menautkan waiter |
| S16 audit | owner basi terdeteksi; `count > max` terdeteksi |
| S17 kebocoran | 8 siklus; `created == reaped == 8`, stack 0, heap 0, invariant 0 |
| S18 objek belum init | mutex/semaphore zero-initialized: semua operasi → 0 tanpa panic dan tanpa mutasi; objek tetap dapat di-init setelahnya |
| S19 konteks init | bootstrap → 1; ISR → 0; callback → 0; objek tidak berubah saat ditolak |
| S20 saturasi counter | `contentions`/`posts`/`waits`/`overflows` dan `acquisitions` pada jalur `wos_mutex_lock()` berhenti di `UINT32_MAX`; ownership, `count`, dan nilai balik tidak terpengaruh. Jalur `wos_mutex_try_lock()` **tidak** dicakup (lihat F1) |
| S21 konteks audit | audit dari ISR → `WOS_SYNC_AUDIT_CTX`; dari task/bootstrap → 0 |

### Bukti runtime QEMU

| Field | Nilai | Arti |
|---|---|---|
| `sync_mutex_total` / `sync_mutex_locks` | 12 / 12 | 3 task × 4 increment, tidak ada update hilang |
| `sync_mutex_contention` | 2 | lock benar-benar harus menunggu |
| `sync_sem_consumed` / `sync_sem_left` | 4 / 0 | konservasi token |
| `sync_sem_posts` / `sync_sem_waits` | 4 / 4 | pasangan post/wait seimbang |
| `sync_sem_overflows` | 0 | tidak ada overflow tak terduga |
| `sync_isr_post_state` / `sync_isr_ran` | 1 / 1 | `post` dari ISR timer membangunkan waiter |
| `sync_waiter_blocked` | 1 | waiter sudah BLOCKED sebelum ISR di-arm |
| `sync_hlt_ok` | 1 | minimal satu HLT terjadi selama menunggu (deterministik: ISR di-arm 2 tick ke depan) |
| `sync_mutex_audit` / `sync_sem_audit` / `sync_invariants` | 0 / 0 / 0 | tidak ada pelanggaran |

### tcal

Build `WOS_FAULT_TIMER_CALIB` tidak pernah `sti` (IF=0), sehingga demo sync
tidak dapat berjalan. Demo menandai dirinya `sync_skipped = 1` dan
`sync_ok = 0`; CI meng-assert keduanya, sementara boot normal meng-assert
`sync_skipped = 0` dan `sync_ok = 1`. Dengan begitu "sengaja dilewati" dapat
dibedakan dari "gagal inisialisasi" — kegagalan init pada boot normal tetap
membuat CI gagal lewat `sync_init_ok = 1`.

### Total host test

21 suite, 8461 assertion, 0 gagal.

## N7.7.4.2 — manual-reset event

### Unit test host

```
ok  572 lulus, 0 gagal (mutex + semaphore)
```

| Uji | Isi |
|---|---|
| E01 init | NULL ditolak; re-init bersih boleh; re-init saat signaled ditolak tanpa menghilangkan level |
| E02 belum init | signal/reset/try_wait/wait → 0 tanpa panic dan tanpa mutasi |
| E03 signal sebelum wait | waiter langsung lolos, tanpa transisi BLOCKED |
| E04 wait sebelum signal | BLOCKED + terdaftar; signal membangunkan |
| E05 banyak waiter | satu signal membangunkan tiga waiter; level tetap menyala |
| E06 signal berulang + reset | signal idempoten (`signals = 2`); reset mematikan level; wait memblokir lagi |
| E07 reset lalu wait baru | **host**: panggilan `wait` baru setelah reset memblokir lagi. **QEMU** (`ev_reset_blocks = 2`) yang membuktikan re-block pada waiter yang sudah dibangunkan |
| E08 konteks + ISR | wait/try_wait ditolak dari bootstrap/ISR; signal dari ISR membangunkan |
| E09 queue pensiun | signal tetap menyalakan level; `try_wait` dan `wait` (level menyala) jalan lewat fast path; `wait` saat level 0 gagal jelas |
| E10 release waiter | `task_release` melepas waiter dari rantai, queue konsisten |
| E11 saturasi | `signals`/`resets`/`wakes` berhenti di `UINT32_MAX` |
| E12 audit | objek belum init → 4; sehat 0; ISR → `WOS_SYNC_AUDIT_CTX`; `signaled = 2` → 1; level menyala dengan waiter → 2 |
| E13 kebocoran | 8 siklus signal/wait/reset; stack 0, heap 0, invariant 0 |
| E14 re-init dengan waiter | re-init ditolak; queue, level, counter, dan status BLOCKED tidak berubah; signal berikutnya tetap membangunkan waiter |

### Bukti runtime QEMU

| Field | Nilai | Arti |
|---|---|---|
| `ev_two_blocked` | 1 | dua waiter benar-benar BLOCKED sebelum signal |
| `ev_two_ready` / `ev_two_ran` | 2 / 2 | satu signal membangunkan dan melanjutkan keduanya |
| `ev_waiter_blocked` | 1 | waiter BLOCKED sebelum ISR di-arm |
| `ev_isr_signal_state` / `ev_isr_ran` | 1 / 1 | `signal` dari ISR timer membangunkan waiter |
| `ev_reset_blocks` | 2 | reset sebelum resume memaksa satu re-block nyata |
| `ev_reset_ran` | 1 | signal ulang membebaskan waiter |
| `ev_hlt_ok` | 1 | minimal satu HLT saat menunggu (ISR di-arm 2 tick ke depan) |
| `ev_two_signals` / `ev_two_wakes` | 1 / 2 | counter event **dua-waiter** saja: satu signal, dua waiter dibangunkan |
| `ev_audit` / `ev_invariants` | 0 / 0 | tidak ada pelanggaran |

### Total host test

21 suite, 8679 assertion, 0 gagal.

## N7.7.5.2 — IPC queue non-blocking

### Unit test host

```
ok  266 lulus, 0 gagal (IPC non-blocking)
```

| Uji | Isi |
|---|---|
| P01 init | NULL q/slots; capacity 0, 65, `UINT32_MAX` ditolak; 1 dan 64 diterima |
| P02 zero-init | semua operasi 0, audit 1, tanpa mutasi |
| P03 init transaksional | objek aktif, tx `serial = MAX` → init 0 tanpa mutasi (`slots`, `capacity`, `head`, `count`, serial tidak berubah, tx tidak dipensiunkan); setelah serial dipulihkan re-init berhasil |
| P04 batas serial | pada objek aktif: `MAX-1` → init 1 dan serial naik ke MAX; re-init berikutnya ditolak tanpa memensiunkan |
| P05 FIFO + copy | tiga pesan, urutan dan payload benar; buffer pengirim diubah setelah send tidak memengaruhi queue |
| P06 len | 0 (byte di atas len tidak diubah), 32, 33 ditolak |
| P07 kapasitas 1 | `head == tail` saat kosong dan penuh; kirim kedua ditolak |
| P08 kapasitas 8 | kosong, sebagian (3), penuh (8); `head == tail` hanya saat kosong/penuh |
| P09 wraparound | cap 4: penuh → ambil 2 → isi 2; urutan tetap 12, 13, 20, 21 |
| P10 readiness | aktif/aktif normal; campuran → semua 0 dan audit 1; pensiun/pensiun → `try_*` tetap jalan |
| P11 re-init dengan waiter | waiter pada `rx_wq` dan pada `tx_wq` → init 0, queue dan storage tidak berubah |
| P12 counter | `sent`/`received` konsisten; saturasi tidak mengubah operasi |
| P13 audit | kode 1 (belum siap), 3 (count > cap), 4 (indeks), 5 (penuh tapi head≠tail), 6 (count mismatch), 7 (len slot), `WOS_IPC_AUDIT_CTX` dari ISR |
| P14 ring rusak | head 999 / count 9 / penuh dengan head≠tail → berhenti di panic, bukan akses `g_slots[999]` |
| P15 konservasi | 64 ronde: `sent - received == count`, `count <= capacity`, audit 0 |
| P17 re-init berisi pesan | kedua queue aktif + `count = 2`: init 0 tanpa mutasi (`slots`, capacity, head/tail, counter, serial wait queue tetap); pesan tetap utuh dan urut |
| P16 mixed state | satu queue aktif + satu fresh → init 0 **tanpa mutasi**: `count`, `slots`, `capacity`, `head`, `tail`, `sent`, `received` utuh dan pesan lama masih dapat diterima; kedua arah campuran dan kasus `count == 0` juga ditolak; objek fresh/fresh tetap dapat di-init |

Host hanya membuktikan bookkeeping; tidak ada context switch, ISR, atau HLT
yang diuji di sini.

### Bukti runtime QEMU

| Field | Nilai | Arti |
|---|---|---|
| `ipc_sent` / `ipc_received` | 3 / 3 | producer mengirim tiga, consumer menerima tiga |
| `ipc_order_ok` / `ipc_payload_ok` | 3 / 3 | urutan FIFO dan isi payload benar |
| `ipc_count_left` | 0 | queue terkuras |
| `ipc_queue_sent` / `ipc_queue_received` | 3 / 3 | counter internal konsisten |
| `ipc_audit` / `ipc_invariants` | 0 / 0 | tidak ada pelanggaran |

Tidak ada klaim blocking, HLT, atau integrasi ISR pada tahap ini.

### Total host test

22 suite, 8945 assertion, 0 gagal.

## N7.7.5.3 — IPC blocking send/receive

### Unit test host

```
ok  529 lulus, 0 gagal (IPC non-blocking + blocking)
```

| Uji | Isi |
|---|---|
| B01 sender blok saat penuh | BLOCKED + `tx_wq.count = 1`; receive membebaskan slot → READY; panggilan ulang berhasil |
| B02 receiver blok saat kosong | BLOCKED + `rx_wq.count = 1`; send membangunkan; payload benar |
| B03 dua sender | satu receive membangunkan **tepat satu** (head FIFO); yang kedua tetap BLOCKED sampai receive berikutnya |
| B04 dua receiver | satu send membangunkan tepat satu; pesan hanya dikonsumsi sekali |
| B05 barging | setelah wake, slot diisi pihak lain → sender memeriksa ulang, blokir lagi (`blocks` +2), lalu berhasil |
| B06 argumen tidak sah | NULL q/msg/out, `len = 33` → 0 tanpa transisi BLOCKED dan tanpa menautkan waiter |
| B07 konteks | bootstrap, ISR, dan IF=0 ditolak; tidak ada waiter tercatat |
| B08 objek pensiun | fast path 1, operasi yang perlu menunggu → 0, `tx_wq.count = 0` |
| B09 objek belum init | 0 tanpa panic |
| B10 counter | `waits_tx`/`waits_rx` bertambah saat menunggu; saturasi `UINT32_MAX` tidak mengubah operasi |
| B11 release | `task_release` melepas waiter dari `rx_wq`/`tx_wq`, rantai bersih |
| B12 FIFO + kebocoran | 4 siklus receive-menunggu → send; urutan dan payload benar; stack 0, heap 0 |

**Batas host:** `task_test_set_block_stub(1)` membiarkan task BLOCKED dan
panggilan blocking mengembalikan 0. Host membuktikan bookkeeping (state,
rantai wait queue, urutan wake, counter). Resume context, pemulihan IF, dan
HLT **hanya** dibuktikan di QEMU.

### Bukti runtime QEMU

| Field | Nilai | Arti |
|---|---|---|
| `ipc_rcv_blocked` | 1 | receiver BLOCKED pada queue kosong |
| `ipc_rcv_hlt` | 1 | HLT terjadi saat tidak ada task READY |
| `ipc_rcv_ran` / `ipc_rcv_type_ok` | 1 / 1 | receiver dilanjutkan dan payload benar |
| `ipc_rcv_if_after` | 1 | IF pulih setelah resume |
| `ipc_snd_blocked` | 1 | sender BLOCKED pada queue penuh |
| `ipc_isr_send_state` | 1 | `try_send` **dari ISR** menulis ke slot yang dibebaskan |
| `ipc_snd_reblocked` | 1 | sender memeriksa ulang, menemukan penuh, BLOCKED lagi (`blocks` +2) |
| `ipc_snd_final` | 1 | sender berhasil setelah slot bebas lagi |
| `ipc_snd_if_after` | 1 | IF pulih setelah sender bangun |
| `ipc_blk_fifo_ok` | 1 | urutan 51 → 53 (ISR) → 52 benar |
| `ipc_blk_invariants` / `ipc_blk_audit` | 0 / 0 | tidak ada pelanggaran |

Urutan race dijamin: receiver tetap RUNNING setelah membangunkan sender,
meng-arm ISR, dan baru keluar setelah `wos_ipc_demo_isr_state() != 0` —
sehingga ISR terbukti berjalan **sebelum** sender di-dispatch.

### Total host test

22 suite, 9208 assertion, 0 gagal.

## N7.7.5.4 — keyboard IRQ1 -> IPC

### Unit test host

```
ok  142 lulus, 0 gagal (input -> ipc)
```

| Uji | Isi |
|---|---|
| K01 tanpa attachment | `publish` → 0; queue, `published`, dan `dropped` tidak berubah |
| K02 attach tidak sah | NULL, `slots` NULL, capacity 0/65, queue pensiun, magic asing, **serta** `count > capacity`, `head`/`tail` di luar rentang, relasi modulo salah, penuh dengan `head != tail`, dan `len` slot rusak → 0 tanpa panic |
| K03 attach + payload | attach valid, idempoten, queue kedua ditolak; `type`/`len`/payload utuh |
| K04 copy semantics | sumber diubah setelah publish; isi queue tidak berubah |
| K05 queue penuh | publish → 0, `dropped` naik, pesan lama utuh, FIFO terjaga |
| K06 konteks ISR | `publish` dari ISR berhasil, tidak ada transisi BLOCKED |
| K07 wake | receiver BLOCKED dibangunkan, payload benar, invariant 0 |
| K09 dua receiver | dua waiter BLOCKED, dua publish → keduanya READY, FIFO per waiter |
| K08 saturasi | `published`/`dropped` berhenti di `UINT32_MAX` |
| K10 helper slot | hanya task hidup dihitung; ID basi (setelah reap / generation berbeda) dianggap mati |
| K11 queue pensiun | artifisial: fast path RETIRED tetap menerima pesan, `wake_one` pada queue DEAD no-op, drop dihitung saat penuh |

**Batas host:** IRQ1, EOI, dan context switch tidak dijalankan; host hanya
membuktikan bookkeeping jalur publish.

### Bukti runtime QEMU+OVMF (QMP send-key)

| Assert | Arti |
|---|---|
| `[ipckbd] attached cap=1` | queue terpasang |
| `stat q=1` + `drop>=4` | queue penuh, event dibuang dan dihitung |
| `ready blocked=1`, `ready blocked=2` | konsumen benar-benar BLOCKED sebelum IRQ |
| `ev ... ch=a/b`, make+break | IRQ1 menerbitkan dan membangunkan receiver |
| `[ipckbd#1]` dan `[ipckbd#2]` | dua receiver masing-masing menerima |
| `attached cap=1` tepat satu kali + `sudah terpasang` | attach kedua ditolak, attachment pertama utuh |
| `consumer sudah maksimum` | kapasitas konsumen dihitung dari task hidup |
| urutan `ready blocked=2` < event pertama | receiver tertidur **sebelum** IRQ |
| `input_irq_matches = 1`, `input_overrun = 0` | akuntansi IRQ1/EOI seimbang |

### Total host test

23 suite, 9371 assertion, 0 gagal.

## N7.7.5.6 — stress IPC + lifecycle waiter

### Bukti runtime QEMU+OVMF (T1)

Demo `task_demo_ipc_stress()`: queue kapasitas 2, 2 produsen × 4 pesan
(**8 pesan aplikasi**), 2 konsumen. Kedua produsen terbukti BLOCKED **sebelum**
konsumen dibuat, lalu sisa pesan dialirkan lewat `wake_one` di bawah context
switch nyata.

| Field | Nilai | Arti |
|---|---|---|
| `ipc_stress_blocked` / `ipc_stress_full` | 1 / 1 | kedua produsen BLOCKED saat queue penuh |
| `ipc_stress_sent` / `ipc_stress_received` | 8 / 8 | seluruh pesan aplikasi terkirim dan diterima |
| `ipc_stress_consumers` (`c0`/`c1`) | 2 (4/4) | kedua konsumen berpartisipasi |
| `ipc_stress_fifo_ok` / `dup` / `bad` | 1 / 0 / 0 | FIFO per produsen, tanpa duplikat/pesan rusak |
| `ipc_stress_count_left` | 0 | queue kosong di akhir |
| `ipc_stress_qsent` / `qrecv` | 10 / 10 | 8 pesan aplikasi + 2 token berhenti |
| `ipc_stress_used` / `stack` / `queued` | 0 / 0 / 0 | seluruh task direap, tidak ada yang tertinggal |
| `ipc_stress_invariants` / `audit` | 0 / 0 | tidak ada pelanggaran |

Konservasi pesan aplikasi: `sent == received + count` → 8 == 8 + 0. Dua token
berhenti adalah pesan internal untuk mematikan konsumen, sehingga penghitung
queue berakhir 10/10 tanpa mengubah konservasi 8/8.

Setiap konsumen memanggil `task_yield()` setelah satu pesan agar jadwal demo
deterministik. Tanpa itu satu konsumen dapat menguras kedua slot (terukur
`c0=8, c1=0`). `task_yield()` di sini **bukan** jaminan fairness IPC umum:
scheduler tetap round-robin kooperatif tanpa preemption.

### Koreksi assertion IRQ1 (T2)

`scripts/ipc-kbd-test.sh` kini mencari `ready blocked=2` lalu mewajibkan event
`[ipckbd#1]` dan `[ipckbd#2]` muncul **setelah** baris itu. Kontrol negatif
(log dipotong tepat di penanda, 23 event pra-penanda): cek lama **lolos**
(false positive), cek baru **gagal** untuk kedua konsumen.

### Unit test host (T3/T4)

```
ok  678 lulus, 0 gagal (IPC non-blocking + blocking)
```

| Uji | Isi |
|---|---|
| T3 release waiter tengah | 3 sender BLOCKED pada `tx_wq`; `task_release` waiter tengah → `count` 3 → 2, `head`/`tail` tetap, ID lama tidak valid, sisa waiter FIFO (drain #1 → waiter pertama, drain #2 → waiter terakhir), `sent == received == 3`, tanpa waiter yatim/stack tertinggal |
| T4 wake-one berurutan | 2 sender BLOCKED; tiap `receive` membangunkan tepat satu sesuai FIFO; `waits_tx == 2` dan tidak turun saat wake; tidak ada wake ganda; pesan keluar FIFO tanpa hilang |

**Batas host:** sama seperti B01–B12, `task_test_set_block_stub(1)` membuat
task tetap BLOCKED dan panggilan blocking mengembalikan 0. Yang dibuktikan
hanya bookkeeping/lifecycle. Context switch assembly, pemulihan IF, eksekusi
IRQ, dan HLT **tidak** dibuktikan di host.

### Total host test

23 suite, 9499 assertion, 0 gagal (IPC 678, wait queue 268, model task 5208).

Suite host dijalankan ulang setelah commit `1063a31`; QEMU dan CI penuh
**tidak** dijalankan ulang pada stage ini. Bukti runtime QEMU tetap berasal
dari N7.7.5.6.2 dan milestone sebelumnya yang sudah diterima, dan CI penuh
terakhir yang tercatat adalah 86 ok / exit 0 pada N7.7.5.6.2.

## N7.7.6 — integrasi IPC + sinkronisasi (X01–X03)

### Unit test host

```
ok  190 lulus, 0 gagal (integrasi IPC + mutex/sem/event)
```

| Uji | Isi |
|---|---|
| X01 mutex + IPC | 2 produsen × 3 pesan, queue kapasitas 2. Urutan per pesan: lock → `seq++` → snapshot → unlock → `send`. Pesan ke-3 memblokir; pada titik itu `mutex.owner == 0`, `tx_wq.count == 1`, produsen BLOCKED. Resume mengirim ulang buffer yang sama tanpa lock ulang. Hasil: 6/6, urutan 1-2-3 per produsen, `acquisitions == 6`, `contentions == 0` |
| X02 semaphore bounded buffer | `free` (2/2) + `filled` (0/2), queue kapasitas 2, 2 produsen × 4, 2 konsumen. `wait(free)` → `send` → `post(filled)`; `wait(filled)` → `receive` → `post(free)`. `waits_tx == 0` dan `waits_rx == 0` (slot/pesan sudah dipesan token); konservasi per objek `count = initial + posts - waits`; akhir `free == 2`, `filled == 0`, overflow 0, 8/8 pesan |
| X03 event + IPC | Batch 4, queue kapasitas 4, 1 produsen, 2 konsumen (2 pesan masing-masing), 1 koordinator. Completion counter di bawah mutex; signal hanya saat `completed == 4` (setelah diproses). `signals == 1`, `wakes == 1`, koordinator READY, `wq.count == 0`, `wos_event_wait()` = 1 sebelum reset, dan waiter baru memblokir setelah reset |

**Model host:** `task_test_set_block_stub(1)` membuat panggilan blocking
mengembalikan 0 dan task tetap BLOCKED; test menjalankan ulang body partisipan
setelah wake. X02 memakai driver yang memilih task lewat `task_run_once()`
supaya urutan tidak bergantung pada isi ready queue.

**Precondition X02:** tidak ada ISR yang menulis ke queue ini. ISR memakai
`try_send` dan melewati semaphore, sehingga jaminan "slot sudah dipesan" tidak
berlaku. Token `filled` adalah hint, bukan reservasi pesan.

**Batas host:** bookkeeping state task, urutan operasi, konservasi, dan
invariant wait queue. Context switch assembly, pemulihan IF, eksekusi IRQ, dan
HLT **tidak** dibuktikan di sini. Tidak ada test QEMU baru untuk X01–X03;
bukti runtime tetap dari milestone sebelumnya.

### Total host test

24 suite, 9689 assertion, 0 gagal (integrasi 190).

## N7.7.6.3 — lifecycle task dan stress slot (X04–X05)

### Unit test host

```
ok  946 lulus, 0 gagal (lifecycle task + stress slot)
```

| Uji | Isi |
|---|---|
| X04-A producer exit | 2 pesan terkirim, `task_reap()` ditolak saat ada task RUNNING, TERMINATED terlihat sebelum reap, reap dari bootstrap membebaskan stack, ID lama ditolak, consumer menerima 2 pesan. `sent/received` 2/2 |
| X04-B release BLOCKED | consumer BLOCKED pada `rx_wq` (count 1, head = slot+1) → `task_release` → count 0, head/tail 0, ID invalid, stack 0, tanpa waiter yatim |
| X04-C release READY | wake → READY, `rx_wq.count == 0`, ready queue 1 → `task_release` → ready queue 0, ID invalid, pesan di queue tetap utuh |
| X04-D batas objek | sem count aktif & sem waiter → init 0; mutex owner & owner+waiter → init 0; event signaled & event waiter → init 0; setelah quiesce re-init berhasil dan `serial` +1 |
| X05-A 32 task | 32 ID unik, bitmask slot `0xFFFFFFFF`, `created/used/ready/queued == 32`; task ke-33 gagal (`rejected_no_slot == 1`) tanpa mutasi |
| X05-B block/wake/reap | 32 BLOCKED (`wq.count == 32`), `wake_all == 32`, ready 32; urutan dispatch dibandingkan dengan ID hasil wake (32/32), lalu terminate + reap 32×; `used/queued/stack == 0` |
| X05-C reuse + generation | 32 release saat READY; stale ID (get_info/wake/release) ditolak 32/32; siklus 2: ID berbeda, slot sama, generation naik, `created == 64`, bitmask penuh, release READY bersih |

**Metrik reclamation (host):** `created` 32→64, `reaped` 32, `released` 64,
`used/queued/stack_bytes` 0, live allocation 0, live bytes 0,
`task_waitq_corruption` 0, `task_check_invariants` 0.

**Kontrol negatif:** melewatkan `task_release` pada X04-C memicu **7 FAIL**
(`task_test_queue_count`, `task_get_info`, `used`, `queued`, `stack_bytes`,
live allocation, live bytes). Membalik urutan dispatch dan menggeser
`created` memicu 33 FAIL (32 urutan + 1 counter) — assertion L1/L2 aktif.

### Bukti runtime QEMU+OVMF (X04-A)

Demo `task_demo_lifecycle()`: consumer dibuat lebih dulu dan BLOCKED pada queue
kosong, lalu producer mengirim 2 pesan dan memanggil `task_exit()` **nyata**.
Kontrol kembali ke bootstrap, producer terlihat TERMINATED sebelum `task_reap()`,
dan consumer yang sudah READY menerima kedua pesan lalu berhenti sendiri.

| Field | Nilai | Arti |
|---|---|---|
| `lc_skipped` | 0 | demo berjalan (IF=1) |
| `lc_cons_blocked` | 1 | consumer BLOCKED sebelum producer berjalan |
| `lc_wq_count` | 1 | waiter terdaftar di `rx_wq` |
| `lc_wq_head_ok` | 1 | `head` menunjuk slot waiter yang benar |
| `lc_prod_send_ok` | 1 | dua pesan terkirim |
| `lc_prod_state` | 1 | producer TERMINATED sebelum reap |
| `lc_reaped` | 1 | reap dari bootstrap berhasil |
| `lc_stale` | 1 | ID producer lama tidak valid |
| `lc_msgs` / `lc_bad` | 2 / 0 | consumer menerima dua pesan utuh |
| `lc_qleft` | 0 | queue kosong di akhir |
| `lc_used` / `lc_stack` / `lc_queued` | 0 / 0 / 0 | seluruh resource kembali |
| `lc_invariants` / `lc_audit` | 0 / 0 | tidak ada pelanggaran |
| `lc_ok` | 1 | seluruh pemeriksaan lulus |

tcal: `lc_skipped = 1`, `lc_ok = 0` (demo tidak berjalan tanpa IF=1).

### Batas bukti dan keterbatasan

- Host tidak mengompilasi `task_exit()`; terminasi host memakai
  `task_test_mark_terminated()`. Context switch, pemulihan IF, dan HLT hanya
  dibuktikan demo QEMU.
- "Mutex dengan waiter tanpa owner" tidak reachable lewat API; yang diuji
  adalah owner+waiter.
- Re-init saat task READY masih in-flight tidak dideteksi API (tanggung jawab
  pemanggil); tidak ada assertion yang mengklaim sebaliknya.
- G1/G2/G3 dari audit N7.7.6.2 masih berlaku untuk X02 (urutan pesan per
  produsen, `posts`/`waits` absolut, partisipasi konsumen) dan belum ditutup.

### Total host test

25 suite, 10635 assertion, 0 gagal (lifecycle 946).

## N7.7.6.4.2 — guard konteks task pada work queue

### Unit test host

```
ok  188 lulus, 0 gagal (deferred work -> task)
```

| Uji | Isi |
|---|---|
| M1 konteks task | Task RUNNING menjadwalkan callback lalu memanggil `kwork_run(1)`: return 0, callback tidak jalan, `kwork_in_callback()==0`, pekerjaan tetap pending, task tetap RUNNING (bukan BLOCKED), `executed==0`, `context_rejected==1` |
| Handoff ke bootstrap | Setelah task di-reap, `kwork_run(1)` dari bootstrap = 1, callback jalan, queue kosong, worker kembali idle |
| Regresi konteks | ISR dan IF=0 tetap ditolak tanpa menjalankan callback; pekerjaan tetap dapat dijalankan bootstrap sesudahnya |
| Rekursi | Callback yang memanggil `kwork_run(1)` mendapat 0; callback luar selesai normal |

**Kontrol negatif:** menghapus guard konteks task dari `kwork.c` membuat test
gagal 6 assertion (return 1, callback jalan, pending 0, `executed` 1,
`context_rejected` 0, handoff bootstrap tidak menemukan pekerjaan).

**Batas host:** `test_kwork.exe` hanya menautkan `kwork.c` sehingga
mendefinisikan `task_current_id() == 0` (model bootstrap-only); uji konteks
task yang sebenarnya ada di `test_kwork_task.exe` yang menautkan `task.c` dan
menjalankan task nyata lewat `task_dispatch()`. Host tidak mengeksekusi entry
task, tetapi jalur `kwork_run()` dan state RUNNING identik dengan kernel.

### Total host test

25 suite, 10673 assertion, 0 gagal.

## N7.7.6.4.3.2 — observabilitas depth dispatcher

### Bukti runtime QEMU

| Field | Boot normal | tcal | Arti |
|---|---|---|---|
| `timer_irq_ctx_seen` | 1 | 0 | `irq_in_interrupt_context()` benar di dalam handler timer nyata |

- Flag sticky di `timer_hw.c`, diset sekali di handler bila depth != 0;
  dicetak di luar `#ifdef WOS_TIMER_TRACE`.
- Assertion CI: boot normal `= 1`, tcal `= 0`. tcal valid karena timer gagal
  dikalibrasi dan tidak ada IRQ timer; flag tidak pernah diset.
- Tidak ada perubahan pada EOI, alur timer, scheduler, atau context switch;
  `timer_eoi_matches = 1`, `timer_spurious = 0`, `timer_stray = 0`,
  `timer_bad_frames = 0` tetap berlaku.

### L1 — timer-only observer

`task_switch_guard_observe()` tetap hanya dipanggil dari handler timer.
Jendela `cli … sti` di `task_switch`/`task_switch_blocked` menjaga IF=0,
sehingga IRQ1 tidak menambah kemampuan deteksi. Build fault-injection V01
(`WOS_FAULT_SWITCH_WINDOW`) tetap menjadi bukti bahwa observer mampu
mendeteksi interrupt di tengah switch.

**Batas bukti:** host tidak menjalankan interrupt; field ini hanya dapat
dibuktikan di QEMU. Tidak ada test host baru untuk L2.

## N8.2.2 — fondasi scheduler preemptive (bookkeeping)

### Unit test host

```
ok  148 lulus, 0 gagal (scheduler preemptive: bookkeeping)
```

| Uji | Isi |
|---|---|
| P01 identitas current | `g_current` terpasang saat dispatch kembali; dispatch kedua ditolak |
| P02 dispatch atomik | postcondition W0: identitas + quantum terpasang; `task_run_once` menolak saat ada current |
| P03 ctx_kind | task baru COOP; block dan yield tetap COOP |
| P04 quantum + FIFO | quantum habis → target head, task berjalan masuk tail; plan COOP valid |
| P05 tanpa READY | tidak ada switch, quantum direset, `preempt_skipped_no_ready` naik |
| P06 deadline layanan | target bootstrap, FIFO `b, a` dipertahankan, `service_decisions` naik |
| P07 saturasi | 1000 tick → counter berhenti di ambang, tidak wrap |
| P08 due sticky | `g_preempt_disable` menolak tanpa menghapus `due`; setelah dilepas layanan terjadi |
| P09 FIFO 3 task | urutan `b, c, a` setelah layanan |
| P10 state tidak sah | current TERMINATED → `preempt_bad_state` |
| P11 bootstrap | `g_current == 0` → ditolak, deadline dianggap terlayani |
| P12 IF=1 | prepare menolak, `preempt_bad_context` naik |
| P13 guard run_once | IF=0 ditolak; sudah ada current ditolak |
| P14 target IRQ | plan `kind == IRQ`, `irq_frame_resumes` naik (frame belum diisi) |
| P15 reset akuntansi | dispatch mereset quantum dan deadline layanan |
| P16 regresi lifecycle | reap bersih, invariant 0, tidak ada alokasi tersisa |

**Kontrol negatif** (di luar repo, `build/neg`): (A) menghapus penetapan
`g_current` pada dispatch → **42 gagal**; (B) menonaktifkan cabang layanan
bootstrap → **13 gagal**; (C) tidak memperbarui `g_current` ke task target
saat preemption → **2 gagal**. Assertion baru terbukti aktif.

**Batas bukti:** host tidak menjalankan interrupt atau assembly context
switch. `task_switch()` adalah stub no-op, sehingga task tetap RUNNING setelah
`task_dispatch()`. Preemption dari timer, frame interrupt, pemulihan IF, dan
HLT hanya dibuktikan di QEMU pada milestone berikutnya.

### Total host test

26 suite, 10821 assertion, 0 gagal (preempt 148).

## N8.2.3 — preemption timer nyata (frame interrupt)

### Unit test host

```
ok  178 lulus, 0 gagal (scheduler preemptive: bookkeeping)
```

Tambahan atas N8.2.2:

| Uji | Isi |
|---|---|
| P14 target IRQ | `ctx_kind=IRQ` + `irq_rsp` valid → plan `kind=IRQ`, `to_frame=irq_rsp`, `irq_resume_planned=1`, `irq_frame_resumes=0` (host tidak menjalankan asm) |
| P17 frame nol | `irq_rsp=0` → prepare menolak, rollback queue, `preempt_bad_state=1` |
| P18 batas frame | frame harus di dalam stack, selaras 8 B, menyisakan 160 B; di bawah canary / kurang ruang / tidak selaras / nol ditolak |

**Batas bukti:** host tidak menjalankan `iretq`; `irq_frame_resumes` hanya
dapat bertambah di QEMU.

### Bukti runtime QEMU (boot normal)

| Field | Nilai | Arti |
|---|---|---|
| `pf_a_iters` / `pf_b_iters` | > 0 | kedua task CPU-bound membuat progres |
| `pf_handoffs` | 26 | task benar-benar saling bergantian |
| `pf_switches` | 24 | switch task-to-task yang dieksekusi |
| `pf_resumes` | 26 | frame IRQ yang benar-benar di-`iretq` |
| `pf_service` | 2 | bootstrap benar-benar di-resume oleh deadline |
| `pf_boot_runs` | 4 | iterasi bootstrap (layanan + exit) |
| `pf_used_left` | 0 | tidak ada task tersisa |
| `pf_ok` | 1 | seluruh pemeriksaan lulus |

- `task_switch_violations = 0`, `task_invariants = 0`,
  `timer_eoi_matches = 1`, `timer_spurious = 0`, `timer_stray = 0`.
- TCAL: `pf_skipped = 1`, `pf_ok = 0` (timer tidak aktif).
- V01 (`WOS_FAULT_SWITCH_WINDOW`): `task_switch_violations = 3`, `pf_ok = 1`
  (pelanggaran memang disuntikkan; `pf_clean_ok` mengabaikannya hanya pada
  build tersebut).

### Total host test

26 suite, 10851 assertion, 0 gagal (preempt 178).

## N8.2.4.2 — kontrol preemption dan invariant context

### Unit test host

```
ok  267 lulus, 0 gagal (scheduler preemptive: bookkeeping)
```

Tambahan atas N8.2.3:

| Uji | Isi |
|---|---|
| P19 block bersarang | kedalaman 1/2/3 menolak prepare; unblock bertahap; prepare kembali 1 setelah 0 |
| P20 batas | unblock di 0 → tetap 0 + `preempt_unblock_underflow=1`; block di `UINT32_MAX` → tetap + `preempt_block_overflow=1` |
| P21 enable bootstrap-only | dari task ditolak, dari ISR ditolak, dari bootstrap diterima; `preempt_enable_rejected` |
| P22 enable idempoten | panggilan kedua tidak mereset `service_ticks` |
| P23 transisi COOP | yield dan block membuang `irq_rsp` (0) dan menandai COOP |
| P24 invariant | IRQ tanpa frame / COOP dengan frame sisa / TERMINATED dengan frame hidup → `task_check_invariants()==19` |
| P25 transisi berulang | 3× IRQ→COOP tidak menyisakan pointer basi; invariant 0 setelah reap |

**Batas bukti:** host tidak menjalankan assembly. `preemptions` (hitungan
eksekusi) tetap 0 di host; yang diuji adalah `preempt_decisions` dan invariant
bookkeeping.

### Bukti runtime QEMU (boot normal)

| Field | Nilai | Arti |
|---|---|---|
| `pf_switches` | 26 | keberangkatan task yang dieksekusi (task→task + layanan) |
| `pf_task_switches` | 24 | switch task→task murni (`switches - service`) |
| `pf_service` | 2 | bootstrap benar-benar di-resume layanan |
| `pf_task_ok` / `pf_ok` | 1 / 1 | preemption task-to-task dan seluruh pemeriksaan lulus |

- `task_switch_violations = 0`, `task_invariants = 0`,
  `timer_eoi_matches = 1`.
- TCAL: `pf_skipped = 1`, `pf_ok = 0`.
- V01: `task_switch_violations = 3`, `pf_ok = 1`, `pf_task_ok = 1`
  (block/unblock di jendela fault bekerja).

### Total host test

26 suite, 10940 assertion, 0 gagal (preempt 267).

## N8.2.4.3 — hardening runtime preemption

### Unit test host

```
ok  302 lulus, 0 gagal (scheduler preemptive: bookkeeping)
```

Tambahan atas N8.2.4.2:

| Uji | Isi |
|---|---|
| P26 layanan satu task | satu task RUNNING + deadline → prepare memilih bootstrap, task READY di tail, dispatch mengembalikannya, counter layanan reset |
| P27 ring handoff | urutan terekam, duplikat berurutan dibuang, perekaman berhenti menambah entri |
| P28 canary | canary dirusak via hook → `canary_failures=1` setelah reap (kontrol negatif M1) |

### Bukti runtime QEMU (boot normal)

| Field | Nilai | Arti |
|---|---|---|
| `pf_sentinel_ok` / `pf_sentinel_preempted` | 1 / 1 | 14 GPR utuh melintasi preemption nyata |
| `pf_sentinel_fail_reg` | 0 | tidak ada register gagal |
| `pf_sent_loops` | > 0 | loop sentinel benar-benar berjalan |
| `pf_order_len` / `pf_order_dups` / `pf_order_ok` | 24 / 0 / 1 | urutan berselang-seling tanpa duplikat |
| `pf_order_a` / `pf_order_b` | ID task | identitas dua task CPU-bound |
| `pf_ord0..pf_ord5` | A,B,A,B,A,B | potongan urutan yang diamati |
| `pf_canary` / `pf_canary_ok` | 0 / 1 | canary utuh setelah reap |
| `pf_single_service` / `pf_single_ok` | 1 / 1 | layanan bootstrap satu task |
| `pf_bootstrap_skips` / `pf_bootstrap_skip_ok` | 2 / 1 | preemption dilewati saat bootstrap |
| `pf_yb_ok` / `pf_yb_blocked` / `pf_yb_woken` / `pf_yb_yields` | 1 / 1 / 1 / 3 | yield + block/wake di bawah preemption |

- TCAL: `pf_skipped=1`, `pf_ok=0`.
- V01: `task_switch_violations=3`, `pf_ok=1`, `pf_sentinel_ok=1`,
  `pf_order_ok=1`, `pf_canary=0`.

### Kontrol negatif

| Mutasi | Hasil |
|---|---|
| Tukar `popq %r9/%r10` di `task_irq_resume` | `pf_sentinel_ok=0`, `pf_sentinel_fail_reg=9`, `pf_ok=0` |
| Hilangkan `rq_push` task yang di-preempt | `pf_order_ok=0`, `pf_ok=0` |
| Rusak canary (hook host) | `canary_failures=1` (P28) |

**Catatan:** uji sentinel memverifikasi register **di dalam loop**. Tanpa itu,
swap register bersifat involusi dan jumlah resume genap dapat menyembunyikan
korupsi pada pemeriksaan akhir.

### Total host test

26 suite, 10975 assertion, 0 gagal (preempt 302).

## N8.2 — Preemptive Scheduler (CLOSED)

### Ringkasan suite host

| Suite | Assertion |
|---|---|
| `test_preempt.exe` | **302** |
| 25 suite lain (N1–N7.7) | 10673 |
| **Total** | **26 suite / 10975 assertion, 0 gagal** |

### Cakupan test N8.2

| Area | Host | QEMU |
|---|---|---|
| Identitas `g_current` / W0 | P01–P02, P13 | boot normal |
| `ctx_kind` + invariant | P03, P23–P25 | invariant 0 |
| Quantum + FIFO plan | P04–P05 | urutan runtime |
| Deadline layanan | P06–P09, P15, P26 | `pf_service`, `pf_single_ok` |
| Nested block/unblock | P19–P20 | V01 (block di jendela fault) |
| Enable bootstrap-only | P21–P22 | demo |
| Frame IRQ validasi | P14, P17–P18 | `pf_sentinel_ok` |
| Ring handoff | P27 | `pf_order_ok` |
| Canary | P28 | `pf_canary` |
| Register sentinel | — (butuh asm) | `pf_sentinel_ok` |
| Yield/block/wake | — | `pf_yb_ok` |
| Bootstrap skip | P11 | `pf_bootstrap_skip_ok` |

### Bukti QEMU+OVMF

| Skenario | Hasil |
|---|---|
| Boot normal | exit 33, `BOOTOK` 1×, `pf_ok=1` |
| Register sentinel | `pf_sentinel_ok=1`, `pf_sentinel_fail_reg=0`, `pf_sentinel_preempted=1`, `pf_sent_loops>0` |
| Canary | `pf_canary=0`, `pf_canary_ok=1` |
| Urutan round-robin | `pf_order_len=24`, `pf_order_dups=0`, `pf_order_ok=1`, ID 5888/4609 berselang |
| Layanan satu task | `pf_single_service=1`, `pf_single_ok=1` |
| Bootstrap skip | `pf_bootstrap_skips=2`, `pf_bootstrap_skip_ok=1` |
| Yield/block/wake | `pf_yb_ok=1`, `pf_yb_blocked=1`, `pf_yb_woken=1`, `pf_yb_yields=3` |
| Invarian | `task_switch_violations=0`, `task_invariants=0`, `timer_eoi_matches=1`, `timer_spurious=0`, `timer_stray=0` |
| TCAL | exit 33, `timer_ready=0`, `pf_skipped=1`, `pf_ok=0` |
| V01 | exit 33, `task_switch_violations=3`, `pf_ok=1` |
| QMP keyboard | `input: 14 assert` lulus |
| IPC keyboard | `ipc-kbd: 11 assert` lulus |
| CI penuh | **89 ok, exit 0, 19m02s** |

Catatan bukti: hanya **6 dari 24** ID round-robin dicetak ke serial
(`pf_ord0..pf_ord5`). Dua puluh empat entri penuh diperiksa di dalam kernel
oleh `pf_check_order()`; 18 sisanya tidak tersedia sebagai observasi mentah di
log. Urutan lengkap ditentukan oleh invariant yang diperiksa (hanya dua ID,
tanpa duplikat berurutan).

### Kontrol negatif

| Mutasi | Bukti |
|---|---|
| Tukar `popq %r9/%r10` di `task_irq_resume` | `pf_sentinel_ok=0`, `pf_sentinel_fail_reg=9`, `pf_ok=0` |
| Hilangkan `rq_push` task yang di-preempt | `pf_order_ok=0`, `pf_clean_ok=0`, `pf_ok=0` |
| Rusak canary via `task_test_corrupt_canary` | `canary_failures=1` (P28) |

### Temuan L2/L3/L5/L6/L7

| ID | Status | Alasan |
|---|---|---|
| L2 | Ditunda | Counter asm `incq` wrap di 2⁶⁴; tidak saturasi. Tidak tercapai praktis; perubahan akan menyentuh jalur assembly |
| L3 | Intentional | Switch tertunda dapat dieksekusi epilog IRQ mana pun setelah prepare ditahan; frame lengkap, bukan defect |
| L5 | Intentional | Quantum didekrementasi saat bootstrap; dispatch selalu mereset |
| L6 | Dokumentasi | `task_get_info().context` hanya valid untuk `ctx_kind == COOP` |
| L7 | Ditunda | Batas 16 dispatch `ipckbd`; return layanan mengonsumsi iterasi. Tidak terbukti defect |

### Lingkungan

Seluruh bukti runtime berasal dari **QEMU + OVMF**. Tidak ada klaim validasi
hardware fisik, VMware, atau SMP.

## N8.3.2 — Syscall Foundation (CLOSED)

### Ringkasan suite host

| Suite | Assertion |
|---|---|
| `test_aspace.exe` | **912** |
| `test_process.exe` | **2223** |
| `test_preempt.exe` | **392** |
| `test_syscall.exe` | 272 |
| `test_vmm_root.exe` | 93 |
| `test_vmm_guard.exe` | 37 |
| `test_acpi.exe` | 85 |
| `test_apic.exe` | 467 |
| `test_paging.exe` | 93 |
| `test_pmm.exe` | 562 |
| `test_mmio_plan.exe` | 103 |
| `test_spcr.exe` | 157 |
| 21 suite lain (N1–N8.2) | 9636 |
| **Total** | **33 suite / 15032 assertion, 0 gagal** |

### Cakupan `test_syscall.c`

| Area | Bukti host |
|---|---|
| Layout frame 176 B + seluruh offset | `sizeof`/`offsetof` runtime, 30 assertion |
| Slot IRET rip/cs/rflags/rsp/ss berurutan | selisih `ss-rip == 4*8` |
| Kesamaan penuh dengan `wos_regs_t` (176 B) | 11 offset + ukuran dibandingkan |
| SYS_NOP / GET_TASK_ID / GET_TICKS / YIELD | dispatch langsung, termasuk bootstrap vs task |
| Nomor 4, 32, 9999 | `-ENOSYS` dan hitungan `enosys` |
| Konteks ISR | `-EBUSY` + `from_isr` |
| Frame write-through | hanya `rax` berubah (r15..rbx dan vector..ss dibandingkan) |
| Guard word setelah frame | dua word di luar 176 B tidak tersentuh |
| Counter seimbang / interleaving | `calls`, `in_dispatch`, `max=2` |
| Overflow vs underflow | terpisah: `overflow=1` tidak menaikkan `underflow` |
| IF=1 dan IF=0 | `calls_if1`, `calls_if0`, `if_mismatch=0`, IF dipertahankan |
| Urutan MSR | STAR, LSTAR, FMASK, lalu EFER (direkam mock) |
| NXE dipertahankan | EFER awal 0 maupun NXE=1 |
| Rollback | STAR/FMASK/SCE gagal → `enabled=0`, SCE tidak tertinggal |

Host **tidak** membuktikan instruksi SYSCALL, IRETQ, sanitasi RFLAGS oleh
stub, preservasi register oleh assembly, atau perilaku lima-nilai IRETQ. Itu
hanya dibuktikan di QEMU melalui probe assembly dan demo.

### Bukti QEMU + OVMF

| Skenario | Hasil |
|---|---|
| Boot normal | exit 33, `BOOTOK` 1×, `sys_ok=1` |
| Jumlah panggilan | `sys_calls=143` (10 demo+probe + 64 repeat + 1 jendela + 35 A + 33 B) |
| IF split | `sys_calls_if1=142`, `sys_calls_if0=1` |
| Preservasi 12 GPR | `sys_regs_ok=1`, `sys_regs_changed=0` |
| Restorasi rsp sekali | `sys_rsp_ok=1` |
| Restorasi rsp berulang | `sys_rsp_repeat_bad=0` (64 return, interrupt aktif) |
| Guard di atas frame | `sys_guard_ok=1` (nilai di `frame+176` utuh setelah pop) |
| Isi slot IRET | `sys_frame_ss=16`, `sys_frame_rsp_delta=176` |
| Balapan RAX | `sys_ret_window_ok=1`, `sys_ret_window_ticks=3` |
| Preemption di tengah syscall | `sys_in_dispatch_max=2`, `sys_in_dispatch=0` |
| Counter | `sys_overflow=0`, `sys_underflow=0`, `sys_if_mismatch=0`, `sys_from_isr=0` |
| ENOSYS | `sys_enosys=1`, `sys_enosys_ok=1` |
| Yield | `sys_yield_ret=0` (task), `sys_boot_yield_busy=1` |
| TCAL (IF=0, tanpa timer) | exit 33, `sys_calls=74`, `sys_calls_if0=74`, `sys_calls_if1=0`, `sys_if0_ok=1`, `sys_if_mismatch=0`, `sys_ret_window_ticks=0`, `sys_ok=1` |
| Invarian lama | `pf_ok=1`, `pf_order_a=5888`, `pf_order_b=4609`, `task_invariants=0`, `task_switch_violations=0` |

### Kontrol negatif

| Mutasi | Bukti yang diharapkan |
|---|---|
| `-DWOS_FAULT_SYSCALL_RET_RAX` (slot hasil dirusak) | kernel tetap `BOOTOK`, `sys_nop_ret=0xffffffffdeadbeef`, `sys_ret_window_ok=0`, `sys_ok=0` |
| Dispatcher menulis melewati frame | guard word berubah (host) / `sys_guard_ok=0` (QEMU) |
| Stub tidak memulihkan satu GPR | `sys_regs_changed` bitmask ≠ 0, `sys_regs_ok=0` |
| Slot rsp salah | `sys_rsp_ok=0` / `sys_guard_ok=0` / `sys_rsp_repeat_bad>0` |
| Counter tanpa critical section | test interleaving kehilangan satu increment |

### Koreksi audit N8.3.2.1

Audit N8.3.2 menyatakan bahwa IRETQ pada CPL yang sama di long mode hanya
memulihkan RIP/CS/RFLAGS, bahwa frame 160 byte cukup, dan bahwa "IRETQ dari
context C biasa berhasil". Ketiganya **salah** dan sudah dikoreksi:

- IRETQ long mode memulihkan lima nilai (RIP, CS, RFLAGS, RSP, SS); frame
  160 byte membuat dua nilai terakhir diambil dari stack pemanggil.
- Return `popfq` + `jmp` memiliki balapan RAX yang nyata (bukan teoretis):
  `rsp = F+136` saat membaca `F+112`, sehingga frame IRQ di `F-24..F+136`
  menimpa slot hasil. Perbaikannya adalah IRETQ, yang menghapus jendela itu.
- Return sekarang memakai IRETQ dengan frame 176 byte; tidak ada lagi deviasi
  dari kontrak arsitektural.

### Lingkungan

Seluruh bukti runtime berasal dari **QEMU + OVMF**. Tidak ada klaim validasi
hardware fisik, VMware, ring 3, atau SMP.

## N8.3.3.2 — Gerbang integritas frame (CLOSED)

### Cakupan host tambahan (`test_syscall.c`, 118 -> 212 assertion)

| Area | Bukti host |
|---|---|
| Frame standar sah | `make_frame()` mengisi vector 0x80, cs 0x08, ss 0x10, rsp = &frame+176, rflags bit 1 |
| Vector salah | `-EINVAL`, `bad_frame=1`, handler tidak dipanggil |
| CS salah (0x10) | `-EINVAL`, `bad_frame=1`, cs dipulihkan |
| SS salah (0x08) | `-EINVAL`, `bad_frame=1`, ss dipulihkan |
| RSP salah (−8, +8, 0) | `-EINVAL` tiga kali, `bad_frame=3`, rsp dipulihkan |
| RFLAGS bit 1 hilang | `-EINVAL`, `bad_frame=1`, bit 1 dipulihkan |
| Saldo akuntansi | setiap tolak: `calls+1`, `in_dispatch=0`, `underflow=0`, `overflow=0` |
| Frame yang diperbaiki | panggilan berikutnya lolos validasi (kelas cs/ss/rsp/rflags) |
| Vector tidak dipulihkan | frame tetap ditolak setelah repair (perilaku yang diharapkan) |
| Semua nomor 0–3 dengan frame sah | hasil benar, `bad_frame=0` |
| Write-through | pada frame sah hanya `rax` berubah (rsp/ss/vector/error utuh) |

### Bukti QEMU + OVMF

| Skenario | Hasil |
|---|---|
| Boot normal | exit 33, `BOOTOK`, `sys_bad_frame=0`, `sys_calls=143`, `sys_ok=1` |
| TCAL | exit 33, `sys_bad_frame=0`, `sys_calls=74`, `sys_ok=1` |
| `WOS_FAULT_SYSCALL_BAD_FRAME` | exit 33, `BOOTOK`, `sys_bad_frame=1`, `sys_bad_frame_ok=1`, `sys_bad_frame_after_ok=1`, `sys_rsp_repeat_bad=0` |
| `WOS_FAULT_SYSCALL_BAD_RIP` | exit 65, `#GP` `rip=0x0000800000000000`, tanpa `BOOTOK` |

### Kontrol negatif

| Mutasi | Bukti yang diharapkan |
|---|---|
| rsp+ss dirusak sebelum validasi | ditolak `-EINVAL`, `bad_frame+1`, kernel tetap `BOOTOK` (return aman) |
| rip non-kanonik | `#GP` saat IRETQ -> panic (exit 65), bukan normalisasi diam-diam |
| rsp/ss tidak dipulihkan (hipotetis) | tidak diuji runtime: backstop stub menutupinya; lihat batas bukti |

### Batas bukti

Host test tidak mengeksekusi assembly, sehingga tidak membuktikan bahwa
`IRETQ` memakai nilai hasil repair. Itu dibuktikan di QEMU oleh build
`WOS_FAULT_SYSCALL_BAD_FRAME` yang kembali normal meski frame masuk rusak.
Kelas `rip` dibuktikan fail closed lewat panic terkontrol. Korupsi yang
disuntikkan **setelah** dispatcher kembali (antara `ret` dan `IRETQ`) tidak
diuji runtime; backstop stub diverifikasi lewat inspeksi dan oleh
`sys_rsp_ok` / `sys_guard_ok` / `sys_rsp_repeat_bad` yang tetap bersih.

## N8.3.3.3 — SYS_TASK_QUERY & ABI argumen (CLOSED)

### Cakupan host tambahan (`test_syscall.c`, 212 -> 241 assertion)

| Area | Bukti host |
|---|---|
| Registrasi nomor 4 | `WOS_SYS_TASK_QUERY == 4`, `WOS_TASKQ_FIELDS == 3` |
| Field state | RUNNING dan READY mengembalikan nilai enum yang benar |
| Field stack bytes | 16384 dan 4096 sesuai task |
| Field generation | `id >> 8` untuk generation 0x1234 |
| Pemilih tidak dikenal | `WOS_TASKQ_FIELDS` dan 9999 -> `-EINVAL` |
| ID 0 | `-EINVAL` |
| Slot kosong / di luar batas | `-EINVAL` |
| ID retired | `-EINVAL` setelah task dihapus |
| Slot dipakai ulang | ID generation lama `-EINVAL`, ID baru berhasil |
| Saldo akuntansi | `bad_frame=0`, `in_dispatch=0`, `underflow=0`, `enosys=0` |
| Nomor 5 | `-ENOSYS`, `enosys=1` |
| Nomor 0–3 | tidak berubah |

Tabel task palsu (`sys_test_task_info`) meniru `slot_by_id()`: menolak ID 0,
slot ≥ `WOS_TASK_MAX`, slot yang tidak ada, dan ID yang tidak cocok persis.

### Bukti QEMU + OVMF

| Skenario | Hasil |
|---|---|
| Boot normal | exit 33, `BOOTOK`, `sys_ok=1`, `sys_calls=151` |
| ABI enam register | `sys_abi6_ok=1`, `sys_abi6_bad=0` |
| Query lewat jalur assembly | `sys_task_query_ok=1`, `sys_task_query_state=2` (RUNNING) |
| Integritas frame | `sys_bad_frame=0` |
| Preservasi register | `sys_regs_changed=0`, `sys_guard_ok=1` |
| rsp | `sys_rsp_repeat_bad=0`, `sys_in_dispatch=0` |
| TCAL | exit 33, `sys_calls=75`, `sys_calls_if0=75`, `sys_abi6_ok=1`, `sys_task_query_ok=1`, `sys_ok=1` |
| Invarian N8.2 | `pf_ok=1`, `task_invariants=0`, `task_switch_violations=0` |

### Kontrol negatif

| Mutasi | Bukti yang diharapkan |
|---|---|
| `-DWOS_FAULT_SYSCALL_ABI_SWAP` (stub mendorong `%r8` ke slot `r10`) | `sys_abi6_ok=0`, `sys_abi6_bad=8` (bit 3) |
| rsp+ss dirusak (N8.3.3.2) | `sys_bad_frame=1`, kernel tetap `BOOTOK` |
| rip non-kanonik (N8.3.3.2) | `#GP` -> panic, exit 65 |

Kontrol negatif ini menyentuh **assembly**, bukan struct C, sehingga
membuktikan uji ABI benar-benar sensitif terhadap jalur entry.

### Pemisahan bukti

| Klaim | Sumber bukti |
|---|---|
| Register bertahan melewati entry assembly | QEMU (`syscall_probe_abi6`) |
| Dispatcher menerima nilai yang diharapkan | QEMU (rekaman di dalam dispatcher) |
| Handler menafsirkan RDI/RSI | host (struct) + QEMU (query nyata) |

### Batas bukti

Query task READY, ID retired, dan slot dipakai ulang hanya dibuktikan di
host: demo tidak dapat menjamin kondisi scheduler tersebut pada saat
tertentu. Tidak ada klaim snapshot atomik lintas-field atau lintas-panggilan.

## N8.3.3.4 — Jangkauan hasil & kontrol negatif (CLOSED)

### Cakupan host tambahan (`test_syscall.c`, 241 -> 272 assertion)

| Area | Bukti host |
|---|---|
| Klasifikasi 0 / 1 / INT64_MAX | `wos_syscall_is_ok` = 1 |
| INT64_MAX + 1 | `wos_syscall_is_ok` = 0 (bit 63) |
| -1, -EINVAL, -EBUSY, INT64_MIN | `wos_syscall_is_ok` = 0 |
| Dekode errno | `wos_syscall_errno(-e) == e` untuk 1..4 |
| INT64_MIN | errno = 2^63 tanpa negasi bertanda |
| Guard tick ber-bit-63 | `SYS_GET_TICKS` -> `-EINVAL`, bukan potongan |
| Guard ID ber-bit-63 | `SYS_GET_TASK_ID` -> `-EINVAL` |
| Batas atas sah | tick `INT64_MAX` dikembalikan apa adanya |
| Tick 0 | sukses, `is_ok` = 1 |
| `SYS_YIELD` | hanya 0 atau `-EBUSY` |
| Generation 56 bit maksimum | query tetap sukses (`< 2^63`) |

### Bukti QEMU + OVMF

| Skenario | Hasil |
|---|---|
| Boot normal | exit 33, `sys_ok=1`, `sys_calls=151`, `sys_from_isr=0`, `sys_from_isr_delta=0`, `sys_isr_ret=0`, `sys_bad_frame=0` |
| TCAL | exit 33, `sys_ok=1`, `sys_from_isr_ok=1`, `sys_calls=75` |
| `WOS_FAULT_SYSCALL_FROM_ISR` | exit 33, `BOOTOK`, `sys_from_isr=1`, `sys_from_isr_delta=1`, `sys_isr_ret=18446744073709551612` (-EBUSY), `sys_from_isr_ok=1`, `sys_in_dispatch=0`, `sys_calls=152`, `sys_ok=1` |
| `..._FROM_ISR + ..._ISR_BYPASS + ..._BAD_FRAME + ..._NO_FRAME_GATE` | exit 33, `sys_from_isr_ok=0`, `sys_isr_ret=0`, `sys_bad_frame_ok=0`, `sys_bad_frame=0` |
| `WOS_FAULT_SYSCALL_BAD_FRAME` (N8.3.3.2) | exit 33, `sys_bad_frame=1`, `sys_rsp_repeat_bad=0` |
| `WOS_FAULT_SYSCALL_BAD_RIP` (N8.3.3.2) | exit 65, `#GP`, tanpa `BOOTOK` |

### Kontrol negatif & sensitivitas

| Kontrol | Bukti bahwa uji bergigi |
|---|---|
| Penolakan ISR | build `..._ISR_BYPASS` -> `sys_isr_ret=0`, `sys_from_isr_ok=0` |
| Gerbang frame | build `..._NO_FRAME_GATE` -> `sys_bad_frame=0`, `sys_bad_frame_ok=0` |
| ABI argumen (N8.3.3.3) | `..._ABI_SWAP` -> `sys_abi6_bad=8`, `sys_abi6_ok=0` |
| Hasil rusak (N8.3.2.1) | `..._RET_RAX` -> `sys_ret_window_ok=0` |

Build bypass tetap `BOOTOK`: yang gagal adalah assertion, bukan kernel. Untuk
frame, hal itu terjadi karena backstop stub memulihkan rsp/ss — jadi
sensitivitas gerbang dibuktikan lewat `sys_bad_frame`, bukan lewat crash.

### Pemisahan bukti

| Klaim | Sumber |
|---|---|
| Klasifikasi RAX & kebijakan konversi | host |
| Penolakan ISR pada jalur assembly | QEMU (injeksi di handler timer) |
| Perbaikan frame rusak sebelum IRETQ | QEMU (N8.3.3.2) |
| Nilai batas `INT64_MAX` dari handler nyata | **tidak diklaim**; hanya guard + helper yang diuji |

## N8.4.2.2 — Process table & lifecycle (CLOSED)

### Cakupan `test_process.c` (271 assertion)

| Area | Bukti host |
|---|---|
| Layout snapshot | `sizeof == 40`, offset pid/state/status/flags/aspace/kstack dipin |
| Awal | seluruh slot `NONE`, invariant 0 |
| Pembuatan | PID == task ID, ACTIVE, status 0, aspace/kstack 0 |
| Banyak process | 3 process ACTIVE, tanpa PID ganda |
| Alokasi gagal | tidak ada record ACTIVE tertinggal |
| Slot habis | 33rd create gagal, jumlah record tidak bertambah |
| Query | ACTIVE / EXITING / DEAD, NULL out, PID 0, slot kosong, slot > max, PID basi |
| Exit | `process_exit(42)` -> TERMINATED + EXITING, status 42 bertahan melewati reap |
| Exit langsung | status default 0, tetap EXITING |
| Release | READY, BLOCKED (unlink wait queue), TERMINATED, RUNNING ditolak |
| Reap | EXITING -> DEAD, record tetap terbaca |
| Exactly-once | reap kedua tidak memanggil teardown lagi |
| Slot reuse | A dilepas, B memakai slot sama dengan generation baru, PID A ditolak |

### Kontrol negatif (host)

| Kontrol | Bukti |
|---|---|
| Lookup slot pada teardown | slot sudah berisi PID B saat teardown A; assertion "B tidak berubah" bergigi |
| Double teardown | mark kedua pada slot DEAD tidak memindahkan resource apa pun |
| PID/generation mismatch | PID lama ditolak, PID baru diterima |
| Hook exit hilang | tabel process dikosongkan saat task hidup -> `task_check_invariants() != 0` |

### Bukti QEMU + OVMF

| Skenario | Hasil |
|---|---|
| Boot normal | exit 33, `BOOTOK`, `proc_ok=1`, `proc_status=42` |
| Pembuatan/reklamasi | `proc_created=46`, `proc_dead=46`, `proc_teardown=46` |
| Exit atomik | `proc_exiting=43` (task yang benar-benar menjalankan `task_exit`) |
| Teardown | `proc_teardown_unsupported=0` |
| PID basi | `proc_rejected_query>=1` |
| Invarian | `task_invariants=0`, `task_switch_violations=0`, `pf_ok=1` |
| Syscall | `sys_ok=1`, `sys_calls=151` (tidak berubah) |

### Pemisahan bukti

Host membuktikan kebijakan tabel, snapshot, dan invarian. QEMU membuktikan
transisi `RUNNING → TERMINATED → EXITING → DEAD` yang sesungguhnya lewat
`task_exit()` dan context switch assembly, serta reklamasi slot nyata.
`task_exit()` tidak dikompilasi di host, sehingga transisi itu tidak dapat
dibuktikan di sana.

### Batas

Tidak ada address space, kernel stack, cleanup IPC/sync otomatis, syscall
baru, atau perubahan ABI. `proc_teardown_unsupported` di-assert 0 karena
resource tersebut memang belum dialokasikan.

## N8.4.2.3 — Exit status & state machine (CLOSED)

### Cakupan host tambahan (271 -> 616 assertion)

| Area | Bukti host |
|---|---|
| Nilai status | `0`, `1`, `-1`, `INT32_MIN`, `INT32_MAX` persis di EXITING dan DEAD |
| Status ACTIVE | nilai tertunda ditulis langsung ke record -> query melaporkan 0 |
| Transisi | NONE->ACTIVE, ACTIVE->EXITING, EXITING->DEAD, READY->DEAD, BLOCKED->DEAD |
| Pelepasan ganda | `task_release` kedua ditolak, record DEAD identik |
| Pelepasan tanpa eksekusi | status 0, tidak berpura-pura `task_exit` |
| Stress | 20 siklus create/exit/reap dengan status -10..9, tanpa record hidup tersisa |
| Generation | slot dipakai ulang 5x, generation naik monoton, PID lama basi |

### Kontrol negatif (host, build terpisah)

| Varian | Cacat yang disuntikkan | Assertion yang gagal |
|---|---|---|
| `WOS_FAULT_PROC_NO_EXIT_HOOK` | `ACTIVE -> EXITING` dilewati | `task_check_invariants() == 0` (I4) |
| `WOS_FAULT_PROC_CLEAR_STATUS` | status dihapus saat transisi DEAD | `pi.exit_status == vals[i]` |
| `WOS_FAULT_PROC_CORRUPT_STATUS` | status dirusak saat disimpan | nilai `0x5a5a5a70` muncul |
| `WOS_FAULT_PROC_STALE_PID` | PID/generation tidak dicocokkan | `process_get_info(stale, &pi) == 0` |
| `WOS_FAULT_PROC_NO_RELEASE_STATE` | transisi pelepasan dilewati | `WOS_PROC_DEAD` (I5) |

Setiap varian dibangun terpisah dan CI memeriksa bahwa kegagalannya berasal
dari assertion yang memang menjadi tanggung jawabnya.

### Bukti QEMU + OVMF

| Skenario | Hasil |
|---|---|
| Boot normal | exit 33, `proc_ok=1`, `proc_status=42`, `proc_default_status=0`, `proc_release_status=0` |
| Reklamasi | `proc_created=47`, `proc_dead=47`, `proc_teardown=47`, `proc_teardown_unsupported=0` |
| Pembuatan | `proc_rejected_create=0` |
| Invarian | `task_invariants=0`, `pf_ok=1`, `sys_ok=1` |
| `WOS_FAULT_PROC_NO_EXIT_HOOK` | exit 33, `proc_ok=0`, `proc_exiting=0` |

### Pemisahan bukti

Host membuktikan kebijakan status, transisi, dan invarian memakai simulasi
`task_test_mark_terminated` (bukan `task_switch.S`). QEMU membuktikan jalur
`task_exit()` yang sesungguhnya untuk ketiga kelas keluar: `process_exit(42)`,
`task_exit()` langsung (status 0), dan pelepasan READY (status 0).

## N8.4.2.4 — Diagnostics & penutupan (CLOSED)

### Cakupan host tambahan (616 -> 689 assertion)

| Area | Bukti host |
|---|---|
| Hitung per-state | snapshot: 3 ACTIVE, lalu 1 ACTIVE + 1 EXITING + 1 DEAD |
| Cap snapshot | `cap=2` membatasi baris, hitungan tetap lengkap |
| `released_before_exit` | jalur exit tidak menambah; pelepasan READY menambah |
| `rejected_transition` | `RUNNING -> DEAD` dan `DEAD -> EXITING` ditolak dan dihitung |
| Masking status di snapshot | status tertunda pada ACTIVE tercetak 0, EXITING memuat nilai asli |
| Isi baris | PID cocok dengan record, flags/aspace/kstack 0 |

### Matriks kontrol negatif

| Varian | Cacat | Tanda kegagalan |
|---|---|---|
| `NO_EXIT_HOOK` | `ACTIVE -> EXITING` dilewati | `task_check_invariants() == 0` |
| `CLEAR_STATUS` | status dihapus saat DEAD | `pi.exit_status == vals[i]` |
| `CORRUPT_STATUS` | status dirusak saat disimpan | `0x5a5a5a70` |
| `STALE_PID` | PID/generation tidak dicocokkan | `process_get_info(stale, &pi) == 0` |
| `NO_RELEASE_STATE` | transisi pelepasan dilewati | `WOS_PROC_DEAD` |
| `BAD_STATE` | state di luar enum | `0x1d` (invarian 29) |
| `DUP_PID` | PID tidak menempel pada slot | `0x1e` (invarian 30) |
| `BAD_FLAGS` | flag kepemilikan tanpa resource | `0x1c` (invarian 28 / I10) |
| `BAD_TEARDOWN` | snapshot mengaku punya resource | `st.teardown_unsupported == 0` |
| `NO_EXIT_HOOK` (QEMU) | hook hilang di kernel | `proc_ok=0`, `proc_exiting=0` |

### Bukti QEMU + OVMF

| Skenario | Hasil |
|---|---|
| Boot normal | exit 33, `proc_ok=1`, `proc_active_now=0`, `proc_exiting_now=0`, `proc_dead_now>=1` |
| Counter | `proc_created=47`, `proc_dead=47`, `proc_released_before_exit=3`, `proc_teardown=47` |
| Penolakan | `proc_rejected_query=1`, `proc_rejected_create=0`, `proc_rejected_transition=0` |
| Dump | `proc_rows=4`, baris berisi `proc_row_state=3` (DEAD) dengan PID dan status |
| Invarian | `task_invariants=0`, `pf_ok=1`, `sys_ok=1` |

### Pemisahan bukti

Host membuktikan counter, snapshot, dan invarian memakai simulasi
`task_test_mark_terminated`. QEMU membuktikan counter dan dump pada jalur
`task_exit()` yang sesungguhnya. `I11` (teardown hanya dari snapshot) tidak
dapat diperiksa runtime karena snapshot adalah variabel stack; ia dijaga
oleh kontrol negatif, bukan oleh assertion runtime.

## N8.4.3.2 — Pemetaan berakar (CLOSED)

### Cakupan `test_vmm_root.c` (93 assertion)

| Area | Bukti host |
|---|---|
| Petakan ke root asing | sukses, 3 halaman tabel dibuat, walk mengembalikan PA+flags benar |
| Root lain tidak tersentuh | snapshot `memcmp` root ketiga identik setelah pemetaan |
| Sensitivitas | memetakan ke root itu MEMANG mengubahnya -> assertion tidak hampa |
| Isolasi dua root | VA milik A tidak terlihat di B dan sebaliknya |
| Root tidak sah | 0 dan tidak selaras ditolak |
| Ketidakselarasan | `va+8`, `pa+8` ditolak |
| VA tidak kanonik | `0x0000800000000000` ditolak, `0xFFFF800000000000` diterima |
| Flags | tanpa `P` ditolak, `PTE_US` ditolak |
| Konflik | pemetaan kedua pada VA sama ditolak tanpa menimpa |
| Rollback alokasi | gagal di level 1/2/3 -> entri PML4[2] kosong, tidak ada halaman bocor |
| Unmap | entri hilang, tidak ada halaman dibebaskan, unmap kedua = 0 |
| Banyak halaman | halaman kedua/ketiga tidak mengalokasikan tabel baru |

### Batas bukti host

Host tidak memiliki CR3 maupun TLB: "root aktif" disimulasikan sebagai root
ketiga yang harus tetap identik, dan "alamat fisik" adalah alamat di arena
statis (simulasi identity map). Perilaku perangkat keras dibuktikan di QEMU.

### Bukti QEMU + OVMF

| Skenario | Hasil |
|---|---|
| Root kedua dibangun | `vmm_root_demo_ok=1` |
| Walk root kedua | `vmm_root_demo_pa_ok=1` |
| Halaman tabel | `vmm_root_demo_tables=3` |
| CR3 & root aktif | tidak berubah (diperiksa di dalam demo) |
| Boot | `BOOTOK`, exit 33, `heap_table_pages=1` tidak berubah |

Demo ini dibangun terpisah (`-DWOS_DEMO_VMM_ROOT`). Boot normal tidak
memuatnya agar waktu boot tetap identik dengan baseline: sesi keyboard QMP
mengirim tombol dengan jeda tetap, sehingga tambahan pekerjaan saat boot
dapat membuat tombol terantre sebelum shell siap.

## N8.4.3.3 — Address space create/destroy (CLOSED)

### Cakupan `test_aspace.c` (725 assertion)

| Area | Bukti host |
|---|---|
| Pembuatan | root baru selaras, bukan root kernel, `PML4[0]`/`PML4[511]` identik, `PML4[1]` kosong, 509 entri privat kosong, tanpa `PTE_US` |
| Banyak address space | 3 root berbeda, entri bersama sama |
| Kegagalan alokasi | `create` = 0, objek di-reset, tidak ada halaman bocor |
| Isolasi | petakan ke A; B dan root kernel identik (`memcmp`), walk masing-masing benar |
| Penghancuran | root+3 tabel kembali ke arena, halaman data tetap terpakai, subtree bersama tetap terpakai |
| Penolakan | root kernel, root aktif, penghancuran ganda, objek nol/tidak selaras, klaim `permanent` palsu |
| Malformed | entri tidak selaras dan `PML4[1]` terisi -> destroy = 0 tanpa membebaskan apa pun |
| Banyak tabel | 7 halaman tabel privat dibebaskan, 4 halaman data tetap |
| Stress | 32 siklus create+map+destroy, hitungan halaman kembali ke baseline |
| Kontrol negatif | membebaskan halaman data manual menurunkan hitungan (assertion tidak hampa); subtree bersama tetap hidup dan masih dipakai root lain |

### Batas bukti host

Host tidak memiliki CR3/TLB: alokator dan root kernel disuntikkan lewat
`aspace_test_init`, dan "alamat fisik" adalah alamat arena statis. Perilaku
perangkat keras dan akuntansi PMM nyata dibuktikan di QEMU.

### Bukti QEMU + OVMF

| Skenario | Hasil |
|---|---|
| Address space kedua | `aspace_demo_ok=1` |
| Tabel privat | `aspace_demo_private_tables=4`, `aspace_demo_map_tables=3` |
| Akuntansi PMM | `aspace_demo_pmm_ok=1` (kembali ke baseline) |
| Siklus | `aspace_created=1`, `aspace_destroyed=1`, `aspace_tables_freed=4`, `aspace_rejected=0` |
| Boot | `BOOTOK`, exit 33 |

Demo dibangun terpisah (`-DWOS_DEMO_ASPACE`) agar boot normal tetap identik
dengan baseline.

### Perbaikan flake

Jendela pengukuran HLT pada demo `BLOCKED` diubah: `idle_step()` dijalankan
lebih dulu, bukan sebagai syarat loop. Sebelumnya, bila wake ISR kebetulan
sudah terjadi sebelum jendela dibuka, `idle_step()` tidak pernah dipanggil
dan CPU tidak pernah diberi kesempatan HLT. Assertion tidak dilemahkan:
`hlt_count` tetap harus naik.

## N8.4.3.4.2 — Root address space pada context/plan (CLOSED)

### Cakupan host (`test_preempt.c`, 302 -> 353 assertion)

| Area | Bukti host |
|---|---|
| Layout context | `offsetof(cr3) == 80`, `sizeof == 88`, offset rsp/rip/rflags/rdi tetap |
| Layout plan | `save_frame`=0, `to_ctx`=8, `to_frame`=16, `kind`=24, `to_cr3`=32 |
| Context awal | `info.context.cr3 == task_kernel_root()` dan bukan 0 |
| Plan COOP | `to_cr3 == to_ctx->cr3` |
| Plan IRQ | `to_cr3 == context task tujuan` (bukan task yang diinterupsi) |
| Layanan bootstrap | `to_cr3 == root kernel`, berbeda dari root task yang di-preempt |
| Root 0 | plan ditolak, `g_current` tidak berubah, task target kembali ke queue |
| `task_init` tanpa root | mengembalikan 0 |

### Kontrol negatif

| Kontrol | Bukti |
|---|---|
| Offset salah | `offsetof`/`sizeof` di-assert; field di tempat lain langsung gagal |
| Context valid dengan cr3 0 | `task_init()` menolak, jadi context tidak pernah terbentuk |
| `to_cr3` dari task yang diinterupsi | task diberi root berbeda; assertion membandingkan dengan root **tujuan** |
| Layanan bootstrap memakai root task | task diberi root sintetis berbeda; plan tetap memakai root kernel |
| `to_cr3` COOP menyimpang dari `to_ctx->cr3` | dibandingkan langsung |

### Batas bukti host

Host tidak mengeksekusi `mov %cr3` dan tidak memiliki TLB. Yang diuji hanya
plumbing field dan kebijakan pengisian. Perpindahan CR3 sesungguhnya baru
dibuktikan di QEMU pada N8.4.3.4.3.

### Bukti QEMU + OVMF

| Skenario | Hasil |
|---|---|
| Boot normal | exit 33, `BOOTOK`, `task_root_ok=1` |
| Regresi | `task_invariants=0`, `blk_hlt_ok=1`, `pf_ok=1`, `sys_ok=1`, `proc_ok=1` |

Perilaku runtime tidak berubah karena CR3 tidak pernah ditulis.

## N8.4.3.4.3 — Perpindahan CR3 (CLOSED)

### Cakupan host (`test_preempt.c`, 353 -> 378 assertion)

| Area | Bukti host |
|---|---|
| Pengikatan | `task_set_aspace_root` menerima root sah pada task READY |
| Penolakan | root 0, root tidak selaras, id tidak sah, dan task RUNNING ditolak |
| Plan COOP | `to_cr3` = root task **tujuan**, bukan task yang berjalan |
| Layanan bootstrap | `to_cr3` = root kernel meski task punya root lain |

Host tidak mengeksekusi `mov %reg, %cr3`; yang diuji hanya kebijakan.

### Bukti QEMU (`-DWOS_DEMO_CR3`)

| Metrik | Nilai |
|---|---|
| `cr3_demo_ok` | 1 |
| `cr3_roots_distinct` | 1 |
| `cr3_coop_seen` / `cr3_coop_bad` | 6 / 0 |
| `cr3_pre_seen` / `cr3_pre_bad` | 8540 / 0 |
| `cr3_preempts` | 6 |
| `cr3_back_ok` | 1 |
| Boot | `BOOTOK`, exit 33 |

Jalur yang dibuktikan: bootstrap → task, task → bootstrap (yield), task
exit → bootstrap, preemption timer antar dua root berbeda, dan kembali ke
root kernel. Setiap observasi membaca CR3 **dan** halaman privat yang hanya
ada di address space task tersebut.

### Batas

Tidak ada lifecycle guard `aspace_destroy`, pengikatan oleh process, user
mapping, ring 3, PCID/PGE, atau FPU/SSE.

## N8.4.3.4.4 — Registry & lifecycle guard (CLOSED)

### Cakupan host (`test_aspace.c`, 725 -> 801 assertion)

| Area | Bukti host |
|---|---|
| Siklus registry | create `FREE→LIVE`, destroy `→FREE`, generation naik, slot dipakai ulang |
| Handle basi | generation lama ditolak setelah slot dipakai ulang |
| Alias | salinan handle ditolak pada destroy kedua, tidak ada double free |
| Handle tidak sah | slot `NONE`, di luar jangkauan, dan NULL ditolak |
| Kernel | handle kernel valid, `root_of` = root kernel, destroy ditolak |
| Referensi task | destroy ditolak selama root dipegang, berhasil setelah dilepas |
| Referensi process | idem untuk sisi process |
| CR3 aktif | destroy ditolak, berhasil setelah tidak aktif |
| Tanpa pemindai | destroy ditolak (tidak dapat membuktikan apa pun) |
| Klaim teardown | `LIVE→RETIRED`, handle eksternal ditolak, hanya `free_retired` yang membebaskan |
| Salinan record | `free_retired` kedua ditolak |
| Pra-bebas gagal | tidak membebaskan, slot dibiarkan `RETIRED`, dihitung |
| Rollback | subtree rusak → destroy 0, handle kembali `LIVE`, generation tetap |
| Isolasi | destroy A tidak menyentuh tabel privat B maupun halaman data |
| Stress | 32 siklus, arena kembali ke baseline |
| Registry penuh | create ke-34 ditolak |

### Bukti QEMU (`-DWOS_DEMO_CR3` fase 3)

| Metrik | Nilai |
|---|---|
| `cr3_guard_blocked` | 1 (destroy ditolak saat task memegang root) |
| `cr3_guard_ok` | 1 (destroy berhasil setelah reap) |
| `cr3_pmm_ok` | 1 (PMM kembali ke baseline) |
| Demo lain | `cr3_demo_ok=1`, `cr3_preempts=6`, `cr3_back_ok=1` |

### Batas

Host memakai pemindai referensi palsu; pemindai nyata
(`task_root_in_use`/`process_root_in_use`) diuji di suite masing-masing dan
di QEMU. Belum ada pengikatan address space oleh process.

## N8.4.3.4 — CR3 switching & guard (CLOSED)

| Sub | Commit | Bukti utama |
|---|---|---|
| .4.2 | `a333f5c` | host: offset/size context & plan, root kernel di semua context |
| .4.3 | `acd2ba7` | QEMU: `cr3_demo_ok=1`, `cr3_preempts=6`, `cr3_coop_seen=6`, `cr3_back_ok=1` |
| .4.4 | `aa9cb79` | host: registry 801 assertion; QEMU: `cr3_guard_blocked=1`, `cr3_guard_ok=1`, `cr3_pmm_ok=1` |

**Final:** 30 suite / 12 906 assertion / 0 gagal; CI 106 ok, exit 0.
Seluruh bukti runtime berasal dari QEMU + OVMF; tidak ada validasi perangkat
keras atau VMware.

## N8.4.3.5.2 — Metadata kepemilikan (CLOSED)

Setiap test mematok **kode error** yang diharapkan, bukan sekadar `!= 0`,
sehingga membuktikan cabang yang dimaksud benar-benar dieksekusi.

| Area | Kode | Bukti host |
|---|---|---|
| Slot baru | — | `owner_pid == 0`, `state == LIVE`, generation sesuai handle |
| Slot FREE | — | `root == 0` dan `owner == 0` setelah destroy |
| Handle kernel | — | tidak pernah menjadi slot registry |
| Baseline tanpa binding | 0 | `task_check_invariants() == 0` |
| O8 owner | 38 | slot `FREE` dengan owner ≠ 0 |
| O8 root | 38 | slot `FREE` dengan root ≠ 0 |
| O7 | 39 | root kernel dengan owner process |
| O2 | 40 | `LIVE` tanpa owner yang direferensikan record |
| O3 | 41 | `RETIRED` yang masih direferensikan record |
| O1 tanpa referensi | 42 | owner tercatat, tidak ada record yang memegang |
| O1 owner salah | 42 | record memegang slot, owner registry lain |
| O4 slot hilang | 34 | handle menunjuk slot registry yang tidak ada |
| O4 generation | 34 | generation record basi pada slot `RETIRED` |
| O5 | 37 | root cache process ≠ registry |
| O6 | 33 | process `DEAD` yang menyimpan handle |

### Negative control

Pemeriksaan dihapus sementara, suite dijalankan ulang, lalu source
dipulihkan:

| Dihapus | Hasil |
|---|---|
| `return 40` (O2) | `test_process` gagal: `== 40` mendapat 37 |
| `return 41` (O3) | `test_process` gagal: `== 41` mendapat 37 |
| pemeriksaan O1 | `test_process` gagal: 2 assertion `== 42` |

O1 semula dipecah dua kondisi (`refs != 1` dan `pid != owner`); menghapus
salah satunya tidak membuat test gagal karena cabang lain menutupinya.
Keduanya digabung menjadi satu kondisi supaya benar-benar load-bearing.

### Batas bukti

Tidak ada test positif untuk "binding yang benar", karena pada tahap ini
setiap `aspace_pml4 != 0` pada process ACTIVE memang pelanggaran I10
(N8.4.2 belum mengalokasikan resource). Test positif baru sah setelah
binding diimplementasikan di N8.4.3.5.4.

## N8.4.3.5.3.2 — Binding milik process (CLOSED)

| Area | Bukti host |
|---|---|
| Binding sukses | record `{slot, gen, root}`, `ctx.cr3` == root, invariants 0 |
| Handle NULL | ditolak |
| Generation basi / slot luar rentang | ditolak |
| Slot RETIRED | ditolak |
| Handle kernel | diterima untuk task unbound, ditolak untuk klaim owner |
| Task ID tidak sah / bukan READY | ditolak |
| Root nol | tidak pernah ditulis ke TCB |
| Task owned dipindah ke AS lain | ditolak (O5) |
| Owner PID salah | `aspace_release_owner` ditolak |
| AS owned dihancurkan | `aspace_destroy` ditolak |
| AS tanpa owner | destroy tetap berjalan |
| Binding gagal | tidak ada task, owner, atau metadata parsial |
| Klaim kedua | ditolak (satu AS satu process) |

### Negative control

| Dihapus | Hasil |
|---|---|
| owner gate di `aspace_destroy` | `test_aspace` gagal (7 assertion) |
| guard O5 di setter | `test_process` gagal (2 assertion) |
| gate klaim `owner_pid == 0` | `test_aspace` 2 gagal, `test_process` 1 gagal |
| rollback record process (`.5.3.2.2`) | `test_process` 44 gagal: record tetap `ACTIVE`, invariant 22, dan slot tidak dapat dipakai ulang |

### Koreksi .5.3.2.2 — rollback kegagalan binding

| Kelas kegagalan | Bukti |
|---|---|
| handle di luar rentang | record `NONE`, invariant 0, slot dipakai ulang |
| generation basi | idem |
| slot `RETIRED` | idem |
| sudah dimiliki process lain | idem; ownership pemilik lama utuh |
| root kernel | idem |
| handle NULL | ditolak sebelum alokasi; tidak ada state yang berubah |

Setiap kasus diuji dalam **satu lifecycle** tanpa `env_reset()`: setelah
kegagalan, `task_create()` biasa harus berhasil pada slot yang sama, lalu
task tersebut di-exit dan di-reap. Counter `rejected_bind` = 5,
`rejected_no_slot` = 0.

### Batas bukti

Host hanya membuktikan kebijakan dan metadata. Tidak ada `mov %cr3` di host;
perpindahan CR3 tetap dibuktikan di QEMU (`cr3_demo`), dan demo tersebut masih
memakai task unbound sampai migrasi di N8.4.3.5.4.

## N8.4.3.5.4.2 — Transfer kepemilikan & reklamasi (CLOSED)

| Area | Bukti host |
|---|---|
| Siklus terikat penuh | create → bind → exit → reap → `FREE`, generation naik, arena baseline |
| `process_exit` pada task terikat | exit status utuh, EXITING → DEAD, reklamasi tepat sekali |
| Klaim: PID salah / generation basi / root salah / slot luar rentang / PID nol | ditolak, registry tidak berubah |
| Free: PID salah / PID nol / generation basi / double free | ditolak, tidak ada halaman dibebaskan |
| Proteksi referensi | task lain menunjuk root → `RETIRED` dipertahankan; setelah referensi hilang, `aspace_free_retired` berhasil |
| Klaim gagal saat DEAD | metadata process dipertahankan, O1 (42) terlihat |
| 32 siklus berulang | arena baseline setiap siklus, tidak ada slot tertinggal `RETIRED` |

### Negative control

| Dihapus | Hasil |
|---|---|
| owner PID check pada claim | `test_aspace` 5 assertion gagal |
| generation check pada claim | `test_aspace` 5 assertion gagal |
| expected-root check pada claim | `test_aspace` 5 assertion gagal |
| owner PID check pada free | `test_aspace` 5 assertion gagal |
| gate `aspace_slot` di `mark_dead` (kembali ke cache root) | `test_process` gagal: metadata terhapus, slot `0xffffffff` |

### Batas bukti

Host membuktikan bookkeeping, kebijakan, dan akuntansi arena. Perpindahan CR3
dan stack nyata tetap dibuktikan di QEMU; demo CR3 masih memakai task unbound
sampai O9b dan migrasinya di .5.4.3.

## N8.4.3.5.4.2.2 — Bukti QEMU lifecycle terikat (CLOSED)

| Bukti | Nilai |
|---|---|
| `bound_lifecycle_ok` | 1 |
| `bound_cr3_task` vs `bound_cr3_kroot` | berbeda (root privat) |
| `bound_back_ok` | 1 (CR3 kembali ke root kernel) |
| `bound_exit_status` | 42 |
| `bound_proc_dead` | 1 |
| `bound_reg_free` | 1 |
| `bound_gen_after` | `bound_gen_before + 1` |
| `bound_owner_zero` | 1 |
| `bound_pmm_ok` | 1 |

CI menjalankan build `-DWOS_DEMO_BOUND` sebagai langkah terpisah dan
meng-assert seluruh nilai di atas. Demo CR3 unbound (`-DWOS_DEMO_CR3`) tetap
dijalankan dan tidak berubah.

Batas bukti: host test P34–P38 membuktikan bookkeeping dan kebijakan;
langkah QEMU ini membuktikan perpindahan CR3, `process_exit`, perpindahan ke
bootstrap, dan reap nyata pada build yang sama.

## N8.4.3.5.4.3.2 — O9b & migrasi demo CR3 (CLOSED)

| Area | Bukti host |
|---|---|
| Unbound READY | `ctx.cr3 == kernel root`, checker 0 |
| Setter root privat (unbound) | ditolak |
| Setter kernel handle (unbound) | diterima |
| Task terikat | hanya root miliknya (O5) |
| Injeksi root privat (unbound) | error 43 |
| TCB UNUSED / reap | tidak false positive |
| EXITING dan slot reuse | O9b tetap benar |

Negative control: menghapus setter guard -> `test_process` 3 assertion gagal
(termasuk P39) dan `test_preempt` 2 assertion gagal.

QEMU: `cr3_demo_ok = 1`, `cr3_coop_bad = 0`, `cr3_pre_bad = 0`,
`cr3_back_ok = 1`, `cr3_guard_blocked = 1`, `cr3_guard_ok = 1`,
`cr3_pmm_ok = 1`; `bound_lifecycle_ok = 1`.

## N8.4.3.5.4.4 — Negative control ownership & reclamation (CLOSED)

| NC | Bukti host |
|---|---|
| NC1 destroy AS milik process | ditolak, handle valid, owner/root tetap, PMM tetap, lifecycle lanjut dan reklamasi sah |
| NC2 handle salah (slot lain / generation) | ditolak, snapshot registry identik |
| NC3 PID salah / nol | ditolak, ownership tidak berpindah |
| NC4 expected root salah | ditolak, AS tetap LIVE, tidak ada reklamasi |
| NC5 free-retired owner/gen/slot salah | ditolak, slot tetap RETIRED, tidak ada halaman dibebaskan; free sah memulihkan PMM |

Mutation testing (source dipulihkan setelah tiap eksperimen):

| Guard dihapus | Hasil |
|---|---|
| owner gate `aspace_destroy` | `test_process` 16 assertion gagal |
| generation check claim | `test_aspace` 18 assertion gagal |
| owner PID check claim | `test_aspace` 17 assertion gagal |
| expected-root check claim | `test_aspace` 15 assertion gagal |
| owner check free-retired | `test_aspace` 13 assertion gagal |

Batas bukti: NC1–NC5 adalah host test (bookkeeping, registry, arena). Perpindahan
CR3 dan stack nyata dibuktikan di QEMU oleh `cr3_demo` — termasuk
`cr3_guard_blocked = 1` yang memakai pemindai referensi produksi — dan
`bound_demo`. Batasan arsitektur (kernel stack, IPC/sync, ring-3, identity
mapping, satu AS per process) dirangkum di README bagian N8.4.3.

## N8.4.3.6 — Guard shared-slot dan validasi range VMM (CLOSED)

Guard di lapisan VMM (`vmm.c` + `vmm_guard.c`) sebelum tabel disentuh:

- `vmm_slot_forbidden()`: root kernel bebas; root privat `PML4[511]` **selalu**
  ditolak; root privat `PML4[0]` ditolak selama child-table masih shared
  (alamat fisik sama dengan kernel root).
- `vmm_va_range_ok()`: alignment VA, non-zero bytes, overflow VA, kanonik
  kedua endpoint, half yang sama (tidak melintasi canonical hole), dan seluruh
  indeks PML4 yang dilewati.
- `vmm_pa_range_ok()`: alignment dan overflow PA.

| Kasus | Hasil |
|---|---|
| kernel di `PML4[0]`/`PML4[511]` | diterima |
| privat di `PML4[511]` (child cocok atau tidak) | ditolak |
| privat di `PML4[0]` saat shared | ditolak |
| privat di `PML4[0]` setelah privat | diterima |
| range lintas canonical hole / non-kanonik | ditolak tanpa perubahan tabel |
| overflow VA/PA, alignment salah, bytes 0 | ditolak |

Mutation: menghapus hard rule 511 -> 4 assertion gagal; menghapus canonical-half
check -> 1 assertion gagal.

QEMU `high_half_demo` (`-DWOS_DEMO_HIGH`): root privat memetakan `PML4[300]`
(VA `0xFFFF960000000000`), walk mengembalikan PA yang benar, unmap
menghilangkannya, subtree bersama tidak berubah, PMM kembali ke baseline.
Marker: `high_half_demo_ok = 1`, `high_half_idx = 300`, `high_half_map_ok = 1`,
`high_half_unmap_ok = 1`, `high_half_pmm_ok = 1`, `high_half_cleanup_ok = 1`.

Jalur gagal diuji dengan fault injection (`-DWOS_FAULT_HIGH_ROOT`, `_DATA`,
`_MAP`, `_PREUNMAP`, `_UNMAP`): `high_half_demo_ok = 0`,
`high_half_destroy_ok = 1`, `high_half_cleanup_ok = 1`,
`high_half_pmm_ok = 1` — address space tidak tertinggal LIVE, tabel privat
dibebaskan, PMM kembali ke baseline. `PREUNMAP` memastikan unmap tetap
dijalankan walau pemeriksaan sebelum unmap gagal (`unmap_ok = 1`); `UNMAP`
memastikan kegagalan unmap terdeteksi (`unmap_ok = 0`) dan cleanup tetap
membebaskan AS sebelum halaman data.

## N8.4.4.1 — Direct Physical Map (IMPLEMENTATION & TEST)

Akses halaman page table tidak lagi bergantung pada identity mapping
`PML4[0]`. Seluruh API paging publik menerima alamat fisik; dereference lewat
resolver dua fase (`paging_set_resolver`):

1. **Identity resolver** (`vmm_resolver_bootstrap()`) dipasang sebelum
   `vmm_build()`/`vmm_validate()` — selama CR3 loader masih aktif.
2. **Physmap resolver** dipasang di dalam `vmm_switch()` tepat setelah CR3
   berpindah, sebelum pemanggilan API paging berikutnya.

Physmap: `PML4[511]` PDPT[0..7], base `0xFFFFFF8000000000`, 8 GiB, flag
`P|RW|NX`, supervisor. Isi = run PFN dengan `pmm_state != RESERVED` (bitmap
PMM final adalah sumber kebenaran). Head/tail 4 KiB, tengah 2 MiB.

`paging_collect_tables()` mengembalikan alamat fisik (bukan pointer).

### Host test baru

| Area | Suite | Isi |
|---|---|---|
| PMM | `test_pmm` | `pmm_reserve` dua tahap (idempoten, tolak ALLOCATED tanpa mutasi, overflow, pembulatan), `mark_range` overflow-safe, descriptor overflow (`invalid_desc`), `pages` dibulatkan ke atas, invariant counter |
| Paging | `test_paging` | resolver arena PA→pointer host, PA di luar arena gagal, `collect_tables` mengembalikan PA |
| APIC | `test_apic` | MAXPHYADDR 36–52 + malformed (0, 35, 53), MSR tidak tersedia, bit reserved, EN/EXTD 4 kombinasi, 4/5 GiB valid, 64 GiB invalid, 8 GiB ditolak window, override 64-bit |
| ACPI | `test_acpi` | RSDP/XSDT/RSDT di luar window, len melewati window, payload bukan kelipatan entri, fallback XSDT→RSDT, keduanya invalid, override LAPIC 64-bit tidak terpotong |
| MMIO plan | `test_mmio_plan` | batas 1 MiB..8 GiB, alignment, dedupe, kapasitas penuh, LAPIC MSR/MADT/efektif independen, IOAPIC hanya dari MADT |

### QEMU

| Run | Marker |
|---|---|
| normal boot | `cpuid_max_phyaddr = 40`, `cpuid_max_phyaddr_valid = 1`, `mmio_reserved_pages = 2`, `apic_status = ok`, `task_invariants = 0`, `sys_ok = 1` |
| `-DWOS_DEMO_PHYSMAP` | `physmap_demo_ok = 1`, `physmap_struct_ok = 1`, `physmap_flags_ok = 1`, `physmap_count_ok = 1`, `physmap_mmio_ok = 1`, `physmap_priv_ok = 1`, `physmap_pmm_ok = 1`; 4K head di `0x100000`, 2M middle di `0x400000` |
| `-DWOS_FAULT_PIC` | `apic_fallback_pic = 1`, `apic_mmio_failed = 0`, `BOOTOK` |

`physmap_demo` memeriksa: `PML4[0]` dan `PML4[511]` utuh; seluruh entri
physmap ber-flag `P|RW|NX`, tanpa `US/PCD/PWT`, PA = VA − base; setiap halaman
terpetakan non-`RESERVED` dan jumlahnya sama dengan `usable_pages`; halaman low
reserve dan MMIO APIC tidak punya alias WB; root privat nonaktif diakses lewat
resolver physmap (map/walk/collect PA/unmap/destroy, PMM baseline).

## N8.4.4.1 revisi — Targeted fixes R1–R6 (READY FOR AUDIT)

Perbaikan atas temuan audit independen pada commit `8a3894f`:

- **R1 MADT trailing byte**: `madt_parse` menolak sisa byte setelah entri
  terakhir (`off != length`), header entri wajib lengkap, `elen` tidak boleh
  melewati sisa tabel.
- **R2 MADT capacity overflow**: entri LAPIC/IOAPIC/ISO yang melebihi
  kapasitas (8/4/16) menolak seluruh tabel (return 0), tanpa truncation.
- **R3 validasi alamat perangkat**: `madt_device_addr_ok()` memeriksa
  alignment, >= 1 MiB, overflow, identity window, dan overlap dengan RAM
  `WOS_MEM_USABLE`; `madt_filter_devices()` menolak kandidat LAPIC/IOAPIC
  yang overlap RAM tanpa mengarang alamat pengganti; `mmio_plan` memvalidasi
  ulang setiap kandidat dan `main` menolak `apic_pr.phys` yang overlap RAM
  (fallback PIC).
- **R4 SPCR dua tahap**: `console_platform_init` hanya mem-parse dan menyimpan
  kandidat SPCR; COM1 tetap early console; rentang SPCR masuk `mmio_plan`,
  direservasi sebelum `mem_selftest`, baru dipetakan dan diaktifkan setelah
  `vmm_switch` + `vmm_post_check`.
- **R5 UC SPCR**: `console_spcr_activate` memetakan via `vmm_map_mmio()`
  (setelah CR3 final), lalu memverifikasi nyata tiap PTE lewat
  `paging_walk_entry` + `pat_type_from_pte == UC`; gagal = fallback COM1.
- **R6 GAS/interface**: `spcr_parse_table` hanya menerima interface 0x00
  (16550), GAS width 8 / offset 0 / access byte, space 0/1, alamat I/O
  16-bit yang seluruh registernya muat, dan rentang MMIO di dalam identity
  window; halaman dibulatkan keluar (1–2 halaman). `uart_init` menjaga
  batas port/alamat.

### Pengujian revisi

| ID | Bukti |
|---|---|
| T1–T4 | `test_acpi`: trailing byte, kapasitas LAPIC/IOAPIC/ISO (plus batas tepat) |
| T5–T6 | `test_mmio_plan`: IOAPIC/LAPIC overlap RAM usable ditolak; `mmio_range_valid` |
| T7–T9 | `test_spcr`: interface/GAS/port 16-bit ditolak |
| T10–T11 | `test_spcr`: pembulatan halaman & lintas 2 halaman (rencana + reservasi) |
| T12–T13 | `test_spcr`: aktivasi sebelum map UC ditolak; urutan map→verify→uart ditegakkan; fixture integrasi memakai PMM nyata + backend paging palsu |

QEMU seam `-DWOS_TEST_SPCR` (tabel SPCR sintetis di 0xFEDC0000): melewati
parse → plan → reserve (`mmio_reserved_pages = 3`) → CR3 switch → peta UC
nyata via `vmm_map_mmio` → verifikasi PTE UC nyata
(`spcr_state_after_activate = 4`, `spcr_uc_verified = 1`) → UART loopback
palsu gagal → `spcr_active = 0`, `spcr_fallback_com1 = 1`. CI memeriksa
urutan penanda parse < reserve < switch < UC verified.

Keterbatasan: QEMU/OVMF tidak menyediakan SPCR nyata; aktivasi UART SPCR
yang sukses (loopback 0xAE) hanya diuji di host dengan backend UART palsu.
Jalur paging nyata (vmm_map_mmio + walk PTE + PAT) diuji di QEMU seam.

## N8.4.4.1 revisi — ACPI-04 & ACPI-05 (READY FOR AUDIT)

- **ACPI-04 partial IOAPIC topology**: `madt_filter_devices()` menandai
  `ioapic_rejected` bila ada kandidat IOAPIC MADT yang ditolak; kandidat tetap
  dibuang dari daftar. `madt_topology_usable()` mengembalikan 0 untuk topology
  tidak lengkap; `apic_platform_require_complete_topology()` memaksa hasil
  `apic_platform_check()` menjadi `WOS_APIC_BAD_ADDRESS` (phys 0) sehingga
  `apic_platform_init()` keluar ke fallback PIC sebelum menyentuh MMIO.
- **ACPI-05 System I/O vs UC verified**: state `SPCR_FLOW_IO_READY`
  dipisahkan dari `SPCR_FLOW_MAPPED_UC`; `spcr_flow_uc_verified()` hanya 1
  untuk SPCR MMIO yang PTE-nya terverifikasi (state MAPPED_UC/ACTIVE) dan
  selalu 0 untuk System I/O. Diagnostik `spcr_uc_verified` di main memakai
  helper tersebut.

Regression: `test_mmio_plan` (ACPI-04: 1 valid + 1 invalid IOAPIC → rejected,
count 1, topology unusable, APIC dipaksa BAD_ADDRESS; all-valid tetap OK),
`test_spcr` (ACPI-05: System I/O → IO_READY/ACTIVE dengan uc_verified 0,
map/verify calls 0; MMIO tetap verify PTE dan uc_verified 1 hanya setelah
sukses). QEMU seam `-DWOS_TEST_MADT_PARTIAL` (fallback PIC, ioapic_count=0,
mmio_failed=0) dan `-DWOS_TEST_SPCR_IO` (aktif, uc_verified=0).

## Temuan yang ditunda (status N7.7.6)

| ID | Lokasi | Ringkasan | Dampak | Status |
|---|---|---|---|---|
| **F1** | `kernel/src/sync.c:149` | `mutex->acquisitions++` belum saturating; S20 hanya menguji `wos_mutex_lock()`, bukan `wos_mutex_try_lock()` | overflow counter diagnostik; ownership/wake/nilai balik tidak terpengaruh | **Deferred** — patch terpisah; bukan blocker teknis |
| **G1** | `tests/test_integration.c` (X02) | urutan pesan per produsen tidak diassert | regresi urutan tidak terdeteksi di X02 | Terbuka |
| **G2** | X02 | `posts`/`waits` absolut tidak diassert | konservasi hanya diuji lewat persamaan + `count` akhir | Terbuka |
| **G3** | X02 | partisipasi konsumen ditegakkan driver | bukan assertion langsung | Terbuka |

## Keterbatasan yang diketahui (status N1–N7.7.6)

1. **Hanya QEMU + OVMF.** Belum diuji pada VMware UEFI maupun perangkat keras
   fisik. Boot sukses di QEMU tidak membuktikan kompatibilitas hardware.
2. **Identitas 0–8 GiB** dibangun loader dengan 2 MiB pages. Mesin dengan RAM
   besar atau alokasi di atas 8 GiB ditolak dengan pesan fatal, bukan ditangani.
3. **Framebuffer dipetakan `PCD` saja** → dengan PAT default berarti **UC-**
   (bukan UC). Untuk buffer tampilan ini aman. WC memerlukan PAT kustom yang
   belum ada.
4. **Page table loader** sudah tidak dipakai setelah migrasi CR3, tetapi
   **belum dibebaskan**: ditandai `WOS_MEM_LOADER` (reserved) dan belum ada
   jalur reclaim yang terverifikasi. 12 halaman (~48 KiB) tetap tertahan.
5. **Belum ada initrd.** Field `initrd_*` selalu nol, flag tidak diset.
6. **Runtime services tidak dipakai** dan tidak dipetakan. Tidak ada
   `SetVirtualAddressMap`.
7. **Serial**: SPCR dibaca bila tersedia; bila tidak, fallback COM1 `0x3F8`
   dengan uji loopback. UART yang gagal uji loopback dianggap tidak ada dan
   kernel tetap berjalan tanpa serial.
8. **Grid terminal dibatasi 320×100 sel** (statis, belum ada heap). Layar di
   atas 2560×1600 dipotong di pojok kiri atas.
9. **UART MMIO** mengasumsikan register 8-bit stride 1; varian stride 32-bit
   belum didukung.
10. **Font berasal dari GNU Unifont** (GPLv2+ dengan font embedding exception /
    OFL 1.1); lihat README bagian lisensi font.
11. **Reproducibility** terikat pada toolchain dan konfigurasi QEMU yang
    tercatat di atas.
12. **Checksum RSDP dan setiap tabel ACPI divalidasi**, tetapi isi MADT/FADT
    belum dipakai.
13. **Terminal bukan desktop**: tidak ada jendela, compositor, atau window
    manager.
14. **Interrupt global aktif sejak N7.5c.** Dua vektor perangkat di-unmask:
    timer `0x40` dan keyboard `0x31`. PIC `IMR=0xFF`; dari 24 redirection
    entry hanya entry 1 (IRQ1) yang tidak dimask. Vektor lain memakai stub
    stray yang menghitung dan kembali, bukan panic.
15. **IST tidak dipakai**; TSS hanya menyediakan RSP0 untuk transisi ring 0.
16. **Belum ada unwinder**, sehingga dump exception tidak memuat stack trace.
17. **Belum ada dukungan PAT**, sehingga tipe cache hanya dapat dipilih lewat
    `PCD`/`PWT` (WB, WT, UC-, UC); write-combining untuk framebuffer belum
    mungkin.
18. **Keyboard hanya PS/2 lewat i8042.** Perangkat USB-only butuh xHCI + HID.
    Jalur "tanpa controller" hanya diverifikasi lewat build simulasi.
19. **Kursor selalu di akhir baris.** Panah kiri/kanan, Insert/Delete, dan key
    repeat belum ada. Tab hanya melengkapi nama perintah.
20. **Tidak ada input dari serial**; konsol serial tetap keluaran saja.
21. **PMM hanya mengelola sampai 8 GiB** dan hanya `WOS_MEM_USABLE`. RAM di
    atas 8 GiB belum didukung dan tidak diklaim.
22. **Heap hanya satu instance global** berukuran tetap 2 MiB; belum ada
    pertumbuhan dinamis maupun slab untuk alokasi kecil.
23. **Identity mapping 0–8 GiB masih aktif.** Penghapusannya butuh pemetaan
    ulang BootInfo/memmap/ACPI ke higher-half lebih dulu.
24. **SMEP, SMAP, PCID, dan SYSCALL belum diaktifkan.** NX dan `CR0.WP` sudah
    aktif sejak N7.3; SMEP/SMAP butuh pemisahan peta user/kernel (N8).
25. **Hanya xAPIC.** x2APIC dilaporkan `x2apic-belum-didukung` dan memakai
    fallback PIC. MSI/MSI-X belum ada; routing hanya lewat pin I/O APIC.
26. **Local APIC software-disabled** pada N7.5b (`SVR.EN = 0`).
    `lapic_enable()` sudah ada dan diuji, tetapi belum dipanggil.
27. **MMIO APIC dipetakan pada jendela identitas**, bukan VA khusus, supaya
    tidak ada alias dengan cache type berbeda.
28. **IRQ1 aktif**; polling hanya dipakai bila IRQ1 gagal diaktifkan atau
    PS/2 tidak tersedia. Kedua mode tidak pernah berjalan bersamaan.
29. **Tick 100 Hz bukan waktu dinding**: tidak dikoreksi NTP/RTC dan tidak
    menghitung waktu saat interrupt mati. Tidak ada scheduler/preemption.
30. **Laju tick bergantung host.** Di bawah TCG QEMU dapat menunda pengiriman
    timer; 98–100 Hz adalah hasil ukur, bukan jaminan.
31. **Kalibrasi bergantung PIT 8254.** Tanpa PIT yang menanggapi, timer tidak
    dinyalakan dan kernel boot dengan IF=0.
32. **Registry dibatasi 8 sumber** (statis) dan satu owner per GSI. Shared IRQ
    belum didukung.
33. **Deteksi storm hanya mencatat**; tidak ada pemulihan otomatis, masking,
    atau auto-disable perangkat.
34. **Hanya keyboard pada IRQ1.** IRQ12 (mouse) tidak pernah diaktifkan; data
    aux yang muncul dibaca lalu dibuang agar tidak menyumbat output buffer.
35. **Perintah i8042 tidak dapat dilakukan setelah IRQ1 aktif** tanpa memask
    redirection entry lebih dulu: respons perintah berbagi output buffer
    dengan scancode dan akan direbut ISR.
36. **MTRR belum dibaca maupun divalidasi.** Tipe cache yang dilaporkan adalah
    tipe pilihan PAT; tipe efektif (PAT + MTRR) tidak diaudit.

## Yang belum diuji (dan tidak diklaim)

- Boot pada perangkat keras dengan Secure Boot aktif.
- Syscall dan scheduler — belum ada implementasinya. Interrupt perangkat selain
  timer LAPIC belum pernah diaktifkan.
- Keyboard pada perangkat keras fisik dan keyboard USB belum diuji.
- Fitur CPU seperti SMEP/SMAP/PCID/LA57 baru sebatas terdeteksi; efeknya
  belum diuji karena belum diaktifkan.
- `PixelBitMask` dan `PixelBltOnly` hanya diverifikasi lewat unit test host,
  karena GOP OVMF selalu `bgr-reserved-8bit` sehingga jalur tersebut tidak
  dapat dipicu di QEMU.
- Jalur SPCR hanya diverifikasi lewat unit test dengan tabel ACPI buatan,
  karena OVMF tidak menyediakan tabel SPCR.
