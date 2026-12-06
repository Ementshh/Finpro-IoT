#pragma once

// ---------- Kredensial Blynk (WAJIB sebelum #include <BlynkSimpleEsp32.h>) ----------
// Biarkan "YOUR_AUTH_TOKEN" jika hanya menggunakan MQTT + Node-RED (Blynk otomatis dilewati)
#define BLYNK_TEMPLATE_ID "TMPL6TQisSOdT"
#define BLYNK_TEMPLATE_NAME "MedDispenser"
#define BLYNK_AUTH_TOKEN "DFwjXP35FjLFVrTfnGSrArUWOxA9Z8ad"

// ---------- Kredensial WiFi Router / Hotspot ----------
#define WIFI_SSID            "sayamgoreng"
#define WIFI_PASSWORD        "kalilinuxx"

// ---------- Konfigurasi MQTT Broker ----------
// Default memakai broker publik gratis agar langsung siap demo; ganti ke IP lokal Mosquitto bila perlu
#define MQTT_SERVER          "broker.hivemq.com"
#define MQTT_PORT            1883

#define TOPIC_EVENT          "meds/box1/event"
#define TOPIC_STATUS         "meds/box1/status"
#define TOPIC_SCHEDULE       "meds/box1/schedule"
#define TOPIC_ACK            "meds/box1/ack"
#define TOPIC_CMD            "meds/box1/cmd"

// ---------- Konfigurasi ESP-MESH ----------
#define MESH_PREFIX          "medBoxMesh"
#define MESH_PASSWORD        "meshpass123"
#define MESH_PORT            5555
#define DEFAULT_MESH_CHANNEL 1

// ---------- Pin Node #3: THIRD (Gateway / Root Node) ----------
#define PIN_LED_STATUS       2

// ---------- NTP & Watchdog ----------
#define GMT_OFFSET_SEC       (7L * 3600L)  // WIB UTC+7
#define NTP_SYNC_INTERVAL_MS 600000UL      // Sinkron ulang ke mesh tiap 10 menit
#define NODE_OFFLINE_MS      120000UL      // Alert jika Dispenser hilang > 2 menit
