# Build Aplikasi Android (RykuLab)

Aplikasi Android dibuat dengan **Capacitor**: membungkus dashboard web yang sudah ada ke dalam
aplikasi Android asli. Satu kode sumber untuk web dan HP, satu database (Firebase RTDB), jadi
data **selalu sinkron** antara laptop dan HP.

| Item | Nilai |
|---|---|
| Nama aplikasi | **RykuLab** |
| Package / Application ID | `com.rykulab.farm` |
| Versi | 1.0 (versionCode 1) |
| Minimum Android | 6.0 (API 23) |
| Target SDK | 35 (Android 15) |
| Web source | `index.html`, `kebun.html`, `js/` di root repo |
| Proyek Android | `mobile/` |

---

## 1. Build otomatis lewat GitHub Actions (disarankan, tanpa install apa pun)

Setiap kali ada perubahan yang di-push ke branch `main`, GitHub otomatis membuat APK.

1. Buka repo → tab **Actions** → workflow **Build Android APK (RykuLab)**.
2. Tunggu hingga tanda ✅ hijau (sekitar 4–6 menit).
3. Buka run terakhir → bagian **Artifacts** → unduh **RykuLab-Android-APK** (file `.zip`).
4. Ekstrak → dapat `app-debug.apk` → kirim ke HP (WhatsApp/Drive/kabel) → install.

Bisa juga dijalankan manual: **Actions → Build Android APK (RykuLab) → Run workflow**.

## 2. Build lokal di laptop (opsional)

Butuh **JDK 21** dan **Android SDK** (Android Studio), lalu:

```powershell
cd mobile
npm install
npm run sync
cd android
.\gradlew.bat assembleDebug
```

Hasil: `mobile/android/app/build/outputs/apk/debug/app-debug.apk`

## 3. Install di HP Android

1. Kirim `app-debug.apk` ke HP.
2. Buka file tersebut → jika muncul peringatan, pilih **Setelan → Izinkan dari sumber ini**.
3. **Install** → **Buka**.
4. Login dengan akun yang sama seperti di web (admin untuk mengelola, device untuk perangkat).

> APK debug ditandatangani dengan kunci debug. Untuk Play Store, buat keystore rilis dan
> aktifkan `signingConfigs` (belum termasuk di repo ini).

## 4. Yang berubah saat dibungkus jadi aplikasi

`mobile/scripts/prepare-www.mjs` menyalin halaman web ke `mobile/www` dan mengubahnya:

| Aspek | Web (GitHub Pages) | Aplikasi Android |
|---|---|---|
| Tailwind, Chart.js, Font Awesome, Firebase SDK | CDN internet | **disalin lokal** ke `mobile/vendor` (tetap jalan tanpa internet) |
| Font (DM Sans, Plus Jakarta Sans, JetBrains Mono) | Google Fonts | disalin lokal |
| Foto hero default | Unsplash | disalin lokal (`assets/hero.jpg`) |
| Tombol Back HP | — | diarahkan: tutup dialog → kembali ke tab sebelumnya |
| Area aman (notch/gesture bar) | — | `viewport-fit=cover` + padding `safe-area-inset` |

Kalau menambah library CDN baru di `index.html`, tambahkan juga ke `mobile/scripts/vendor.mjs`
dan aturan penggantinya di `prepare-www.mjs`, supaya aplikasi tetap berfungsi offline.

## 5. Mengganti ikon & splash

Ikon sumber: `assets/branding/icon.svg` (vektor). Turunkan ke PNG:

```powershell
# butuh sharp: npm i -g sharp-cli (atau jalankan skrip di C:\tmp\opencode\icon-build)
```

Ikon Android ada di `mobile/android/app/src/main/res/mipmap-*/`.
Splash ada di `mobile/android/app/src/main/res/drawable*/splash.png`.
Warna latar adaptif: `res/values/ic_launcher_background.xml` (`#0b241c`).

## 6. Menaikkan versi

Edit `mobile/android/app/build.gradle`:

```gradle
versionCode 2        // harus naik setiap rilis
versionName "1.1"
```

## 7. Struktur folder

```
mobile/
├── capacitor.config.json     # appId, appName, splash, status bar
├── package.json              # skrip build & dependensi Capacitor
├── tailwind.config.cjs       # konfigurasi Tailwind untuk build offline
├── scripts/
│   ├── vendor.mjs            # unduh library CDN → vendor/
│   └── prepare-www.mjs       # susun www/ + ganti URL CDN ke lokal
├── src/
│   ├── mobile.css            # safe-area, sentuhan, tampilan native
│   └── mobile.js             # tombol Back, status jaringan
├── www/                      # hasil build (tidak di-commit)
└── android/                  # proyek Android (di-commit)
```

## 8. Masalah umum

| Gejala | Penyebab | Solusi |
|---|---|---|
| `SDK location not found` | build lokal tanpa Android SDK | pakai GitHub Actions, atau set `ANDROID_HOME` |
| Aplikasi putih kosong | `www/` belum dibuat | jalankan `npm run sync` |
| Login gagal di HP | akun tidak punya role | set `users/<uid>/role` di RTDB |
| Data tidak update | tidak ada internet | aplikasi butuh internet untuk telemetri (library tetap lokal) |
| `INSTALL_FAILED_UPDATE_INCOMPATIBLE` | APK ditandatangani kunci berbeda | hapus aplikasi lama dulu |
