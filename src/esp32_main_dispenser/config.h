#pragma once

// ---------- Pin Node #1: MAIN (Dispenser Node) ----------
#define PIN_SDA          21
#define PIN_SCL          22
#define PIN_REED         4   // INPUT_PULLUP: LOW saat magnet dekat (tutup rapat), HIGH saat dibuka
#define PIN_CONFIRM_BTN  5   // INPUT_PULLUP: LOW saat ditekan (tahan >= 3s untuk BLE setup)
#define PIN_LED          26
#define PIN_BUZZER       27

// ---------- Konfigurasi ESP-MESH ----------
#define MESH_PREFIX          "medBoxMesh"
#define MESH_PASSWORD        "meshpass123"
#define MESH_PORT            5555
#define DEFAULT_MESH_CHANNEL 1
#define WIFI_ROUTER_SSID     "sayamgoreng"  // Opsional: samakan dengan Gateway untuk auto-detect channel

// ---------- Durasi Timer Mode Normal (ms) ----------
#define NORMAL_SCHED_CHECK_MS    30000UL    // 30 detik
#define NORMAL_CONFIRM_WIN_MS    150000UL   // 2,5 menit
#define NORMAL_ESCALATION_MS     300000UL   // 5 menit
#define NORMAL_MISSED_MS         1800000UL  // 30 menit
#define NORMAL_MUTE_MS           600000UL   // 10 menit

// ---------- Durasi Timer Mode Demo Praktikum (ms) ----------
#define DEMO_SCHED_CHECK_MS      5000UL     // 5 detik
#define DEMO_CONFIRM_WIN_MS      15000UL    // 15 detik
#define DEMO_ESCALATION_MS       20000UL    // 20 detik
#define DEMO_MISSED_MS           45000UL    // 45 detik
#define DEMO_MUTE_MS             20000UL    // 20 detik

// ---------- Timer Tetap ----------
#define BUZZER_TICK_MS           250UL
#define DEBOUNCE_MS              50UL
#define BLE_HOLD_MS              3000UL
#define BLE_TIMEOUT_MS           120000UL
#define STATUS_HEARTBEAT_MS      15000UL

// ---------- BLE GATT Setup ----------
#define BLE_DEVICE_NAME          "MedBox-Setup"
#define BLE_SERVICE_UUID         "4fafc201-1fb5-459e-8fcc-c5c9c331914b"
#define BLE_SCHED_CHAR_UUID      "beb5483e-36e1-4688-b7f5-ea07361b26a8"

// ---------- Power Management ----------
#define CPU_FREQ_IDLE_MHZ        80
#define CPU_FREQ_ACTIVE_MHZ      240
