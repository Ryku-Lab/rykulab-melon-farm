# Skema Data & Alur Telemetri

## Pohon data

```
farms/kebun01/
  config/            farmProfile, instalasiSpec, cycle, varietas, pipaRows,
                     abMixConfig, abMixRecipe, sprayConfig, sprayProtocol
  tasks/             calendarEntries
  finance/           transaksi
  logs/              logSemprot
  live/              telemetri terakhir (ditimpa tiap 10 detik)
  readings/YYYYMMDDHHmm/   snapshot 1 menit
  daily/YYYY-MM-DD/        rollup harian (untuk grafik)
  holes/H01..H50           { block, no }
  plants/H01-P1..H50-P2    { hole, block, slot, variety, status, note, plantedAt }
  fruits/...-F1, ...-F2    { plant, hole, block, slot, status, weightKg, setAt, harvestedAt }
  commands/<pushId>        { cmd, ts, status: pending|ack, by }
  devices/<id>             { lastSeen, rssi, fw }
users/<uid>/role           "admin" | "worker" | "device"
```

## Status

- Tanaman: `hidup`, `mati`, `afkir`
- Buah: `kosong`, `set`, `abort`, `panen`

## Payload `live`

```json
{
  "tds": 912, "suhu": 26.8, "target": 900, "tol": 50,
  "sisaA": 4200, "sisaB": 4180,
  "vpv": 18.4, "ipv": 5.8, "ppv": 106.7,
  "vbat": 13.6, "ibat": 1.25, "pbat": 17.0,
  "duty": 72.5, "pwh": 142.5, "pvwh": 210.0,
  "nft": 1, "nspd": 100, "fan": 40, "auto": 1, "alarm": 0,
  "status": "AUTO: AKTIF", "rssi": -62, "ip": "192.168.1.45",
  "ssid": "Kebun", "up": 86400, "rtc": "2026-12-03 14:02:11",
  "dev": "SCADA-Melon-1A2B", "ts": 1796346131000
}
```

## Alur

```
ESP32 ──login──► identitytoolkit (idToken 1 jam)
      ──PUT───► /live.json?auth=TOKEN              (10 detik)
      ──PUT───► /readings/YYYYMMDDHHmm.json         (1 menit)
      ──GET───► /commands.json?orderBy=status&equalTo=pending (5 detik)
      ──PATCH─► /commands/<id>/status = "ack"
Web   ──onValue──► /live, /config, /tasks, /finance, /logs
Web   ──push────► /commands
```

## Kuota Spark (Rp0)

- RTDB: 1 GB simpan, 10 GB/bulan download, 100 koneksi.
- Perkiraan: `readings` 1.440/hari × ±150 B ≈ 216 KB/hari ≈ 6,5 MB/bulan.
- Grafik memakai `daily`, bukan `readings` mentah, agar kuota aman.
