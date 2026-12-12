/**
  ******************************************************************************
  * @file    : SCADA_Melon_Autodosing_MPPT.ino
  * @brief   : Full Industrial SCADA IoT Autodosing Melon + Integrasi STM32 MPPT
  * @author  : Febry Kurniawan
  * @details :
  *   - Tema UI Dashboard: Neutral Industrial Slate (Monokrom/Netral)
  *   - Fitur mDNS ("http://melon.local") + Pengaturan Static IP (Kunci IP Tetap)
  *     langsung dari Web Dashboard dengan Auto-Fallback DHCP.
  *   - Built-in Web Wi-Fi Manager & Wi-Fi Scanner (Simpan SSID & Password di NVS
  *     tanpa perlu ubah kode Arduino lagi + Fallback Hotspot AP otomatis).
  *   - Flow-Gated Sensing: Sensor berhenti baca saat Pompa NFT OFF + Jeda
  *     stabilisasi aliran 60 detik saat Pompa NFT baru menyala.
  *   - Jadwal Jam Dosing (Pagi & Sore) dapat diatur langsung dari Web Dashboard
  *     + Proteksi Darurat Siang jika PPM turun drastis (Keran Pelampung).
  *   - Komunikasi UART2 (9600 bps) ke STM32F407 USART1 (PA9/PA10).
  *   - Web OTA Firmware Update (.bin) tanpa kabel USB.
  *   - [BARU] Panel Input Kendali STM32 (perintah manual + parameter) dan Slider
  *     Kipas Pendingin MPPT (STM32 TIM1_CH4) via UART2, dilengkapi verifikasi
  *     setpoint & sinkron ulang otomatis saat link STM32 tersambung kembali.
  *   - [BARU] Slider Kecepatan Pompa NFT (PWM LEDC GPIO 14, tersimpan di NVS).
  ******************************************************************************
  */

#include <WiFi.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <Update.h>
#include <Preferences.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <PubSubClient.h> // Wajib install library 'PubSubClient' by Nick O'Leary di Library Manager
#include <time.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>

// =========================================================================
// 1. KONFIGURASI JARINGAN WI-FI, mDNS & STATIC IP (DAPAT DIUBAH DARI WEB)
// =========================================================================
String wifiSSID     = "";
String wifiPass     = "";
String mdnsHost     = "melon"; // Bisa diakses via http://melon.local

// Pengaturan Static IP (Kunci IP Tetap agar tidak berubah-ubah)
bool   gunakanStaticIP = false;
String staticIP_Str    = "";
String staticGW_Str    = "";
String staticSN_Str    = "255.255.255.0";

// Hotspot Cadangan (Access Point) selalu siap di 192.168.4.1
String apSSID   = "SCADA-Melon-IoT";
String apPass   = "12345678";
bool   statusTerhubungWiFi = false;

// Pengaturan Cloud MQTT Broker (Tersimpan di NVS & Dapat Diatur dari Web Dashboard)
bool   mqttAktif           = false;
String mqttBroker          = "broker.emqx.io";
int    mqttPort            = 1883;
String mqttUser            = "";
String mqttPass            = "";
String mqttTopicTelemetri  = "scada_melon/febry/telemetri";
String mqttTopicPerintah   = "scada_melon/febry/perintah";
String mqttTopicStatus     = "scada_melon/febry/status";
String statusKoneksiMQTT   = "OFFLINE";
unsigned long waktuCobaMQTTTerakhir = 0;
unsigned long waktuPublishMQTT      = 0;
unsigned long intervalPublishMQTT   = 5000; // Kirim data ke MQTT setiap 5 detik

// =========================================================================
// 2. DEFINISI PIN HARDWARE ESP32-WROOM (30 PIN)
// =========================================================================
#define TDS_POWER_PIN   25  // Pin VCC Modul TDS (Power Gating anti-korosi)
#define TDS_SENSOR_PIN  32  // Pin A0 Modul TDS (ADC1 - Aman untuk Wi-Fi)
#define TEMP_SENSOR_PIN 4   // Pin Data DS18B20 (Modul Khurslab)
#define POMPA_A_PIN     26  // Pin Gate/PWM Modul MOSFET 075N03L Pompa Dosing A
#define POMPA_B_PIN     27  // Pin Gate/PWM Modul MOSFET 075N03L Pompa Dosing B
#define POMPA_NFT_PIN   14  // Pin Gate/PWM Modul MOSFET 075N03L Pompa Sirkulasi NFT

// Pengaturan PWM Pompa NFT (LEDC ESP32) -> dikendalikan slider di Dashboard
#define NFT_PWM_FREQ           1000   // Hz. Naikkan ke 5000-20000 jika motor pompa berdengung (pantau suhu MOSFET)
#define NFT_PWM_RES_BIT        10     // Resolusi 10 bit (0-1023)
#define NFT_PWM_MAX_RAW        ((1 << NFT_PWM_RES_BIT) - 1)
#define NFT_PWM_CH             0      // Channel LEDC (hanya dipakai ESP32 Arduino core 2.x)
#define NFT_SPEED_MIN_PERSEN   30     // Batas bawah slider: di bawah ini kebanyakan pompa DC macet. Sesuaikan setelah uji.
#define NFT_KICK_PERSEN_BAWAH  60     // Jika setpoint < nilai ini, pompa diberi hentakan 100% saat baru menyala
#define NFT_KICK_MS            500UL  // Lama hentakan start (ms)

// Pin Komunikasi UART2 ke STM32F407 (USART1 PA9/PA10 - Baudrate 9600)
#define STM32_RX2_PIN   16  // Terhubung ke PA9 (USART1_TX) STM32
#define STM32_TX2_PIN   17  // Terhubung ke PA10 (USART1_RX) STM32
#define STM32_BAUD      9600

// Pin LCD IPS 240x240 GMT130-V1.0 (ST7789 Tanpa Pin CS)
#define TFT_CS    -1
#define TFT_DC    21
#define TFT_RST   19
#define TFT_BL    22
#define TFT_SCLK  18
#define TFT_MOSI  23

// =========================================================================
// 3. PARAMETER KALIBRASI, JADWAL NFT, JADWAL DOSING & TELEMETRI MPPT
// =========================================================================
float kValue          = 3.4642; // Hasil kalibrasi terbaru setelah modifikasi probe
float offsetSuhu      = 0.0;    // Koreksi suhu DS18B20
float debitPompaA_mLs = 1.60;   // Hasil kalibrasi 16g / 10 detik (100 mL/min)
float debitPompaB_mLs = 1.60;

int   targetPPM       = 1200;   // Target PPM aktif
int   toleransiPPM    = 50;     // Hysteresis bawah (PPM)
float dosisPerSiklus  = 50.0;   // Dosis suntik standar (mL)
int   faseTanaman     = 3;      // 1:Semai, 2:Veg1, 3:Veg2, 4:Gen, 5:Manis
bool  modeAutoDosing  = false;  // Status Auto Dosing

// Parameter Jadwal Jam Dosing (Pagi & Sore - Dapat Diatur di Web)
bool  gunakanJadwalDosing = true; // true = Hanya Pagi & Sore, false = 24 Jam
int   pagiMulaiJam        = 6;    // Default Pagi: 06:30 - 08:30
int   pagiMulaiMnt        = 30;
int   pagiSelesaiJam      = 8;
int   pagiSelesaiMnt      = 30;
int   soreMulaiJam        = 16;   // Default Sore: 16:00 - 17:45
int   soreMulaiMnt        = 0;
int   soreSelesaiJam      = 17;
int   soreSelesaiMnt      = 45;
int   batasDaruratPPM     = 300;  // Jika siang drop > 300 PPM di bawah target, izinkan suntik darurat

// Parameter Kontrol Pompa Utama NFT & Interlock Sensor (Flow-Gated Sensing)
int   modePompaNFT          = 2;     // 0 = OFF, 1 = ON 24 Jam, 2 = AUTO (Siang Nonstop, Malam Siklus)
bool  statusRelaiNFT        = false; // Status aktual pin MOSFET NFT (HIGH/LOW)
bool  statusRelaiNFTSebelum = false;
unsigned long waktuMulaiON_NFT = 0;  // Mencatat kapan pompa NFT mulai menyala
unsigned long jedaStabilAliran_ms = 60000UL; // Tunggu 60 detik setelah pompa NFT ON baru baca sensor
bool  sudahBacaAwal         = false;
String statusBacaSensor     = "MENUNGGU ALIRAN";

int   jamMulaiSiang   = 6;      // Pukul 06:00 pagi mulai nyala nonstop
int   jamMulaiMalam   = 18;     // Pukul 18:00 sore mulai mode siklus hemat baterai
int   menitMalamON    = 10;     // Durasi pompa NFT menyala saat malam (10 menit)
int   menitMalamOFF   = 10;     // Durasi pompa NFT istirahat saat malam (10 menit)
unsigned long waktuUbahSiklusNFT = 0;

// Kecepatan Pompa NFT (PWM) - setpoint tersimpan di NVS
int  nftSpeedPersen        = 100;   // Setpoint kecepatan saat pompa NFT menyala (NFT_SPEED_MIN_PERSEN - 100 %)
int  nftPwmAktifPersen     = 0;     // Output PWM aktual saat ini (0 jika pompa OFF / istirahat / LVD)
int  nftPwmRawTerakhir     = -1;    // Cache nilai LEDC terakhir (hindari tulis ulang berulang)
bool nftKickAktif          = false;
unsigned long nftKickMulai = 0;

// Kontrol Kipas Pendingin MPPT di STM32 (TIM1_CH4)
// Sengaja TIDAK disimpan di NVS: setelah ESP32 restart, kipas kembali AUTO (aman untuk heatsink).
int  fanMode               = 0;     // 0 = AUTO (ikut arus), 1 = MANUAL (slider), 2 = PAKSA OFF
int  fanDutyManual         = 50;    // Setpoint slider (0-100 %)
bool fanButuhCek           = false; // true = menunggu konfirmasi telemetri STM32
int  fanRetry              = 0;
unsigned long fanCekMulai  = 0;
bool stm32TerhubungSebelum = false;

// Jam Sistem (Prioritas 1: RTC DS3231 STM32 | Prioritas 2: NTP | Prioritas 3: Internal)
int   jamSekarang     = 8;
int   menitSekarang   = 0;
int   detikSekarang   = 0;
unsigned long miliDetikJamTerakhir = 0;

// Parameter Umur Tanaman Melon (Tersimpan di NVS & Tersinkron ke EEPROM STM32)
int   umurHSS         = 10;
int   umurHST         = 1;
int   umurHSP         = 0;
int   targetPanenHSP  = 40;
bool  autoSyncPPMUmur = false;

// Manajemen Inventaris Jeriken Nutrisi (mL)
float kapasitasJeriken = 5000.0;
float sisaNutrisiA_mL  = 5000.0;
float sisaNutrisiB_mL  = 5000.0;
float totalPakaiA_mL   = 0.0;
float totalPakaiB_mL   = 0.0;

// Variabel Telemetri Real-Time dari STM32 MPPT (via Serial2 UART)
float mppt_Vpv         = 0.0;
float mppt_Ipv         = 0.0;
float mppt_Ppv         = 0.0;
float mppt_Vconv       = 0.0;
float mppt_Iconv       = 0.0;
float mppt_Pconv       = 0.0;
float mppt_Duty        = 0.0;
float mppt_PumpDuty    = 0.0;
float mppt_LVDC        = 11.5;
float mppt_LVDR        = 11.9;
int   mppt_NightInt    = 1;
int   mppt_SysMode     = 1;
int   mppt_LVDFlag     = 0;
float mppt_pvWh        = 0.0;
float mppt_pumpWh      = 0.0;
bool  stm32Terhubung   = false;
unsigned long waktuTerimaSTM32 = 0;
String bufferUART_STM32 = "";

// Parameter Safety & Interlock Industri
bool   alarmLockout         = false;
String pesanAlarm          = "NORMAL";
int    hitungSuntikBeruntun = 0;
int    batasSuntikBeruntun  = 3;
float  tdsSebelumSuntik     = 0;

// Pengaturan Waktu Siklus Sensor & Aduk
unsigned long intervalCekSensor = 5000;   // Evaluasi tiap 5 detik
unsigned long jedaAdukTandon    = 900000; // Jeda aduk 15 menit (900.000 ms)

// Variabel Pembacaan & State Machine Pompa Dosing
unsigned long waktuCekTerakhir    = 0;
unsigned long waktuSuntikTerakhir = 0;
bool          sudahPernahSuntik   = false;
float         tdsTerakhir         = 0;
float         tdsDasarGlobal      = 0;
float         suhuTerakhir        = 27.5;
int           adcTerakhir         = 0;
String        ipAddressStr        = "192.168.4.1";
String        gatewayStr          = "192.168.4.1";
String        subnetStr           = "255.255.255.0";
String        statusSistem        = "STANDBY";

enum StatePompa { POMPA_IDLE, POMPA_JALAN_A, POMPA_JEDA_AB, POMPA_JALAN_B, POMPA_PRIMING };
StatePompa    statePompaSekarang  = POMPA_IDLE;
unsigned long waktuMulaiState     = 0;
unsigned long durasiTargetA_ms    = 0;
unsigned long durasiTargetB_ms    = 0;
float         volSuntikAktifA     = 0;
float         volSuntikAktifB     = 0;

// Buffer Riwayat Grafik (TDS, Suhu, dan Energi MPPT) & Audit Log
#define MAX_HIST 40
float  histTDS[MAX_HIST];
float  histSuhu[MAX_HIST];
float  histPVWh[MAX_HIST];
float  histPumpWh[MAX_HIST];
float  histPpv[MAX_HIST];
String histWaktu[MAX_HIST];
int    histCount = 0;

#define MAX_LOG 25
String auditLogs[MAX_LOG];
int    logCount = 0;

WebServer         server(80);
Preferences       prefs;
Adafruit_ST7789   tft = Adafruit_ST7789(&SPI, TFT_CS, TFT_DC, TFT_RST);
OneWire           oneWire(TEMP_SENSOR_PIN);
DallasTemperature sensors(&oneWire);
WiFiClient        espWiFiClient;
PubSubClient      mqttClient(espWiFiClient);

bool     cloudAktif        = true;
String   cloudEmail        = "";
String   cloudPass         = "";
String   cloudApiKey       = "";
String   cloudDbHost       = "melon-nft-5684d-default-rtdb.asia-southeast1.firebasedatabase.app";
String   cloudFarmPath     = "farms/kebun01";
String   cloudIdToken      = "";
String   cloudRefreshToken = "";
String   cloudStatus       = "CLOUD: OFF";
unsigned long cloudTokenMs = 0;
unsigned long cloudLiveMs  = 0;
unsigned long cloudReadMs  = 0;
unsigned long cloudCmdMs   = 0;
unsigned long cloudRetryMs = 0;
unsigned long cloudBackoffMs = 30000UL;
bool     cloudForce        = false;

// Deklarasi Prototype Fungsi agar Kompilator Arduino IDE Tidak Error Urutan Fungsi
void tambahLog(String pesan);
void kirimPerintahKeSTM32(String cmd);
void bacaDataUART_STM32();
void simpanTitikGrafik(float tds, float suhu);
void terapkanTargetOtomatisUmur();
void muatMemoriNVS();
void simpanMemoriNVS();
void kelolaJadwalPompaNFT();
void kelolaJamSistem();
void bacaSensorTDSSuhu(bool paksaBaca = false);
void updateTampilanLCD();
void mulaiSiklusSuntik(float volumeA_mL, float volumeB_mL, String alasan);
void kelolaStateMachinePompa();
void evaluasiAutodosingIndustri();
void publishTelemetriMQTT(bool paksaKirim = false);
void kelolaKoneksiMQTT();
void nftPwmInit();
void nftPwmTulis(int persen);
void terapkanPWMNFT();
void kirimKipasKeSTM32();
void kirimPerintahKipas();
void catatPerintahKipasManual(const String& cmd);
void kelolaSinkronKipas();
void prosesPerintah(String pesan);
void simpanCloudNVS();
bool cloudLogin();
bool cloudRefresh();
void cloudPutLive();
void cloudPutReading();
void cloudPollCommands();
void cloudTick();

// =========================================================================
// 4. FUNGSI JAM SISTEM, AUDIT LOG & KOMUNIKASI UART STM32
// =========================================================================
String formatJamSistem() {
  char buf[12];
  sprintf(buf, "%02d:%02d:%02d", jamSekarang, menitSekarang, detikSekarang);
  return String(buf);
}

String formatHHMM(int h, int m) {
  char buf[8];
  sprintf(buf, "%02d:%02d", h, m);
  return String(buf);
}

void tambahLog(String pesan) {
  String entri = "[" + formatJamSistem() + "] " + pesan;
  Serial.println(entri);
  if (logCount < MAX_LOG) {
    auditLogs[logCount++] = entri;
  } else {
    for (int i = 0; i < MAX_LOG - 1; i++) auditLogs[i] = auditLogs[i + 1];
    auditLogs[MAX_LOG - 1] = entri;
  }
}

void kirimPerintahKeSTM32(String cmd) {
  Serial2.print(cmd + "\n");
  Serial.println("TX -> STM32: " + cmd);
}

// -------------------------------------------------------------------------
// KIPAS PENDINGIN MPPT (STM32 TIM1_CH4): kirim perintah, catat perintah manual,
// verifikasi setpoint lewat telemetri & sinkron ulang saat link tersambung lagi
// -------------------------------------------------------------------------
void kirimKipasKeSTM32() {
  if (fanMode == 0)      kirimPerintahKeSTM32("FAN AUTO");
  else if (fanMode == 2) kirimPerintahKeSTM32("FAN OFF");
  else                   kirimPerintahKeSTM32("FAN=" + String(fanDutyManual));
}

void kirimPerintahKipas() {
  kirimKipasKeSTM32();
  fanCekMulai = millis();
  fanRetry    = 0;
  fanButuhCek = (fanMode != 0);   // AUTO tidak punya target pasti untuk diverifikasi
}

// Dipanggil saat operator mengetik perintah kipas lewat kolom input manual / MQTT "STM:...".
// Tujuannya agar status di Dashboard tetap sama dengan kondisi STM32.
void catatPerintahKipasManual(const String& cmd) {
  String u = cmd; u.toUpperCase();
  String l = cmd; l.toLowerCase();
  if (cmd != u && cmd != l) return;   // Firmware STM32 hanya mengenali huruf kapital penuh / kecil penuh

  if (u == "FAN AUTO" || u == "PUMP AUTO") {
    fanMode = 0;
  } else if (u == "FAN OFF" || u == "PUMP OFF") {
    fanMode = 2;
  } else if (u == "FAN ON" || u == "PUMP ON") {
    fanMode = 1; fanDutyManual = 90;   // Force ON default di STM32 = 90%
  } else if (u.startsWith("FAN=") || u.startsWith("PUMP=")) {
    float v = u.substring(u.indexOf('=') + 1).toFloat();
    if (v < 0.0f) v = 0.0f;
    if (v > 100.0f) v = 100.0f;
    fanMode = 1; fanDutyManual = (int)(v + 0.5f);
  } else {
    return;
  }
  fanCekMulai = millis();
  fanRetry    = 0;
  fanButuhCek = (fanMode != 0);
}

void kelolaSinkronKipas() {
  unsigned long sekarang = millis();

  // 1) Link STM32 baru tersambung / STM32 baru restart -> samakan mode kipas dengan Dashboard
  if (stm32Terhubung && !stm32TerhubungSebelum) {
    kirimPerintahKipas();
    if (fanMode == 1)      tambahLog("Link STM32 aktif: kipas MANUAL " + String(fanDutyManual) + "% dikirim ulang.");
    else if (fanMode == 2) tambahLog("Link STM32 aktif: kipas PAKSA OFF dikirim ulang.");
  }
  stm32TerhubungSebelum = stm32Terhubung;

  // 2) Verifikasi: bandingkan setpoint dengan duty kipas aktual di telemetri STM32
  if (!fanButuhCek || !stm32Terhubung) return;
  if (sekarang - fanCekMulai < 2500UL) return;

  float target = (fanMode == 2) ? 0.0f : (float)fanDutyManual;
  if (fabsf(mppt_PumpDuty - target) <= 3.0f) {
    fanButuhCek = false;              // STM32 sudah mengikuti setpoint
    return;
  }
  if (fanRetry < 2) {
    fanRetry++;
    kirimKipasKeSTM32();              // Perintah UART bisa hilang (tanpa ACK) -> kirim ulang
    fanCekMulai = sekarang;
    tambahLog("Kipas: setpoint belum diikuti STM32, kirim ulang (" + String(fanRetry) + "/2).");
  } else {
    fanButuhCek = false;
    tambahLog("PERINGATAN: STM32 tidak mengikuti setpoint kipas " + String((int)target) + "% (aktual " + String(mppt_PumpDuty, 0) + "%). Cek kabel UART.");
  }
}

void bacaDataUART_STM32() {
  while (Serial2.available() > 0) {
    char c = (char)Serial2.read();
    if (c == '\n') {
      bufferUART_STM32.trim();
      if (bufferUART_STM32.length() > 15) {
        float vpv, ipv, ppv, vconv, iconv, pconv, duty, pduty, lvdc, lvdr, pvwh, pumpwh;
        int n_int, age_stm, h_rtc, m_rtc, s_rtc, smode, lvd_f;

        int parsed = sscanf(bufferUART_STM32.c_str(),
                            "%f,%f,%f,%f,%f,%f,%f,%f,%f,%f,%d,%d,%d,%d,%d,%f,%f,%d,%d",
                            &vpv, &ipv, &ppv, &vconv, &iconv, &pconv,
                            &duty, &pduty, &lvdc, &lvdr,
                            &n_int, &age_stm, &h_rtc, &m_rtc, &s_rtc,
                            &pvwh, &pumpwh, &smode, &lvd_f);

        if (parsed >= 15) {
          mppt_Vpv      = vpv;
          mppt_Ipv      = ipv;
          mppt_Ppv      = ppv;
          mppt_Vconv    = vconv;
          mppt_Iconv    = iconv;
          mppt_Pconv    = pconv;
          mppt_Duty     = duty;
          mppt_PumpDuty = pduty;
          mppt_LVDC     = lvdc;
          mppt_LVDR     = lvdr;
          mppt_NightInt = n_int;

          if (h_rtc >= 0 && h_rtc < 24 && m_rtc >= 0 && m_rtc < 60) {
            jamSekarang   = h_rtc;
            menitSekarang = m_rtc;
            detikSekarang = s_rtc;
          }

          if (parsed >= 17) {
            mppt_pvWh   = pvwh;
            mppt_pumpWh = pumpwh;
          }
          if (parsed == 19) {
            mppt_SysMode = smode;
            mppt_LVDFlag = lvd_f;
          }

          stm32Terhubung   = true;
          waktuTerimaSTM32 = millis();
        }
      }
      bufferUART_STM32 = "";
    } else if (c != '\r') {
      if (bufferUART_STM32.length() < 180) bufferUART_STM32 += c;
      else bufferUART_STM32 = "";
    }
  }

  if (millis() - waktuTerimaSTM32 > 4000) {
    stm32Terhubung = false;
  }
}

void simpanTitikGrafik(float tds, float suhu) {
  String w = formatJamSistem();
  if (histCount < MAX_HIST) {
    histTDS[histCount]    = tds;
    histSuhu[histCount]   = suhu;
    histPVWh[histCount]   = mppt_pvWh;
    histPumpWh[histCount] = mppt_pumpWh;
    histPpv[histCount]    = mppt_Ppv;
    histWaktu[histCount]  = w;
    histCount++;
  } else {
    for (int i = 0; i < MAX_HIST - 1; i++) {
      histTDS[i]    = histTDS[i + 1];
      histSuhu[i]   = histSuhu[i + 1];
      histPVWh[i]   = histPVWh[i + 1];
      histPumpWh[i] = histPumpWh[i + 1];
      histPpv[i]    = histPpv[i + 1];
      histWaktu[i]  = histWaktu[i + 1];
    }
    histTDS[MAX_HIST - 1]    = tds;
    histSuhu[MAX_HIST - 1]   = suhu;
    histPVWh[MAX_HIST - 1]   = mppt_pvWh;
    histPumpWh[MAX_HIST - 1] = mppt_pumpWh;
    histPpv[MAX_HIST - 1]    = mppt_Ppv;
    histWaktu[MAX_HIST - 1]  = w;
  }
}

String dapatkanInfoAgronomi() {
  if (umurHST <= 0) return "Fase Semai (" + String(umurHSS) + " HSS): Jaga kelembaban rockwool, nutrisi 500-600 PPM.";
  if (umurHSP > 0) {
    if (umurHSP <= 10) return "Pembesaran Buah Awal (" + String(umurHSP) + " HSP): Seleksi buah terbaik, target 1500 PPM.";
    if (umurHSP <= 25) return "Pembentukan Netting (" + String(umurHSP) + " HSP): Jaga kestabilan air & kalsium (1500-1600 PPM).";
    if (umurHSP < targetPanenHSP) return "Fase Pemanisan / Sweetening (" + String(umurHSP) + " HSP): Naikkan ke 1800 PPM untuk dongkrak Brix.";
    return "SIAP PANEN (" + String(umurHSP) + " HSP): Umur buah matang optimal!";
  } else {
    if (umurHST <= 7)  return "Adaptasi Pindah Tanam (" + String(umurHST) + " HST): Perakaran awal, target 600-800 PPM.";
    if (umurHST <= 21) return "Vegetatif Aktif (" + String(umurHST) + " HST): Rambatkan sulur & pangkas tunas air bawah (900-1000 PPM).";
    if (umurHST <= 30) return "Polinasi Bunga (" + String(umurHST) + " HST): Kawinkan bunga betina ruas 9-13 pagi hari (1200 PPM).";
    return "Fase Generatif (" + String(umurHST) + " HST): Isi angka HSP jika bunga sudah berhasil diserbuki (1500 PPM).";
  }
}

void terapkanTargetOtomatisUmur() {
  if (!autoSyncPPMUmur) return;
  if (umurHST <= 7) {
    faseTanaman = 1; targetPPM = 600; dosisPerSiklus = 30.0;
  } else if (umurHST <= 21 && umurHSP == 0) {
    faseTanaman = 2; targetPPM = 900; dosisPerSiklus = 40.0;
  } else if (umurHST > 21 && umurHSP == 0) {
    faseTanaman = 3; targetPPM = 1200; dosisPerSiklus = 50.0;
  } else if (umurHSP > 0 && umurHSP <= 25) {
    faseTanaman = 4; targetPPM = 1500; dosisPerSiklus = 60.0;
  } else if (umurHSP > 25) {
    faseTanaman = 5; targetPPM = 1800; dosisPerSiklus = 60.0;
  }
}

// =========================================================================
// 5. MEMORI PERMANEN NVS (TERMASUK WI-FI, mDNS & STATIC IP)
// =========================================================================
void muatMemoriNVS() {
  prefs.begin("scada_melon", true);
  wifiSSID            = prefs.getString("w_ssid", "");
  wifiPass            = prefs.getString("w_pass", "");
  mdnsHost            = prefs.getString("mdns", "melon");
  gunakanStaticIP     = prefs.getBool("st_en", false);
  staticIP_Str        = prefs.getString("st_ip", "");
  staticGW_Str        = prefs.getString("st_gw", "");
  staticSN_Str        = prefs.getString("st_sn", "255.255.255.0");
  apSSID              = prefs.getString("ap_ssid", "SCADA-Melon-IoT");
  apPass              = prefs.getString("ap_pass", "12345678");
  kValue              = prefs.getFloat("kval", 3.4642);
  debitPompaA_mLs     = prefs.getFloat("debA", 1.60);
  debitPompaB_mLs     = prefs.getFloat("debB", 1.60);
  targetPPM           = prefs.getInt("target", 1200);
  toleransiPPM        = prefs.getInt("tol", 50);
  dosisPerSiklus      = prefs.getFloat("dosis", 50.0);
  faseTanaman         = prefs.getInt("fase", 3);
  modeAutoDosing      = prefs.getBool("auto", false);
  kapasitasJeriken    = prefs.getFloat("kapJ", 5000.0);
  sisaNutrisiA_mL     = prefs.getFloat("sisaA", 5000.0);
  sisaNutrisiB_mL     = prefs.getFloat("sisaB", 5000.0);
  totalPakaiA_mL      = prefs.getFloat("totA", 0.0);
  totalPakaiB_mL      = prefs.getFloat("totB", 0.0);
  jedaAdukTandon      = prefs.getULong("jeda", 900000);
  umurHSS             = prefs.getInt("hss", 10);
  umurHST             = prefs.getInt("hst", 1);
  umurHSP             = prefs.getInt("hsp", 0);
  targetPanenHSP      = prefs.getInt("panenHSP", 40);
  autoSyncPPMUmur     = prefs.getBool("syncUmur", false);
  modePompaNFT        = prefs.getInt("modeNFT", 2);
  menitMalamON        = prefs.getInt("nftON", 10);
  menitMalamOFF       = prefs.getInt("nftOFF", 10);
  nftSpeedPersen      = constrain(prefs.getInt("nftSpd", 100), NFT_SPEED_MIN_PERSEN, 100);
  jamSekarang         = prefs.getInt("jamSimpan", 8);
  menitSekarang       = prefs.getInt("mntSimpan", 0);
  gunakanJadwalDosing = prefs.getBool("jDoseOn", true);
  pagiMulaiJam        = prefs.getInt("pMJam", 6);
  pagiMulaiMnt        = prefs.getInt("pMMnt", 30);
  pagiSelesaiJam      = prefs.getInt("pSJam", 8);
  pagiSelesaiMnt      = prefs.getInt("pSMnt", 30);
  soreMulaiJam        = prefs.getInt("sMJam", 16);
  soreMulaiMnt        = prefs.getInt("sMMnt", 0);
  soreSelesaiJam      = prefs.getInt("sSJam", 17);
  soreSelesaiMnt      = prefs.getInt("sSMnt", 45);
  batasDaruratPPM     = prefs.getInt("darurat", 300);
  mqttAktif           = prefs.getBool("mq_en", false);
  mqttBroker          = prefs.getString("mq_host", "broker.emqx.io");
  mqttPort            = prefs.getInt("mq_port", 1883);
  mqttUser            = prefs.getString("mq_user", "");
  mqttPass            = prefs.getString("mq_pass", "");
  mqttTopicTelemetri  = prefs.getString("mq_tpub", "scada_melon/febry/telemetri");
  mqttTopicPerintah   = prefs.getString("mq_tsub", "scada_melon/febry/perintah");
  mqttTopicStatus     = prefs.getString("mq_tsts", "scada_melon/febry/status");
  cloudAktif          = prefs.getBool("cl_en", true);
  cloudEmail          = prefs.getString("cl_mail", "");
  cloudPass           = prefs.getString("cl_pass", "");
  cloudApiKey         = prefs.getString("cl_key", "");
  cloudDbHost         = prefs.getString("cl_host", "melon-nft-5684d-default-rtdb.asia-southeast1.firebasedatabase.app");
  cloudFarmPath       = prefs.getString("cl_farm", "farms/kebun01");
  prefs.end();
}

void simpanMemoriNVS() {
  prefs.begin("scada_melon", false);
  prefs.putFloat("kval", kValue);
  prefs.putFloat("debA", debitPompaA_mLs);
  prefs.putFloat("debB", debitPompaB_mLs);
  prefs.putInt("target", targetPPM);
  prefs.putInt("tol", toleransiPPM);
  prefs.putFloat("dosis", dosisPerSiklus);
  prefs.putInt("fase", faseTanaman);
  prefs.putBool("auto", modeAutoDosing);
  prefs.putFloat("kapJ", kapasitasJeriken);
  prefs.putFloat("sisaA", sisaNutrisiA_mL);
  prefs.putFloat("sisaB", sisaNutrisiB_mL);
  prefs.putFloat("totA", totalPakaiA_mL);
  prefs.putFloat("totB", totalPakaiB_mL);
  prefs.putULong("jeda", jedaAdukTandon);
  prefs.putInt("hss", umurHSS);
  prefs.putInt("hst", umurHST);
  prefs.putInt("hsp", umurHSP);
  prefs.putInt("panenHSP", targetPanenHSP);
  prefs.putBool("syncUmur", autoSyncPPMUmur);
  prefs.putInt("modeNFT", modePompaNFT);
  prefs.putInt("nftON", menitMalamON);
  prefs.putInt("nftOFF", menitMalamOFF);
  prefs.putInt("nftSpd", nftSpeedPersen);
  prefs.putInt("jamSimpan", jamSekarang);
  prefs.putInt("mntSimpan", menitSekarang);
  prefs.putBool("jDoseOn", gunakanJadwalDosing);
  prefs.putInt("pMJam", pagiMulaiJam);
  prefs.putInt("pMMnt", pagiMulaiMnt);
  prefs.putInt("pSJam", pagiSelesaiJam);
  prefs.putInt("pSMnt", pagiSelesaiMnt);
  prefs.putInt("sMJam", soreMulaiJam);
  prefs.putInt("sMMnt", soreMulaiMnt);
  prefs.putInt("sSJam", soreSelesaiJam);
  prefs.putInt("sSMnt", soreSelesaiMnt);
  prefs.putInt("darurat", batasDaruratPPM);
  prefs.end();
}

void simpanCloudNVS() {
  prefs.begin("scada_melon", false);
  prefs.putBool("cl_en", cloudAktif);
  prefs.putString("cl_mail", cloudEmail);
  prefs.putString("cl_pass", cloudPass);
  prefs.putString("cl_key", cloudApiKey);
  prefs.putString("cl_host", cloudDbHost);
  prefs.putString("cl_farm", cloudFarmPath);
  prefs.end();
}

void simpanWiFiNVS(String ssidBaru, String passBaru, String apSsidBaru, String apPassBaru,
                   String hostBaru, bool stEn, String stIP, String stGW, String stSN) {
  prefs.begin("scada_melon", false);
  prefs.putString("w_ssid", ssidBaru);
  prefs.putString("w_pass", passBaru);
  if (apSsidBaru.length() >= 3) prefs.putString("ap_ssid", apSsidBaru);
  if (apPassBaru.length() >= 8) prefs.putString("ap_pass", apPassBaru);
  if (hostBaru.length() >= 2)   prefs.putString("mdns", hostBaru);
  prefs.putBool("st_en", stEn);
  prefs.putString("st_ip", stIP);
  prefs.putString("st_gw", stGW);
  prefs.putString("st_sn", stSN.length() > 6 ? stSN : "255.255.255.0");
  prefs.end();

  wifiSSID        = ssidBaru;
  wifiPass        = passBaru;
  if (apSsidBaru.length() >= 3) apSSID = apSsidBaru;
  if (apPassBaru.length() >= 8) apPass = apPassBaru;
  if (hostBaru.length() >= 2)   mdnsHost = hostBaru;
  gunakanStaticIP = stEn;
  staticIP_Str    = stIP;
  staticGW_Str    = stGW;
  staticSN_Str    = stSN.length() > 6 ? stSN : "255.255.255.0";
}

void simpanMQTTNVS(bool en, String host, int port, String user, String pass, String tPub, String tSub) {
  prefs.begin("scada_melon", false);
  prefs.putBool("mq_en", en);
  if (host.length() >= 3) prefs.putString("mq_host", host);
  if (port > 0)           prefs.putInt("mq_port", port);
  prefs.putString("mq_user", user);
  prefs.putString("mq_pass", pass);
  if (tPub.length() >= 3) prefs.putString("mq_tpub", tPub);
  if (tSub.length() >= 3) prefs.putString("mq_tsub", tSub);
  prefs.end();

  mqttAktif = en;
  if (host.length() >= 3) mqttBroker = host;
  if (port > 0)           mqttPort   = port;
  mqttUser = user;
  mqttPass = pass;
  if (tPub.length() >= 3) mqttTopicTelemetri = tPub;
  if (tSub.length() >= 3) mqttTopicPerintah  = tSub;
}

// =========================================================================
// 6. LOGIKA JADWAL POMPA UTAMA NFT & DETEKSI STABILISASI ALIRAN (60 DETIK)
// =========================================================================
bool apakahWaktuSiang() {
  return (jamSekarang >= jamMulaiSiang && jamSekarang < jamMulaiMalam);
}

String infoSiklusNFT = "SIANG (NONSTOP)";

// --- PWM Pompa NFT (kompatibel ESP32 Arduino core 2.x dan 3.x) ---
void nftPwmTulis(int persen) {
  if (persen < 0)   persen = 0;
  if (persen > 100) persen = 100;
  int raw = (int)(((long)persen * NFT_PWM_MAX_RAW) / 100L);
  if (raw == nftPwmRawTerakhir) return;
  nftPwmRawTerakhir = raw;
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcWrite(POMPA_NFT_PIN, raw);
#else
  ledcWrite(NFT_PWM_CH, raw);
#endif
}

void nftPwmInit() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
  ledcAttach(POMPA_NFT_PIN, NFT_PWM_FREQ, NFT_PWM_RES_BIT);
#else
  ledcSetup(NFT_PWM_CH, NFT_PWM_FREQ, NFT_PWM_RES_BIT);
  ledcAttachPin(POMPA_NFT_PIN, NFT_PWM_CH);
#endif
  nftPwmRawTerakhir = -1;
  nftPwmTulis(0);
}

// Menentukan output PWM: 0% jika pompa OFF (jadwal/manual/LVD), selain itu = setpoint slider
// (didahului hentakan start 100% singkat bila setpoint rendah agar motor pasti berputar).
void terapkanPWMNFT() {
  int target = 0;
  if (statusRelaiNFT) {
    if (nftKickAktif && (millis() - nftKickMulai < NFT_KICK_MS)) {
      target = 100;
    } else {
      nftKickAktif = false;
      target = nftSpeedPersen;
    }
  } else {
    nftKickAktif = false;
  }
  nftPwmAktifPersen = target;
  nftPwmTulis(target);
}

void setRelaiNFT(bool nyala) {
  statusRelaiNFT = nyala;
  if (nyala && !statusRelaiNFTSebelum) {
    waktuMulaiON_NFT = millis();
    if (nftSpeedPersen < NFT_KICK_PERSEN_BAWAH) {
      nftKickAktif = true;
      nftKickMulai = millis();
    }
  }
  statusRelaiNFTSebelum = nyala;
  terapkanPWMNFT();
}

void kelolaJadwalPompaNFT() {
  unsigned long sekarang = millis();

  if (stm32Terhubung && mppt_LVDFlag == 1) {
    setRelaiNFT(false);
    infoSiklusNFT = "LVD CUT-OFF: BATERAI LOW (<" + String(mppt_LVDC, 1) + "V)";
    return;
  }

  if (modePompaNFT == 0) {
    setRelaiNFT(false);
    infoSiklusNFT = "MANUAL: MATI (OFF)";
    return;
  }

  if (modePompaNFT == 1) {
    setRelaiNFT(true);
    infoSiklusNFT = "MANUAL: ON 24 JAM";
    return;
  }

  bool sedangMengadukPupuk = sudahPernahSuntik && ((sekarang - waktuSuntikTerakhir) < jedaAdukTandon);
  if (sedangMengadukPupuk) {
    setRelaiNFT(true);
    infoSiklusNFT = "AUTO: ON (ADUK PUPUK)";
    return;
  }

  if (apakahWaktuSiang()) {
    setRelaiNFT(true);
    waktuUbahSiklusNFT = sekarang;
    infoSiklusNFT = "SIANG: ON NONSTOP";
  } else {
    unsigned long batasDurasi_ms = statusRelaiNFT ? (menitMalamON * 60000UL) : (menitMalamOFF * 60000UL);
    unsigned long berjalan_ms    = sekarang - waktuUbahSiklusNFT;

    if (berjalan_ms >= batasDurasi_ms) {
      setRelaiNFT(!statusRelaiNFT);
      waktuUbahSiklusNFT = sekarang;
      berjalan_ms = 0;
    }

    unsigned long sisaDetik = (batasDurasi_ms - berjalan_ms) / 1000UL;
    char buf[36];
    sprintf(buf, "MALAM: %s (%02lu:%02lu)", statusRelaiNFT ? "NYALA" : "ISTIRAHAT", sisaDetik / 60, sisaDetik % 60);
    infoSiklusNFT = String(buf);
  }
}

bool apakahAliranSiapDibaca() {
  if (!statusRelaiNFT) {
    statusBacaSensor = "HOLD (POMPA NFT OFF)";
    return false;
  }
  unsigned long durasiNyala = millis() - waktuMulaiON_NFT;
  if (sudahBacaAwal && durasiNyala < jedaStabilAliran_ms) {
    unsigned long sisa = (jedaStabilAliran_ms - durasiNyala) / 1000UL;
    statusBacaSensor = "TUNGGU ALIRAN (" + String(sisa) + "s)";
    return false;
  }
  statusBacaSensor = "AKTIF MEMBACA (FLOW OK)";
  return true;
}

bool apakahDalamJendelaDosing() {
  if (!gunakanJadwalDosing) return true;

  int menitSkrg = (jamSekarang * 60) + menitSekarang;
  int pMulai    = (pagiMulaiJam * 60) + pagiMulaiMnt;
  int pSelesai  = (pagiSelesaiJam * 60) + pagiSelesaiMnt;
  int sMulai    = (soreMulaiJam * 60) + soreMulaiMnt;
  int sSelesai  = (soreSelesaiJam * 60) + soreSelesaiMnt;

  bool diPagi = (menitSkrg >= pMulai && menitSkrg <= pSelesai);
  bool diSore = (menitSkrg >= sMulai && menitSkrg <= sSelesai);
  return (diPagi || diSore);
}

void kelolaJamSistem() {
  unsigned long sekarang = millis();
  if (sekarang - miliDetikJamTerakhir >= 1000UL) {
    miliDetikJamTerakhir += 1000UL;

    if (!stm32Terhubung) {
      struct tm timeinfo;
      if (WiFi.status() == WL_CONNECTED && getLocalTime(&timeinfo, 5)) {
        jamSekarang   = timeinfo.tm_hour;
        menitSekarang = timeinfo.tm_min;
        detikSekarang = timeinfo.tm_sec;
      } else {
        detikSekarang++;
        if (detikSekarang >= 60) {
          detikSekarang = 0;
          menitSekarang++;
          if (menitSekarang >= 60) {
            menitSekarang = 0;
            jamSekarang++;
            if (jamSekarang >= 24) {
              jamSekarang = 0;
              umurHSS++;
              if (umurHST > 0) umurHST++;
              if (umurHSP > 0) umurHSP++;
              terapkanTargetOtomatisUmur();
              simpanMemoriNVS();
              tambahLog("Pergantian hari otomatis (00:00): " + String(umurHST) + " HST.");
            }
          }
        }
      }
    }
  }
}

// =========================================================================
// 7. HALAMAN WEB DASHBOARD SCADA INDUSTRI (MONOKROM + mDNS + STATIC IP)
// =========================================================================
const char halamanHTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="id">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <title>Industrial SCADA - Smart Melon & MPPT MShOA</title>
  <style>
    :root {
      --bg: #090d16;
      --card: #111827;
      --card-sub: #0f172a;
      --border: #1f2937;
      --border-light: #334155;
      --btn-bg: #1e293b;
      --btn-hover: #334155;
      --btn-active: #3b4252;
      --accent: #475569;
      --accent-active: #64748b;
      --danger: #7f1d1d;
      --text: #f3f4f6;
      --muted: #9ca3af;
    }
    * { box-sizing: border-box; }
    body { font-family: 'Segoe UI', system-ui, -apple-system, sans-serif; background: var(--bg); color: var(--text); margin: 0; padding: 12px; }
    .container { max-width: 1180px; margin: auto; }
    .topbar { display:flex; flex-wrap:wrap; justify-content:space-between; align-items:center; background:var(--card); padding:14px 18px; border-radius:10px; margin-bottom:12px; border:1px solid var(--border-light); }
    .topbar h1 { margin:0; font-size:1.15rem; font-weight:700; color:#e5e7eb; letter-spacing:0.3px; }
    .diag-bar { display:flex; gap:14px; font-size:0.78rem; color:var(--muted); flex-wrap:wrap; margin-top:5px; align-items:center; }
    .badge { padding:4px 10px; border-radius:6px; font-weight:600; font-size:0.76rem; letter-spacing:0.4px; }
    .bg-ok { background:#1e293b; color:#e2e8f0; border:1px solid #475569; }
    .bg-warn { background:#1f2937; color:#cbd5e1; border:1px solid #374151; }
    .bg-err { background:var(--danger); color:#fecaca; border:1px solid #b91c1c; animation: pulse 1.4s infinite; }
    @keyframes pulse { 0%,100%{opacity:1;} 50%{opacity:0.6;} }
    .alarm-banner { display:none; background:var(--danger); border:1px solid #dc2626; color:#fff; padding:12px 16px; border-radius:8px; margin-bottom:12px; justify-content:space-between; align-items:center; }
    .grid-4 { display:grid; grid-template-columns:repeat(auto-fit, minmax(210px, 1fr)); gap:12px; margin-bottom:12px; }
    .grid-3 { display:grid; grid-template-columns:repeat(auto-fit, minmax(150px, 1fr)); gap:10px; margin-bottom:10px; }
    .grid-2 { display:grid; grid-template-columns:repeat(auto-fit, minmax(340px, 1fr)); gap:12px; margin-bottom:12px; }
    .card { background:var(--card); border:1px solid var(--border); border-radius:10px; padding:14px; }
    .card-title { font-size:0.75rem; color:var(--muted); text-transform:uppercase; letter-spacing:0.7px; font-weight:600; margin-bottom:10px; display:flex; justify-content:space-between; align-items:center; border-bottom:1px solid var(--border); padding-bottom:6px; }
    .big-val { font-size:2.0rem; font-weight:700; color:#f9fafb; line-height:1.1; }
    .sub-val { font-size:0.78rem; color:var(--muted); margin-top:6px; }
    .prog-wrap { background:var(--card-sub); height:10px; border-radius:6px; overflow:hidden; margin:8px 0; border:1px solid var(--border-light); }
    .prog-fill { height:100%; background:#64748b; transition:width 0.4s; }
    .btn-grid { display:grid; grid-template-columns:repeat(auto-fit, minmax(135px, 1fr)); gap:8px; }
    button { padding:9px 12px; border:1px solid var(--border-light); border-radius:6px; font-weight:600; cursor:pointer; background:var(--btn-bg); color:#e2e8f0; font-size:0.8rem; transition:background 0.15s, border-color 0.15s; }
    button:hover { background:var(--btn-hover); border-color:#64748b; }
    button:active { transform:scale(0.98); }
    .btn-primary { background:#334155; border-color:#64748b; color:#fff; }
    .btn-primary:hover { background:#475569; }
    .btn-active { background:#475569 !important; border:1.5px solid #cbd5e1 !important; color:#ffffff !important; }
    .btn-danger { background:#451a1a; border-color:#7f1d1d; color:#fca5a5; }
    .btn-danger:hover { background:#7f1d1d; color:#fff; }
    .form-grid { display:grid; grid-template-columns:repeat(auto-fit, minmax(125px, 1fr)); gap:10px; }
    label { font-size:0.73rem; color:var(--muted); display:block; margin-bottom:4px; }
    input, select { width:100%; padding:7px 9px; border-radius:6px; border:1px solid var(--border-light); background:var(--card-sub); color:#f3f4f6; font-size:0.86rem; }
    input:focus, select:focus { outline:none; border-color:#64748b; }
    canvas { width:100%; height:220px; background:var(--card-sub); border-radius:6px; border:1px solid var(--border); }
    .log-box { background:var(--card-sub); border:1px solid var(--border); border-radius:6px; height:190px; overflow-y:auto; padding:8px 12px; font-family:Consolas, monospace; font-size:0.78rem; color:#cbd5e1; }
    .log-line { padding:3px 0; border-bottom:1px solid #1e293b; }
    .age-box { background:var(--card-sub); border:1px solid var(--border); border-radius:8px; padding:10px; text-align:center; }
    .age-num { font-size:1.6rem; font-weight:700; color:#f3f4f6; }
    .age-lbl { font-size:0.72rem; color:var(--muted); margin-top:3px; }
    .agro-hint { background:var(--card-sub); border-left:3px solid #64748b; padding:9px 12px; border-radius:4px; font-size:0.81rem; color:#d1d5db; margin-top:8px; }
    .sec-label { font-size:0.72rem; color:var(--muted); text-transform:uppercase; letter-spacing:0.6px; font-weight:600; margin-bottom:8px; }
    .slider-head { display:flex; justify-content:space-between; font-size:0.82rem; color:var(--muted); margin-bottom:2px; }
    .slider-head b { color:#f3f4f6; }
    input[type=range] { padding:0; border:none; background:transparent; height:30px; accent-color:#94a3b8; cursor:pointer; }
    .hint { font-size:0.76rem; color:var(--muted); line-height:1.45; margin-top:8px; }
    .hint code { background:var(--card-sub); border:1px solid var(--border); border-radius:4px; padding:0 4px; color:#cbd5e1; }
    .inline-set { display:flex; gap:6px; }
    .inline-set input { min-width:0; }
    .inline-set button { padding:6px 12px; white-space:nowrap; }
  </style>
</head>
<body>
<div class="container">
  <!-- TOP DIAGNOSTIC BAR -->
  <div class="topbar">
    <div>
      <h1>INDUSTRIAL SCADA — SMART MELON AUTODOSING & MPPT CONTROLLER</h1>
      <div class="diag-bar">
        <span>Jam: <b id="jam" style="color:#fff">08:00:00</b> <button style="padding:3px 8px; font-size:0.72rem; margin-left:4px;" onclick="sinkronJamHP()">Sync Jam ke RTC</button></span>
        <span>UART STM32: <b id="stm_link" style="color:#e2e8f0">MENUNGGU...</b></span>
        <span>Sensor: <b id="sens_st" style="color:#e2e8f0">AKTIF</b></span>
        <span>Wi-Fi: <b id="w_ssid_top">-</b> (<b id="rssi">0</b> dBm)</span>
        <span>Domain: <b id="mdns_top" style="color:#fff">http://melon.local</b></span>
        <span>IP: <b id="ip" style="color:#fff">192.168.4.1</b> (<span id="ip_mode">DHCP</span>)</span>
        <span>MQTT Cloud: <b id="mqtt_top" style="color:#e2e8f0">OFFLINE</b></span>
      </div>
    </div>
    <div><span id="st_badge" class="badge bg-ok">STANDBY</span></div>
  </div>

  <!-- ALARM BANNER -->
  <div id="alarm_box" class="alarm-banner">
    <div><b>INTERLOCK ALARM AKTIF:</b> <span id="alarm_txt"></span> (Pompa dikunci demi keamanan tandon)</div>
    <button class="btn-primary" onclick="kirimCmd('reset_alarm')">RESET ALARM</button>
  </div>

  <!-- ROW 1: KPI TELEMETRY NUTRISI & INVENTARIS -->
  <div class="grid-4">
    <div class="card">
      <div class="card-title"><span>KEPEKATAN NUTRISI (TDS)</span><span>ADC: <b id="adc">0</b></span></div>
      <div class="big-val"><span id="tds">0</span> <small style="font-size:0.95rem; color:var(--muted)">PPM</small></div>
      <div class="sub-val">Target: <b id="t_ppm" style="color:#e5e7eb">1200</b> PPM (±<span id="tol">50</span>) <button style="padding:2px 6px; font-size:0.68rem; float:right;" onclick="kirimCmd('baca_paksa')">Baca Paksa</button></div>
    </div>
    <div class="card">
      <div class="card-title"><span>SUHU AIR (U-TRAP)</span><span>DS18B20</span></div>
      <div class="big-val"><span id="suhu">0.0</span> <small style="font-size:0.95rem; color:var(--muted)">°C</small></div>
      <div class="sub-val" id="sub_sens">Kompensasi Suhu Otomatis</div>
    </div>
    <div class="card">
      <div class="card-title"><span>STOK JERIKEN A</span><span id="persenA">100%</span></div>
      <div style="font-size:1.25rem; font-weight:700"><span id="sisaA">5000</span> <small style="color:var(--muted)">mL</small></div>
      <div class="prog-wrap"><div id="barA" class="prog-fill" style="width:100%;"></div></div>
      <div class="sub-val">Total Terpakai: <b id="totA">0</b> mL</div>
    </div>
    <div class="card">
      <div class="card-title"><span>STOK JERIKEN B</span><span id="persenB">100%</span></div>
      <div style="font-size:1.25rem; font-weight:700"><span id="sisaB">5000</span> <small style="color:var(--muted)">mL</small></div>
      <div class="prog-wrap"><div id="barB" class="prog-fill" style="width:100%;"></div></div>
      <div class="sub-val">Total Terpakai: <b id="totB">0</b> mL</div>
    </div>
  </div>

  <!-- ROW 2: JADWAL JAM AUTODOSING (PAGI & SORE) -->
  <div class="card" style="margin-bottom:12px;">
    <div class="card-title">
      <span>JADWAL JAM KERJA AUTODOSING (MODE PAGI & SORE — OPTIMASI KERAN PELAMPUNG)</span>
      <span id="jdose_badge" class="badge bg-ok">JADWAL PAGI & SORE: AKTIF</span>
    </div>
    <div class="grid-2" style="margin-bottom:0; align-items:center;">
      <div>
        <div style="font-size:0.95rem; font-weight:600; color:#e5e7eb; margin-bottom:6px;" id="jdose_info">Sesi Pagi: 06:30–08:30 | Sesi Sore: 16:00–17:45</div>
        <div style="font-size:0.78rem; color:var(--muted); margin-bottom:10px; line-height:1.45;">
          • <b>Siang Hari:</b> Dosing ditahan sementara saat air keran pelampung masuk agar tanaman menyerap air segar tanpa stres osmotik.<br>
          • <b>Sore Hari:</b> Mengembalikan PPM ke target utama setelah penguapan siang selesai.<br>
          • <b>Interlock Aliran:</b> Sensor TDS otomatis berhenti membaca saat Pompa NFT mati & menunggu <b>60 detik</b> setelah pompa menyala.
        </div>
        <div class="btn-grid">
          <button id="btnJDose1" class="btn-active" onclick="setModeJadwalDosing(1)">JADWAL PAGI & SORE (HEMAT)</button>
          <button id="btnJDose0" onclick="setModeJadwalDosing(0)">BEBAS 24 JAM (NONSTOP)</button>
        </div>
      </div>
      <div class="form-grid" style="align-items:end;">
        <div><label>Pagi Mulai (HH:MM)</label><input type="time" id="in_p_mulai" value="06:30"></div>
        <div><label>Pagi Selesai (HH:MM)</label><input type="time" id="in_p_selesai" value="08:30"></div>
        <div><label>Sore Mulai (HH:MM)</label><input type="time" id="in_s_mulai" value="16:00"></div>
        <div><label>Sore Selesai (HH:MM)</label><input type="time" id="in_s_selesai" value="17:45"></div>
        <div><label>Drop Darurat Siang (PPM)</label><input type="number" id="in_darurat" min="100" max="800" step="50"></div>
        <div><button class="btn-primary" style="width:100%" onclick="simpanJadwalDosing()">SIMPAN JADWAL DOSING</button></div>
      </div>
    </div>
  </div>

  <!-- ROW 3: PANEL MONITORING & KONTROL MPPT MShOA (STM32F407 VIA UART) -->
  <div class="card" style="margin-bottom:12px;">
    <div class="card-title">
      <span>TELEMETRI & KENDALI SOLAR MPPT MShOA (STM32F407 BUCK CONVERTER — 150Wp / 30Ah)</span>
      <span id="mppt_badge" class="badge bg-ok">MODE: MShOA MPPT</span>
    </div>
    <div class="grid-4" style="margin-bottom:10px;">
      <div class="age-box">
        <div class="age-num"><span id="m_ppv">0.0</span> <small style="font-size:0.8rem; color:var(--muted)">W</small></div>
        <div class="age-lbl"><b>Daya Panel Surya (PV)</b><br><span id="m_vpv">0.0</span> V &nbsp;|&nbsp; <span id="m_ipv">0.00</span> A</div>
      </div>
      <div class="age-box">
        <div class="age-num"><span id="m_vbat">0.0</span> <small style="font-size:0.8rem; color:var(--muted)">V</small></div>
        <div class="age-lbl"><b>Baterai 30Ah (Buck Out)</b><br><span id="m_ibat">0.00</span> A &nbsp;|&nbsp; <span id="m_pbat">0.0</span> W</div>
      </div>
      <div class="age-box">
        <div class="age-num"><span id="m_duty">0.0</span> <small style="font-size:0.8rem; color:var(--muted)">%</small></div>
        <div class="age-lbl"><b>Duty Cycle PWM Buck</b><br>Efisiensi: <b id="m_eff">0</b>%</div>
      </div>
      <div class="age-box">
        <div class="age-num"><span id="m_pvwh">0.0</span> <small style="font-size:0.8rem; color:var(--muted)">Wh</small></div>
        <div class="age-lbl"><b>Produksi Surya Hari Ini</b><br>Beban Pompa: <b id="m_pwh">0.0</b> Wh</div>
      </div>
    </div>
    <div class="btn-grid">
      <button onclick="cmdSTM('MPPT')">MODE MShOA MPPT</button>
      <button onclick="cmdSTM('SWEEP')">SWEEP SCAN PV</button>
      <button onclick="cmdSTM('CV ON')">CV CHARGING: ON</button>
      <button onclick="cmdSTM('CV OFF')">CV CHARGING: OFF</button>
      <button onclick="cmdSTM('RESET WH')">RESET Wh HARIAN</button>
      <button class="btn-danger" onclick="cmdSTM('Reset')">RESET PWM (0%)</button>
    </div>
  </div>

  <!-- ROW 3B: PANEL INPUT KENDALI STM32 + SLIDER KIPAS PENDINGIN MPPT -->
  <div class="card" style="margin-bottom:12px;">
    <div class="card-title">
      <span>PANEL INPUT KENDALI STM32 — SLIDER KIPAS PENDINGIN & PERINTAH MANUAL (UART2)</span>
      <span id="fan_badge" class="badge bg-ok">KIPAS: AUTO</span>
    </div>
    <div class="grid-2" style="margin-bottom:0; align-items:start;">
      <div>
        <div class="sec-label">Kecepatan Kipas Pendingin MPPT (PWM TIM1_CH4)</div>
        <div class="slider-head"><span>Setpoint: <b id="fan_set_lbl">50%</b></span><span>Aktual di STM32: <b id="fan_act_lbl">--</b></span></div>
        <input type="range" id="sl_fan" min="0" max="100" step="5" value="50" oninput="kipasGeser(this.value)" onchange="kipasLepas(this.value)">
        <div class="btn-grid" style="margin-top:8px;">
          <button id="fan_m0" class="btn-active" onclick="setModeKipas('auto')">AUTO (IKUT ARUS)</button>
          <button id="fan_m1" onclick="setModeKipas('manual')">MANUAL (SLIDER)</button>
          <button id="fan_m2" class="btn-danger" onclick="setModeKipas('off')">PAKSA OFF</button>
        </div>
        <div class="hint">
          • <b>AUTO:</b> kipas mengikuti arus output buck (default firmware STM32).<br>
          • <b>MANUAL:</b> geser slider 0–100 %. Kipas tidak lagi mengikuti arus, jadi pantau suhu heatsink MOSFET.<br>
          • Mode kipas tidak disimpan permanen: setelah ESP32 restart kembali ke AUTO.
        </div>
      </div>
      <div>
        <div class="sec-label">Input Perintah Manual ke STM32</div>
        <div class="inline-set">
          <input type="text" id="in_stm_cmd" maxlength="30" placeholder="contoh: CV_SET=14.4" onkeydown="if(event.key==='Enter') kirimPerintahManual()">
          <button class="btn-primary" onclick="kirimPerintahManual()">KIRIM</button>
        </div>
        <div class="hint">
          Contoh: <code>MPPT</code> <code>SWEEP</code> <code>DUTY=45</code> <code>CV_SET=14.4</code> <code>FAN=70</code> <code>FAN AUTO</code> <code>LVDC=11.5</code><br>
          Maksimal 30 karakter. Penulisan huruf besar/kecil mengikuti yang dikenali firmware STM32. Hasilnya terlihat di telemetri &amp; Audit Trail.
        </div>
        <div style="margin-top:12px;">
          <button class="btn-danger" onclick="resetSTM32()">RESET STM32 (SYS_RESET)</button>
        </div>
      </div>
    </div>

    <div class="sec-label" style="margin-top:16px;">Parameter STM32 (dikirim sebagai perintah UART)</div>
    <div class="form-grid" style="grid-template-columns:repeat(auto-fit, minmax(200px, 1fr));">
      <div><label>Duty Manual Buck (0–99 %)</label>
        <div class="inline-set"><input type="number" id="p_duty" min="0" max="99" step="1" placeholder="45"><button onclick="kirimParam('DUTY=','p_duty',0,99,'Duty manual akan MENONAKTIFKAN mode MPPT dan proteksi CV (risiko overcharge baterai). Lanjutkan?')">SET</button></div></div>
      <div><label>Target CV Baterai (11–16 V)</label>
        <div class="inline-set"><input type="number" id="p_cv" min="11" max="16" step="0.1" placeholder="14.4"><button onclick="kirimParam('CV_SET=','p_cv',11,16)">SET</button></div></div>
      <div><label>LVD Cut-off (9–14 V) · aktif <b id="cur_lvdc">-</b></label>
        <div class="inline-set"><input type="number" id="p_lvdc" min="9" max="14" step="0.1" placeholder="11.5"><button onclick="kirimParam('LVDC=','p_lvdc',9,14)">SET</button></div></div>
      <div><label>LVD Recovery (9–15 V) · aktif <b id="cur_lvdr">-</b></label>
        <div class="inline-set"><input type="number" id="p_lvdr" min="9" max="15" step="0.1" placeholder="11.9"><button onclick="kirimParam('LVDR=','p_lvdr',9,15)">SET</button></div></div>
      <div><label>Kipas AUTO: mati jika arus &lt; (0.1–5 A)</label>
        <div class="inline-set"><input type="number" id="p_foff" min="0.1" max="5" step="0.1" placeholder="0.5"><button onclick="kirimParam('F_OFF=','p_foff',0.1,5)">SET</button></div></div>
      <div><label>Kipas AUTO: 50% jika arus &gt; (0.2–10 A)</label>
        <div class="inline-set"><input type="number" id="p_fmid" min="0.2" max="10" step="0.1" placeholder="1.0"><button onclick="kirimParam('F_MID=','p_fmid',0.2,10)">SET</button></div></div>
      <div><label>Kipas AUTO: 90% jika arus &gt; (0.5–15 A)</label>
        <div class="inline-set"><input type="number" id="p_fhigh" min="0.5" max="15" step="0.1" placeholder="2.0"><button onclick="kirimParam('F_HIGH=','p_fhigh',0.5,15)">SET</button></div></div>
    </div>
  </div>

  <!-- ROW 4: KONTROL JADWAL POMPA SIRKULASI UTAMA NFT (SIANG / MALAM) -->
  <div class="card" style="margin-bottom:12px;">
    <div class="card-title">
      <span>MANAJEMEN ENERGI & JADWAL POMPA SIRKULASI UTAMA NFT (GPIO 14)</span>
      <span id="nft_badge" class="badge bg-ok">POMPA NFT: MENYALA</span>
    </div>
    <div class="grid-2" style="margin-bottom:0; align-items:center;">
      <div>
        <div style="font-size:0.95rem; font-weight:600; color:#e5e7eb; margin-bottom:6px;" id="nft_info">SIANG: ON NONSTOP (06:00 - 18:00)</div>
        <div style="font-size:0.78rem; color:var(--muted); margin-bottom:10px; line-height:1.45;">
          • <b>Siang (06:00–18:00):</b> Menyala 100% Nonstop (Tenaga Panel Surya 150 Wp)<br>
          • <b>Malam (18:00–06:00):</b> Mode Hemat Baterai 30Ah (<span id="lbl_on">10</span> Menit ON / <span id="lbl_off">10</span> Menit OFF)<br>
          • <b>Proteksi LVD Baterai:</b> Cut-Off &lt; <b id="lbl_lvdc">11.5</b>V &nbsp;|&nbsp; Recovery &ge; <b id="lbl_lvdr">11.9</b>V
        </div>
        <div class="btn-grid">
          <button id="nft_m2" class="btn-active" onclick="setModeNFT(2)">AUTO JADWAL SIANG/MALAM</button>
          <button id="nft_m1" onclick="setModeNFT(1)">PAKSA ON 24 JAM</button>
          <button id="nft_m0" onclick="setModeNFT(0)">MATIKAN POMPA NFT</button>
        </div>
      </div>
      <div class="form-grid" style="align-items:end;">
        <div><label>Malam Nyala (Menit)</label><input type="number" id="in_nft_on" min="1" max="120"></div>
        <div><label>Malam Mati (Menit)</label><input type="number" id="in_nft_off" min="1" max="120"></div>
        <div><button class="btn-primary" style="width:100%" onclick="simpanJadwalNFT()">SIMPAN SIKLUS MALAM</button></div>
      </div>
    </div>
    <div style="margin-top:14px; padding-top:12px; border-top:1px solid var(--border);">
      <div class="sec-label">Kecepatan Pompa NFT (PWM GPIO 14)</div>
      <div class="slider-head"><span>Setpoint saat menyala: <b id="nft_set_lbl">100%</b></span><span>Output PWM aktual: <b id="nft_pwm_lbl">0%</b></span></div>
      <input type="range" id="sl_nft" min="30" max="100" step="5" value="100" oninput="nftGeser(this.value)" onchange="nftLepas(this.value)">
      <div class="hint">
        • Berlaku di semua mode (AUTO jadwal &amp; ON 24 jam). Saat pompa istirahat / OFF / LVD cut-off, output tetap 0 %.<br>
        • Batas bawah <b id="nft_min_lbl">30</b> % agar pompa tidak macet. Jika setpoint rendah, pompa diberi hentakan 100 % singkat saat mulai menyala.<br>
        • Kecepatan lebih rendah = debit sirkulasi turun &amp; hemat baterai, pastikan air tetap mengalir merata di seluruh talang NFT.
      </div>
    </div>
  </div>

  <!-- ROW 5: KALENDER UMUR TANAMAN MELON (HSS, HST, HSP) -->
  <div class="card" style="margin-bottom:12px;">
    <div class="card-title">
      <span>KALENDER FENOLOGI & UMUR TANAMAN MELON (50 LUBANG / 100 TANAMAN)</span>
      <span id="panen_badge" class="badge bg-ok">Estimasi Panen: -- Hari Lagi</span>
    </div>
    <div class="grid-3">
      <div class="age-box">
        <div class="age-num"><span id="v_hss">10</span> <small style="font-size:0.85rem; color:var(--muted)">HSS</small></div>
        <div class="age-lbl"><b>Hari Setelah Semai</b></div>
      </div>
      <div class="age-box">
        <div class="age-num"><span id="v_hst">1</span> <small style="font-size:0.85rem; color:var(--muted)">HST</small></div>
        <div class="age-lbl"><b>Hari Setelah Tanam</b> (Sync STM32)</div>
      </div>
      <div class="age-box">
        <div class="age-num"><span id="v_hsp">0</span> <small style="font-size:0.85rem; color:var(--muted)">HSP</small></div>
        <div class="age-lbl"><b>Hari Setelah Polinasi</b> (Target <span id="v_thsp">40</span> HSP)</div>
      </div>
    </div>
    <div class="prog-wrap"><div id="barPanen" class="prog-fill" style="width:10%;"></div></div>
    <div id="agro_txt" class="agro-hint">Memuat rekomendasi fase budidaya...</div>

    <div class="form-grid" style="margin-top:12px; align-items:end;">
      <div><label>Set Umur HSS (Hari)</label><input type="number" id="in_hss" min="0"></div>
      <div><label>Set Umur HST (Hari)</label><input type="number" id="in_hst" min="0"></div>
      <div><label>Set Umur HSP (Bunga)</label><input type="number" id="in_hsp" min="0"></div>
      <div><label>Target Panen (HSP)</label><input type="number" id="in_thsp" min="30" max="55"></div>
      <div><button class="btn-primary" style="width:100%" onclick="simpanUmur()">UPDATE UMUR</button></div>
      <div><button style="width:100%" onclick="kirimCmd('plus_hari')">+1 HARI MANUAL</button></div>
    </div>
  </div>

  <!-- ROW 6: REAL-TIME TREND CHART & CROP STAGE PRESETS -->
  <div class="grid-2">
    <div class="card">
      <div class="card-title">
        <span>GRAFIK TREN REAL-TIME (TDS PPM vs SUHU °C)</span>
        <span>━ TDS &nbsp;┅ Target &nbsp;━ Suhu</span>
      </div>
      <canvas id="chartCanvas" width="500" height="155" style="height:155px; margin-bottom:10px;"></canvas>
      <div class="card-title" style="margin-top:4px;">
        <span>GRAFIK PENDAPATAN ENERGI & DAYA MPPT (Wh & W)</span>
        <span>━ PV (Wh) &nbsp;┅ Beban (Wh) &nbsp;━ Daya PV (W)</span>
      </div>
      <canvas id="chartMPPTCanvas" width="500" height="155" style="height:155px;"></canvas>
    </div>

    <div class="card">
      <div class="card-title">
        <span>PRESET FASE NUTRISI & INVENTARIS</span>
        <button id="btnSyncUmur" style="padding:3px 9px; font-size:0.7rem;" onclick="kirimCmd('toggle_sync_umur')">AUTO-PPM IKUT UMUR: OFF</button>
      </div>
      <div class="btn-grid" style="margin-bottom:12px;">
        <button id="f1" onclick="pilihFase(1,600,30)">1. Semai (600 PPM)</button>
        <button id="f2" onclick="pilihFase(2,900,40)">2. Veg Awal (900 PPM)</button>
        <button id="f3" onclick="pilihFase(3,1200,50)">3. Polinasi (1200 PPM)</button>
        <button id="f4" onclick="pilihFase(4,1500,60)">4. Buah (1500 PPM)</button>
        <button id="f5" onclick="pilihFase(5,1800,60)">5. Manis (1800 PPM)</button>
        <button onclick="kirimCmd('refill')">ISI PENUH JERIKEN</button>
        <button style="grid-column: span 2;" onclick="if(confirm('Yakin ingin mereset Total Pemakaian Pekatan A & B menjadi 0 mL?')) kirimCmd('reset_total')">RESET TOTAL PEMAKAIAN A & B (0 mL)</button>
      </div>
      <div class="card-title"><span>PANEL KENDALI POMPA DOSING & KALIBRASI</span></div>
      <div class="btn-grid">
        <button id="btnAuto" class="btn-primary" onclick="kirimCmd('toggle_auto')">AUTO DOSING: OFF</button>
        <button onclick="kirimCmd('priming')">PRIMING SELANG (5s)</button>
        <button onclick="kirimCmd('kal_a')">KALIBRASI POMPA A (10s)</button>
        <button onclick="kirimCmd('kal_b')">KALIBRASI POMPA B (10s)</button>
        <button onclick="kirimCmd('tes_10ml')">SUNTIK MANUAL 10 mL</button>
        <button class="btn-danger" onclick="kirimCmd('stop')">STOP DARURAT</button>
      </div>
    </div>
  </div>

  <!-- ROW 7: PARAMETER KALIBRASI NVS & AUDIT TRAIL LOG -->
  <div class="grid-2">
    <div class="card">
      <div class="card-title"><span>PARAMETER KALIBRASI & SISTEM (NVS FLASH)</span></div>
      <div class="form-grid">
        <div><label>Target Nutrisi (PPM)</label><input type="number" id="in_target" step="10"></div>
        <div><label>Toleransi Bawah (PPM)</label><input type="number" id="in_tol" step="10"></div>
        <div><label>Dosis / Siklus (mL)</label><input type="number" id="in_dosis" step="5"></div>
        <div><label>Faktor Kalibrasi (kValue)</label><input type="number" id="in_kval" step="0.0001"></div>
        <div><label>Saran kValue (1382 ppm)</label><input type="text" id="saran_k" readonly style="color:#cbd5e1"></div>
        <div><label>Debit Pompa A (mL/s)</label><input type="number" id="in_debA" step="0.01"></div>
        <div><label>Debit Pompa B (mL/s)</label><input type="number" id="in_debB" step="0.01"></div>
        <div><label>Kapasitas Jeriken (mL)</label><input type="number" id="in_kapJ" step="500"></div>
        <div><label>Jeda Aduk Tandon (Menit)</label><input type="number" id="in_jeda" step="1"></div>
      </div>
      <button class="btn-primary" style="width:100%; margin-top:12px;" onclick="simpanSetting()">SIMPAN PERMANEN KE MEMORI ESP32</button>
    </div>

    <div class="card">
      <div class="card-title">
        <span>AUDIT TRAIL & RIWAYAT AKTIVITAS SISTEM</span>
        <button style="padding:3px 10px; font-size:0.72rem;" onclick="window.location='/api/csv'">DOWNLOAD EXCEL (.CSV)</button>
      </div>
      <div id="logBox" class="log-box">Memuat riwayat sistem...</div>
    </div>
  </div>

  <!-- ROW 8: PENGATURAN WI-FI, mDNS, STATIC IP & WEB OTA -->
  <div class="grid-2">
    <div class="card">
      <div class="card-title">
        <span>PENGATURAN WI-FI, DOMAIN mDNS & STATIC IP (NVS FLASH)</span>
        <button id="btnScanWiFi" style="padding:3px 10px; font-size:0.72rem;" onclick="scanWiFi()">SCAN WI-FI SEKITAR</button>
      </div>
      <div style="font-size:0.78rem; color:var(--muted); margin-bottom:10px; line-height:1.45;">
        • <b>Akses Tanpa Hafal IP:</b> Ketik <b>http://<span id="lbl_mdns">melon</span>.local</b> di browser.<br>
        • <b>Kunci IP Tetap (Static IP):</b> Klik tombol <b>"Isi Otomatis dari IP Saat Ini"</b> untuk mengunci alamat IP agar tidak pernah berubah lagi. Jika gagal, ESP32 otomatis kembali ke DHCP.
      </div>
      <div class="form-grid">
        <div style="grid-column: span 2;">
          <label>Hasil Scan Wi-Fi Sekitar (Klik untuk pilih)</label>
          <select id="sel_wifi" onchange="pilihHasilScan()">
            <option value="">-- Klik tombol 'Scan Wi-Fi Sekitar' di kanan atas --</option>
          </select>
        </div>
        <div><label>Nama Wi-Fi Utama (SSID)</label><input type="text" id="in_w_ssid" placeholder="Nama Wi-Fi Rumah/Kebun"></div>
        <div><label>Password Wi-Fi Utama</label><input type="password" id="in_w_pass" placeholder="Kosongkan jika tidak diubah"></div>
        <div><label>Nama Domain Lokal (mDNS .local)</label><input type="text" id="in_mdns" placeholder="melon"></div>
        <div>
          <label>Mode Alamat IP</label>
          <select id="in_st_en">
            <option value="0">DHCP Otomatis (Dinamis)</option>
            <option value="1">Kunci Static IP (Tetap)</option>
          </select>
        </div>
        <div><label>Static IP Address</label><input type="text" id="in_st_ip" placeholder="192.168.1.200"></div>
        <div><label>Gateway Router</label><input type="text" id="in_st_gw" placeholder="192.168.1.1"></div>
        <div><label>Subnet Mask</label><input type="text" id="in_st_sn" placeholder="255.255.255.0"></div>
        <div><label>Isi Cepat Static IP</label><button type="button" style="width:100%; padding:7px;" onclick="ambilIPSekarang()">Isi dari IP Saat Ini</button></div>
        <div><label>Nama Hotspot AP Cadangan</label><input type="text" id="in_ap_ssid" placeholder="SCADA-Melon-IoT"></div>
        <div><label>Password Hotspot AP (Min 8 Kar)</label><input type="text" id="in_ap_pass" placeholder="12345678"></div>
      </div>
      <div style="display:flex; gap:8px; margin-top:12px;">
        <button class="btn-primary" style="flex:2;" onclick="simpanWiFi()">SIMPAN JARINGAN & HUBUNGKAN ULANG</button>
        <button class="btn-danger" style="flex:1;" onclick="resetWiFi()">LUPAKAN WI-FI (MODE AP)</button>
      </div>
    </div>

    <div class="card">
      <div class="card-title">
        <span>OVER-THE-AIR (OTA) FIRMWARE UPDATE (TANPA KABEL USB)</span>
        <span id="ota_pct">SIAP UPLOAD FILE (.BIN)</span>
      </div>
      <div style="font-size:0.78rem; color:var(--muted); margin-bottom:10px; line-height:1.45;">
        Gunakan menu <b>Sketch &gt; Export Compiled Binary (Ctrl+Alt+S)</b> di Arduino IDE, lalu pilih file <b>.ino.bin</b> di bawah ini untuk memperbarui program secara nirkabel.
      </div>
      <div style="display:flex; gap:10px; align-items:center; flex-wrap:wrap;">
        <input type="file" id="ota_file" accept=".bin" style="flex:1;">
        <button class="btn-primary" onclick="uploadOTA()">UPLOAD FIRMWARE (.BIN)</button>
      </div>
      <div class="prog-wrap" style="margin-top:10px;">
        <div id="barOTA" class="prog-fill" style="width:0%;"></div>
      </div>
    </div>
  </div>

  <!-- ROW 9: PENGATURAN CLOUD MQTT BROKER (MONITORING & KENDALI JARAK JAUH LUAR KOTA) -->
  <div class="card" style="margin-bottom:12px;">
    <div class="card-title">
      <span>PENGATURAN CLOUD MQTT BROKER — MONITORING & KENDALI JARAK JAUH (INTERNET / 4G HP)</span>
      <span id="mqtt_badge" class="badge bg-warn">MQTT: OFFLINE</span>
    </div>
    <div style="font-size:0.78rem; color:var(--muted); margin-bottom:10px; line-height:1.45;">
      • <b>Fungsi:</b> Mengirim data TDS, Suhu, Stok Jeriken, dan Telemetri MPPT ke internet secara <i>real-time</i> serta menerima perintah jarak jauh dari aplikasi HP (seperti <i>IoT MQTT Panel</i> / <i>MQTT Dash</i>) saat Anda berada di luar rumah/kota.<br>
      • <b>Opsional:</b> jalur utama sekarang <b>Cloud Firebase</b> di bawah. Broker publik <code>broker.emqx.io</code> tidak punya autentikasi, jadi matikan MQTT setelah cloud terbukti jalan.<br>
      • <b>Perintah Remote via Topic Perintah:</b> Kirim teks <code>AUTO_ON</code>, <code>AUTO_OFF</code>, <code>SUNTIK_10ML</code>, <code>RESET_ALARM</code>, <code>NFT_AUTO</code>, <code>NFT_ON</code>, <code>NFT_OFF</code>, <code>TARGET=1500</code>, <code>NFT_SPEED=70</code>, <code>FAN=60</code>, <code>FAN_AUTO</code>, <code>FAN_OFF</code>, atau <code>STM:MPPT</code> / <code>STM:SWEEP</code>.
    </div>
    <div class="form-grid">
      <div>
        <label>Status Fitur MQTT</label>
        <select id="in_mq_en">
          <option value="1">Aktif (ON)</option>
          <option value="0">Nonaktif (OFF)</option>
        </select>
      </div>
      <div><label>Alamat MQTT Broker (Host)</label><input type="text" id="in_mq_host" placeholder="broker.emqx.io"></div>
      <div><label>Port MQTT (TCP)</label><input type="number" id="in_mq_port" placeholder="1883"></div>
      <div><label>Username MQTT (Opsional)</label><input type="text" id="in_mq_user" placeholder="Kosongkan jika publik"></div>
      <div><label>Password MQTT (Opsional)</label><input type="password" id="in_mq_pass" placeholder="Kosongkan jika tidak diubah"></div>
      <div><label>Topic Telemetri (Publish JSON)</label><input type="text" id="in_mq_tpub" placeholder="scada_melon/febry/telemetri"></div>
      <div><label>Topic Perintah (Subscribe Cmd)</label><input type="text" id="in_mq_tsub" placeholder="scada_melon/febry/perintah"></div>
    </div>
    <div style="display:flex; gap:8px; margin-top:12px; flex-wrap:wrap;">
      <button class="btn-primary" style="flex:2;" onclick="simpanMQTT()">SIMPAN PENGATURAN MQTT & HUBUNGKAN</button>
      <button style="flex:1;" onclick="tesKirimMQTT()">TES KIRIM DATA MQTT SEKARANG</button>
    </div>
  </div>

  <!-- ROW 10: CLOUD FIREBASE RTDB -->
  <div class="card" style="margin-bottom:12px;">
    <div class="card-title">
      <span>CLOUD FIREBASE (RTDB) — JALUR ONLINE UTAMA</span>
      <span id="cloud_badge" class="badge bg-warn">CLOUD: OFF</span>
    </div>
    <div style="font-size:0.78rem; color:var(--muted); margin-bottom:10px; line-height:1.45;">
      ESP32 login ke Firebase, menulis <code>live</code> tiap 10 detik dan <code>readings</code> tiap 1 menit, lalu mengambil perintah dari <code>commands</code>. Tidak butuh broker MQTT.
    </div>
    <div class="form-grid">
      <div><label>Email Akun Device</label><input type="text" id="in_cl_mail" placeholder="nama+device01@gmail.com"></div>
      <div><label>Password Device <a href="#" style="color:#22d3a6;font-size:0.7rem;" onclick="const p=document.getElementById('in_cl_pass');p.type=(p.type==='password'?'text':'password');return false;">lihat</a></label><input type="password" id="in_cl_pass" placeholder="Kosongkan jika tidak diubah"></div>
      <div><label>API Key Firebase</label><input type="text" id="in_cl_key" placeholder="AIza..."></div>
      <div><label>Host RTDB</label><input type="text" id="in_cl_host" placeholder="...firebasedatabase.app"></div>
      <div><label>Farm Path</label><input type="text" id="in_cl_farm" placeholder="farms/kebun01"></div>
    </div>
    <div style="display:flex; gap:8px; margin-top:12px; flex-wrap:wrap;">
      <button class="btn-primary" style="flex:2;" onclick="simpanCloud()">SIMPAN &amp; HUBUNGKAN CLOUD</button>
      <button style="flex:1;" onclick="tesCloud()">TES LOGIN CLOUD</button>
    </div>
  </div>
</div>

<script>
  let pertamaMuat = true;
  let ipAktifSekarang = "";
  let gwAktifSekarang = "";
  let snAktifSekarang = "255.255.255.0";

  function gambarGrafik(arrTDS, arrSuhu, target) {
    const c = document.getElementById('chartCanvas');
    const ctx = c.getContext('2d');
    const W = c.width, H = c.height;
    ctx.clearRect(0, 0, W, H);

    ctx.strokeStyle = '#1f2937'; ctx.lineWidth = 1;
    for (let i = 1; i <= 4; i++) {
      let y = (H / 5) * i;
      ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(W, y); ctx.stroke();
    }

    if (!arrTDS || arrTDS.length === 0) return;
    const maxPPM = Math.max(2200, target + 300);

    let yTarget = H - (target / maxPPM) * (H - 30) - 15;
    ctx.strokeStyle = '#64748b'; ctx.setLineDash([6, 4]);
    ctx.beginPath(); ctx.moveTo(0, yTarget); ctx.lineTo(W, yTarget); ctx.stroke();
    ctx.setLineDash([]);

    ctx.strokeStyle = '#e2e8f0'; ctx.lineWidth = 2.2;
    ctx.beginPath();
    for (let i = 0; i < arrTDS.length; i++) {
      let x = (i / Math.max(1, arrTDS.length - 1)) * (W - 20) + 10;
      let y = H - (arrTDS[i] / maxPPM) * (H - 30) - 15;
      if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
    }
    ctx.stroke();

    ctx.strokeStyle = '#94a3b8'; ctx.lineWidth = 1.6;
    ctx.beginPath();
    for (let i = 0; i < arrSuhu.length; i++) {
      let x = (i / Math.max(1, arrSuhu.length - 1)) * (W - 20) + 10;
      let y = H - (arrSuhu[i] / 50.0) * (H - 30) - 15;
      if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
    }
    ctx.stroke();
  }

  function gambarGrafikMPPT(arrPVWh, arrPumpWh, arrPpv) {
    const c = document.getElementById('chartMPPTCanvas');
    if (!c) return;
    const ctx = c.getContext('2d');
    const W = c.width, H = c.height;
    ctx.clearRect(0, 0, W, H);

    ctx.strokeStyle = '#1f2937'; ctx.lineWidth = 1;
    for (let i = 1; i <= 4; i++) {
      let y = (H / 5) * i;
      ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(W, y); ctx.stroke();
    }

    if (!arrPVWh || arrPVWh.length === 0) return;
    let maxWh = 100.0;
    for (let i = 0; i < arrPVWh.length; i++) {
      if (arrPVWh[i] > maxWh) maxWh = arrPVWh[i];
      if (arrPumpWh && arrPumpWh[i] > maxWh) maxWh = arrPumpWh[i];
      if (arrPpv && arrPpv[i] > maxWh) maxWh = arrPpv[i];
    }
    maxWh = maxWh * 1.15;

    // Garis Putus-putus: Beban Pompa (Wh)
    if (arrPumpWh && arrPumpWh.length > 0) {
      ctx.strokeStyle = '#64748b'; ctx.lineWidth = 1.6; ctx.setLineDash([5, 4]);
      ctx.beginPath();
      for (let i = 0; i < arrPumpWh.length; i++) {
        let x = (i / Math.max(1, arrPumpWh.length - 1)) * (W - 20) + 10;
        let y = H - (arrPumpWh[i] / maxWh) * (H - 24) - 12;
        if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
      }
      ctx.stroke();
      ctx.setLineDash([]);
    }

    // Garis Tebal Terang: Produksi Energi Surya PV (Wh)
    ctx.strokeStyle = '#e2e8f0'; ctx.lineWidth = 2.2;
    ctx.beginPath();
    for (let i = 0; i < arrPVWh.length; i++) {
      let x = (i / Math.max(1, arrPVWh.length - 1)) * (W - 20) + 10;
      let y = H - (arrPVWh[i] / maxWh) * (H - 24) - 12;
      if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
    }
    ctx.stroke();

    // Garis Abu-abu Muda: Daya PV Real-Time (W)
    if (arrPpv && arrPpv.length > 0) {
      ctx.strokeStyle = '#94a3b8'; ctx.lineWidth = 1.5;
      ctx.beginPath();
      for (let i = 0; i < arrPpv.length; i++) {
        let x = (i / Math.max(1, arrPpv.length - 1)) * (W - 20) + 10;
        let y = H - (arrPpv[i] / maxWh) * (H - 24) - 12;
        if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
      }
      ctx.stroke();
    }
  }

  async function ambilData() {
    try {
      const res = await fetch('/api/status');
      const d = await res.json();

      document.getElementById('tds').innerText = d.tds.toFixed(0);
      document.getElementById('suhu').innerText = d.suhu.toFixed(1);
      document.getElementById('adc').innerText = d.adc;
      document.getElementById('t_ppm').innerText = d.target;
      document.getElementById('tol').innerText = d.tol;
      document.getElementById('jam').innerText = d.jam;
      document.getElementById('w_ssid_top').innerText = d.w_mode;
      document.getElementById('rssi').innerText = d.rssi;
      document.getElementById('mdns_top').innerText = 'http://' + d.mdns + '.local';
      document.getElementById('lbl_mdns').innerText = d.mdns;
      document.getElementById('ip').innerText = d.ip;
      document.getElementById('ip_mode').innerText = d.st_en ? 'STATIC IP' : 'DHCP';
      document.getElementById('saran_k').value = d.saran_k.toFixed(4);
      document.getElementById('sens_st').innerText = d.sens_st;
      document.getElementById('sub_sens').innerText = 'Status Sensor: ' + d.sens_st;

      ipAktifSekarang = d.ip;
      gwAktifSekarang = d.gw;
      snAktifSekarang = d.sn;

      // Update Jadwal Dosing Pagi & Sore
      document.getElementById('jdose_info').innerText =
        `Sesi Pagi: ${d.p_m}–${d.p_s} WIB | Sesi Sore: ${d.s_m}–${d.s_s} WIB (Darurat Siang: -${d.darurat} PPM)`;
      const jdB = document.getElementById('jdose_badge');
      jdB.innerText = d.jdose_on ? (d.jdose_now ? 'JADWAL DOSING: JAM AKTIF' : 'JADWAL DOSING: TUNGGU JAM') : 'MODE DOSING: 24 JAM';
      document.getElementById('btnJDose1').className = d.jdose_on ? 'btn-active' : '';
      document.getElementById('btnJDose0').className = !d.jdose_on ? 'btn-active' : '';

      // Update Telemetri STM32 MPPT
      document.getElementById('stm_link').innerText = d.stm_ok ? 'TERHUBUNG (9600 bps)' : 'TERPUTUS';
      document.getElementById('m_vpv').innerText = d.vpv.toFixed(1);
      document.getElementById('m_ipv').innerText = d.ipv.toFixed(2);
      document.getElementById('m_ppv').innerText = d.ppv.toFixed(1);
      document.getElementById('m_vbat').innerText = d.vbat.toFixed(1);
      document.getElementById('m_ibat').innerText = d.ibat.toFixed(2);
      document.getElementById('m_pbat').innerText = d.pbat.toFixed(1);
      document.getElementById('m_duty').innerText = d.duty.toFixed(1);
      document.getElementById('m_pvwh').innerText = d.pvwh.toFixed(1);
      document.getElementById('m_pwh').innerText = d.pwh.toFixed(1);
      let eff = (d.ppv > 1.0) ? Math.min(99, (d.pbat / d.ppv) * 100) : 0;
      document.getElementById('m_eff').innerText = eff.toFixed(0);
      document.getElementById('lbl_lvdc').innerText = d.lvdc.toFixed(1);
      document.getElementById('lbl_lvdr').innerText = d.lvdr.toFixed(1);

      const mpptB = document.getElementById('mppt_badge');
      if (!d.stm_ok) { mpptB.innerText = 'UART STM32 OFFLINE'; mpptB.className = 'badge bg-warn'; }
      else if (d.lvd_f === 1) { mpptB.innerText = 'LVD CUT-OFF AKTIF'; mpptB.className = 'badge bg-err'; }
      else {
        mpptB.innerText = (d.smode === 1) ? 'MODE: MShOA MPPT' : ((d.smode === 2) ? 'MODE: SWEEP SCAN' : 'MODE: MANUAL PWM');
        mpptB.className = 'badge bg-ok';
      }

      // Update Status Pompa Utama NFT
      document.getElementById('nft_info').innerText = d.nft_info;
      document.getElementById('lbl_on').innerText = d.nft_on;
      document.getElementById('lbl_off').innerText = d.nft_off;
      const nftB = document.getElementById('nft_badge');
      nftB.innerText = d.nft_relai ? 'POMPA NFT: MENYALA (ON)' : 'POMPA NFT: ISTIRAHAT (OFF)';
      nftB.className = 'badge ' + (d.nft_relai ? 'bg-ok' : 'bg-warn');
      for (let m = 0; m <= 2; m++) {
        document.getElementById('nft_m' + m).className = (d.nft_mode === m) ? 'btn-active' : '';
      }

      // Slider Pompa NFT (PWM) - tidak ditimpa saat sedang digeser (jeda 3 detik)
      document.getElementById('nft_pwm_lbl').innerText = d.nft_pwm + '%';
      document.getElementById('nft_min_lbl').innerText = d.nft_min;
      const slN = document.getElementById('sl_nft');
      slN.min = d.nft_min;
      if (Date.now() - tglNFT > 3000) {
        slN.value = d.nft_spd;
        document.getElementById('nft_set_lbl').innerText = d.nft_spd + '%';
      }

      // Kipas Pendingin MPPT (STM32) & parameter aktif
      const namaModeKipas = ['AUTO', 'MANUAL ' + d.fan_set + '%', 'PAKSA OFF'];
      const fanB = document.getElementById('fan_badge');
      fanB.innerText = d.stm_ok ? ('KIPAS: ' + namaModeKipas[d.fan_mode]) : 'KIPAS: STM32 OFFLINE';
      fanB.className = 'badge ' + ((d.stm_ok && d.fan_mode === 0) ? 'bg-ok' : 'bg-warn');
      document.getElementById('fan_act_lbl').innerText = d.stm_ok ? (d.fan_act.toFixed(0) + '%') : '--';
      for (let m = 0; m <= 2; m++) {
        document.getElementById('fan_m' + m).className = (d.fan_mode === m) ? 'btn-active' : (m === 2 ? 'btn-danger' : '');
      }
      const slF = document.getElementById('sl_fan');
      if (Date.now() - tglKipas > 3000) {
        slF.value = d.fan_set;
        document.getElementById('fan_set_lbl').innerText = d.fan_set + '%';
      }
      document.getElementById('cur_lvdc').innerText = d.lvdc.toFixed(1);
      document.getElementById('cur_lvdr').innerText = d.lvdr.toFixed(1);

      // Update Modul HSS, HST, HSP
      document.getElementById('v_hss').innerText = d.hss;
      document.getElementById('v_hst').innerText = d.hst;
      document.getElementById('v_hsp').innerText = d.hsp;
      document.getElementById('v_thsp').innerText = d.thsp;
      document.getElementById('agro_txt').innerHTML = '<b>Rekomendasi Agronomi:</b> ' + d.agro;

      let sisaPanen = (d.hsp > 0) ? Math.max(0, d.thsp - d.hsp) : Math.max(0, 65 - d.hst);
      document.getElementById('panen_badge').innerText = (sisaPanen === 0) ? 'SIAP PANEN!' : ('Estimasi Panen: ' + sisaPanen + ' Hari Lagi');
      let progPanen = (d.hsp > 0) ? Math.min(100, (d.hsp / d.thsp) * 100) : Math.min(100, (d.hst / 65.0) * 100);
      document.getElementById('barPanen').style.width = progPanen + '%';

      const btnSync = document.getElementById('btnSyncUmur');
      btnSync.innerText = d.sync_umur ? 'AUTO-PPM IKUT UMUR: ON' : 'AUTO-PPM IKUT UMUR: OFF';
      btnSync.className = d.sync_umur ? 'btn-active' : '';

      // Stok Jeriken A & B
      let pA = Math.max(0, Math.min(100, (d.sisaA / d.kapJ) * 100));
      let pB = Math.max(0, Math.min(100, (d.sisaB / d.kapJ) * 100));
      document.getElementById('sisaA').innerText = d.sisaA.toFixed(0);
      document.getElementById('sisaB').innerText = d.sisaB.toFixed(0);
      document.getElementById('totA').innerText = d.totA.toFixed(0);
      document.getElementById('totB').innerText = d.totB.toFixed(0);
      document.getElementById('persenA').innerText = pA.toFixed(0) + '%';
      document.getElementById('persenB').innerText = pB.toFixed(0) + '%';
      document.getElementById('barA').style.width = pA + '%';
      document.getElementById('barB').style.width = pB + '%';

      const stB = document.getElementById('st_badge');
      stB.innerText = d.status;
      stB.className = 'badge ' + (d.alarm ? 'bg-err' : (d.auto ? 'bg-ok' : 'bg-warn'));
      document.getElementById('alarm_box').style.display = d.alarm ? 'flex' : 'none';
      document.getElementById('alarm_txt').innerText = d.alarm_msg;

      const btnA = document.getElementById('btnAuto');
      btnA.innerText = d.auto ? 'AUTO DOSING: ON' : 'AUTO DOSING: OFF';
      btnA.className = d.auto ? 'btn-active' : '';

      for (let i = 1; i <= 5; i++) {
        document.getElementById('f' + i).className = (d.fase === i) ? 'btn-active' : '';
      }

      if (pertamaMuat) {
        document.getElementById('in_target').value = d.target;
        document.getElementById('in_tol').value = d.tol;
        document.getElementById('in_dosis').value = d.dosis;
        document.getElementById('in_kval').value = d.kval;
        document.getElementById('in_debA').value = d.debA;
        document.getElementById('in_debB').value = d.debB;
        document.getElementById('in_kapJ').value = d.kapJ;
        document.getElementById('in_jeda').value = (d.jeda / 60000).toFixed(0);
        document.getElementById('in_hss').value = d.hss;
        document.getElementById('in_hst').value = d.hst;
        document.getElementById('in_hsp').value = d.hsp;
        document.getElementById('in_thsp').value = d.thsp;
        document.getElementById('in_nft_on').value = d.nft_on;
        document.getElementById('in_nft_off').value = d.nft_off;
        document.getElementById('in_p_mulai').value = d.p_m;
        document.getElementById('in_p_selesai').value = d.p_s;
        document.getElementById('in_s_mulai').value = d.s_m;
        document.getElementById('in_s_selesai').value = d.s_s;
        document.getElementById('in_darurat').value = d.darurat;
        document.getElementById('in_w_ssid').value = d.w_ssid;
        document.getElementById('in_mdns').value = d.mdns;
        document.getElementById('in_st_en').value = d.st_en ? "1" : "0";
        document.getElementById('in_st_ip').value = d.st_ip ? d.st_ip : d.ip;
        document.getElementById('in_st_gw').value = d.st_gw ? d.st_gw : d.gw;
        document.getElementById('in_st_sn').value = d.st_sn ? d.st_sn : d.sn;
        document.getElementById('in_ap_ssid').value = d.ap_ssid;
        document.getElementById('in_ap_pass').value = d.ap_pass;
        document.getElementById('in_mq_en').value = d.mq_en ? "1" : "0";
        document.getElementById('in_mq_host').value = d.mq_host;
        document.getElementById('in_mq_port').value = d.mq_port;
        document.getElementById('in_mq_user').value = d.mq_user;
        document.getElementById('in_mq_tpub').value = d.mq_tpub;
        document.getElementById('in_mq_tsub').value = d.mq_tsub;        document.getElementById("in_cl_mail").value = d.cl_mail || "";
        document.getElementById("in_cl_key").value = d.cl_key || "";
        document.getElementById("in_cl_host").value = d.cl_host || "";
        document.getElementById("in_cl_farm").value = d.cl_farm || "";
        pertamaMuat = false;
      }

      document.getElementById('mqtt_top').innerText = d.mq_st;
      const mqB = document.getElementById('mqtt_badge');
      mqB.innerText = 'MQTT: ' + d.mq_st;
      mqB.className = 'badge ' + (d.mq_ok ? 'bg-ok' : 'bg-warn');
      const clB = document.getElementById("cloud_badge");
      if (clB) {
        clB.innerText = d.cloud_st || "CLOUD: OFF";
        clB.className = "badge " + ((d.cloud_st || "").indexOf("ONLINE") >= 0 ? "bg-ok" : "bg-warn");
      }

      gambarGrafik(d.h_tds, d.h_suhu, d.target);
      gambarGrafikMPPT(d.h_pvwh, d.h_pwh, d.h_ppv);

      const lb = document.getElementById('logBox');
      lb.innerHTML = d.logs.map(l => `<div class="log-line">${l}</div>`).reverse().join('');
    } catch (e) { console.log(e); }
  }

  function ambilIPSekarang() {
    document.getElementById('in_st_en').value = "1";
    document.getElementById('in_st_ip').value = ipAktifSekarang;
    document.getElementById('in_st_gw').value = gwAktifSekarang;
    document.getElementById('in_st_sn').value = snAktifSekarang;
    alert('Alamat IP saat ini (' + ipAktifSekarang + ') telah dimasukkan ke kolom Static IP. Klik tombol "SIMPAN JARINGAN & HUBUNGKAN ULANG" untuk menguncinya secara permanen.');
  }

  async function scanWiFi() {
    const btn = document.getElementById('btnScanWiFi');
    const sel = document.getElementById('sel_wifi');
    btn.innerText = 'MEMINDAI...';
    sel.innerHTML = '<option value="">Sedang memindai jaringan Wi-Fi sekitar (tunggu 3 detik)...</option>';
    try {
      const res = await fetch('/api/wifi_scan');
      const list = await res.json();
      if (list.length === 0) {
        sel.innerHTML = '<option value="">Tidak ditemukan jaringan Wi-Fi di sekitar</option>';
      } else {
        sel.innerHTML = '<option value="">-- Pilih Wi-Fi dari daftar di bawah ini (' + list.length + ' ditemukan) --</option>';
        list.forEach(item => {
          const opt = document.createElement('option');
          opt.value = item.ssid;
          opt.innerText = `${item.ssid} (${item.rssi} dBm) ${item.enc ? '[Terproteksi]' : '[Terbuka]'}`;
          sel.appendChild(opt);
        });
      }
    } catch (e) {
      sel.innerHTML = '<option value="">Gagal melakukan scan Wi-Fi</option>';
    }
    btn.innerText = 'SCAN WI-FI SEKITAR';
  }

  function pilihHasilScan() {
    const val = document.getElementById('sel_wifi').value;
    if (val) document.getElementById('in_w_ssid').value = val;
  }

  async function simpanWiFi() {
    const ssid = document.getElementById('in_w_ssid').value.trim();
    const pass = document.getElementById('in_w_pass').value;
    const mdns = document.getElementById('in_mdns').value.trim().toLowerCase() || 'melon';
    const stEn = document.getElementById('in_st_en').value;
    const stIP = document.getElementById('in_st_ip').value.trim();
    const stGW = document.getElementById('in_st_gw').value.trim();
    const stSN = document.getElementById('in_st_sn').value.trim();
    const ap_s = document.getElementById('in_ap_ssid').value.trim();
    const ap_p = document.getElementById('in_ap_pass').value;

    if (!ssid) { alert('Nama Wi-Fi (SSID) tidak boleh kosong!'); return; }
    if (ap_p.length > 0 && ap_p.length < 8) { alert('Password Hotspot AP minimal 8 karakter!'); return; }

    if (!confirm(`Simpan konfigurasi jaringan Wi-Fi "${ssid}" (Domain: http://${mdns}.local) dan hubungkan ulang ESP32 sekarang?`)) return;

    const p = new URLSearchParams({
      ssid: ssid, pass: pass, mdns: mdns,
      st_en: stEn, st_ip: stIP, st_gw: stGW, st_sn: stSN,
      ap_ssid: ap_s, ap_pass: ap_p
    });
    await fetch('/api/wifi_save?' + p.toString());
    alert(`Pengaturan disimpan! ESP32 sedang restart.\nAnda dapat membuka http://${mdns}.local atau alamat IP di layar LCD.`);
    setTimeout(() => location.reload(), 6000);
  }

  async function resetWiFi() {
    if (!confirm('Yakin ingin menghapus Wi-Fi utama dan kembali ke mode Hotspot AP (192.168.4.1)?')) return;
    await fetch('/api/wifi_reset');
    alert('Wi-Fi utama dihapus! ESP32 akan restart ke mode Hotspot AP Cadangan (192.168.4.1).');
    setTimeout(() => location.reload(), 5000);
  }

  async function kirimCmd(aksi) {
    await fetch('/api/cmd?act=' + aksi);
    pertamaMuat = true;
    ambilData();
  }

  async function cmdSTM(perintah) {
    const r = await fetch('/api/stm_cmd?val=' + encodeURIComponent(perintah));
    if (!r.ok) alert('Perintah ditolak ESP32: ' + (await r.text()));
    ambilData();
  }

  async function setModeNFT(mode) {
    await fetch('/api/save_nft?mode=' + mode);
    ambilData();
  }

  async function simpanJadwalNFT() {
    const on = document.getElementById('in_nft_on').value;
    const off = document.getElementById('in_nft_off').value;
    await fetch(`/api/save_nft?on=${on}&off=${off}`);
    alert('Siklus malam Pompa NFT berhasil disimpan!');
    ambilData();
  }

  async function setModeJadwalDosing(aktif) {
    await fetch('/api/save_jdose?on=' + aktif);
    ambilData();
  }

  async function simpanJadwalDosing() {
    const pm = document.getElementById('in_p_mulai').value.split(':');
    const ps = document.getElementById('in_p_selesai').value.split(':');
    const sm = document.getElementById('in_s_mulai').value.split(':');
    const ss = document.getElementById('in_s_selesai').value.split(':');
    const dr = document.getElementById('in_darurat').value;

    const p = new URLSearchParams({
      pmh: pm[0], pmm: pm[1],
      psh: ps[0], psm: ps[1],
      smh: sm[0], smm: sm[1],
      ssh: ss[0], ssm: ss[1],
      darurat: dr
    });
    await fetch('/api/save_jdose?' + p.toString());
    alert('Jadwal jam kerja Autodosing Pagi & Sore berhasil disimpan!');
    pertamaMuat = true;
    ambilData();
  }

  async function sinkronJamHP() {
    const now = new Date();
    await fetch(`/api/sync_jam?h=${now.getHours()}&m=${now.getMinutes()}&s=${now.getSeconds()}`);
    alert('Jam HP berhasil dikirim ke ESP32 dan RTC DS3231 STM32!');
    ambilData();
  }

  async function pilihFase(fase, target, dosis) {
    document.getElementById('in_target').value = target;
    document.getElementById('in_dosis').value = dosis;
    await fetch(`/api/save?fase=${fase}&target=${target}&dosis=${dosis}`);
    ambilData();
  }

  async function simpanUmur() {
    const p = new URLSearchParams({
      hss: document.getElementById('in_hss').value,
      hst: document.getElementById('in_hst').value,
      hsp: document.getElementById('in_hsp').value,
      thsp: document.getElementById('in_thsp').value
    });
    await fetch('/api/save_umur?' + p.toString());
    alert('Data Umur HSS, HST, dan HSP berhasil disimpan ke ESP32 & EEPROM STM32!');
    pertamaMuat = true;
    ambilData();
  }

  async function simpanSetting() {
    const p = new URLSearchParams({
      target: document.getElementById('in_target').value,
      tol: document.getElementById('in_tol').value,
      dosis: document.getElementById('in_dosis').value,
      kval: document.getElementById('in_kval').value,
      debA: document.getElementById('in_debA').value,
      debB: document.getElementById('in_debB').value,
      kapJ: document.getElementById('in_kapJ').value,
      jeda: document.getElementById('in_jeda').value * 60000
    });
    await fetch('/api/save?' + p.toString());
    alert('Konfigurasi berhasil disimpan ke Memori NVS ESP32!');
    ambilData();
  }

  function uploadOTA() {
    const fileInput = document.getElementById('ota_file');
    if (!fileInput.files.length) { alert('Pilih file .bin terlebih dahulu!'); return; }
    const file = fileInput.files[0];
    const formData = new FormData();
    formData.append('update', file);

    const xhr = new XMLHttpRequest();
    xhr.open('POST', '/api/ota', true);
    xhr.upload.onprogress = function(e) {
      if (e.lengthComputable) {
        let pct = Math.round((e.loaded / e.total) * 100);
        document.getElementById('barOTA').style.width = pct + '%';
        document.getElementById('ota_pct').innerText = 'UPLOADING: ' + pct + '%';
      }
    };
    xhr.onload = function() {
      if (xhr.status === 200) {
        document.getElementById('ota_pct').innerText = 'BERHASIL! RESTARTING...';
        alert('Update Firmware Berhasil! ESP32 akan restart dalam 5 detik.');
        setTimeout(() => location.reload(), 6000);
      } else {
        alert('Update Gagal!');
      }
    };
    xhr.send(formData);
  }

  async function simpanMQTT() {
    const p = new URLSearchParams({
      en: document.getElementById('in_mq_en').value,
      host: document.getElementById('in_mq_host').value.trim(),
      port: document.getElementById('in_mq_port').value,
      user: document.getElementById('in_mq_user').value.trim(),
      pass: document.getElementById('in_mq_pass').value,
      tpub: document.getElementById('in_mq_tpub').value.trim(),
      tsub: document.getElementById('in_mq_tsub').value.trim()
    });
    await fetch('/api/mqtt_save?' + p.toString());
    alert('Pengaturan Cloud MQTT berhasil disimpan ke NVS ESP32!');
    pertamaMuat = true;
    ambilData();
  }

  async function tesKirimMQTT() {
    await fetch('/api/mqtt_test');
    alert('Paket JSON Telemetri telah dikirim ke MQTT Broker!');
    ambilData();
  }

  async function simpanCloud() {
    const p = new URLSearchParams({
      mail: document.getElementById("in_cl_mail").value.trim(),
      pass: document.getElementById("in_cl_pass").value,
      key: document.getElementById("in_cl_key").value.trim(),
      host: document.getElementById("in_cl_host").value.trim(),
      farm: document.getElementById("in_cl_farm").value.trim()
    });
    await fetch("/api/cloud_save?" + p.toString());
    alert("Pengaturan cloud disimpan. ESP32 akan login ulang.");
    pertamaMuat = true;
    ambilData();
  }

  async function tesCloud() {
    const r = await fetch("/api/cloud_test");
    const j = await r.json().catch(() => ({}));
    alert(j.ok ? "Login cloud berhasil." : ("Login cloud gagal: " + (j.status || "periksa email/password/API key")));
    ambilData();
  }

  // ===== SLIDER KIPAS PENDINGIN MPPT (STM32) & KECEPATAN POMPA NFT (PWM ESP32) =====
  let tmrKipas = null, tglKipas = 0;
  let tmrNFT   = null, tglNFT   = 0;

  // Saat slider digeser: label langsung berubah, perintah dikirim maksimal ~4x/detik (throttle)
  function kipasGeser(v) {
    tglKipas = Date.now();
    document.getElementById('fan_set_lbl').innerText = v + '%';
    if (!tmrKipas) {
      tmrKipas = setTimeout(() => {
        tmrKipas = null;
        fetch('/api/fan?duty=' + document.getElementById('sl_fan').value + '&final=0').catch(() => {});
      }, 250);
    }
  }
  // Saat slider dilepas: kirim nilai akhir (dicatat di Audit Trail)
  async function kipasLepas(v) {
    tglKipas = Date.now();
    if (tmrKipas) { clearTimeout(tmrKipas); tmrKipas = null; }
    await fetch('/api/fan?duty=' + v + '&final=1');
    ambilData();
  }
  async function setModeKipas(mode) {
    await fetch('/api/fan?mode=' + mode + '&final=1');
    ambilData();
  }

  function nftGeser(v) {
    tglNFT = Date.now();
    document.getElementById('nft_set_lbl').innerText = v + '%';
    if (!tmrNFT) {
      tmrNFT = setTimeout(() => {
        tmrNFT = null;
        fetch('/api/nft_speed?val=' + document.getElementById('sl_nft').value + '&final=0').catch(() => {});
      }, 250);
    }
  }
  async function nftLepas(v) {
    tglNFT = Date.now();
    if (tmrNFT) { clearTimeout(tmrNFT); tmrNFT = null; }
    await fetch('/api/nft_speed?val=' + v + '&final=1');
    ambilData();
  }

  // ===== INPUT PERINTAH & PARAMETER STM32 =====
  async function kirimPerintahManual() {
    const el = document.getElementById('in_stm_cmd');
    const c = el.value.trim();
    if (!c) return;
    if (c.length > 30) { alert('Perintah maksimal 30 karakter!'); return; }
    await cmdSTM(c);
    el.value = '';
  }

  async function kirimParam(prefix, idInput, min, max, konfirmasi) {
    const v = parseFloat(document.getElementById(idInput).value);
    if (isNaN(v) || v < min || v > max) { alert('Nilai harus di antara ' + min + ' s/d ' + max + '!'); return; }
    if (konfirmasi && !confirm(konfirmasi)) return;
    await cmdSTM(prefix + v);
  }

  async function resetSTM32() {
    if (!confirm('Reset STM32 sekarang? Output buck & kipas mati sesaat dan MPPT mulai ulang dari awal (sekitar 10 detik).')) return;
    await cmdSTM('SYS_RESET');
  }

  setInterval(ambilData, 2000);
  ambilData();
</script>
</body>
</html>
)rawliteral";

// =========================================================================
// 8. FUNGSI BACA SENSOR (FLOW-GATED) & TAMPILAN LCD IPS 240x240
// =========================================================================
int getMedianNum(int bArray[], int iFilterLen) {
  int bTab[iFilterLen];
  for (byte i = 0; i < iFilterLen; i++) bTab[i] = bArray[i];
  for (int j = 0; j < iFilterLen - 1; j++) {
    for (int i = 0; i < iFilterLen - j - 1; i++) {
      if (bTab[i] > bTab[i + 1]) {
        int bTemp = bTab[i]; bTab[i] = bTab[i + 1]; bTab[i + 1] = bTemp;
      }
    }
  }
  return ((iFilterLen & 1) > 0) ? bTab[(iFilterLen - 1) / 2] : (bTab[iFilterLen / 2] + bTab[iFilterLen / 2 - 1]) / 2;
}

void bacaSensorTDSSuhu(bool paksaBaca) {
  if (!paksaBaca && !apakahAliranSiapDibaca()) {
    digitalWrite(TDS_POWER_PIN, LOW);
    return;
  }

  sensors.requestTemperatures();
  float t = sensors.getTempCByIndex(0) + offsetSuhu;
  suhuTerakhir = (t <= -50.0 || t >= 80.0) ? 27.5 : t;

  digitalWrite(TDS_POWER_PIN, HIGH);
  unsigned long tMulai = millis();
  while (millis() - tMulai < 1500) {
    server.handleClient();
    bacaDataUART_STM32();
    kelolaJamSistem();
    kelolaJadwalPompaNFT();
    delay(2);
  }

  int analogBuffer[30];
  for (int i = 0; i < 30; i++) {
    analogBuffer[i] = analogRead(TDS_SENSOR_PIN);
    delay(10);
  }
  digitalWrite(TDS_POWER_PIN, LOW);

  adcTerakhir = getMedianNum(analogBuffer, 30);
  float tegangan = adcTerakhir * (3.3 / 4095.0);
  float teganganKomp = tegangan / (1.0 + 0.02 * (suhuTerakhir - 25.0));

  tdsDasarGlobal = (133.42 * pow(teganganKomp, 3) - 255.86 * pow(teganganKomp, 2) + 857.39 * teganganKomp) * 0.5;
  tdsTerakhir = tdsDasarGlobal * kValue;
  sudahBacaAwal = true;

  simpanTitikGrafik(tdsTerakhir, suhuTerakhir);
}

void gambarKerangkaLCD() {
  tft.fillScreen(ST77XX_BLACK);
  tft.fillRect(0, 0, 240, 32, ST77XX_WHITE);
  tft.setTextColor(ST77XX_BLACK);
  tft.setTextSize(2);
  tft.setCursor(12, 8);
  tft.print("SCADA MELON IOT");
  tft.drawFastHLine(0, 110, 240, ST77XX_WHITE);
  tft.drawFastHLine(0, 185, 240, ST77XX_WHITE);
}

void updateTampilanLCD() {
  tft.setTextColor(ST77XX_CYAN, ST77XX_BLACK);
  tft.setTextSize(2);
  tft.setCursor(10, 36);
  tft.printf("TDS(F%d) %02d:%02d", faseTanaman, jamSekarang, menitSekarang);

  tft.setTextColor(alarmLockout ? ST77XX_RED : ST77XX_YELLOW, ST77XX_BLACK);
  tft.setTextSize(4);
  tft.setCursor(10, 62);
  char bufTDS[12];
  sprintf(bufTDS, "%4.0f PPM", tdsTerakhir);
  tft.print(bufTDS);

  tft.setTextSize(2);
  tft.setTextColor(ST77XX_WHITE, ST77XX_BLACK);
  tft.setCursor(10, 118);
  tft.printf("T:%4.1fC B:%4.1fV", suhuTerakhir, mppt_Vconv);

  tft.setTextColor(ST77XX_GREEN, ST77XX_BLACK);
  tft.setCursor(10, 141);
  tft.printf("PV:%4.1fW HST:%2d ", mppt_Ppv, umurHST);

  tft.setTextColor(statusRelaiNFT ? ST77XX_CYAN : ST77XX_ORANGE, ST77XX_BLACK);
  tft.setCursor(10, 164);
  tft.printf("NFT: %-14s", statusRelaiNFT ? (apakahWaktuSiang() ? "ON (SIANG)" : "ON (SIKLUS)") : "HOLD (OFF)");

  tft.fillRect(0, 190, 240, 50, ST77XX_BLACK);
  tft.setTextColor(alarmLockout ? ST77XX_RED : (modeAutoDosing ? ST77XX_GREEN : ST77XX_YELLOW), ST77XX_BLACK);
  tft.setTextSize(2);
  tft.setCursor(10, 194);
  tft.print(statusSistem.substring(0, 18));

  tft.setTextSize(1);
  tft.setTextColor(ST77XX_WHITE, ST77XX_BLACK);
  tft.setCursor(10, 220);
  tft.printf("IP:%s %s.local", ipAddressStr.c_str(), mdnsHost.c_str());
}

// =========================================================================
// 9. STATE MACHINE POMPA DOSING & INVENTARIS JERIKEN
// =========================================================================
void mulaiSiklusSuntik(float volumeA_mL, float volumeB_mL, String alasan) {
  volSuntikAktifA  = volumeA_mL;
  volSuntikAktifB  = volumeB_mL;
  durasiTargetA_ms = (unsigned long)((volumeA_mL / debitPompaA_mLs) * 1000.0);
  durasiTargetB_ms = (unsigned long)((volumeB_mL / debitPompaB_mLs) * 1000.0);
  waktuMulaiState  = millis();

  tambahLog(alasan + " (" + String(volumeA_mL, 0) + "mL A & B)");

  if (durasiTargetA_ms > 0) {
    statePompaSekarang = POMPA_JALAN_A;
    digitalWrite(POMPA_A_PIN, HIGH);
    digitalWrite(POMPA_B_PIN, LOW);
    statusSistem = "SUNTIK POMPA A";
  } else if (durasiTargetB_ms > 0) {
    statePompaSekarang = POMPA_JALAN_B;
    digitalWrite(POMPA_A_PIN, LOW);
    digitalWrite(POMPA_B_PIN, HIGH);
    statusSistem = "SUNTIK POMPA B";
  }
  updateTampilanLCD();
}

void kelolaStateMachinePompa() {
  if (statePompaSekarang == POMPA_IDLE) return;
  unsigned long durasiBerjalan = millis() - waktuMulaiState;

  if (statePompaSekarang == POMPA_PRIMING) {
    if (durasiBerjalan >= 5000) {
      digitalWrite(POMPA_A_PIN, LOW);
      digitalWrite(POMPA_B_PIN, LOW);
      statePompaSekarang = POMPA_IDLE;
      statusSistem = "PRIMING SELESAI";
      tambahLog("Priming selang 5 detik selesai.");
      updateTampilanLCD();
    }
  } 
  else if (statePompaSekarang == POMPA_JALAN_A) {
    if (durasiBerjalan >= durasiTargetA_ms) {
      digitalWrite(POMPA_A_PIN, LOW);
      sisaNutrisiA_mL = max(0.0f, sisaNutrisiA_mL - volSuntikAktifA);
      totalPakaiA_mL += volSuntikAktifA;
      simpanMemoriNVS();

      if (durasiTargetB_ms > 0) {
        statePompaSekarang = POMPA_JEDA_AB;
        waktuMulaiState = millis();
        statusSistem = "JEDA POMPA A-B";
      } else {
        statePompaSekarang = POMPA_IDLE;
        statusSistem = "KALIBRASI A OK";
      }
      updateTampilanLCD();
    }
  } 
  else if (statePompaSekarang == POMPA_JEDA_AB) {
    if (durasiBerjalan >= 2000) {
      digitalWrite(POMPA_B_PIN, HIGH);
      statePompaSekarang = POMPA_JALAN_B;
      waktuMulaiState = millis();
      statusSistem = "SUNTIK POMPA B";
      updateTampilanLCD();
    }
  } 
  else if (statePompaSekarang == POMPA_JALAN_B) {
    if (durasiBerjalan >= durasiTargetB_ms) {
      digitalWrite(POMPA_B_PIN, LOW);
      sisaNutrisiB_mL = max(0.0f, sisaNutrisiB_mL - volSuntikAktifB);
      totalPakaiB_mL += volSuntikAktifB;
      simpanMemoriNVS();

      statePompaSekarang = POMPA_IDLE;
      statusSistem = modeAutoDosing ? "MENUNGGU ADUK" : "SELESAI SUNTIK";
      updateTampilanLCD();
    }
  }
}

// =========================================================================
// 10. LOGIKA SAFETY INTERLOCK, JADWAL DOSING PAGI/SORE & PROPORSIONAL
// =========================================================================
void evaluasiAutodosingIndustri() {
  if (!modeAutoDosing || alarmLockout) return;

  if (!apakahAliranSiapDibaca()) {
    statusSistem = statusRelaiNFT ? "TUNGGU ALIRAN" : "HOLD (NFT OFF)";
    return;
  }

  if (tdsTerakhir < 50.0) {
    alarmLockout = true;
    modeAutoDosing = false;
    pesanAlarm = "PROBE TDS KERING / DILUAR AIR (<50 PPM)";
    statusSistem = "ALARM: PROBE!";
    tambahLog("ALARM LOCKOUT: TDS < 50 PPM saat pompa NFT aktif.");
    simpanMemoriNVS();
    return;
  }

  if (suhuTerakhir > 38.0 || suhuTerakhir < 10.0) {
    alarmLockout = true;
    modeAutoDosing = false;
    pesanAlarm = "SUHU AIR EKSTREM (" + String(suhuTerakhir, 1) + " C)";
    statusSistem = "ALARM: SUHU!";
    tambahLog("ALARM LOCKOUT: Suhu ekstrem terdeteksi.");
    simpanMemoriNVS();
    return;
  }

  if (sisaNutrisiA_mL < dosisPerSiklus || sisaNutrisiB_mL < dosisPerSiklus) {
    alarmLockout = true;
    modeAutoDosing = false;
    pesanAlarm = "STOK JERIKEN A/B HABIS! ISI ULANG.";
    statusSistem = "ALARM: JERIKEN!";
    tambahLog("ALARM LOCKOUT: Stok larutan nutrisi A/B habis.");
    simpanMemoriNVS();
    return;
  }

  float kekuranganPPM = targetPPM - tdsTerakhir;
  bool dalamJamDosing = apakahDalamJendelaDosing();
  bool dropDaruratSiang = apakahWaktuSiang() && (kekuranganPPM >= batasDaruratPPM);

  if (!dalamJamDosing && !dropDaruratSiang) {
    statusSistem = "AUTO: TUNGGU JAM";
    return;
  }

  unsigned long sekarang = millis();
  bool waktuAdukSelesai = (!sudahPernahSuntik) || (sekarang - waktuSuntikTerakhir >= jedaAdukTandon);

  if (tdsTerakhir < (targetPPM - toleransiPPM)) {
    if (waktuAdukSelesai) {
      if (hitungSuntikBeruntun > 0 && (tdsTerakhir - tdsSebelumSuntik) < 8.0) {
        if (hitungSuntikBeruntun >= batasSuntikBeruntun) {
          alarmLockout = true;
          modeAutoDosing = false;
          pesanAlarm = "3x SUNTIK TANPA KENAIKAN PPM (Cek Pompa Aduk/Selang)";
          statusSistem = "ALARM: GAGAL NAIK";
          tambahLog("ALARM LOCKOUT: 3x suntik berturut-turut gagal menaikkan PPM.");
          simpanMemoriNVS();
          return;
        }
      }

      float dosisAktual = (kekuranganPPM < 100.0) ? max(15.0f, dosisPerSiklus * 0.5f) : dosisPerSiklus;

      tdsSebelumSuntik = tdsTerakhir;
      hitungSuntikBeruntun++;
      sudahPernahSuntik = true;
      waktuSuntikTerakhir = sekarang;

      String labelSuntik = dropDaruratSiang && !dalamJamDosing ? "DOSING DARURAT #" : "AUTO DOSING #";
      mulaiSiklusSuntik(dosisAktual, dosisAktual, labelSuntik + String(hitungSuntikBeruntun));
    } else {
      statusSistem = "TUNGGU ADUK...";
    }
  } else {
    hitungSuntikBeruntun = 0;
    statusSistem = "NUTRISI OPTIMAL";
  }
}

// =========================================================================
// 11. ENDPOINT API WEB SERVER (TERMASUK mDNS & STATIC IP MANAGER)
// =========================================================================
void siapkanRouteWebServer() {
  server.on("/", HTTP_GET, []() {
    server.send_P(200, "text/html", halamanHTML);
  });

  server.on("/api/status", HTTP_GET, []() {
    float saranK = (tdsDasarGlobal > 50) ? (1382.0 / tdsDasarGlobal) : kValue;
    String modeJaringan = (WiFi.status() == WL_CONNECTED) ? WiFi.SSID() : ("AP: " + apSSID);
    String json = "{";
    json += "\"tds\":" + String(tdsTerakhir, 1) + ",";
    json += "\"suhu\":" + String(suhuTerakhir, 1) + ",";
    json += "\"adc\":" + String(adcTerakhir) + ",";
    json += "\"sens_st\":\"" + statusBacaSensor + "\",";
    json += "\"target\":" + String(targetPPM) + ",";
    json += "\"tol\":" + String(toleransiPPM) + ",";
    json += "\"dosis\":" + String(dosisPerSiklus, 1) + ",";
    json += "\"fase\":" + String(faseTanaman) + ",";
    // Jadwal Dosing Pagi & Sore
    json += "\"jdose_on\":" + String(gunakanJadwalDosing ? "true" : "false") + ",";
    json += "\"jdose_now\":" + String(apakahDalamJendelaDosing() ? "true" : "false") + ",";
    json += "\"p_m\":\"" + formatHHMM(pagiMulaiJam, pagiMulaiMnt) + "\",";
    json += "\"p_s\":\"" + formatHHMM(pagiSelesaiJam, pagiSelesaiMnt) + "\",";
    json += "\"s_m\":\"" + formatHHMM(soreMulaiJam, soreMulaiMnt) + "\",";
    json += "\"s_s\":\"" + formatHHMM(soreSelesaiJam, soreSelesaiMnt) + "\",";
    json += "\"darurat\":" + String(batasDaruratPPM) + ",";
    // Kalender Umur
    json += "\"hss\":" + String(umurHSS) + ",";
    json += "\"hst\":" + String(umurHST) + ",";
    json += "\"hsp\":" + String(umurHSP) + ",";
    json += "\"thsp\":" + String(targetPanenHSP) + ",";
    json += "\"sync_umur\":" + String(autoSyncPPMUmur ? "true" : "false") + ",";
    json += "\"agro\":\"" + dapatkanInfoAgronomi() + "\",";
    // Pompa NFT
    json += "\"nft_mode\":" + String(modePompaNFT) + ",";
    json += "\"nft_relai\":" + String(statusRelaiNFT ? "true" : "false") + ",";
    json += "\"nft_on\":" + String(menitMalamON) + ",";
    json += "\"nft_off\":" + String(menitMalamOFF) + ",";
    json += "\"nft_info\":\"" + infoSiklusNFT + "\",";
    json += "\"nft_spd\":" + String(nftSpeedPersen) + ",";
    json += "\"nft_pwm\":" + String(nftPwmAktifPersen) + ",";
    json += "\"nft_min\":" + String(NFT_SPEED_MIN_PERSEN) + ",";
    // Kipas Pendingin MPPT (STM32)
    json += "\"fan_mode\":" + String(fanMode) + ",";
    json += "\"fan_set\":" + String(fanDutyManual) + ",";
    json += "\"fan_act\":" + String(mppt_PumpDuty, 1) + ",";
    // Data MPPT dari STM32
    json += "\"stm_ok\":" + String(stm32Terhubung ? "true" : "false") + ",";
    json += "\"vpv\":" + String(mppt_Vpv, 1) + ",";
    json += "\"ipv\":" + String(mppt_Ipv, 2) + ",";
    json += "\"ppv\":" + String(mppt_Ppv, 1) + ",";
    json += "\"vbat\":" + String(mppt_Vconv, 1) + ",";
    json += "\"ibat\":" + String(mppt_Iconv, 2) + ",";
    json += "\"pbat\":" + String(mppt_Pconv, 1) + ",";
    json += "\"duty\":" + String(mppt_Duty, 1) + ",";
    json += "\"lvdc\":" + String(mppt_LVDC, 1) + ",";
    json += "\"lvdr\":" + String(mppt_LVDR, 1) + ",";
    json += "\"pvwh\":" + String(mppt_pvWh, 1) + ",";
    json += "\"pwh\":" + String(mppt_pumpWh, 1) + ",";
    json += "\"smode\":" + String(mppt_SysMode) + ",";
    json += "\"lvd_f\":" + String(mppt_LVDFlag) + ",";
    // Parameter Kalibrasi & Stok
    json += "\"kval\":" + String(kValue, 4) + ",";
    json += "\"saran_k\":" + String(saranK, 4) + ",";
    json += "\"debA\":" + String(debitPompaA_mLs, 2) + ",";
    json += "\"debB\":" + String(debitPompaB_mLs, 2) + ",";
    json += "\"kapJ\":" + String(kapasitasJeriken, 0) + ",";
    json += "\"sisaA\":" + String(sisaNutrisiA_mL, 0) + ",";
    json += "\"sisaB\":" + String(sisaNutrisiB_mL, 0) + ",";
    json += "\"totA\":" + String(totalPakaiA_mL, 0) + ",";
    json += "\"totB\":" + String(totalPakaiB_mL, 0) + ",";
    json += "\"jeda\":" + String(jedaAdukTandon) + ",";
    json += "\"auto\":" + String(modeAutoDosing ? "true" : "false") + ",";
    json += "\"alarm\":" + String(alarmLockout ? "true" : "false") + ",";
    json += "\"alarm_msg\":\"" + pesanAlarm + "\",";
    json += "\"status\":\"" + statusSistem + "\",";
    json += "\"jam\":\"" + formatJamSistem() + "\",";
    // Info Wi-Fi, mDNS & Static IP
    json += "\"w_mode\":\"" + modeJaringan + "\",";
    json += "\"w_ssid\":\"" + wifiSSID + "\",";
    json += "\"mdns\":\"" + mdnsHost + "\",";
    json += "\"st_en\":" + String(gunakanStaticIP ? "true" : "false") + ",";
    json += "\"st_ip\":\"" + staticIP_Str + "\",";
    json += "\"st_gw\":\"" + staticGW_Str + "\",";
    json += "\"st_sn\":\"" + staticSN_Str + "\",";
    json += "\"ap_ssid\":\"" + apSSID + "\",";
    json += "\"ap_pass\":\"" + apPass + "\",";
    json += "\"rssi\":" + String(WiFi.RSSI()) + ",";
    json += "\"ip\":\"" + ipAddressStr + "\",";
    json += "\"gw\":\"" + gatewayStr + "\",";
    json += "\"sn\":\"" + subnetStr + "\",";
    // Info Cloud MQTT
    json += "\"mq_en\":" + String(mqttAktif ? "true" : "false") + ",";
    json += "\"mq_ok\":" + String(mqttClient.connected() ? "true" : "false") + ",";
    json += "\"mq_st\":\"" + statusKoneksiMQTT + "\",";    json += "\"cloud_st\":\"" + cloudStatus + "\",";
    json += "\"cl_on\":" + String(cloudAktif ? "true" : "false") + ",";
    json += "\"cl_mail\":\"" + cloudEmail + "\",";
    json += "\"cl_key\":\"" + cloudApiKey + "\",";
    json += "\"cl_host\":\"" + cloudDbHost + "\",";
    json += "\"cl_farm\":\"" + cloudFarmPath + "\",";
    json += "\"mq_host\":\"" + mqttBroker + "\",";
    json += "\"mq_port\":" + String(mqttPort) + ",";
    json += "\"mq_user\":\"" + mqttUser + "\",";
    json += "\"mq_tpub\":\"" + mqttTopicTelemetri + "\",";
    json += "\"mq_tsub\":\"" + mqttTopicPerintah + "\",";

    json += "\"h_tds\":[";
    for (int i = 0; i < histCount; i++) {
      json += String(histTDS[i], 0) + (i < histCount - 1 ? "," : "");
    }
    json += "],\"h_suhu\":[";
    for (int i = 0; i < histCount; i++) {
      json += String(histSuhu[i], 1) + (i < histCount - 1 ? "," : "");
    }
    json += "],\"h_pvwh\":[";
    for (int i = 0; i < histCount; i++) {
      json += String(histPVWh[i], 1) + (i < histCount - 1 ? "," : "");
    }
    json += "],\"h_pwh\":[";
    for (int i = 0; i < histCount; i++) {
      json += String(histPumpWh[i], 1) + (i < histCount - 1 ? "," : "");
    }
    json += "],\"h_ppv\":[";
    for (int i = 0; i < histCount; i++) {
      json += String(histPpv[i], 1) + (i < histCount - 1 ? "," : "");
    }
    json += "],\"logs\":[";
    for (int i = 0; i < logCount; i++) {
      json += "\"" + auditLogs[i] + "\"" + (i < logCount - 1 ? "," : "");
    }
    json += "]}";
    server.send(200, "application/json", json);
  });

  server.on("/api/wifi_scan", HTTP_GET, []() {
    int n = WiFi.scanNetworks();
    String json = "[";
    for (int i = 0; i < n; ++i) {
      if (i > 0) json += ",";
      String ssidClean = WiFi.SSID(i);
      ssidClean.replace("\"", "");
      json += "{\"ssid\":\"" + ssidClean + "\",\"rssi\":" + String(WiFi.RSSI(i)) +
              ",\"enc\":" + String(WiFi.encryptionType(i) != WIFI_AUTH_OPEN ? "true" : "false") + "}";
    }
    json += "]";
    WiFi.scanDelete();
    server.send(200, "application/json", json);
  });

  server.on("/api/wifi_save", HTTP_GET, []() {
    String sBaru  = server.hasArg("ssid") ? server.arg("ssid") : wifiSSID;
    String pBaru  = server.hasArg("pass") ? server.arg("pass") : "";
    String hostB  = server.hasArg("mdns") ? server.arg("mdns") : mdnsHost;
    bool   stEn   = server.hasArg("st_en") ? (server.arg("st_en").toInt() == 1) : gunakanStaticIP;
    String stIP   = server.hasArg("st_ip") ? server.arg("st_ip") : staticIP_Str;
    String stGW   = server.hasArg("st_gw") ? server.arg("st_gw") : staticGW_Str;
    String stSN   = server.hasArg("st_sn") ? server.arg("st_sn") : staticSN_Str;
    String apS    = server.hasArg("ap_ssid") ? server.arg("ap_ssid") : apSSID;
    String apP    = server.hasArg("ap_pass") ? server.arg("ap_pass") : apPass;

    if (pBaru.length() == 0 && sBaru == wifiSSID) {
      pBaru = wifiPass;
    }

    simpanWiFiNVS(sBaru, pBaru, apS, apP, hostB, stEn, stIP, stGW, stSN);
    tambahLog("Jaringan disimpan ke NVS: " + sBaru + " (" + hostB + ".local)");
    server.send(200, "text/plain", "OK");
    delay(600);
    ESP.restart();
  });

  server.on("/api/wifi_reset", HTTP_GET, []() {
    simpanWiFiNVS("", "", apSSID, apPass, mdnsHost, false, "", "", "255.255.255.0");
    tambahLog("Wi-Fi di-reset ke Mode Hotspot AP.");
    server.send(200, "text/plain", "OK");
    delay(600);
    ESP.restart();
  });

  server.on("/api/mqtt_save", HTTP_GET, []() {
    bool   en   = server.hasArg("en") ? (server.arg("en").toInt() == 1) : mqttAktif;
    String host = server.hasArg("host") ? server.arg("host") : mqttBroker;
    int    port = server.hasArg("port") ? server.arg("port").toInt() : mqttPort;
    String user = server.hasArg("user") ? server.arg("user") : mqttUser;
    String pass = server.hasArg("pass") ? server.arg("pass") : "";
    String tpub = server.hasArg("tpub") ? server.arg("tpub") : mqttTopicTelemetri;
    String tsub = server.hasArg("tsub") ? server.arg("tsub") : mqttTopicPerintah;

    if (pass.length() == 0 && user == mqttUser) {
      pass = mqttPass;
    }

    simpanMQTTNVS(en, host, port, user, pass, tpub, tsub);
    if (mqttClient.connected()) mqttClient.disconnect();
    waktuCobaMQTTTerakhir = 0;
    tambahLog("Konfigurasi MQTT diupdate: " + host + ":" + String(port));
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/mqtt_test", HTTP_GET, []() {
    publishTelemetriMQTT(true);
    tambahLog("Tes kirim paket JSON ke MQTT Broker dilakukan.");
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/cloud_save", HTTP_GET, []() {
    if (server.hasArg("mail")) { cloudEmail = server.arg("mail"); cloudEmail.trim(); }
    if (server.hasArg("pass")) { String p = server.arg("pass"); p.trim(); if (p.length() > 0) cloudPass = p; }
    if (server.hasArg("key")) { cloudApiKey = server.arg("key"); cloudApiKey.trim(); }
    if (server.hasArg("host") && server.arg("host").length() > 3) { cloudDbHost = server.arg("host"); cloudDbHost.trim(); }
    if (server.hasArg("farm") && server.arg("farm").length() > 3) { cloudFarmPath = server.arg("farm"); cloudFarmPath.trim(); }
    simpanCloudNVS();
    cloudIdToken = "";
    cloudRefreshToken = "";
    cloudRetryMs = millis() - 600000UL;
    cloudBackoffMs = 30000UL;
    cloudStatus = "CLOUD: MENYAMBUNG...";
    server.send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/cloud_test", HTTP_GET, []() {
    bool ok = cloudLogin();
    String j = "{\"ok\":" + String(ok ? "true" : "false") + ",\"status\":\"" + cloudStatus + "\"}";
    server.send(200, "application/json", j);
  });

  server.on("/api/save_jdose", HTTP_GET, []() {
    if (server.hasArg("on")) {
      gunakanJadwalDosing = (server.arg("on").toInt() == 1);
      tambahLog(gunakanJadwalDosing ? "Mode Jadwal Dosing Pagi & Sore DIAKTIFKAN." : "Mode Dosing 24 Jam DIAKTIFKAN.");
    }
    if (server.hasArg("pmh")) pagiMulaiJam   = server.arg("pmh").toInt();
    if (server.hasArg("pmm")) pagiMulaiMnt   = server.arg("pmm").toInt();
    if (server.hasArg("psh")) pagiSelesaiJam = server.arg("psh").toInt();
    if (server.hasArg("psm")) pagiSelesaiMnt = server.arg("psm").toInt();
    if (server.hasArg("smh")) soreMulaiJam   = server.arg("smh").toInt();
    if (server.hasArg("smm")) soreMulaiMnt   = server.arg("smm").toInt();
    if (server.hasArg("ssh")) soreSelesaiJam = server.arg("ssh").toInt();
    if (server.hasArg("ssm")) soreSelesaiMnt = server.arg("ssm").toInt();
    if (server.hasArg("darurat")) batasDaruratPPM = server.arg("darurat").toInt();

    simpanMemoriNVS();
    tambahLog("Jadwal Dosing diupdate: Pagi " + formatHHMM(pagiMulaiJam, pagiMulaiMnt) + "-" +
              formatHHMM(pagiSelesaiJam, pagiSelesaiMnt) + " | Sore " +
              formatHHMM(soreMulaiJam, soreMulaiMnt) + "-" + formatHHMM(soreSelesaiJam, soreSelesaiMnt));
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/stm_cmd", HTTP_GET, []() {
    if (!server.hasArg("val")) {
      server.send(400, "text/plain", "PARAMETER val KOSONG");
      return;
    }
    String cmd = server.arg("val");
    cmd.replace("\r", "");
    cmd.replace("\n", "");
    cmd.trim();
    // Buffer penerima STM32 hanya 32 byte -> batasi 30 karakter agar perintah tidak terpotong
    if (cmd.length() == 0 || cmd.length() > 30) {
      server.send(400, "text/plain", "PERINTAH HARUS 1-30 KARAKTER");
      return;
    }
    kirimPerintahKeSTM32(cmd);
    catatPerintahKipasManual(cmd);
    tambahLog("Perintah ke STM32 MPPT: " + cmd);
    server.send(200, "text/plain", "OK");
  });

  // Slider Kipas Pendingin MPPT. final=0 -> saat digeser (tanpa log), final=1 -> saat dilepas / tombol mode
  server.on("/api/fan", HTTP_GET, []() {
    bool akhir = server.hasArg("final") && server.arg("final") == "1";
    if (server.hasArg("mode")) {
      String m = server.arg("mode");
      if (m == "auto")        fanMode = 0;
      else if (m == "manual") fanMode = 1;
      else if (m == "off")    fanMode = 2;
    }
    if (server.hasArg("duty")) {
      int d = server.arg("duty").toInt();
      if (d < 0)   d = 0;
      if (d > 100) d = 100;
      fanDutyManual = d;
      fanMode = 1;   // menggeser slider = pindah ke MANUAL
    }
    kirimPerintahKipas();
    if (akhir) {
      String info;
      if (fanMode == 0)      info = "AUTO (ikut arus)";
      else if (fanMode == 2) info = "PAKSA OFF";
      else                   info = "MANUAL " + String(fanDutyManual) + "%";
      tambahLog("Kipas pendingin MPPT -> " + info);
    }
    server.send(200, "text/plain", "OK");
  });

  // Slider Kecepatan Pompa NFT (PWM GPIO 14). Disimpan ke NVS hanya saat final=1 (hemat siklus tulis flash)
  server.on("/api/nft_speed", HTTP_GET, []() {
    if (server.hasArg("val")) {
      int v = server.arg("val").toInt();
      if (v < NFT_SPEED_MIN_PERSEN) v = NFT_SPEED_MIN_PERSEN;
      if (v > 100)                  v = 100;
      nftSpeedPersen = v;
      terapkanPWMNFT();
      if (server.hasArg("final") && server.arg("final") == "1") {
        simpanMemoriNVS();
        tambahLog("Kecepatan Pompa NFT diatur ke " + String(nftSpeedPersen) + "%");
      }
    }
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/csv", HTTP_GET, []() {
    String csv = "No,Jam,HSS,HST,HSP,TDS (PPM),Suhu (C),Target (PPM),Vpv (V),Ppv (W),Vbat (V),Pbat (W),Duty MPPT (%),Pompa NFT\r\n";
    for (int i = 0; i < histCount; i++) {
      csv += String(i + 1) + "," + histWaktu[i] + "," + String(umurHSS) + "," +
             String(umurHST) + "," + String(umurHSP) + "," + String(histTDS[i], 1) + "," +
             String(histSuhu[i], 1) + "," + String(targetPPM) + "," +
             String(mppt_Vpv, 1) + "," + String(mppt_Ppv, 1) + "," +
             String(mppt_Vconv, 1) + "," + String(mppt_Pconv, 1) + "," +
             String(mppt_Duty, 1) + "," + String(statusRelaiNFT ? "ON" : "OFF") + "\r\n";
    }
    server.sendHeader("Content-Disposition", "attachment; filename=riwayat_scada_melon_mppt.csv");
    server.send(200, "text/csv", csv);
  });

  server.on("/api/save_nft", HTTP_GET, []() {
    if (server.hasArg("mode")) {
      modePompaNFT = server.arg("mode").toInt();
      waktuUbahSiklusNFT = millis();
      tambahLog("Mode Pompa NFT diubah ke: " + String(modePompaNFT == 2 ? "AUTO JADWAL" : (modePompaNFT == 1 ? "ON 24 JAM" : "MATI")));
    }
    if (server.hasArg("on"))  menitMalamON  = max(1, (int)server.arg("on").toInt());
    if (server.hasArg("off")) menitMalamOFF = max(1, (int)server.arg("off").toInt());
    simpanMemoriNVS();
    kelolaJadwalPompaNFT();
    updateTampilanLCD();
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/sync_jam", HTTP_GET, []() {
    if (server.hasArg("h")) jamSekarang   = server.arg("h").toInt();
    if (server.hasArg("m")) menitSekarang = server.arg("m").toInt();
    if (server.hasArg("s")) detikSekarang = server.arg("s").toInt();
    simpanMemoriNVS();

    char bufTime[20];
    sprintf(bufTime, "TIME:%02d:%02d:%02d", jamSekarang, menitSekarang, detikSekarang);
    kirimPerintahKeSTM32(String(bufTime));

    tambahLog("Jam disinkronkan ke ESP32 & RTC DS3231 STM32: " + formatJamSistem());
    kelolaJadwalPompaNFT();
    updateTampilanLCD();
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/save_umur", HTTP_GET, []() {
    if (server.hasArg("hss"))  umurHSS        = server.arg("hss").toInt();
    if (server.hasArg("hst"))  umurHST        = server.arg("hst").toInt();
    if (server.hasArg("hsp"))  umurHSP        = server.arg("hsp").toInt();
    if (server.hasArg("thsp")) targetPanenHSP = server.arg("thsp").toInt();
    terapkanTargetOtomatisUmur();
    simpanMemoriNVS();

    kirimPerintahKeSTM32("AGE=" + String(umurHST));

    tambahLog("Umur diupdate: " + String(umurHSS) + " HSS, " + String(umurHST) + " HST, " + String(umurHSP) + " HSP.");
    updateTampilanLCD();
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/cmd", HTTP_GET, []() {
    String act = server.arg("act");
    if (act == "toggle_auto") {
      if (alarmLockout) {
        statusSistem = "RESET ALARM DULU";
      } else {
        modeAutoDosing = !modeAutoDosing;
        hitungSuntikBeruntun = 0;
        simpanMemoriNVS();
        statusSistem = modeAutoDosing ? "AUTO: AKTIF" : "AUTO: OFF";
        tambahLog(modeAutoDosing ? "Mode Autodosing DIAKTIFKAN." : "Mode Autodosing DINONAKTIFKAN.");
      }
    } else if (act == "baca_paksa") {
      bacaSensorTDSSuhu(true);
      tambahLog("Baca paksa sensor TDS manual: " + String(tdsTerakhir, 0) + " PPM.");
    } else if (act == "toggle_sync_umur") {
      autoSyncPPMUmur = !autoSyncPPMUmur;
      terapkanTargetOtomatisUmur();
      simpanMemoriNVS();
      tambahLog(autoSyncPPMUmur ? "Auto-Sync PPM berdasar umur: ON" : "Auto-Sync PPM berdasar umur: OFF");
    } else if (act == "plus_hari") {
      umurHSS++;
      if (umurHST > 0) umurHST++;
      if (umurHSP > 0) umurHSP++;
      terapkanTargetOtomatisUmur();
      simpanMemoriNVS();
      kirimPerintahKeSTM32("AGE=" + String(umurHST));
      tambahLog("Umur tanaman +1 Hari (" + String(umurHST) + " HST / " + String(umurHSP) + " HSP).");
    } else if (act == "reset_alarm") {
      alarmLockout = false;
      pesanAlarm = "NORMAL";
      hitungSuntikBeruntun = 0;
      statusSistem = "ALARM DIRESET";
      tambahLog("Alarm Interlock di-reset oleh operator.");
    } else if (act == "refill") {
      sisaNutrisiA_mL = kapasitasJeriken;
      sisaNutrisiB_mL = kapasitasJeriken;
      simpanMemoriNVS();
      tambahLog("Stok Jeriken A & B diisi penuh (" + String(kapasitasJeriken, 0) + " mL).");
    } else if (act == "reset_total") {
      totalPakaiA_mL = 0.0;
      totalPakaiB_mL = 0.0;
      simpanMemoriNVS();
      statusSistem = "TOTAL PAKAI 0 mL";
      tambahLog("Total pemakaian kumulatif Pekatan A & B di-reset ke 0 mL.");
    } else if (act == "priming") {
      digitalWrite(POMPA_A_PIN, HIGH);
      digitalWrite(POMPA_B_PIN, HIGH);
      statePompaSekarang = POMPA_PRIMING;
      waktuMulaiState = millis();
      statusSistem = "PRIMING 5 DETIK";
    } else if (act == "kal_a") {
      volSuntikAktifA = 0; durasiTargetA_ms = 10000; durasiTargetB_ms = 0;
      digitalWrite(POMPA_A_PIN, HIGH);
      statePompaSekarang = POMPA_JALAN_A;
      waktuMulaiState = millis();
      statusSistem = "KALIBRASI A 10s";
      tambahLog("Uji Kalibrasi Pompa A (10 detik) dimulai.");
    } else if (act == "kal_b") {
      volSuntikAktifB = 0; durasiTargetA_ms = 0; durasiTargetB_ms = 10000;
      digitalWrite(POMPA_B_PIN, HIGH);
      statePompaSekarang = POMPA_JALAN_B;
      waktuMulaiState = millis();
      statusSistem = "KALIBRASI B 10s";
      tambahLog("Uji Kalibrasi Pompa B (10 detik) dimulai.");
    } else if (act == "tes_10ml") {
      mulaiSiklusSuntik(10.0, 10.0, "Suntik Manual");
    } else if (act == "stop") {
      digitalWrite(POMPA_A_PIN, LOW);
      digitalWrite(POMPA_B_PIN, LOW);
      statePompaSekarang = POMPA_IDLE;
      modeAutoDosing = false;
      statusSistem = "STOP DARURAT";
      tambahLog("STOP DARURAT ditekan! Pompa dosing dimatikan.");
    }
    updateTampilanLCD();
    server.send(200, "text/plain", "OK");
  });

  server.on("/api/save", HTTP_GET, []() {
    if (server.hasArg("fase"))   faseTanaman      = server.arg("fase").toInt();
    if (server.hasArg("target")) targetPPM        = server.arg("target").toInt();
    if (server.hasArg("tol"))    toleransiPPM     = server.arg("tol").toInt();
    if (server.hasArg("dosis"))  dosisPerSiklus   = server.arg("dosis").toFloat();
    if (server.hasArg("kval"))   kValue           = server.arg("kval").toFloat();
    if (server.hasArg("debA"))   debitPompaA_mLs  = server.arg("debA").toFloat();
    if (server.hasArg("debB"))   debitPompaB_mLs  = server.arg("debB").toFloat();
    if (server.hasArg("kapJ"))   kapasitasJeriken = server.arg("kapJ").toFloat();
    if (server.hasArg("jeda"))   jedaAdukTandon   = server.arg("jeda").toInt();
    simpanMemoriNVS();
    statusSistem = "SETTING DISIMPAN";
    tambahLog("Parameter diupdate (Target: " + String(targetPPM) + " PPM, Tol: " + String(toleransiPPM) + ").");
    updateTampilanLCD();
    server.send(200, "text/plain", "SAVED");
  });

  // Endpoint Khusus Penerima File Binary (.bin) Web OTA Update
  server.on("/api/ota", HTTP_POST, []() {
    server.sendHeader("Connection", "close");
    server.send(200, "text/plain", (Update.hasError()) ? "FAIL" : "OK");
    delay(500);
    ESP.restart();
  }, []() {
    HTTPUpload& upload = server.upload();
    if (upload.status == UPLOAD_FILE_START) {
      digitalWrite(POMPA_A_PIN, LOW);
      digitalWrite(POMPA_B_PIN, LOW);
      statePompaSekarang = POMPA_IDLE;
      statusSistem = "OTA UPDATING...";
      updateTampilanLCD();

      Serial.printf("Mulai OTA Update: %s\n", upload.filename.c_str());
      if (!Update.begin(UPDATE_SIZE_UNKNOWN)) {
        Update.printError(Serial);
      }
    } else if (upload.status == UPLOAD_FILE_WRITE) {
      if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
        Update.printError(Serial);
      }
    } else if (upload.status == UPLOAD_FILE_END) {
      if (Update.end(true)) {
        Serial.printf("OTA Sukses! Total: %u bytes. Merestart...\n", upload.totalSize);
        statusSistem = "OTA SUKSES!";
        updateTampilanLCD();
      } else {
        Update.printError(Serial);
      }
    }
  });
}

// =========================================================================
// 12. SETUP & LOOP UTAMA (DENGAN mDNS, STATIC IP & AUTO-FALLBACK DHCP)
// =========================================================================
// =========================================================================
// 11B. MODUL KOMUNIKASI CLOUD MQTT (NON-BLOCKING PUBLISH & SUBSCRIBE)
// =========================================================================
void terimaPerintahMQTT(char* topic, byte* payload, unsigned int length) {
  String pesan = "";
  for (unsigned int i = 0; i < length; i++) {
    pesan += (char)payload[i];
  }
  pesan.trim();
  tambahLog("MQTT RX [" + String(topic) + "]: " + pesan);

  prosesPerintah(pesan);
}

void prosesPerintah(String pesan) {
  if (pesan == "AUTO_ON") {
    if (!alarmLockout) {
      modeAutoDosing = true;
      hitungSuntikBeruntun = 0;
      simpanMemoriNVS();
      statusSistem = "AUTO: AKTIF";
    }
  } else if (pesan == "AUTO_OFF") {
    modeAutoDosing = false;
    simpanMemoriNVS();
    statusSistem = "AUTO: OFF";
  } else if (pesan == "SUNTIK_10ML") {
    mulaiSiklusSuntik(10.0, 10.0, "MQTT Suntik 10mL");
  } else if (pesan == "RESET_ALARM") {
    alarmLockout = false;
    pesanAlarm = "NORMAL";
    hitungSuntikBeruntun = 0;
    statusSistem = "ALARM DIRESET";
  } else if (pesan == "REFILL") {
    sisaNutrisiA_mL = kapasitasJeriken;
    sisaNutrisiB_mL = kapasitasJeriken;
    simpanMemoriNVS();
  } else if (pesan == "NFT_AUTO") {
    modePompaNFT = 2;
    simpanMemoriNVS();
    kelolaJadwalPompaNFT();
  } else if (pesan == "NFT_ON") {
    modePompaNFT = 1;
    simpanMemoriNVS();
    kelolaJadwalPompaNFT();
  } else if (pesan == "NFT_OFF") {
    modePompaNFT = 0;
    simpanMemoriNVS();
    kelolaJadwalPompaNFT();
  } else if (pesan.startsWith("TARGET=")) {
    int tBaru = pesan.substring(7).toInt();
    if (tBaru >= 300 && tBaru <= 2500) {
      targetPPM = tBaru;
      simpanMemoriNVS();
    }
  } else if (pesan.startsWith("NFT_SPEED=")) {
    int v = pesan.substring(10).toInt();
    if (v >= NFT_SPEED_MIN_PERSEN && v <= 100) {
      nftSpeedPersen = v;
      simpanMemoriNVS();
      terapkanPWMNFT();
    }
  } else if (pesan == "FAN_AUTO") {
    fanMode = 0;
    kirimPerintahKipas();
  } else if (pesan == "FAN_OFF") {
    fanMode = 2;
    kirimPerintahKipas();
  } else if (pesan.startsWith("FAN=")) {
    int v = pesan.substring(4).toInt();
    if (v < 0)   v = 0;
    if (v > 100) v = 100;
    fanDutyManual = v;
    fanMode = 1;
    kirimPerintahKipas();
  } else if (pesan.startsWith("STM:")) {
    kirimPerintahKeSTM32(pesan.substring(4));
    catatPerintahKipasManual(pesan.substring(4));
  }
  updateTampilanLCD();
  cloudForce = true;
  publishTelemetriMQTT(true);
}

void publishTelemetriMQTT(bool paksaKirim) {
  if (!mqttAktif || !mqttClient.connected()) return;
  unsigned long sekarang = millis();
  if (!paksaKirim && (sekarang - waktuPublishMQTT < intervalPublishMQTT)) return;
  waktuPublishMQTT = sekarang;

  char payload[440];
  snprintf(payload, sizeof(payload),
           "{\"tds\":%.0f,\"suhu\":%.1f,\"target\":%d,\"sisaA\":%.0f,\"sisaB\":%.0f,"
           "\"vpv\":%.1f,\"ipv\":%.2f,\"ppv\":%.1f,\"vbat\":%.1f,\"ibat\":%.2f,\"pbat\":%.1f,"
           "\"duty\":%.1f,\"pvwh\":%.1f,\"pwh\":%.1f,\"hst\":%d,\"hsp\":%d,"
           "\"nft\":%d,\"nspd\":%d,\"fan\":%.0f,\"auto\":%d,\"alarm\":%d,\"status\":\"%s\"}",
           tdsTerakhir, suhuTerakhir, targetPPM, sisaNutrisiA_mL, sisaNutrisiB_mL,
           mppt_Vpv, mppt_Ipv, mppt_Ppv, mppt_Vconv, mppt_Iconv, mppt_Pconv,
           mppt_Duty, mppt_pvWh, mppt_pumpWh, umurHST, umurHSP,
           statusRelaiNFT ? 1 : 0, nftSpeedPersen, mppt_PumpDuty, modeAutoDosing ? 1 : 0, alarmLockout ? 1 : 0,
           statusSistem.c_str());

  mqttClient.publish(mqttTopicTelemetri.c_str(), payload);
}

void kelolaKoneksiMQTT() {
  if (!mqttAktif) {
    statusKoneksiMQTT = "NONAKTIF (OFF)";
    if (mqttClient.connected()) mqttClient.disconnect();
    return;
  }
  if (WiFi.status() != WL_CONNECTED) {
    statusKoneksiMQTT = "MENUNGGU WI-FI";
    return;
  }
  if (mqttBroker.length() < 3) {
    statusKoneksiMQTT = "BROKER KOSONG";
    return;
  }

  if (!mqttClient.connected()) {
    unsigned long sekarang = millis();
    if (waktuCobaMQTTTerakhir == 0 || (sekarang - waktuCobaMQTTTerakhir >= 10000UL)) {
      waktuCobaMQTTTerakhir = sekarang;
      mqttClient.setServer(mqttBroker.c_str(), mqttPort);
      mqttClient.setCallback(terimaPerintahMQTT);
      mqttClient.setBufferSize(512);

      String clientId = "SCADA-Melon-" + String((uint32_t)ESP.getEfuseMac(), HEX);
      bool berhasil = false;
      if (mqttUser.length() > 0) {
        berhasil = mqttClient.connect(clientId.c_str(), mqttUser.c_str(), mqttPass.c_str(),
                                      mqttTopicStatus.c_str(), 0, true, "OFFLINE");
      } else {
        berhasil = mqttClient.connect(clientId.c_str(), mqttTopicStatus.c_str(), 0, true, "OFFLINE");
      }

      if (berhasil) {
        statusKoneksiMQTT = "TERHUBUNG (" + mqttBroker + ")";
        mqttClient.publish(mqttTopicStatus.c_str(), "ONLINE", true);
        mqttClient.subscribe(mqttTopicPerintah.c_str());
        tambahLog("Terhubung ke Cloud MQTT: " + mqttBroker);
        publishTelemetriMQTT(true);
      } else {
        statusKoneksiMQTT = "GAGAL (RC=" + String(mqttClient.state()) + ")";
      }
    }
    return;
  }

  statusKoneksiMQTT = "TERHUBUNG";
  mqttClient.loop();
  publishTelemetriMQTT(false);
}

void aktifkanLayananMDNS() {
  if (MDNS.begin(mdnsHost.c_str())) {
    MDNS.addService("http", "tcp", 80);
    tambahLog("Domain mDNS aktif: http://" + mdnsHost + ".local");
  }
}

void hubungkanJaringanWiFi() {
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(apSSID.c_str(), apPass.c_str());

  if (wifiSSID.length() > 0) {
    statusSistem = "KONEK: " + wifiSSID.substring(0, 10);
    updateTampilanLCD();

    // Jika fitur Static IP diaktifkan, pasang konfigurasi IP Tetap terlebih dahulu
    if (gunakanStaticIP && staticIP_Str.length() >= 7 && staticGW_Str.length() >= 7) {
      IPAddress local_IP, gateway, subnet, dns1(8, 8, 8, 8);
      if (local_IP.fromString(staticIP_Str) && gateway.fromString(staticGW_Str) && subnet.fromString(staticSN_Str)) {
        WiFi.config(local_IP, gateway, subnet, dns1);
        tambahLog("Mencoba Static IP: " + staticIP_Str);
      }
    }

    WiFi.begin(wifiSSID.c_str(), wifiPass.c_str());
    int percobaan = 0;
    while (WiFi.status() != WL_CONNECTED && percobaan < 18) {
      bacaDataUART_STM32();
      delay(500);
      percobaan++;
    }

    // Auto-Fallback: Jika gagal konek dengan Static IP (misal karena ganti ke Hotspot HP beda subnet),
    // otomatis coba ulang dengan DHCP Otomatis agar tidak pernah gagal terhubung!
    if (WiFi.status() != WL_CONNECTED && gunakanStaticIP) {
      tambahLog("Static IP gagal di jaringan ini, beralih ke DHCP...");
      WiFi.disconnect();
      WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);
      WiFi.begin(wifiSSID.c_str(), wifiPass.c_str());
      percobaan = 0;
      while (WiFi.status() != WL_CONNECTED && percobaan < 16) {
        bacaDataUART_STM32();
        delay(500);
        percobaan++;
      }
    }

    if (WiFi.status() == WL_CONNECTED) {
      statusTerhubungWiFi = true;
      ipAddressStr = WiFi.localIP().toString();
      gatewayStr   = WiFi.gatewayIP().toString();
      subnetStr    = WiFi.subnetMask().toString();
      configTime(25200, 0, "pool.ntp.org", "time.nist.gov");
      tambahLog("Terhubung Wi-Fi '" + wifiSSID + "' | IP: " + ipAddressStr);
      aktifkanLayananMDNS();
      return;
    } else {
      tambahLog("Gagal konek ke '" + wifiSSID + "'. Mode Hotspot AP aktif.");
    }
  } else {
    tambahLog("SSID Wi-Fi belum diatur. Gunakan Hotspot AP 192.168.4.1.");
  }

  statusTerhubungWiFi = false;
  ipAddressStr = WiFi.softAPIP().toString();
  gatewayStr   = ipAddressStr;
  subnetStr    = "255.255.255.0";
  aktifkanLayananMDNS();
}

// =========================================================================
// 11C. CLOUD FIREBASE RTDB (AUTH REST + PUT/GET) - TANPA BROKER
// =========================================================================

String cloudDeviceId() {
  return "SCADA-Melon-" + String((uint32_t)ESP.getEfuseMac(), HEX);
}

String cloudTimeString() {
  struct tm t;
  if (!getLocalTime(&t, 50)) return "";
  char b[24];
  strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &t);
  return String(b);
}

String cloudMinuteKey() {
  struct tm t;
  if (!getLocalTime(&t, 50)) return "";
  char b[16];
  strftime(b, sizeof(b), "%Y%m%d%H%M", &t);
  return String(b);
}

String jsonStrField(const String& src, const char* key);

String jsonEscape(const String& s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if (c == '\n') o += "\\n";
    else if (c == '\r') o += "\\r";
    else if (c == '\t') o += "\\t";
    else if ((uint8_t)c < 0x20) { }
    else o += c;
  }
  return o;
}

String cloudPesanError(const String& res) {
  String msg = jsonStrField(res, "message");
  if (msg.length() == 0) {
    int i = res.indexOf("\"message\"");
    if (i >= 0) {
      int a = res.indexOf('"', res.indexOf(':', i));
      int b = (a >= 0) ? res.indexOf('"', a + 1) : -1;
      if (a >= 0 && b > a) msg = res.substring(a + 1, b);
    }
  }
  if (msg == "INVALID_LOGIN_CREDENTIALS" || msg == "EMAIL_NOT_FOUND" || msg == "INVALID_PASSWORD") return "PASSWORD / EMAIL SALAH";
  if (msg == "API_KEY_INVALID" || msg == "API key not valid. Please pass a valid API key.") return "API KEY SALAH";
  if (msg == "USER_DISABLED") return "AKUN DINONAKTIFKAN";
  if (msg == "TOO_MANY_ATTEMPTS_TRY_LATER") return "TERLALU SERING, TUNGGU";
  if (msg.length() > 0) {
    if (msg.length() > 28) msg = msg.substring(0, 28);
    return msg;
  }
  return "";
}

String jsonStrField(const String& src, const char* key) {
  int k = src.indexOf(String("\"") + key + "\"");
  if (k < 0) return "";
  int c = src.indexOf(':', k + strlen(key) + 1);
  if (c < 0) return "";
  int a = src.indexOf('"', c);
  if (a < 0) return "";
  int b = src.indexOf('"', a + 1);
  if (b < 0) return "";
  return src.substring(a + 1, b);
}

bool cloudDbCall(const char* method, const String& path, const String& body, String& out) {
  WiFiClientSecure tls;
  tls.setInsecure();
  HTTPClient http;
  http.setConnectTimeout(4000);
  http.setTimeout(6000);
  String url = "https://" + cloudDbHost + path;
  if (cloudIdToken.length() > 0) {
    url += (path.indexOf('?') >= 0) ? "&auth=" : "?auth=";
    url += cloudIdToken;
  }
  if (!http.begin(tls, url)) return false;
  http.addHeader("Content-Type", "application/json");
  int code = -1;
  if (strcmp(method, "GET") == 0)        code = http.GET();
  else if (strcmp(method, "PUT") == 0)   code = http.PUT(body);
  else if (strcmp(method, "PATCH") == 0) code = http.PATCH(body);
  out = http.getString();
  http.end();
  return code >= 200 && code < 300;
}

bool cloudLogin() {
  cloudEmail.trim();
  cloudPass.trim();
  cloudApiKey.trim();
  cloudDbHost.trim();
  cloudFarmPath.trim();
  if (cloudEmail.length() < 3 || cloudPass.length() < 4 || cloudApiKey.length() < 10) {
    cloudStatus = "CLOUD: BELUM DIATUR";
    return false;
  }
  WiFiClientSecure tls;
  tls.setInsecure();
  HTTPClient http;
  http.setConnectTimeout(4000);
  http.setTimeout(6000);
  String url = "https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key=" + cloudApiKey;
  if (!http.begin(tls, url)) { cloudStatus = "CLOUD: URL GAGAL"; return false; }
  http.addHeader("Content-Type", "application/json");
  String body = "{\"email\":\"" + jsonEscape(cloudEmail) + "\",\"password\":\"" + jsonEscape(cloudPass) + "\",\"returnSecureToken\":true}";
  int code = http.POST(body);
  String res = http.getString();
  http.end();
  if (code != 200) {
    String pesan = cloudPesanError(res);
    cloudStatus = "CLOUD: LOGIN GAGAL (" + String(code) + ")" + (pesan.length() ? " " + pesan : "");
    Serial.println("[CLOUD] " + res);
    return false;
  }
  cloudIdToken = jsonStrField(res, "idToken");
  cloudRefreshToken = jsonStrField(res, "refreshToken");
  cloudTokenMs = millis();
  cloudStatus = (cloudIdToken.length() > 20) ? "CLOUD: ONLINE" : "CLOUD: TOKEN KOSONG";
  return cloudIdToken.length() > 20;
}

bool cloudRefresh() {
  if (cloudRefreshToken.length() < 10) return cloudLogin();
  WiFiClientSecure tls;
  tls.setInsecure();
  HTTPClient http;
  http.setConnectTimeout(4000);
  http.setTimeout(6000);
  String url = "https://securetoken.googleapis.com/v1/token?key=" + cloudApiKey;
  if (!http.begin(tls, url)) return false;
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  int code = http.POST("grant_type=refresh_token&refresh_token=" + cloudRefreshToken);
  String res = http.getString();
  http.end();
  if (code != 200) return cloudLogin();
  String tok = jsonStrField(res, "id_token");
  if (tok.length() < 20) return cloudLogin();
  cloudIdToken = tok;
  String rt = jsonStrField(res, "refresh_token");
  if (rt.length() > 10) cloudRefreshToken = rt;
  cloudTokenMs = millis();
  return true;
}

void cloudPutLive() {
  if (cloudIdToken.length() < 20) return;
  unsigned long epoch = (unsigned long)time(nullptr);
  if (epoch < 1700000000UL) epoch = 0;
  char buf[700];
  snprintf(buf, sizeof(buf),
    "{\"tds\":%.0f,\"suhu\":%.1f,\"target\":%d,\"tol\":%d,"
    "\"sisaA\":%.0f,\"sisaB\":%.0f,"
    "\"vpv\":%.1f,\"ipv\":%.2f,\"ppv\":%.1f,"
    "\"vbat\":%.1f,\"ibat\":%.2f,\"pbat\":%.1f,"
    "\"duty\":%.1f,\"pwh\":%.1f,\"pvwh\":%.1f,"
    "\"nft\":%d,\"nspd\":%d,\"fan\":%.0f,\"auto\":%d,\"alarm\":%d,"
    "\"status\":\"%s\",\"rssi\":%d,\"ip\":\"%s\",\"ssid\":\"%s\","
    "\"up\":%lu,\"rtc\":\"%s\",\"dev\":\"%s\",\"ts\":%lu}",
    tdsTerakhir, suhuTerakhir, targetPPM, toleransiPPM,
    sisaNutrisiA_mL, sisaNutrisiB_mL,
    mppt_Vpv, mppt_Ipv, mppt_Ppv, mppt_Vconv, mppt_Iconv, mppt_Pconv,
    mppt_Duty, mppt_pumpWh, mppt_pvWh,
    statusRelaiNFT ? 1 : 0, nftSpeedPersen, mppt_PumpDuty,
    modeAutoDosing ? 1 : 0, alarmLockout ? 1 : 0,
    statusSistem.c_str(), WiFi.RSSI(), WiFi.localIP().toString().c_str(), WiFi.SSID().c_str(),
    millis() / 1000UL, cloudTimeString().c_str(), cloudDeviceId().c_str(), epoch);
  String out;
  bool ok = cloudDbCall("PUT", "/" + cloudFarmPath + "/live.json", String(buf), out);
  cloudStatus = ok ? "CLOUD: ONLINE" : "CLOUD: GAGAL KIRIM";
}

void cloudPutReading() {
  if (cloudIdToken.length() < 20) return;
  String key = cloudMinuteKey();
  if (key.length() < 10) return;
  char buf[240];
  snprintf(buf, sizeof(buf),
    "{\"tds\":%.0f,\"suhu\":%.1f,\"vbat\":%.1f,\"vpv\":%.1f,\"ppv\":%.1f,"
    "\"nft\":%d,\"nspd\":%d,\"fan\":%.0f,\"alarm\":%d,\"ts\":%lu}",
    tdsTerakhir, suhuTerakhir, mppt_Vconv, mppt_Vpv, mppt_Ppv,
    statusRelaiNFT ? 1 : 0, nftSpeedPersen, mppt_PumpDuty,
    alarmLockout ? 1 : 0, (unsigned long)time(nullptr));
  String out;
  cloudDbCall("PUT", "/" + cloudFarmPath + "/readings/" + key + ".json", String(buf), out);
}

void cloudAck(const String& key) {
  String out;
  cloudDbCall("PATCH", "/" + cloudFarmPath + "/commands/" + key + ".json", "{\"status\":\"ack\"}", out);
}

void cloudPollCommands() {
  if (cloudIdToken.length() < 20) return;
  String out;
  bool ok = cloudDbCall("GET",
    "/" + cloudFarmPath + "/commands.json?orderBy=%22status%22&equalTo=%22pending%22", "", out);
  if (!ok || out.length() < 4 || out == "null") return;
  int pos = 0;
  int guard = 0;
  while (guard++ < 8) {
    int c = out.indexOf("\"cmd\":\"", pos);
    if (c < 0) break;
    int objStart = out.lastIndexOf("\":{", c);
    if (objStart < 0) break;
    int keyStart = out.lastIndexOf('"', objStart - 1);
    if (keyStart < 0) break;
    String key = out.substring(keyStart + 1, objStart);
    int cs = c + 7;
    int ce = out.indexOf('"', cs);
    if (ce < 0) break;
    String cmd = out.substring(cs, ce);
    pos = ce + 1;
    if (cmd.length() == 0 || key.length() == 0) continue;
    tambahLog("CLOUD CMD: " + cmd);
    prosesPerintah(cmd);
    cloudAck(key);
  }
}

void cloudTick() {
  if (!cloudAktif) { cloudStatus = "CLOUD: OFF"; return; }
  if (WiFi.status() != WL_CONNECTED) { cloudStatus = "CLOUD: NO WIFI"; return; }
  if (cloudEmail.length() < 3 || cloudApiKey.length() < 10) { cloudStatus = "CLOUD: BELUM DIATUR"; return; }
  if (statePompaSekarang != POMPA_IDLE) return;

  unsigned long now = millis();
  if (cloudIdToken.length() < 20) {
    if (now - cloudRetryMs < cloudBackoffMs) return;
    cloudRetryMs = now;
    if (cloudLogin()) {
      cloudLiveMs = 0; cloudCmdMs = 0; cloudReadMs = 0;
      cloudBackoffMs = 30000UL;
    } else if (cloudBackoffMs < 900000UL) {
      cloudBackoffMs *= 2;
    }
    return;
  }
  if (now - cloudTokenMs > 3000000UL) cloudRefresh();

  // Satu permintaan HTTPS per putaran loop supaya kontrol pompa tidak tersendat.
  if (now - cloudCmdMs >= 5000UL) {
    cloudCmdMs = now;
    cloudPollCommands();
    return;
  }
  if (cloudForce || now - cloudLiveMs >= 10000UL) {
    cloudForce = false;
    cloudLiveMs = now;
    cloudPutLive();
    return;
  }
  if (now - cloudReadMs >= 60000UL) {
    cloudReadMs = now;
    cloudPutReading();
  }
}

void setup() {
  Serial.begin(115200);
  Serial2.begin(STM32_BAUD, SERIAL_8N1, STM32_RX2_PIN, STM32_TX2_PIN);
  delay(200);

  pinMode(POMPA_A_PIN, OUTPUT);
  pinMode(POMPA_B_PIN, OUTPUT);
  digitalWrite(POMPA_A_PIN, LOW);
  digitalWrite(POMPA_B_PIN, LOW);
  nftPwmInit();   // GPIO 14 (Pompa NFT) -> PWM LEDC, awal 0% (OFF)

  pinMode(TDS_POWER_PIN, OUTPUT);
  digitalWrite(TDS_POWER_PIN, LOW);
  analogReadResolution(12);
  sensors.begin();

  muatMemoriNVS();
  terapkanTargetOtomatisUmur();
  waktuUbahSiklusNFT = millis();
  waktuMulaiON_NFT   = millis();

  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH);
  pinMode(TFT_RST, OUTPUT);
  digitalWrite(TFT_RST, HIGH); delay(50);
  digitalWrite(TFT_RST, LOW);  delay(100);
  digitalWrite(TFT_RST, HIGH); delay(150);

  SPI.begin(TFT_SCLK, -1, TFT_MOSI, -1);
  tft.init(240, 240, SPI_MODE3);
  tft.setSPISpeed(27000000);
  tft.setRotation(2);

  gambarKerangkaLCD();
  hubungkanJaringanWiFi();

  siapkanRouteWebServer();
  server.begin();

  statusSistem = "STANDBY / SIAP";
  kelolaJadwalPompaNFT();
  bacaSensorTDSSuhu(true);
  updateTampilanLCD();
}

void loop() {
  server.handleClient();
  bacaDataUART_STM32();
  kelolaJamSistem();
  kelolaJadwalPompaNFT();
  kelolaStateMachinePompa();
  kelolaKoneksiMQTT();
  kelolaSinkronKipas();
  cloudTick();

  unsigned long sekarang = millis();
  if (sekarang - waktuCekTerakhir >= intervalCekSensor && statePompaSekarang == POMPA_IDLE) {
    waktuCekTerakhir = sekarang;
    bacaSensorTDSSuhu(false);
    evaluasiAutodosingIndustri();
    updateTampilanLCD();
  }
}
