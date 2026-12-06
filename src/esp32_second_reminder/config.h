#pragma once

// ---------- Pin Node #2: SECOND (Reminder Node) ----------
#define PIN_BUZZER    25
#define PIN_LED       26
#define PIN_MUTE_BTN  4   // INPUT_PULLUP: LOW saat ditekan

// ---------- Konfigurasi ESP-MESH ----------
#define MESH_PREFIX          "medBoxMesh"
#define MESH_PASSWORD        "meshpass123"
#define MESH_PORT            5555
#define DEFAULT_MESH_CHANNEL 1
#define WIFI_ROUTER_SSID     "sayamgoreng"

// ---------- Durasi Mute ----------
#define NORMAL_MUTE_MS       600000UL  // 10 menit
#define DEMO_MUTE_MS         20000UL   // 20 detik
#define BUZZER_TICK_MS       300UL
#define DEBOUNCE_MS          50UL
