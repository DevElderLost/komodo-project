# Crash "guest heap exhausted (1953066648 bytes)" saat memuat level2

Status: penyebab BELUM ditemukan. Patch ini hanya menambah diagnostik.

## Yang sudah dicek
- 1953066648 = 0x74696E98. Ukurannya tidak wajar, kemungkinan data lain terbaca sebagai ukuran.
- `level2` dan `sharedassets2.assets`: ukuran file cocok dengan tabel objeknya; pembacaan terakhir di log lengkap.
- Isi MonoBehaviour belum diverifikasi: butuh `globalgamemanagers.assets`.

## Assembly-CSharp.dll
File di luar Test.zip adalah yang dipakai (dimodifikasi untuk menghapus logika soundbank).
Dibanding DLL di dalam Test.zip:
- field semua tipe sama, jadi layout serialisasi tidak berubah;
- hanya satu instruksi beda, di `SoundBanksLoader::<Initialize>b__12_0`:
  `LoadState = LoadFailed` menjadi `LoadState = Loaded`.
Logika load soundbank lainnya masih ada.

## Langkah berikutnya
Build ulang APK dengan patch ini, ulangi, lalu kirim log. Cari baris `mem ` dan `source`.
