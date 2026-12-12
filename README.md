# Ryku.Lab Smart Melon Farm

Sistem manajemen kebun melon hidroponik NFT (Nutrient Film Technique): dashboard SCADA, manajemen 50 lubang tanam, sinkronisasi cloud Firebase (Spark/Rp0), dan integrasi MPPT STM32.

## Isi repo

| Path | Keterangan |
|---|---|
| `index.html` | Dashboard utama: monitoring, kalender, nutrisi, keuangan, IoT |
| `kebun.html` | Manajemen 50 lubang → 100 tanaman → 200 buah |
| `js/firebase-config.js` | Konfigurasi Firebase (isi `apiKey`) |
| `js/cloud.js` | Auth + RTDB terstruktur (per node, bukan blob) |
| `database.rules.json` | Aturan akses admin / device / viewer |
| `firmware/` | Sketch ESP32 |
| `assets/branding/` | Logo & ikon aplikasi (RykuLab) |
| `mobile/` | Proyek Android (Capacitor) — lihat `docs/BUILD-ANDROID.md` |
| `.github/workflows/android-apk.yml` | Build APK otomatis di GitHub Actions |
| `docs/SCHEMA.md` | Skema data & alur telemetri |
| `docs/SETUP.md` | Panduan Firebase Console + ESP32 (wajib dibaca sekali) |
| `docs/BUILD-ANDROID.md` | Cara build & install aplikasi Android |

## Setup (sekali saja)

1. **Isi apiKey** — Firebase Console → Project settings → General → Your apps → Web app → Config. Tempel `apiKey` ke `js/firebase-config.js`.
2. **Aktifkan Auth** — Authentication → Sign-in method → Email/Password.
3. **Buat akun** — Authentication → Users:
   - akun Anda (admin)
   - `febry030204+device01@gmail.com` (device ESP32)
4. **Set role** — di Realtime Database:
   ```
   users/<UID-anda>/role     = "admin"
   users/<UID-device>/role   = "device"
   ```
   Node `users` tidak bisa ditulis dari aplikasi (rules `.write: false`), jadi harus dari Console.
5. **Deploy rules + hosting** — lewat GitHub Actions (secret `FIREBASE_TOKEN`), atau manual:
   ```
   npx firebase-tools deploy --only hosting,database
   ```

## Catatan keamanan

- Topik MQTT publik `broker.emqx.io` sudah tidak dipakai sebagai jalur utama. Perintah aktuator lewat RTDB.
- Semua data hanya bisa dibaca akun yang punya role.
- Device hanya bisa menulis `live`, `readings`, `daily`, dan meng-ack `commands`.

© 2026 Ryku.Lab
