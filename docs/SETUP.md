# Setup Firebase & ESP32 (sekali saja)

Semua langkah di bawah gratis (Spark Plan). Tidak perlu kartu kredit, tidak perlu Cloud Functions.

## 1. Ambil apiKey

1. Buka [Firebase Console](https://console.firebase.google.com/) → project `melon-nft-5684d`.
2. Klik ikon gerigi → **Project settings** → tab **General**.
3. Scroll ke **Your apps** → pilih app **Web** (`</>`). Kalau belum ada, klik **Add app → Web** (nama bebas, jangan centang Hosting).
4. Salin nilai `apiKey` (diawali `AIza...`).
5. Tempel ke `js/firebase-config.js`:

```js
apiKey: 'AIza...',
```

`apiKey` bukan rahasia. Yang melindungi data adalah `database.rules.json`.

## 2. Aktifkan login Email/Password

**Authentication → Sign-in method → Email/Password → Enable → Save.**

## 3. Buat dua akun

**Authentication → Users → Add user.**

| Akun | Email | Dipakai oleh |
|---|---|---|
| Admin | email Anda | dashboard web |
| Device | `febry030204+device01@gmail.com` | ESP32 |

Password device sebaiknya panjang dan unik (contoh 20 karakter acak). Catat passwordnya, nanti dimasukkan ke ESP32.

## 4. Beri role

**Realtime Database → Data** → tambahkan node:

```
users
  <UID-akun-admin>
    role: "admin"
  <UID-akun-device>
    role: "device"
```

UID ada di halaman Authentication → Users (kolom User UID). Node `users` sengaja tidak bisa ditulis dari aplikasi, jadi harus dari Console.

Tanpa role, akun bisa login tapi tidak bisa membaca/menulis data.

## 5. Pasang rules

**Realtime Database → Rules** → tempel isi `database.rules.json` → **Publish**.

Atau lewat GitHub Actions (langkah 7) yang otomatis ikut men-deploy rules.

Ringkasan hak akses:

| Node | admin | worker | device |
|---|---|---|---|
| config, holes, finance | tulis | – | – |
| plants, fruits, tasks, logs | tulis | tulis | – |
| live, readings, daily | – | – | tulis |
| commands | tulis | – | hanya ack |

## 6. Isi ESP32

1. Sambungkan ESP32 ke Wi-Fi, buka `http://<IP-ESP32>/` atau `http://melon.local/`.
2. Buka kartu **CLOUD FIREBASE (RTDB)**.
3. Isi:
   - Email: `febry030204+device01@gmail.com`
   - Password: password akun device
   - API Key: `AIza...` (sama dengan langkah 1)
   - Host: `melon-nft-5684d-default-rtdb.asia-southeast1.firebasedatabase.app`
   - Farm Path: `farms/kebun01`
4. Klik **SIMPAN & HUBUNGKAN CLOUD**, lalu **TES LOGIN CLOUD**.
5. Badge harus berubah jadi `CLOUD: ONLINE`.

Data akan muncul di `farms/kebun01/live` setiap 10 detik dan `readings/` setiap 1 menit.

## 7. Deploy hosting + rules dari GitHub (opsional)

1. Di komputer: `npx firebase-tools login:ci` → salin token.
2. GitHub repo → **Settings → Secrets and variables → Actions → New repository secret**:
   - Name: `FIREBASE_TOKEN`
   - Value: token dari langkah 1
3. Push ke branch `main` → workflow `.github/workflows/deploy.yml` men-deploy hosting + rules.

Kalau deploy hosting gagal dengan pesan *Hosting site not found*, buka Firebase Console → **Hosting** → **Get started** sekali, lalu jalankan ulang workflow.

Aplikasi juga tetap bisa dibuka lewat GitHub Pages (`https://ryku-lab.github.io/rykulab-melon-farm/`), karena semua file statis.

## 8. Cek berhasil

- Buka dashboard → login dengan akun admin → badge header jadi hijau dan menampilkan email.
- Nilai TDS/suhu di kartu IoT berubah mengikuti ESP32.
- Klik tombol pompa → dalam ≤10 detik perintah dieksekusi ESP32 (`CLOUD CMD` di log perangkat).
- Buka `kebun.html` → klik **Buat 50 Lubang / 100 Tanaman / 200 Buah**.

## Kalau bermasalah

| Gejala | Penyebab umum |
|---|---|
| `CLOUD: LOGIN GAGAL (400)` | email/password salah, atau provider Email/Password belum aktif |
| `CLOUD: LOGIN GAGAL (403)` | apiKey salah / dibatasi |
| `CLOUD: GAGAL KIRIM` | role `device` belum di-set, atau rules belum dipublish |
| Dashboard kosong setelah login | role akun belum di-set |
| Grafik tidak jalan | `readings` belum terisi (ESP32 belum online) |
