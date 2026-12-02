// =========================================================
// ESP32 #3 - THIRD (Gateway / Root Node) [PlatformIO main.cpp]
// Peran: Jembatan ESP-MESH <-> WiFi <-> MQTT (Node-RED) & Blynk
// =========================================================
#include "config.h"  // Harus pertama agar BLYNK_TEMPLATE_ID terbaca oleh library Blynk

#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <BlynkSimpleEsp32.h>
#include <ArduinoJson.h>
#include <painlessMesh.h>
#include <time.h>
#include <cstring>

static painlessMesh mesh;
static WiFiClient espClient;
static PubSubClient mqttClient(espClient);

struct CloudMsg {
  char payload[240];
};

static QueueHandle_t meshToCloudQueue = nullptr;
static QueueHandle_t cloudToMeshQueue = nullptr;

static String mqttClientId;
static bool blynkConfigured = false;
static bool ntpInitialized = false;
static uint8_t pendingHour = 8;
static uint8_t pendingMinute = 0;

static uint32_t lastDispenserSeenMs = 0;
static bool dispenserEverSeen = false;
static bool offlineAlertSent = false;

static bool isBlynkEnabled() {
  return (std::strcmp(BLYNK_AUTH_TOKEN, "YOUR_AUTH_TOKEN") != 0) &&
         (std::strlen(BLYNK_AUTH_TOKEN) >= 16);
}

static uint8_t scanTargetWifiChannel() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  delay(80);
  int n = WiFi.scanNetworks(false, true);
  uint8_t chosen = DEFAULT_MESH_CHANNEL;
  for (int i = 0; i < n; ++i) {
    if (WiFi.SSID(i) == WIFI_SSID) {
      chosen = static_cast<uint8_t>(WiFi.channel(i));
      Serial.printf("[WIFI] Router '%s' ditemukan di channel %u\n", WIFI_SSID, chosen);
      break;
    }
  }
  WiFi.scanDelete();
  return chosen;
}

static void enqueueToMesh(const char* jsonStr) {
  if (cloudToMeshQueue == nullptr) return;
  CloudMsg cm;
  strlcpy(cm.payload, jsonStr, sizeof(cm.payload));
  xQueueSend(cloudToMeshQueue, &cm, pdMS_TO_TICKS(20));
}

static void sendScheduleToMesh(uint8_t h, uint8_t m) {
  JsonDocument doc;
  doc["set_schedule"] = true;
  doc["hour"] = h;
  doc["minute"] = m;
  char out[128];
  serializeJson(doc, out, sizeof(out));
  enqueueToMesh(out);
}

// ---------- Mesh Callback (Core 0) ----------
static void onMeshReceived(uint32_t from, String& msg) {
  (void)from;
  CloudMsg cm;
  strlcpy(cm.payload, msg.c_str(), sizeof(cm.payload));
  xQueueSend(meshToCloudQueue, &cm, 0);
}

// ---------- MQTT Callback (Core 1) ----------
static void onMqttMessage(char* topic, byte* payload, unsigned int length) {
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, payload, length);
  if (err) return;

  String t(topic);
  if (t == TOPIC_SCHEDULE) {
    uint8_t h = doc["hour"] | 255;
    uint8_t m = doc["minute"] | 255;
    if (h <= 23 && m <= 59) {
      pendingHour = h;
      pendingMinute = m;
      sendScheduleToMesh(h, m);
      Serial.printf("[MQTT->MESH] Jadwal baru %02u:%02u\n", h, m);
    }
  } else if (t == TOPIC_CMD) {
    char out[160];
    serializeJson(doc, out, sizeof(out));
    enqueueToMesh(out);
    Serial.printf("[MQTT->MESH] Perintah: %s\n", out);
  }
}

// ---------- Blynk Virtual Pin Handlers ----------
BLYNK_WRITE(V0) {
  long raw = param.asLong();
  if (raw > 23 && raw < 86400L) {
    pendingHour = static_cast<uint8_t>(raw / 3600L);
    pendingMinute = static_cast<uint8_t>((raw % 3600L) / 60L);
  } else if (raw >= 0 && raw <= 23) {
    pendingHour = static_cast<uint8_t>(raw);
  }
  sendScheduleToMesh(pendingHour, pendingMinute);
}

BLYNK_WRITE(V1) {
  int m = param.asInt();
  if (m >= 0 && m <= 59) {
    pendingMinute = static_cast<uint8_t>(m);
    sendScheduleToMesh(pendingHour, pendingMinute);
  }
}

BLYNK_WRITE(V3) {
  if (param.asInt() == 1) {
    enqueueToMesh("{\"remote_confirm\":true}");
  }
}

BLYNK_WRITE(V4) {
  if (param.asInt() == 1) {
    enqueueToMesh("{\"remote_mute\":true}");
  }
}

// ---------- Task: Mesh (Core 0) ----------
static void MeshTask(void*) {
  CloudMsg outMsg;
  for (;;) {
    mesh.update();
    while (xQueueReceive(cloudToMeshQueue, &outMsg, 0) == pdTRUE) {
      mesh.sendBroadcast(String(outMsg.payload));
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// ---------- Task: Cloud Bridge (Core 1) ----------
static void broadcastTimeSyncIfReady() {
  time_t nowSec = time(nullptr);
  if (nowSec > 1700000000L) {
    JsonDocument doc;
    doc["type"] = "time_sync";
    doc["epoch"] = static_cast<uint32_t>(nowSec);
    char out[96];
    serializeJson(doc, out, sizeof(out));
    enqueueToMesh(out);
  }
}

static void CloudTask(void*) {
  uint32_t lastMqttTryMs = 0;
  uint32_t lastBlynkTryMs = 0;
  uint32_t lastNtpBroadcastMs = 0;
  CloudMsg inMsg;

  for (;;) {
    bool wifiUp = (WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0));
    digitalWrite(PIN_LED_STATUS, wifiUp ? HIGH : LOW);

    if (wifiUp) {
      if (!ntpInitialized) {
        configTime(GMT_OFFSET_SEC, 0, "pool.ntp.org", "time.google.com");
        ntpInitialized = true;
        Serial.printf("[WIFI] Terhubung! IP=%s\n", WiFi.localIP().toString().c_str());
      }

      uint32_t nowMs = millis();
      if (nowMs - lastNtpBroadcastMs >= NTP_SYNC_INTERVAL_MS || (lastNtpBroadcastMs == 0 && time(nullptr) > 1700000000L)) {
        lastNtpBroadcastMs = nowMs;
        broadcastTimeSyncIfReady();
      }

      if (!mqttClient.connected() && (nowMs - lastMqttTryMs >= 5000UL)) {
        lastMqttTryMs = nowMs;
        if (mqttClient.connect(mqttClientId.c_str())) {
          mqttClient.subscribe(TOPIC_SCHEDULE);
          mqttClient.subscribe(TOPIC_CMD);
          Serial.printf("[MQTT] Terhubung ke %s:%d\n", MQTT_SERVER, MQTT_PORT);
        }
      }
      if (mqttClient.connected()) {
        mqttClient.loop();
      }

      if (isBlynkEnabled()) {
        if (!blynkConfigured) {
          Blynk.config(BLYNK_AUTH_TOKEN);
          blynkConfigured = true;
        }
        if (Blynk.connected()) {
          Blynk.run();
        } else if (nowMs - lastBlynkTryMs >= 15000UL) {
          lastBlynkTryMs = nowMs;
          Blynk.connect(1500);
        }
      }
    }

    while (xQueueReceive(meshToCloudQueue, &inMsg, 0) == pdTRUE) {
      JsonDocument doc;
      if (deserializeJson(doc, inMsg.payload)) continue;

      const char* type = doc["type"] | "";
      if (std::strcmp(type, "event") == 0) {
        lastDispenserSeenMs = millis();
        dispenserEverSeen = true;
        offlineAlertSent = false;

        if (mqttClient.connected()) {
          mqttClient.publish(TOPIC_EVENT, inMsg.payload);
        }

        const char* status = doc["status"] | "UNKNOWN";
        double comp = doc["compliance"] | 100.0;
        if (isBlynkEnabled() && Blynk.connected()) {
          Blynk.virtualWrite(V2, status);
          Blynk.virtualWrite(V6, comp);
          if (std::strcmp(status, "MISSED") == 0) {
            Blynk.logEvent("med_missed", "Obat belum diambil! Segera cek kondisi pasien.");
          } else if (std::strcmp(status, "OPENED_OUTSIDE_SCHEDULE") == 0) {
            Blynk.logEvent("box_opened_outside", "Kotak obat dibuka di luar jadwal.");
          }
        }
      } else if (std::strcmp(type, "status") == 0) {
        lastDispenserSeenMs = millis();
        dispenserEverSeen = true;
        offlineAlertSent = false;

        doc["gateway_heap"] = esp_get_free_heap_size();
        doc["mesh_nodes"] = static_cast<uint32_t>(mesh.getNodeList().size());

        char enriched[256];
        serializeJson(doc, enriched, sizeof(enriched));
        if (mqttClient.connected()) {
          mqttClient.publish(TOPIC_STATUS, enriched);
        }
        if (isBlynkEnabled() && Blynk.connected()) {
          Blynk.virtualWrite(V2, doc["state"] | "IDLE");
          Blynk.virtualWrite(V5, doc["heap"] | 0);
          Blynk.virtualWrite(V6, doc["compliance"] | 100.0);
        }
      } else if (std::strcmp(type, "ack") == 0) {
        if (mqttClient.connected()) {
          mqttClient.publish(TOPIC_ACK, inMsg.payload);
        }
      }
    }

    if (dispenserEverSeen && !offlineAlertSent && (millis() - lastDispenserSeenMs >= NODE_OFFLINE_MS)) {
      offlineAlertSent = true;
      if (mqttClient.connected()) {
        mqttClient.publish(TOPIC_EVENT, "{\"type\":\"event\",\"status\":\"NODE_OFFLINE\"}");
      }
      if (isBlynkEnabled() && Blynk.connected()) {
        Blynk.logEvent("node_offline", "Salah satu node dispenser offline.");
      }
      Serial.println("[WARN] Node Dispenser terdeteksi offline > 2 menit");
    }

    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Smart Medication Dispenser: ESP32 #3 (THIRD / Gateway) ===");

  pinMode(PIN_LED_STATUS, OUTPUT);
  digitalWrite(PIN_LED_STATUS, LOW);

  mqttClientId = "MedBoxGW-" + String(static_cast<uint32_t>(ESP.getEfuseMac()), HEX);

  meshToCloudQueue = xQueueCreate(16, sizeof(CloudMsg));
  cloudToMeshQueue = xQueueCreate(16, sizeof(CloudMsg));

  uint8_t routerChannel = scanTargetWifiChannel();

  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
  mqttClient.setCallback(onMqttMessage);
  mqttClient.setBufferSize(512);

  mesh.setDebugMsgTypes(ERROR | STARTUP);
  mesh.init(MESH_PREFIX, MESH_PASSWORD, MESH_PORT, WIFI_AP_STA, routerChannel);
  mesh.stationManual(WIFI_SSID, WIFI_PASSWORD);
  mesh.setRoot(true);
  mesh.setContainsRoot(true);
  mesh.onReceive(&onMeshReceived);

  xTaskCreatePinnedToCore(MeshTask,  "MeshTask",  6144, nullptr, 3, nullptr, 0);
  xTaskCreatePinnedToCore(CloudTask, "CloudTask", 8192, nullptr, 2, nullptr, 1);

  Serial.printf("[INIT] Gateway siap (ClientID=%s, Blynk=%s)\n",
                mqttClientId.c_str(), isBlynkEnabled() ? "Aktif" : "Nonaktif (placeholder token)");
}

void loop() {
  vTaskDelay(pdMS_TO_TICKS(1000));
}
