<p align="center"><img src=".github/images/icon.svg" width="112" height="112" alt=""></p>

<h1 align="center">SelaFrame</h1>

<p align="center"><b>Gerakan game Android jadi lebih mulus, dengan frame tambahan di antaranya.</b></p>

<p align="center">
<a href="https://github.com/alfarisielhakim-beep/SelaFrame/releases"><b>Unduh APK</b></a> &nbsp;|&nbsp;
<a href="#pasang">Cara pasang</a> &nbsp;|&nbsp;
<a href="https://github.com/alfarisielhakim-beep/SelaFrame/issues">Lapor masalah</a> &nbsp;|&nbsp;
<a href="README.md">English</a>
</p>

<img src=".github/images/hero-id.gif" width="100%" alt="Dua jalur dengan batang yang bergerak sama. Jalur atas bergerak 25 langkah per detik, jalur bawah 50 dan terlihat lebih mulus.">

<sub>Ini gambar buatan, bukan rekaman game. GIF tidak bisa lebih dari 50 frame per detik. Di HP 120 Hz, x2 naik dari 60 sampai 120.</sub>

SelaFrame merekam satu game lalu menampilkan hasilnya di atas game itu, lengkap dengan frame tambahannya. Game-nya sendiri tidak diubah dan tidak jadi lebih kencang. Aplikasi ini sumber terbuka dan tidak punya izin internet.

Ini Beta 1, untuk Android 14 atau lebih baru. Baru dites di satu HP, Samsung Galaxy A35, jadi laporan dari HP lain paling dibutuhkan.

> [!WARNING]
> **Akun game kamu bisa kena risiko.** Game online bisa menganggap overlay atau layanan aksesibilitas mencurigakan. SelaFrame tidak mengubah file game, tidak menyuntik kode, dan tidak bersembunyi dari anti-cheat, tapi tidak ada yang bisa menjamin akun kamu aman. Delay sentuhan juga naik, jadi kurang cocok untuk game kompetitif.

<table>
<tr>
<td width="33%" align="center" valign="top"><img src=".github/images/main-id.png" width="100%" alt="Layar utama dengan mode x2, Kunci 60 dan Kunci 40, lima resolusi, dan tombol Mulai"><br><b>Pilih lalu mulai</b><br><sub>Tiga mode dan lima resolusi di satu layar</sub></td>
<td width="33%" align="center" valign="top"><img src=".github/images/intro-id.png" width="100%" alt="Layar pertama perkenalan, dengan tombol Lihat risikonya"><br><b>Risikonya dijelaskan dulu</b><br><sub>Lewat perkenalan, sebelum ada yang dinyalakan</sub></td>
<td width="33%" align="center" valign="top"><img src=".github/images/advanced-id.png" width="100%" alt="Layar Lanjutan dengan Salin laporan, Alat tes, dan pintasan tombol volume"><br><b>Berhenti dari dalam game</b><br><sub>Pakai pintasan tombol volume, diatur di Lanjutan</sub></td>
</tr>
</table>

## Bisa jalan di HP saya?

SelaFrame mengeceknya sendiri saat dibuka. Yang dibutuhkan:

- Android 14 atau lebih baru, dan dialog rekam layar yang punya pilihan **Satu aplikasi**. Sebagian HP, misalnya yang memakai rilis pertama Android 14, hanya menawarkan seluruh layar. SelaFrame tidak bisa jalan di sana.
- HP ARM 64-bit dengan Vulkan dan `VK_GOOGLE_display_timing`.
- GPU yang masih punya sisa tenaga saat game berjalan. Kalau game sudah memakai semuanya, SelaFrame malah memperberat.

## Pasang

1. Unduh APK dari [halaman rilis](https://github.com/alfarisielhakim-beep/SelaFrame/releases), lalu buka.
2. Buka SelaFrame dan ikuti perkenalannya. Kamu akan dibawa ke pengaturan aksesibilitas untuk menyalakan **SelaFrame**. Layanan ini cuma dipakai untuk menggambar di atas game.
3. Kalau Android bilang setelannya dibatasi, buka info aplikasi SelaFrame, ketuk menu titik tiga, pilih **Izinkan setelan terbatas**, lalu nyalakan lagi layanannya.

## Main

1. Tutup scrcpy, perekam layar, dan berbagi layar. Android cuma menjalankan satu rekaman layar.
2. Buka game dan tunggu sampai selesai memuat. Beberapa game, misalnya Mobile Legends, mulai di satu jendela lalu pindah ke jendela lain.
3. Kembali ke SelaFrame, pilih mode, lalu ketuk **Mulai**. Di dialog Android pilih **Satu aplikasi**, lalu pilih game-nya.
4. Untuk berhenti, pakai aplikasinya, notifikasi, atau pintasan tombol volume yang bisa diatur di **Lanjutan**.

| Mode | Kerjanya | Cocok untuk |
|---|---|---|
| **x2** | Menampilkan satu frame buatan di antara tiap dua frame asli | Game yang fps-nya stabil, misalnya 60 di layar 120 Hz |
| **Kunci 60** | Menampilkan gambar tiap 1/60 detik, walau game-nya turun di bawah itu | Game yang jalan 20 sampai 50 fps dan naik turun |
| **Kunci 40** | Sama, tapi 40 per detik | Kalau Kunci 60 terlalu berat untuk HP |

Mulai dari resolusi **432p**. Makin kecil, makin ringan dan buram. 1080p cuma untuk HP kencang.

Dengan **Tampilkan fps di layar**, muncul dua angka seperti `60/118`: frame dari game dan frame yang tampil di layar. Titik di sebelahnya hijau saat frame ditambahkan, abu-abu saat istirahat, dan merah saat frame gen mati. Kalau lebih dari separuh frame tambahan telat selama 10 detik, SelaFrame istirahat dulu lalu mencoba lagi.

## Cara kerjanya

<img src=".github/images/x2-id.svg" width="100%" alt="Game menggambar 60 frame per detik. Dengan x2, frame buatan berwarna hijau tampil di antara tiap dua frame, sampai 120 per detik.">

SelaFrame membandingkan tiap frame baru dengan frame sebelumnya, mencari ke mana tiap bagian gambar bergerak, lalu menggambar posisi di antaranya. Untuk itu satu frame harus ditahan dulu sampai frame berikutnya datang, dan itulah sebabnya delay sentuhan naik. Semuanya dikerjakan GPU HP, berbarengan dengan game.

## Yang sudah diukur

Semua angka di bawah berasal dari satu Samsung Galaxy A35 (Mali-G68, Android 17, layar 60/120 Hz) dengan resolusi layar diturunkan ke 540p. Adegannya berbeda, jadi tabel ini bukan perbandingan antar mode.

| Game | Mode | Lama | Fps game | Fps tampil | Rekaman sampai layar, median |
|---|---|---|---|---|---|
| Mobile Legends | x2, 540p | 20 detik | sekitar 60 | 115 sampai 120 | 47 ms |
| Mobile Legends | Kunci 40, 540p | 38 detik | sekitar 60 | 39 sampai 40 | 81 ms |
| Silver Palace, adegan ringan | x2, 432p | 2 menit 52 detik | 30 | 54 sampai 60 | 81 ms untuk seluruh sesi |
| Silver Palace, adegan berat | x2, 432p | sesi yang sama | 24 sampai 29 | 37 sampai 57 | 85 sampai 100 ms |

<details>
<summary>Angka lainnya</summary>

**Silver Palace, Kunci 60, 540p, 4 menit.** 88% slot 60 fps terisi di seluruh sesi, termasuk layar loading. Di 10 detik terberat game turun ke 15 fps dan sekitar 63% terisi. Median rekaman sampai layar: 106 ms. Di sesi kedua selama 67 detik, seluruhnya di adegan dengan game 22 sampai 30 fps, 92% terisi dan mediannya naik ke 146 ms.

**Silver Palace, x2 nyala dan mati bergantian tiap 10 detik, 360p, 4 menit 38 detik, HP hangat.** Median jarak antar frame yang tampil: 16,7 ms saat nyala, 33,3 ms saat mati. 2552 frame buatan dikirim ke layar, 576 lainnya telat (18%).

**Waktu GPU untuk satu frame, tanpa game, dua kali ukur:**

| Ukuran frame | Median |
|---|---|
| 1560x720 | 5,30 dan 4,74 ms |
| 1170x540 | 2,94 dan 3,44 ms |
| 936x432 | 1,94 dan 2,05 ms |
| 780x360 | 1,69 dan 1,59 ms |

</details>

**Belum dites:** HP dengan chip Snapdragon, x2 di 60 fps saat HP panas atau pertarungan panjang, Kunci 40 di game yang fps-nya di bawah 40, 720p dan 1080p di dalam game, tile panel cepat di HP, sentuhan dengan beberapa jari, dan istirahat otomatis yang baru lolos tes di PC.

## Privasi

SelaFrame tidak punya izin internet, jadi tidak bisa mengirim apa pun. Tidak ada iklan dan pelacak. Gambar yang direkam cuma ada di memori dan tidak pernah disimpan. Layanan aksesibilitasnya tidak membaca isi layar maupun yang kamu ketik.

## Lapor masalah

Buka **Lanjutan**, ketuk **Salin laporan**, dan baca dulu isinya sebelum ditempel ke [issue baru](https://github.com/alfarisielhakim-beep/SelaFrame/issues). Tambahkan model HP, nama game, dan apa yang terjadi. Jangan sertakan apa pun tentang akun game kamu.

## Build sendiri

Kamu butuh JDK 17, Android SDK (`compileSdk 36`, build-tools 35.0.0), NDK 28.2.13676358, dan CMake 3.31.6.

```bash
./gradlew testDebugUnitTest lintDebug assembleRelease
```

Di Windows, `tools\release.ps1 -Out <folder baru>` juga memeriksa izin aplikasi, membuat file SHA-256, dan menyalin kode sumbernya. Tambahkan `-Keystore` dan `-Alias` untuk menandatangani APK dengan kunci kamu sendiri.

Aplikasinya ditulis dengan Kotlin, mesinnya dengan C++ dan shader compute Vulkan. Tidak ada kode atau shader dari Lossless Scaling di dalamnya.

## Lisensi

[GPL-3.0](LICENSE). Kamu boleh memakai, mengubah, dan membagikannya, asalkan versi kamu tetap terbuka dengan lisensi yang sama.
