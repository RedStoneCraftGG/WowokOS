# Third-Party Notices

Proyek ini (WowokOS Next) didistribusikan di bawah **GNU General Public
License versi 3** — lihat `LICENSE`.

Komponen pihak ketiga yang ikut didistribusikan dalam repositori ini:

---

## GNU Unifont 16.0.01

| | |
|---|---|
| Sumber | <https://unifoundry.com/unifont/> |
| Digunakan di | `kernel/src/font8x16.c` (bitmap 8x16, ASCII 0x20–0x7E) |
| Dihasilkan oleh | `tools/genfont.py` |
| Lisensi | GNU GPL v2 atau lebih baru **dengan GNU font embedding exception**; juga tersedia di bawah **SIL Open Font License 1.1** |
| Pemegang hak cipta | Roman Czyborra, Paul Hardy, dan kontributor GNU Unifont |

### Ketentuan yang berlaku untuk `kernel/src/font8x16.c`

`kernel/src/font8x16.c` adalah karya turunan dari data glyph GNU Unifont dan
tetap tunduk pada ketentuan GNU Unifont, bukan pada GPLv3 proyek ini. Kedua
lisensi Unifont mengizinkan penyematan font ke dalam perangkat lunak:

- **GPLv2+ dengan font embedding exception** — menyematkan font ke dalam
  dokumen atau program tidak dengan sendirinya memaksa program tersebut
  berlisensi GPL. Atribusi dan ketentuan GPLv2+ tetap berlaku untuk data font.
- **SIL Open Font License 1.1** — font boleh disematkan, disalin, dan
  didistribusikan bersama perangkat lunak asalkan notice hak cipta dan lisensi
  dipertahankan dan font tidak dijual sebagai produk tersendiri.

Karena Unifont berlisensi "GPL v2 atau lebih baru", ketentuannya kompatibel
dengan GPLv3: karya gabungan boleh didistribusikan di bawah GPLv3, dengan
tetap mencantumkan atribusi dan ketentuan Unifont di atas.

### Kewajiban bila memodifikasi font

- Cantumkan bahwa data font telah dimodifikasi, beserta tanggalnya.
- Pertahankan atribusi dan referensi ke <https://unifoundry.com/unifont/>.
- Jangan mengklaim glyph sebagai karya sendiri.

### Catatan

`tools/genfont.py` hanya alat konversi; ia tidak memuat data glyph Unifont.
Toolchain (`llvm-mingw`), QEMU, dan OVMF tidak didistribusikan di repositori ini
dan memiliki lisensinya masing-masing.
