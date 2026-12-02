# Smart Medication Dispenser & Reminder (PlatformIO + ESP32)

Sistem kotak obat pintar berbasis **3 node ESP32 + FreeRTOS + ESP-MESH (`painlessMesh`) + BLE + MQTT (Node-RED) + Blynk**, dengan 1 kompartemen berdaya USB 5V tetap sesuai spesifikasi pada:
- [Rancangan_Smart_Medication_Dispenser_Reminder.md](file:///c:/Users/Clementheo%20Silitonga/Desktop/Files/SEMESTER%205/IoT/Prak/Finpro/Finpro-IoT/Rancangan_Smart_Medication_Dispenser_Reminder.md)
- [Rancangan_Lengkap_Rangkaian_dan_Kode_Dispenser_Obat.md](file:///c:/Users/Clementheo%20Silitonga/Desktop/Files/SEMESTER%205/IoT/Prak/Finpro/Finpro-IoT/Rancangan_Lengkap_Rangkaian_dan_Kode_Dispenser_Obat.md)

---

## 1. Struktur Proyek PlatformIO

```text
Finpro-IoT/
├── platformio.ini                 # 4 environment PlatformIO (Board: esp32dev, Partition: huge_app.csv)
├── diagram.json                   # Diagram wiring gabungan seluruh 3 ESP32
├── include/
│   └── med_logic.h                # State machine murni, validasi buka-tutup-konfirmasi, parser BLE, ring-buffer
├── src/
│   ├── esp32_main_dispenser/      # ESP32 #1 (MAIN): Sensor, RTC/Fallback, 6 Timers, BLE, NVS, Mesh
│   │   ├── main.cpp
│   │   ├── config.h
│   │   └── diagram.json
│   ├── esp32_second_reminder/     # ESP32 #2 (SECOND): Alarm ruangan kedua + tombol mute
│   │   ├── main.cpp
│   │   ├── config.h
│   │   └── diagram.json
│   ├── esp32_third_gateway/       # ESP32 #3 (THIRD): Root Mesh <-> WiFi <-> MQTT <-> Blynk + NTP
│   │   ├── main.cpp
│   │   ├── config.h
│   │   └── diagram.json
│   └── deadlock_demo/             # Demo khusus Modul 5.3: Circular-Wait Deadlock vs Lock Ordering
│       └── main.cpp
├── nodered/
│   └── flows.json                 # Dashboard klasik node-red-dashboard (/ui) siap import
└── tests/
    └── test_med_logic.cpp         # Unit test C++17 logika state machine
```

---

## 2. Pemetaan 9 Modul Pembelajaran Praktikum

| Modul | Implementasi di Proyek |
|---|---|
| **5.1 Multiprocessing & Task** | `SensorTask`, `SchedulerTask`, `AlarmTask` di Core 1; `CommTask` & `BLETask` di Core 0 |
| **5.2 Memory, Queue & NVS** | `xTaskCreateStaticPinnedToCore` (`SchedulerTask`), `eventQueue`, `telemetryQueue`, buffer offline NVS 16 slot (`Preferences`), pantau `esp_get_free_heap_size()` & `uxTaskGetStackHighWaterMark()` |
| **5.3 Deadlock & Synchronization** | `i2cMutex`, `scheduleMutex`, `reedSemaphore` (`xSemaphoreGiveFromISR`), serta environment khusus `deadlock_demo` |
| **5.4 Software Timer** | `scheduleCheckTimer`, `confirmWindowTimer`, `escalationTimer`, `missedTimer`, `buzzerPatternTimer`, `debounceTimer`, `muteTimer` |
| **5.5 Bluetooth Low Energy (BLE)** | `BLETask` on-demand (tahan tombol konfirmasi ≥ 3 detik) menerima jadwal `"HH:MM"` → simpan NVS → `BLEDevice::deinit(false)` |
| **5.6 MQTT, HTTP/NTP & WiFi** | Topik `meds/box1/{event,status,schedule,ack,cmd}` + sinkronisasi waktu NTP (`UTC+7`) di Gateway → Mesh |
| **5.7 Power Management** | CPU frequency scaling dinamis (`80 MHz` saat `IDLE`, `240 MHz` saat alarm/BLE aktif) |
| **5.8 IoT Platform** | `nodered/flows.json` (`node-red-dashboard`) + dukungan penuh Blynk `V0`–`V6` & `Blynk.logEvent()` |
| **5.9 ESP-MESH** | Jaringan 3 node `painlessMesh` (`medBoxMesh`) dengan auto-scan channel WiFi router |

---

## 3. Ringkasan Wiring & `diagram.json`

Lihat skema visual interaktif di [`diagram.json`](file:///c:/Users/Clementheo%20Silitonga/Desktop/Files/SEMESTER%205/IoT/Prak/Finpro/Finpro-IoT/diagram.json) (atau file `diagram.json` per folder `src/<node>/`).

| Node | Komponen | Pin ESP32 | Keterangan |
|---|---|---|---|
| **#1 MAIN** | RTC DS3231 (`SDA` / `SCL`) | `GPIO 21` / `GPIO 22` | VCC ke `3V3`, GND ke `GND` (otomatis fallback ke jam internal jika belum terpasang) |
| **#1 MAIN** | Reed Switch (MC-38 NO) | `GPIO 4` | Kaki lain ke `GND` (`INPUT_PULLUP`: `LOW` saat tertutup, `HIGH` saat dibuka) |
| **#1 MAIN** | Tombol Konfirmasi / BLE Setup | `GPIO 5` | Kaki lain ke `GND` (tekan singkat = konfirmasi, tahan ≥ 3 dtk = BLE Setup) |
| **#1 MAIN** | LED (+ resistor 220 Ω) | `GPIO 26` | Katoda ke `GND` |
| **#1 MAIN** | Buzzer Aktif (+) | `GPIO 27` | Negatif ke `GND` |
| **#2 SECOND** | Buzzer Aktif (+) | `GPIO 25` | Negatif ke `GND` |
| **#2 SECOND** | LED (+ resistor 220 Ω) | `GPIO 26` | Katoda ke `GND` |
| **#2 SECOND** | Tombol Mute | `GPIO 4` | Kaki lain ke `GND` (`INPUT_PULLUP`) |
| **#3 THIRD** | LED Status WiFi (+ 220 Ω) | `GPIO 2` | LED built-in DevKit juga terhubung di GPIO 2 |

---

## 4. Konfigurasi Sebelum Upload

1. **ESP32 #3 (`src/esp32_third_gateway/config.h`)**:
   - Isi `WIFI_SSID` dan `WIFI_PASSWORD` sesuai WiFi/Hotspot yang memiliki akses internet.
   - `MQTT_SERVER` default ke `"broker.hivemq.com"` (port `1883`). Jika memakai Mosquitto lokal, ganti dengan IP laptop Anda.
   - *(Opsional)* Isi `BLYNK_TEMPLATE_ID`, `BLYNK_TEMPLATE_NAME`, dan `BLYNK_AUTH_TOKEN`. Jika dibiarkan `"YOUR_AUTH_TOKEN"`, Gateway otomatis melewati Blynk tanpa blocking dan tetap menjalankan MQTT + Node-RED.
2. **ESP32 #1 & #2 (`src/esp32_main_dispenser/config.h` & `src/esp32_second_reminder/config.h`)**:
   - Samakan `WIFI_ROUTER_SSID` dengan `WIFI_SSID` di Gateway agar saat boot ketiga node mengunci channel RF yang sama.
   - Pastikan `MESH_PREFIX`, `MESH_PASSWORD`, dan `MESH_PORT` identik di ketiga file `config.h`.

---

## 5. Cara Build & Upload di PlatformIO (VS Code / CLI)

Buka folder `Finpro-IoT` di **VS Code** yang sudah terpasang ekstensi **PlatformIO IDE** (atau gunakan CLI `pio`):

```powershell
# Build seluruh environment
pio run

# Upload satu per satu sesuai board yang sedang dicolok ke USB:
pio run -e esp32_third_gateway   -t upload -t monitor
pio run -e esp32_main_dispenser  -t upload -t monitor
pio run -e esp32_second_reminder -t upload -t monitor

# Upload demo Modul 5.3 (Deadlock vs Lock Ordering):
pio run -e deadlock_demo -t upload -t monitor
```

> **Tip:** Jika ketiga ESP32 dicolok bersamaan ke USB laptop, buka `platformio.ini` lalu aktifkan baris `upload_port = COMx` dan `monitor_port = COMx` pada masing-masing environment.
> Di VS Code, cukup pilih environment lewat ikon switcher env di status bar bawah (*Switch PlatformIO Project Environment*), lalu klik **Upload** (`→`).

---

## 6. Setup Node-RED Dashboard (`/ui`)

1. Jalankan `node-red`, lalu buka `http://localhost:1880`.
2. Pastikan palet **`node-red-dashboard`** sudah terinstal (*Menu `☰` → Manage palette → Install → cari `node-red-dashboard`*).
3. Klik **Menu `☰` → Import → select a file to import**, pilih [`nodered/flows.json`](file:///c:/Users/Clementheo%20Silitonga/Desktop/Files/SEMESTER%205/IoT/Prak/Finpro/Finpro-IoT/nodered/flows.json), lalu klik **Deploy**.
4. Buka dashboard di **`http://localhost:1880/ui`**.

---

## 7. Setup Aplikasi Blynk (Opsional)

Buat Datastream di **Blynk Console** pada template `MedDispenser`:

| Virtual Pin | Nama | Tipe | Min / Max |
|---|---|---|---|
| `V0` | `schedule_hour` | Integer | `0` – `23` |
| `V1` | `schedule_minute` | Integer | `0` – `59` |
| `V2` | `status_text` | String | - |
| `V3` | `confirm_button` | Integer (Push Button) | `0` – `1` |
| `V4` | `mute_button` | Integer (Push Button) | `0` – `1` |
| `V5` | `heap_status` | Integer | `0` – `350000` |
| `V6` | `compliance_rate` | Double (%) | `0` – `100` |

Tambahkan **Events** di Blynk Console (aktifkan *Notifications*):
- `med_missed`
- `box_opened_outside`
- `node_offline`

---

## 8. Cara Demo Praktikum (Langkah demi Langkah)

1. **Nyalakan berurutan:** ESP32 #3 (Gateway) tunggu LED status menyala (WiFi/MQTT/NTP terhubung) → nyalakan ESP32 #1 (Dispenser) → nyalakan ESP32 #2 (Reminder).
2. **Aktifkan Mode Demo Cepat:** Di Node-RED (`/ui`), aktifkan switch **Mode Demo Praktikum (Detik)** (atau ketik `DEMO ON` di Serial Monitor Node #1). Timer berubah menjadi: konfirmasi `15 dtk`, eskalasi L2 `20 dtk`, missed `45 dtk`, mute `20 dtk`.
3. **Skenario `TAKEN` (Verifikasi Ketat Fisik):**
   - Klik **Trigger Uji Alarm Sekarang** di Node-RED (atau ketik `TRIGGER` di Serial Node #1) → LED & buzzer Level 1 aktif.
   - Buka tutup kotak (reed switch lepas magnet) → tutup kembali → tekan tombol konfirmasi (`GPIO 5`) → status menjadi `TAKEN`, alarm berhenti, persentase kepatuhan naik di Node-RED/Blynk.
4. **Skenario Eskalasi Mesh & Mute → `MISSED`:**
   - Klik **Trigger Uji Alarm Sekarang** dan biarkan `20 dtk` → masuk **Level 2**, buzzer Node #2 di ruangan lain ikut berbunyi via Mesh.
   - Tekan tombol mute (`GPIO 4` di Node #2) untuk membungkam sementara `20 dtk`.
   - Jika dibiarkan hingga `45 dtk` tanpa konfirmasi → status menjadi `MISSED` dan pop-up alert muncul di Node-RED + notifikasi Blynk.
5. **Setup Jadwal via BLE (*nRF Connect*):**
   - Tahan tombol konfirmasi Node #1 selama **≥ 3 detik** (LED berkedip ganda, Mesh jeda sementara).
   - Buka aplikasi *nRF Connect* di HP → scan & connect ke **`MedBox-Setup`** → tulis string UTF-8 misal `08:30` ke characteristic `beb5483e-36e1-4688-b7f5-ea07361b26a8`. Jadwal tersimpan ke NVS, BLE mati otomatis (`deinit`), dan Mesh tersambung kembali.
6. **Demo Deadlock (Modul 5.3):**
   - Upload environment `deadlock_demo`, buka Serial Monitor (`115200`). Ketik `f` untuk melihat mode aman (*lock ordering + timeout*), ketik `d` untuk memicu circular-wait deadlock dan melihat deteksi `SupervisorTask`.
