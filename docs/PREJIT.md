# Pre-compile Mono

Taruh di folder game (satu folder dengan DurangoV2.exe):

- `prejit.txt` : boleh kosong. Opsional: nama assembly per baris, `pause=N` (ms jeda tiap 20 method, default 5).
- `Assembly-CSharp.prejit` : daftar method yang aman, dibuat dengan `tools/prejit_list.cs`. Buat ulang setiap kali DLL berubah.

Hanya method yang tidak memicu static constructor yang dikompilasi (13877 dari 39737 untuk DLL saat ini).
Mono menjalankan static constructor saat kompilasi, jadi sisanya tetap dikompilasi saat dipakai.
Matikan: hapus `prejit.txt`. Kalau game keluar saat precompile, method itu dicatat di `prejit_skip.txt`.
