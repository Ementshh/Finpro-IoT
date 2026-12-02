// =========================================================
// ESP32 #1 - MAIN (Dispenser Node) [PlatformIO main.cpp]
// Fitur: FreeRTOS Multi-Core, Static Task, Queues, Mutex/Semaphore,
//        6 Software Timers, RTC DS3231 + Fallback Jam Internal,
//        NVS Schedule & Offline Ring Buffer, BLE On-Demand,
//        CPU Frequency Scaling, dan painlessMesh.
// =========================================================
#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <RTClib.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <painlessMesh.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <cmath>
#include <cstring>
#include <time.h>
#include <sys/time.h>
#include <esp_system.h>

#include "config.h"
#include "med_logic.h"

// ---------- Tipe Pesan RTOS ----------
enum EventType : uint8_t {
  EVT_REED_CHANGED = 0,
  EVT_BTN_CONFIRM,
  EVT_BLE_TOGGLE,
  EVT_BLE_SCHEDULE_WRITTEN,
  EVT_BLE_EXIT,
  EVT_SCHED_TICK,
  EVT_CONFIRM_WIN_EXPIRED,
  EVT_ESCALATION_EXPIRED,
  EVT_MISSED_EXPIRED,
  EVT_MUTE_EXPIRED,
  EVT_MESH_SET_SCHEDULE,
  EVT_MESH_REMOTE_CONFIRM,
  EVT_MESH_REMOTE_MUTE,
  EVT_MESH_TRIGGER_NOW,
  EVT_MESH_SET_DEMO,
  EVT_MESH_TIME_SYNC,
  EVT_SERIAL_STATUS
};

struct AppEvent {
  EventType type;
  bool flag;
  uint8_t hour;
  uint8_t minute;
  uint8_t second;
  uint32_t epoch;
};

struct TelemetryMsg {
  bool isCriticalEvent;
  char payload[220];
};

// ---------- Global Hardware & Network ----------
static painlessMesh mesh;
static RTC_DS3231 rtc;
static Preferences cfgPrefs;
static Preferences bufPrefs;

static bool rtcAvailable = false;
static bool meshRunning = false;
static uint8_t activeMeshChannel = DEFAULT_MESH_CHANNEL;

// ---------- RTOS Handles ----------
static QueueHandle_t eventQueue = nullptr;
static QueueHandle_t telemetryQueue = nullptr;

static SemaphoreHandle_t i2cMutex = nullptr;
static SemaphoreHandle_t scheduleMutex = nullptr;
static SemaphoreHandle_t reedSemaphore = nullptr;

static TimerHandle_t scheduleCheckTimer = nullptr;
static TimerHandle_t confirmWindowTimer = nullptr;
static TimerHandle_t escalationTimer = nullptr;
static TimerHandle_t missedTimer = nullptr;
static TimerHandle_t buzzerPatternTimer = nullptr;
static TimerHandle_t debounceTimer = nullptr;
static TimerHandle_t muteTimer = nullptr;

// Static allocation untuk SchedulerTask (Modul 5.2)
static StaticTask_t schedulerTaskTCB;
static StackType_t schedulerTaskStack[6144 / sizeof(StackType_t)];
static TaskHandle_t schedulerTaskHandle = nullptr;
static TaskHandle_t bleTaskHandle = nullptr;

// ---------- State Bersama ----------
static MedTracker tracker;
static OfflineRingIndex offlineRing;
static volatile bool demoMode = false;
static volatile bool localMuted = false;
static volatile bool bleSetupMode = false;
static volatile bool bleStopRequested = false;
static volatile uint32_t buzzerTickCounter = 0;

// ---------- Helper: Channel Auto-Scan ----------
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

// ---------- Helper: Sinkronisasi & Pembacaan Waktu ----------
static void seedDefaultClockIfUnset() {
  time_t nowSec = time(nullptr);
  if (nowSec < 1700000000L) {
    struct tm tmSeed = {};
    tmSeed.tm_year = 2026 - 1900;
    tmSeed.tm_mon = 0;
    tmSeed.tm_mday = 1;
    tmSeed.tm_hour = 7;
    tmSeed.tm_min = 59;
    tmSeed.tm_sec = 0;
    time_t fakeEpoch = mktime(&tmSeed);
    struct timeval tv = {fakeEpoch, 0};
    settimeofday(&tv, nullptr);
  }
}

static void syncClockFromEpoch(uint32_t epoch) {
  if (epoch < 1700000000UL) return;
  struct timeval tv = {static_cast<time_t>(epoch), 0};
  settimeofday(&tv, nullptr);

  if (rtcAvailable && xSemaphoreTake(i2cMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
    rtc.adjust(DateTime(epoch));
    xSemaphoreGive(i2cMutex);
  }
}

static bool getCurrentDateTime(int32_t& outDayKey, uint8_t& outH, uint8_t& outM, uint8_t& outS, uint32_t& outEpoch) {
  if (rtcAvailable && xSemaphoreTake(i2cMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
    bool lost = rtc.lostPower();
    DateTime now = rtc.now();
    xSemaphoreGive(i2cMutex);

    if (!lost && now.year() >= 2024) {
      outH = now.hour();
      outM = now.minute();
      outS = now.second();
      outEpoch = now.unixtime();
      outDayKey = static_cast<int32_t>(now.unixtime() / 86400UL);
      return true;
    }
  }

  time_t nowSec = time(nullptr);
  struct tm tmNow = {};
  localtime_r(&nowSec, &tmNow);
  outH = static_cast<uint8_t>(tmNow.tm_hour);
  outM = static_cast<uint8_t>(tmNow.tm_min);
  outS = static_cast<uint8_t>(tmNow.tm_sec);
  outEpoch = static_cast<uint32_t>(nowSec);
  outDayKey = static_cast<int32_t>(nowSec / 86400L);
  return true;
}

// ---------- Helper: NVS Schedule & Offline Buffer ----------
static void loadScheduleFromNVS() {
  cfgPrefs.begin("med_cfg", true);
  uint8_t h = cfgPrefs.getUChar("hour", 8);
  uint8_t m = cfgPrefs.getUChar("minute", 0);
  bool d = cfgPrefs.getBool("demo", false);
  cfgPrefs.end();

  if (h <= 23 && m <= 59) {
    tracker.schedule = {h, m};
  }
  demoMode = d;
}

static void saveScheduleToNVS(uint8_t h, uint8_t m) {
  cfgPrefs.begin("med_cfg", false);
  cfgPrefs.putUChar("hour", h);
  cfgPrefs.putUChar("minute", m);
  cfgPrefs.end();
}

static void saveDemoToNVS(bool d) {
  cfgPrefs.begin("med_cfg", false);
  cfgPrefs.putBool("demo", d);
  cfgPrefs.end();
}

static void loadOfflineRingState() {
  bufPrefs.begin("med_buf", true);
  offlineRing.head = bufPrefs.getUChar("head", 0);
  offlineRing.count = bufPrefs.getUChar("count", 0);
  if (offlineRing.head >= OfflineRingIndex::kCapacity || offlineRing.count > OfflineRingIndex::kCapacity) {
    offlineRing.head = 0;
    offlineRing.count = 0;
  }
  bufPrefs.end();
}

static void pushOfflineEventToNVS(const char* jsonStr) {
  bufPrefs.begin("med_buf", false);
  uint8_t slot = offlineRing.pushSlot();
  char key[8];
  snprintf(key, sizeof(key), "ev%u", slot);
  bufPrefs.putString(key, jsonStr);
  bufPrefs.putUChar("head", offlineRing.head);
  bufPrefs.putUChar("count", offlineRing.count);
  bufPrefs.end();
  Serial.printf("[NVS] Event disimpan offline di slot %u (total=%u)\n", slot, offlineRing.count);
}

static void flushOfflineEventsFromNVS() {
  if (offlineRing.count == 0 || !meshRunning || mesh.getNodeList().empty()) {
    return;
  }

  bufPrefs.begin("med_buf", false);
  while (offlineRing.count > 0) {
    uint8_t slot = 0;
    if (!offlineRing.peekSlot(slot)) break;
    char key[8];
    snprintf(key, sizeof(key), "ev%u", slot);
    String cached = bufPrefs.getString(key, "");
    if (cached.length() > 0) {
      mesh.sendBroadcast(cached);
      Serial.printf("[NVS] Replay event offline slot %u: %s\n", slot, cached.c_str());
    }
    offlineRing.popSlot(slot);
    bufPrefs.putUChar("head", offlineRing.head);
    bufPrefs.putUChar("count", offlineRing.count);
  }
  bufPrefs.end();
}

// ---------- Helper: Telemetry Queue ----------
static void enqueueTelemetry(const char* jsonStr, bool isCriticalEvent) {
  if (telemetryQueue == nullptr) return;
  TelemetryMsg msg;
  msg.isCriticalEvent = isCriticalEvent;
  strlcpy(msg.payload, jsonStr, sizeof(msg.payload));
  if (xQueueSend(telemetryQueue, &msg, pdMS_TO_TICKS(20)) != pdTRUE && isCriticalEvent) {
    pushOfflineEventToNVS(jsonStr);
  }
}

static void publishStatusEvent(const char* statusStr) {
  int32_t dayKey = 0;
  uint8_t h = 0, m = 0, s = 0;
  uint32_t epoch = 0;
  getCurrentDateTime(dayKey, h, m, s, epoch);

  JsonDocument doc;
  doc["type"] = "event";
  doc["status"] = statusStr;
  doc["ts"] = epoch;
  doc["compliance"] = std::round(medCompliancePercent(tracker) * 10.0) / 10.0;
  doc["taken"] = tracker.totalTaken;
  doc["scheduled"] = tracker.totalScheduled;

  char out[220];
  serializeJson(doc, out, sizeof(out));
  Serial.printf("[EVENT] %s\n", out);
  enqueueTelemetry(out, true);
}

static void publishScheduleAck(uint8_t h, uint8_t m) {
  JsonDocument doc;
  doc["type"] = "ack";
  doc["ack"] = true;
  doc["hour"] = h;
  doc["minute"] = m;
  char out[220];
  serializeJson(doc, out, sizeof(out));
  enqueueTelemetry(out, false);
}

static void publishSystemHeartbeat() {
  uint8_t h = 0, m = 0;
  if (xSemaphoreTake(scheduleMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
    h = tracker.schedule.hour;
    m = tracker.schedule.minute;
    xSemaphoreGive(scheduleMutex);
  }

  JsonDocument doc;
  doc["type"] = "status";
  doc["heap"] = esp_get_free_heap_size();
  doc["stack_hwm"] = uxTaskGetStackHighWaterMark(schedulerTaskHandle);
  doc["cpu_mhz"] = getCpuFrequencyMhz();
  doc["state"] = medStateToString(tracker.state);
  doc["hour"] = h;
  doc["minute"] = m;
  doc["compliance"] = std::round(medCompliancePercent(tracker) * 10.0) / 10.0;
  doc["demo"] = demoMode;
  doc["rtc"] = rtcAvailable;
  doc["offline_q"] = offlineRing.count;

  char out[220];
  serializeJson(doc, out, sizeof(out));
  enqueueTelemetry(out, false);
}

// ---------- Helper: Power Management (Modul 5.7) ----------
static void applyPowerPolicy() {
  uint32_t target = (tracker.state == MED_IDLE && !bleSetupMode) ? CPU_FREQ_IDLE_MHZ : CPU_FREQ_ACTIVE_MHZ;
  if (getCpuFrequencyMhz() != target) {
    setCpuFrequencyMhz(target);
    Serial.printf("[PWR] CPU Freq -> %lu MHz\n", static_cast<unsigned long>(getCpuFrequencyMhz()));
  }
}

// ---------- Helper: Timer Duration Update ----------
static void applyTimerDurations(bool isDemo) {
  xTimerChangePeriod(scheduleCheckTimer, pdMS_TO_TICKS(isDemo ? DEMO_SCHED_CHECK_MS : NORMAL_SCHED_CHECK_MS), 0);
  if (xTimerIsTimerActive(confirmWindowTimer) == pdFALSE) {
    xTimerChangePeriod(confirmWindowTimer, pdMS_TO_TICKS(isDemo ? DEMO_CONFIRM_WIN_MS : NORMAL_CONFIRM_WIN_MS), 0);
    xTimerStop(confirmWindowTimer, 0);
  }
  if (xTimerIsTimerActive(escalationTimer) == pdFALSE) {
    xTimerChangePeriod(escalationTimer, pdMS_TO_TICKS(isDemo ? DEMO_ESCALATION_MS : NORMAL_ESCALATION_MS), 0);
    xTimerStop(escalationTimer, 0);
  }
  if (xTimerIsTimerActive(missedTimer) == pdFALSE) {
    xTimerChangePeriod(missedTimer, pdMS_TO_TICKS(isDemo ? DEMO_MISSED_MS : NORMAL_MISSED_MS), 0);
    xTimerStop(missedTimer, 0);
  }
  if (xTimerIsTimerActive(muteTimer) == pdFALSE) {
    xTimerChangePeriod(muteTimer, pdMS_TO_TICKS(isDemo ? DEMO_MUTE_MS : NORMAL_MUTE_MS), 0);
    xTimerStop(muteTimer, 0);
  }
}

// ---------- ISR ----------
void IRAM_ATTR reedISR() {
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(reedSemaphore, &woken);
  if (woken == pdTRUE) {
    portYIELD_FROM_ISR();
  }
}

// ---------- Software Timer Callbacks ----------
static void onScheduleCheckTimer(TimerHandle_t) {
  AppEvent ev = {EVT_SCHED_TICK, false, 0, 0, 0, 0};
  xQueueSend(eventQueue, &ev, 0);
}

static void onConfirmWindowTimer(TimerHandle_t) {
  AppEvent ev = {EVT_CONFIRM_WIN_EXPIRED, false, 0, 0, 0, 0};
  xQueueSend(eventQueue, &ev, 0);
}

static void onEscalationTimer(TimerHandle_t) {
  AppEvent ev = {EVT_ESCALATION_EXPIRED, false, 0, 0, 0, 0};
  xQueueSend(eventQueue, &ev, 0);
}

static void onMissedTimer(TimerHandle_t) {
  AppEvent ev = {EVT_MISSED_EXPIRED, false, 0, 0, 0, 0};
  xQueueSend(eventQueue, &ev, 0);
}

static void onMuteTimer(TimerHandle_t) {
  AppEvent ev = {EVT_MUTE_EXPIRED, false, 0, 0, 0, 0};
  xQueueSend(eventQueue, &ev, 0);
}

static void onDebounceTimer(TimerHandle_t) {
  bool isOpen = (digitalRead(PIN_REED) == HIGH);
  AppEvent ev = {EVT_REED_CHANGED, isOpen, 0, 0, 0, 0};
  xQueueSend(eventQueue, &ev, 0);
}

static void onBuzzerPatternTimer(TimerHandle_t) {
  buzzerTickCounter++;
}

// ---------- Mesh Callback ----------
static void onMeshReceived(uint32_t from, String& msg) {
  (void)from;
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, msg);
  if (err) return;

  if (doc["set_schedule"].is<bool>() && doc["set_schedule"].as<bool>()) {
    uint8_t h = doc["hour"] | 255;
    uint8_t m = doc["minute"] | 255;
    if (h <= 23 && m <= 59) {
      AppEvent ev = {EVT_MESH_SET_SCHEDULE, false, h, m, 0, 0};
      xQueueSend(eventQueue, &ev, 0);
    }
  }
  if (doc["remote_confirm"].is<bool>() && doc["remote_confirm"].as<bool>()) {
    AppEvent ev = {EVT_MESH_REMOTE_CONFIRM, false, 0, 0, 0, 0};
    xQueueSend(eventQueue, &ev, 0);
  }
  if (doc["remote_mute"].is<bool>() && doc["remote_mute"].as<bool>()) {
    AppEvent ev = {EVT_MESH_REMOTE_MUTE, false, 0, 0, 0, 0};
    xQueueSend(eventQueue, &ev, 0);
  }
  if (doc["trigger_now"].is<bool>() && doc["trigger_now"].as<bool>()) {
    AppEvent ev = {EVT_MESH_TRIGGER_NOW, false, 0, 0, 0, 0};
    xQueueSend(eventQueue, &ev, 0);
  }
  if (doc["set_demo"].is<bool>()) {
    AppEvent ev = {EVT_MESH_SET_DEMO, doc["set_demo"].as<bool>(), 0, 0, 0, 0};
    xQueueSend(eventQueue, &ev, 0);
  }
  if (doc["type"] == "time_sync" && doc["epoch"].is<uint32_t>()) {
    AppEvent ev = {EVT_MESH_TIME_SYNC, false, 0, 0, 0, doc["epoch"].as<uint32_t>()};
    xQueueSend(eventQueue, &ev, 0);
  }
}

// ---------- BLE GATT Callbacks & Task On-Demand ----------
class ScheduleCharCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* pCharacteristic) override {
    const uint8_t* raw = pCharacteristic->getData();
    size_t len = pCharacteristic->getLength();
    uint8_t h = 0, m = 0;
    if (parseBleSchedulePayload(raw, len, h, m)) {
      AppEvent ev = {EVT_BLE_SCHEDULE_WRITTEN, false, h, m, 0, 0};
      xQueueSend(eventQueue, &ev, 0);
      pCharacteristic->setValue("OK");
      pCharacteristic->notify();
      bleStopRequested = true;
    } else {
      pCharacteristic->setValue("ERR_FMT");
      pCharacteristic->notify();
    }
  }
};

static void startMeshStack() {
  if (meshRunning) return;
  activeMeshChannel = scanMeshOrRouterChannel();
  mesh.setDebugMsgTypes(ERROR | STARTUP);
  mesh.init(MESH_PREFIX, MESH_PASSWORD, MESH_PORT, WIFI_AP_STA, activeMeshChannel);
  mesh.setContainsRoot(true);
  mesh.onReceive(&onMeshReceived);
  meshRunning = true;
  Serial.printf("[MESH] Aktif di channel %u\n", activeMeshChannel);
}

static void stopMeshStack() {
  if (!meshRunning) return;
  mesh.stop();
  WiFi.disconnect(true, true);
  WiFi.mode(WIFI_OFF);
  meshRunning = false;
  Serial.println("[MESH] Dijeda sementara untuk mode BLE setup");
}

static void BLETask(void*) {
  bleStopRequested = false;
  uint32_t startMs = millis();

  BLEDevice::init(BLE_DEVICE_NAME);
  BLEServer* server = BLEDevice::createServer();
  BLEService* service = server->createService(BLE_SERVICE_UUID);
  BLECharacteristic* schedChar = service->createCharacteristic(
      BLE_SCHED_CHAR_UUID,
      BLECharacteristic::PROPERTY_READ |
      BLECharacteristic::PROPERTY_WRITE |
      BLECharacteristic::PROPERTY_NOTIFY);
  schedChar->addDescriptor(new BLE2902());
  schedChar->setCallbacks(new ScheduleCharCallbacks());

  char curBuf[8];
  if (xSemaphoreTake(scheduleMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    snprintf(curBuf, sizeof(curBuf), "%02u:%02u", tracker.schedule.hour, tracker.schedule.minute);
    xSemaphoreGive(scheduleMutex);
  } else {
    snprintf(curBuf, sizeof(curBuf), "08:00");
  }
  schedChar->setValue(curBuf);

  service->start();
  BLEAdvertising* adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(BLE_SERVICE_UUID);
  adv->start();
  Serial.printf("[BLE] Advertising sebagai '%s'. Tulis jadwal format HH:MM (mis. 08:30)\n", BLE_DEVICE_NAME);

  while (!bleStopRequested && (millis() - startMs < BLE_TIMEOUT_MS)) {
    vTaskDelay(pdMS_TO_TICKS(100));
  }

  adv->stop();
  BLEDevice::deinit(false);
  bleTaskHandle = nullptr;

  AppEvent ev = {EVT_BLE_EXIT, false, 0, 0, 0, 0};
  xQueueSend(eventQueue, &ev, 0);
  vTaskDelete(nullptr);
}

// ---------- Helper: Eksekusi MedAction ----------
static void executeMedAction(const MedAction& act) {
  if (act.stopConfirmWindow) xTimerStop(confirmWindowTimer, 0);
  if (act.stopEscalation) xTimerStop(escalationTimer, 0);
  if (act.stopMissed) xTimerStop(missedTimer, 0);

  if (act.startConfirmWindow) {
    xTimerChangePeriod(confirmWindowTimer,
                       pdMS_TO_TICKS(demoMode ? DEMO_CONFIRM_WIN_MS : NORMAL_CONFIRM_WIN_MS), 0);
  }
  if (act.startEscalation) {
    localMuted = false;
    xTimerStop(muteTimer, 0);
    xTimerChangePeriod(escalationTimer,
                       pdMS_TO_TICKS(demoMode ? DEMO_ESCALATION_MS : NORMAL_ESCALATION_MS), 0);
  }
  if (act.startMissed) {
    xTimerChangePeriod(missedTimer,
                       pdMS_TO_TICKS(demoMode ? DEMO_MISSED_MS : NORMAL_MISSED_MS), 0);
  }

  if (act.sendEscalateMesh) {
    JsonDocument doc;
    doc["escalate"] = true;
    doc["demo"] = demoMode;
    char out[128];
    serializeJson(doc, out, sizeof(out));
    enqueueTelemetry(out, false);
  }
  if (act.sendStopAlarmMesh) {
    localMuted = false;
    xTimerStop(muteTimer, 0);
    enqueueTelemetry("{\"stop_alarm\":true}", false);
  }
  if (act.publishEvent != nullptr) {
    publishStatusEvent(act.publishEvent);
  }

  applyPowerPolicy();
}

// ---------- Task: Sensor (Core 1) ----------
static void SensorTask(void*) {
  pinMode(PIN_REED, INPUT_PULLUP);
  pinMode(PIN_CONFIRM_BTN, INPUT_PULLUP);
  tracker.lidCurrentlyOpen = (digitalRead(PIN_REED) == HIGH);
  attachInterrupt(digitalPinToInterrupt(PIN_REED), reedISR, CHANGE);

  bool lastBtnRaw = HIGH;
  bool stableBtn = HIGH;
  uint32_t lastDebounceMs = 0;
  uint32_t pressStartMs = 0;
  bool holdTriggered = false;

  for (;;) {
    if (xSemaphoreTake(reedSemaphore, pdMS_TO_TICKS(25)) == pdTRUE) {
      xTimerReset(debounceTimer, 0);
    }

    bool raw = digitalRead(PIN_CONFIRM_BTN);
    uint32_t nowMs = millis();
    if (raw != lastBtnRaw) {
      lastDebounceMs = nowMs;
      lastBtnRaw = raw;
    }
    if ((nowMs - lastDebounceMs) >= DEBOUNCE_MS && raw != stableBtn) {
      stableBtn = raw;
      if (stableBtn == LOW) {
        pressStartMs = nowMs;
        holdTriggered = false;
      } else {
        if (!holdTriggered) {
          AppEvent ev = {EVT_BTN_CONFIRM, false, 0, 0, 0, 0};
          xQueueSend(eventQueue, &ev, 0);
        }
      }
    }
    if (stableBtn == LOW && !holdTriggered && (nowMs - pressStartMs) >= BLE_HOLD_MS) {
      holdTriggered = true;
      AppEvent ev = {EVT_BLE_TOGGLE, false, 0, 0, 0, 0};
      xQueueSend(eventQueue, &ev, 0);
    }
  }
}

// ---------- Task: Scheduler / State Machine (Static Core 1) ----------
static void SchedulerTask(void*) {
  AppEvent ev;
  for (;;) {
    if (xQueueReceive(eventQueue, &ev, pdMS_TO_TICKS(500)) == pdTRUE) {
      switch (ev.type) {
        case EVT_REED_CHANGED: {
          Serial.printf("[SENSOR] Tutup kotak: %s\n", ev.flag ? "TERBUKA" : "TERTUTUP");
          executeMedAction(medOnReedChanged(tracker, ev.flag));
          break;
        }
        case EVT_BTN_CONFIRM: {
          if (tracker.state == MED_IDLE) {
            Serial.println("[BTN] Tombol ditekan saat IDLE (diabaikan)");
          } else if (!(tracker.lidOpenedInCycle && tracker.lidClosedAfterOpen && !tracker.lidCurrentlyOpen)) {
            Serial.println("[BTN] Ditolak: buka dan tutup kembali kotak obat terlebih dahulu!");
          } else {
            executeMedAction(medOnPhysicalConfirm(tracker));
          }
          break;
        }
        case EVT_SCHED_TICK: {
          int32_t dayKey = 0;
          uint8_t h = 0, m = 0, s = 0;
          uint32_t epoch = 0;
          getCurrentDateTime(dayKey, h, m, s, epoch);
          if (xSemaphoreTake(scheduleMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            MedAction act = medOnScheduleTick(tracker, dayKey, h, m);
            xSemaphoreGive(scheduleMutex);
            executeMedAction(act);
          }
          break;
        }
        case EVT_CONFIRM_WIN_EXPIRED:
          executeMedAction(medOnConfirmWindowExpired(tracker));
          break;
        case EVT_ESCALATION_EXPIRED:
          executeMedAction(medOnEscalationExpired(tracker));
          break;
        case EVT_MISSED_EXPIRED:
          executeMedAction(medOnMissedExpired(tracker));
          break;
        case EVT_MUTE_EXPIRED:
          localMuted = false;
          Serial.println("[ALARM] Mute selesai");
          break;
        case EVT_MESH_SET_SCHEDULE:
        case EVT_BLE_SCHEDULE_WRITTEN: {
          if (xSemaphoreTake(scheduleMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            tracker.schedule = {ev.hour, ev.minute};
            xSemaphoreGive(scheduleMutex);
          }
          saveScheduleToNVS(ev.hour, ev.minute);
          Serial.printf("[SCHED] Jadwal disimpan: %02u:%02u\n", ev.hour, ev.minute);
          publishScheduleAck(ev.hour, ev.minute);
          break;
        }
        case EVT_MESH_REMOTE_CONFIRM:
          executeMedAction(medOnRemoteConfirm(tracker));
          break;
        case EVT_MESH_REMOTE_MUTE:
          if (isActiveReminderState(tracker.state)) {
            localMuted = true;
            xTimerChangePeriod(muteTimer, pdMS_TO_TICKS(demoMode ? DEMO_MUTE_MS : NORMAL_MUTE_MS), 0);
            enqueueTelemetry("{\"remote_mute\":true}", false);
            Serial.println("[ALARM] Di-mute sementara dari jarak jauh");
          }
          break;
        case EVT_MESH_TRIGGER_NOW:
          executeMedAction(medOnTriggerNow(tracker));
          break;
        case EVT_MESH_SET_DEMO:
          demoMode = ev.flag;
          saveDemoToNVS(demoMode);
          applyTimerDurations(demoMode);
          Serial.printf("[MODE] DEMO_MODE = %s\n", demoMode ? "ON" : "OFF");
          publishSystemHeartbeat();
          break;
        case EVT_MESH_TIME_SYNC:
          syncClockFromEpoch(ev.epoch);
          break;
        case EVT_BLE_TOGGLE: {
          if (!bleSetupMode) {
            bleSetupMode = true;
            applyPowerPolicy();
            stopMeshStack();
            if (bleTaskHandle == nullptr) {
              xTaskCreatePinnedToCore(BLETask, "BLETask", 6144, nullptr, 1, &bleTaskHandle, 0);
            }
          } else {
            bleStopRequested = true;
          }
          break;
        }
        case EVT_BLE_EXIT:
          bleSetupMode = false;
          startMeshStack();
          applyPowerPolicy();
          publishScheduleAck(tracker.schedule.hour, tracker.schedule.minute);
          publishSystemHeartbeat();
          break;
        case EVT_SERIAL_STATUS: {
          int32_t dayKey = 0;
          uint8_t h = 0, m = 0, s = 0;
          uint32_t epoch = 0;
          getCurrentDateTime(dayKey, h, m, s, epoch);
          Serial.printf("[STATUS] Waktu=%02u:%02u:%02u RTC=%s | Jadwal=%02u:%02u | State=%s | Tutup=%s | Demo=%s | Kepatuhan=%.1f%% | Heap=%lu | CPU=%luMHz | MeshNodes=%u\n",
                        h, m, s, rtcAvailable ? "DS3231" : "Internal",
                        tracker.schedule.hour, tracker.schedule.minute,
                        medStateToString(tracker.state),
                        tracker.lidCurrentlyOpen ? "OPEN" : "CLOSED",
                        demoMode ? "ON" : "OFF",
                        medCompliancePercent(tracker),
                        static_cast<unsigned long>(esp_get_free_heap_size()),
                        static_cast<unsigned long>(getCpuFrequencyMhz()),
                        meshRunning ? static_cast<unsigned>(mesh.getNodeList().size()) : 0U);
          break;
        }
      }
    }
  }
}

// ---------- Task: Alarm (Core 1) ----------
static void AlarmTask(void*) {
  pinMode(PIN_LED, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_LED, LOW);
  digitalWrite(PIN_BUZZER, LOW);

  for (;;) {
    uint32_t tick = buzzerTickCounter;
    if (bleSetupMode) {
      bool ledOn = (tick % 4 == 0) || (tick % 4 == 1 && (millis() % 250 < 120));
      digitalWrite(PIN_LED, ledOn ? HIGH : LOW);
      digitalWrite(PIN_BUZZER, LOW);
    } else if (tracker.state == MED_REMIND_L1 || tracker.state == MED_OPENED_NOT_CONFIRMED) {
      bool pulse = (tick % 4 == 0);
      digitalWrite(PIN_LED, HIGH);
      digitalWrite(PIN_BUZZER, (!localMuted && pulse) ? HIGH : LOW);
    } else if (tracker.state == MED_REMIND_L2) {
      bool fastPulse = (tick % 2 == 0);
      digitalWrite(PIN_LED, fastPulse ? HIGH : LOW);
      digitalWrite(PIN_BUZZER, (!localMuted && fastPulse) ? HIGH : LOW);
    } else {
      digitalWrite(PIN_LED, LOW);
      digitalWrite(PIN_BUZZER, LOW);
    }
    vTaskDelay(pdMS_TO_TICKS(60));
  }
}

// ---------- Task: Comm & Serial CLI (Core 0) ----------
static void handleSerialLine(String line) {
  line.trim();
  if (line.length() == 0) return;

  String upper = line;
  upper.toUpperCase();

  if (upper == "HELP") {
    Serial.println("Perintah: STATUS | TRIGGER | CONFIRM | MUTE | DEMO ON | DEMO OFF | SCHEDULE HH:MM | TIME HH:MM:SS | BLE");
  } else if (upper == "STATUS") {
    AppEvent ev = {EVT_SERIAL_STATUS, false, 0, 0, 0, 0};
    xQueueSend(eventQueue, &ev, 0);
  } else if (upper == "TRIGGER") {
    AppEvent ev = {EVT_MESH_TRIGGER_NOW, false, 0, 0, 0, 0};
    xQueueSend(eventQueue, &ev, 0);
  } else if (upper == "CONFIRM") {
    AppEvent ev = {EVT_MESH_REMOTE_CONFIRM, false, 0, 0, 0, 0};
    xQueueSend(eventQueue, &ev, 0);
  } else if (upper == "MUTE") {
    AppEvent ev = {EVT_MESH_REMOTE_MUTE, false, 0, 0, 0, 0};
    xQueueSend(eventQueue, &ev, 0);
  } else if (upper == "DEMO ON") {
    AppEvent ev = {EVT_MESH_SET_DEMO, true, 0, 0, 0, 0};
    xQueueSend(eventQueue, &ev, 0);
  } else if (upper == "DEMO OFF") {
    AppEvent ev = {EVT_MESH_SET_DEMO, false, 0, 0, 0, 0};
    xQueueSend(eventQueue, &ev, 0);
  } else if (upper == "BLE") {
    AppEvent ev = {EVT_BLE_TOGGLE, false, 0, 0, 0, 0};
    xQueueSend(eventQueue, &ev, 0);
  } else if (upper.startsWith("SCHEDULE ")) {
    String val = line.substring(9);
    val.trim();
    uint8_t h = 0, m = 0;
    if (parseBleSchedulePayload(reinterpret_cast<const uint8_t*>(val.c_str()), val.length(), h, m)) {
      AppEvent ev = {EVT_BLE_SCHEDULE_WRITTEN, false, h, m, 0, 0};
      xQueueSend(eventQueue, &ev, 0);
    } else {
      Serial.println("[CLI] Format salah. Gunakan: SCHEDULE HH:MM");
    }
  } else if (upper.startsWith("TIME ")) {
    int hh = 0, mm = 0, ss = 0;
    if (sscanf(line.substring(5).c_str(), "%d:%d:%d", &hh, &mm, &ss) == 3 &&
        hh >= 0 && hh <= 23 && mm >= 0 && mm <= 59 && ss >= 0 && ss <= 59) {
      struct tm tmNew = {};
      tmNew.tm_year = 2026 - 1900;
      tmNew.tm_mon = 0;
      tmNew.tm_mday = 1;
      tmNew.tm_hour = hh;
      tmNew.tm_min = mm;
      tmNew.tm_sec = ss;
      time_t ep = mktime(&tmNew);
      AppEvent ev = {EVT_MESH_TIME_SYNC, false, 0, 0, 0, static_cast<uint32_t>(ep)};
      xQueueSend(eventQueue, &ev, 0);
      Serial.printf("[CLI] Waktu diset ke %02d:%02d:%02d\n", hh, mm, ss);
    } else {
      Serial.println("[CLI] Format salah. Gunakan: TIME HH:MM:SS");
    }
  }
}

static void CommTask(void*) {
  uint32_t lastHeartbeatMs = 0;
  TelemetryMsg msg;

  for (;;) {
    if (meshRunning) {
      mesh.update();
      flushOfflineEventsFromNVS();
    }

    while (xQueueReceive(telemetryQueue, &msg, 0) == pdTRUE) {
      if (meshRunning && !mesh.getNodeList().empty()) {
        mesh.sendBroadcast(String(msg.payload));
      } else if (msg.isCriticalEvent) {
        pushOfflineEventToNVS(msg.payload);
      }
    }

    uint32_t nowMs = millis();
    if (!bleSetupMode && (nowMs - lastHeartbeatMs >= STATUS_HEARTBEAT_MS)) {
      lastHeartbeatMs = nowMs;
      publishSystemHeartbeat();
    }

    while (Serial.available() > 0) {
      String line = Serial.readStringUntil('\n');
      handleSerialLine(line);
    }

    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// ---------- Setup & Loop ----------
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Smart Medication Dispenser: ESP32 #1 (MAIN) ===");

  Wire.begin(PIN_SDA, PIN_SCL);
  rtcAvailable = rtc.begin();
  Serial.printf("[RTC] DS3231 %s\n", rtcAvailable ? "terdeteksi" : "tidak terdeteksi (pakai fallback jam internal)");
  seedDefaultClockIfUnset();

  eventQueue = xQueueCreate(20, sizeof(AppEvent));
  telemetryQueue = xQueueCreate(12, sizeof(TelemetryMsg));
  i2cMutex = xSemaphoreCreateMutex();
  scheduleMutex = xSemaphoreCreateMutex();
  reedSemaphore = xSemaphoreCreateBinary();

  loadScheduleFromNVS();
  loadOfflineRingState();

  scheduleCheckTimer = xTimerCreate("schedChk", pdMS_TO_TICKS(demoMode ? DEMO_SCHED_CHECK_MS : NORMAL_SCHED_CHECK_MS), pdTRUE, nullptr, onScheduleCheckTimer);
  confirmWindowTimer = xTimerCreate("confirmW", pdMS_TO_TICKS(demoMode ? DEMO_CONFIRM_WIN_MS : NORMAL_CONFIRM_WIN_MS), pdFALSE, nullptr, onConfirmWindowTimer);
  escalationTimer   = xTimerCreate("escalate", pdMS_TO_TICKS(demoMode ? DEMO_ESCALATION_MS : NORMAL_ESCALATION_MS), pdFALSE, nullptr, onEscalationTimer);
  missedTimer       = xTimerCreate("missed",   pdMS_TO_TICKS(demoMode ? DEMO_MISSED_MS : NORMAL_MISSED_MS), pdFALSE, nullptr, onMissedTimer);
  muteTimer         = xTimerCreate("muteTmr",  pdMS_TO_TICKS(demoMode ? DEMO_MUTE_MS : NORMAL_MUTE_MS), pdFALSE, nullptr, onMuteTimer);
  buzzerPatternTimer= xTimerCreate("buzPat",   pdMS_TO_TICKS(BUZZER_TICK_MS), pdTRUE, nullptr, onBuzzerPatternTimer);
  debounceTimer     = xTimerCreate("debounce", pdMS_TO_TICKS(DEBOUNCE_MS), pdFALSE, nullptr, onDebounceTimer);

  startMeshStack();
  applyPowerPolicy();

  schedulerTaskHandle = xTaskCreateStaticPinnedToCore(
      SchedulerTask, "SchedulerTask", sizeof(schedulerTaskStack) / sizeof(StackType_t),
      nullptr, 3, schedulerTaskStack, &schedulerTaskTCB, 1);

  xTaskCreatePinnedToCore(SensorTask, "SensorTask", 4096, nullptr, 3, nullptr, 1);
  xTaskCreatePinnedToCore(AlarmTask,  "AlarmTask",  2048, nullptr, 2, nullptr, 1);
  xTaskCreatePinnedToCore(CommTask,   "CommTask",   6144, nullptr, 2, nullptr, 0);

  xTimerStart(scheduleCheckTimer, 0);
  xTimerStart(buzzerPatternTimer, 0);

  Serial.println("[INIT] Sistem siap. Ketik HELP di Serial Monitor untuk perintah uji.");
}

void loop() {
  vTaskDelay(pdMS_TO_TICKS(1000));
}
