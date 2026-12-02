// =========================================================
// ESP32 #2 - SECOND (Reminder Node) [PlatformIO main.cpp]
// Peran: Alarm ruangan tambahan via ESP-MESH dengan tombol mute lokal
// =========================================================
#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <painlessMesh.h>

#include "config.h"

static painlessMesh mesh;

enum CmdType : uint8_t {
  CMD_ESCALATE = 0,
  CMD_STOP_ALARM,
  CMD_REMOTE_MUTE,
  CMD_LOCAL_MUTE,
  CMD_MUTE_EXPIRED
};

struct ReminderCmd {
  CmdType type;
  bool demo;
};

static QueueHandle_t cmdQueue = nullptr;
static TimerHandle_t muteTimer = nullptr;
static TimerHandle_t buzzerPatternTimer = nullptr;

static volatile bool alarmActive = false;
static volatile bool muted = false;
static volatile bool demoMode = false;
static volatile uint32_t buzzerTickCounter = 0;

static uint8_t scanMeshOrRouterChannel() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  delay(80);
  int n = WiFi.scanNetworks(false, true);
  uint8_t chosen = DEFAULT_MESH_CHANNEL;
  for (int i = 0; i < n; ++i) {
    String ssid = WiFi.SSID(i);
    if (ssid == WIFI_ROUTER_SSID || ssid == MESH_PREFIX) {
      chosen = static_cast<uint8_t>(WiFi.channel(i));
      Serial.printf("[WIFI] Channel terdeteksi (%s): CH %u\n", ssid.c_str(), chosen);
      break;
    }
  }
  WiFi.scanDelete();
  return chosen;
}

static void onMuteExpired(TimerHandle_t) {
  ReminderCmd cmd = {CMD_MUTE_EXPIRED, false};
  xQueueSend(cmdQueue, &cmd, 0);
}

static void onBuzzerPatternTimer(TimerHandle_t) {
  buzzerTickCounter++;
}

static void onMeshReceived(uint32_t from, String& msg) {
  (void)from;
  JsonDocument doc;
  if (deserializeJson(doc, msg)) return;

  if (doc["escalate"].is<bool>() && doc["escalate"].as<bool>()) {
    ReminderCmd cmd = {CMD_ESCALATE, doc["demo"] | false};
    xQueueSend(cmdQueue, &cmd, 0);
  }
  if (doc["stop_alarm"].is<bool>() && doc["stop_alarm"].as<bool>()) {
    ReminderCmd cmd = {CMD_STOP_ALARM, false};
    xQueueSend(cmdQueue, &cmd, 0);
  }
  if (doc["remote_mute"].is<bool>() && doc["remote_mute"].as<bool>()) {
    ReminderCmd cmd = {CMD_REMOTE_MUTE, doc["demo"] | false};
    xQueueSend(cmdQueue, &cmd, 0);
  }
}

static void AlarmTask(void*) {
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_LED, LOW);
  digitalWrite(PIN_BUZZER, LOW);

  ReminderCmd cmd;
  for (;;) {
    while (xQueueReceive(cmdQueue, &cmd, 0) == pdTRUE) {
      switch (cmd.type) {
        case CMD_ESCALATE:
          demoMode = cmd.demo;
          alarmActive = true;
          muted = false;
          xTimerStop(muteTimer, 0);
          Serial.println("[ALARM] Eskalasi Level 2 aktif di Reminder Node!");
          break;
        case CMD_STOP_ALARM:
          alarmActive = false;
          muted = false;
          xTimerStop(muteTimer, 0);
          Serial.println("[ALARM] Alarm dihentikan (stop_alarm diterima)");
          break;
        case CMD_REMOTE_MUTE:
        case CMD_LOCAL_MUTE:
          if (alarmActive) {
            muted = true;
            uint32_t ms = (cmd.demo || demoMode) ? DEMO_MUTE_MS : NORMAL_MUTE_MS;
            xTimerChangePeriod(muteTimer, pdMS_TO_TICKS(ms), 0);
            Serial.printf("[ALARM] Di-mute selama %lu detik\n", static_cast<unsigned long>(ms / 1000UL));
          }
          break;
        case CMD_MUTE_EXPIRED:
          muted = false;
          Serial.println("[ALARM] Durasi mute selesai");
          break;
      }
    }

    if (alarmActive && !muted) {
      bool on = (buzzerTickCounter % 2 == 0);
      digitalWrite(PIN_LED, on ? HIGH : LOW);
      digitalWrite(PIN_BUZZER, on ? HIGH : LOW);
    } else if (alarmActive && muted) {
      digitalWrite(PIN_LED, (buzzerTickCounter % 8 == 0) ? HIGH : LOW);
      digitalWrite(PIN_BUZZER, LOW);
    } else {
      digitalWrite(PIN_LED, LOW);
      digitalWrite(PIN_BUZZER, LOW);
    }

    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

static void ButtonTask(void*) {
  pinMode(PIN_MUTE_BTN, INPUT_PULLUP);
  bool lastRaw = HIGH;
  bool stable = HIGH;
  uint32_t lastChangeMs = 0;

  for (;;) {
    bool raw = digitalRead(PIN_MUTE_BTN);
    uint32_t nowMs = millis();
    if (raw != lastRaw) {
      lastChangeMs = nowMs;
      lastRaw = raw;
    }
    if ((nowMs - lastChangeMs) >= DEBOUNCE_MS && raw != stable) {
      stable = raw;
      if (stable == LOW) {
        ReminderCmd cmd = {CMD_LOCAL_MUTE, demoMode};
        xQueueSend(cmdQueue, &cmd, 0);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(25));
  }
}

static void CommTask(void*) {
  for (;;) {
    mesh.update();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Smart Medication Dispenser: ESP32 #2 (SECOND / Reminder) ===");

  cmdQueue = xQueueCreate(12, sizeof(ReminderCmd));
  muteTimer = xTimerCreate("muteTimer", pdMS_TO_TICKS(NORMAL_MUTE_MS), pdFALSE, nullptr, onMuteExpired);
  buzzerPatternTimer = xTimerCreate("buzPat", pdMS_TO_TICKS(BUZZER_TICK_MS), pdTRUE, nullptr, onBuzzerPatternTimer);

  uint8_t channel = scanMeshOrRouterChannel();
  mesh.setDebugMsgTypes(ERROR | STARTUP);
  mesh.init(MESH_PREFIX, MESH_PASSWORD, MESH_PORT, WIFI_AP_STA, channel);
  mesh.setContainsRoot(true);
  mesh.onReceive(&onMeshReceived);

  xTimerStart(buzzerPatternTimer, 0);

  xTaskCreatePinnedToCore(AlarmTask,  "AlarmTask",  3072, nullptr, 2, nullptr, 1);
  xTaskCreatePinnedToCore(ButtonTask, "ButtonTask", 2048, nullptr, 2, nullptr, 1);
  xTaskCreatePinnedToCore(CommTask,   "CommTask",   4096, nullptr, 2, nullptr, 0);

  Serial.printf("[MESH] Reminder Node aktif di channel %u\n", channel);
}

void loop() {
  vTaskDelay(pdMS_TO_TICKS(1000));
}
