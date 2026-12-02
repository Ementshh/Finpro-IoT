// =========================================================
// Modul 5.3 - Demo Deadlock & Solusi Lock Ordering + Timeout
// Jalankan di Serial Monitor (115200 baud):
//   Ketik 'f' -> Mode FIXED (urutan konsisten i2cMutex -> scheduleMutex + timeout)
//   Ketik 'd' -> Mode DEADLOCK (urutan terbalik AB-BA -> circular wait)
//   Ketik 'r' -> Restart ESP32 setelah mendemokan deadlock
// =========================================================
#include <Arduino.h>

static SemaphoreHandle_t i2cMutex = nullptr;
static SemaphoreHandle_t scheduleMutex = nullptr;

static volatile bool deadlockMode = false;
static volatile uint32_t taskACounter = 0;
static volatile uint32_t taskBCounter = 0;

static void TaskA(void*) {
  for (;;) {
    if (deadlockMode) {
      xSemaphoreTake(i2cMutex, portMAX_DELAY);
      Serial.println("[TaskA] Mengunci i2cMutex, bekerja 50ms...");
      vTaskDelay(pdMS_TO_TICKS(50));
      Serial.println("[TaskA] Menunggu scheduleMutex (portMAX_DELAY)...");
      xSemaphoreTake(scheduleMutex, portMAX_DELAY);
      taskACounter++;
      xSemaphoreGive(scheduleMutex);
      xSemaphoreGive(i2cMutex);
    } else {
      if (xSemaphoreTake(i2cMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        if (xSemaphoreTake(scheduleMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
          taskACounter++;
          Serial.printf("[TaskA-FIXED] Sukses akses aman (count=%lu)\n",
                        static_cast<unsigned long>(taskACounter));
          xSemaphoreGive(scheduleMutex);
        } else {
          Serial.println("[TaskA-FIXED] Timeout ambil scheduleMutex -> lepas i2cMutex");
        }
        xSemaphoreGive(i2cMutex);
      }
      vTaskDelay(pdMS_TO_TICKS(1000));
    }
  }
}

static void TaskB(void*) {
  for (;;) {
    if (deadlockMode) {
      xSemaphoreTake(scheduleMutex, portMAX_DELAY);
      Serial.println("[TaskB] Mengunci scheduleMutex, bekerja 50ms...");
      vTaskDelay(pdMS_TO_TICKS(50));
      Serial.println("[TaskB] Menunggu i2cMutex (portMAX_DELAY)...");
      xSemaphoreTake(i2cMutex, portMAX_DELAY);
      taskBCounter++;
      xSemaphoreGive(i2cMutex);
      xSemaphoreGive(scheduleMutex);
    } else {
      if (xSemaphoreTake(i2cMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        if (xSemaphoreTake(scheduleMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
          taskBCounter++;
          Serial.printf("[TaskB-FIXED] Sukses akses aman (count=%lu)\n",
                        static_cast<unsigned long>(taskBCounter));
          xSemaphoreGive(scheduleMutex);
        } else {
          Serial.println("[TaskB-FIXED] Timeout ambil scheduleMutex -> lepas i2cMutex");
        }
        xSemaphoreGive(i2cMutex);
      }
      vTaskDelay(pdMS_TO_TICKS(1000));
    }
  }
}

static void SupervisorTask(void*) {
  uint32_t prevA = 0;
  uint32_t prevB = 0;

  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(2000));
    if (deadlockMode && taskACounter == prevA && taskBCounter == prevB) {
      Serial.println("[ALERT] DEADLOCK TERDETEKSI! TaskA pegang i2cMutex menunggu scheduleMutex, TaskB pegang scheduleMutex menunggu i2cMutex.");
      Serial.println("[INFO] Ketik 'r' lalu Enter untuk ESP.restart() dan kembali ke mode FIXED.");
    }
    prevA = taskACounter;
    prevB = taskBCounter;
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Demo Modul 5.3: Deadlock vs Lock Ordering ===");
  Serial.println("Mode awal: FIXED. Ketik 'd' untuk memicu DEADLOCK, 'f' untuk FIXED, 'r' untuk restart.");

  i2cMutex = xSemaphoreCreateMutex();
  scheduleMutex = xSemaphoreCreateMutex();

  xTaskCreatePinnedToCore(TaskA,          "TaskA",      3072, nullptr, 2, nullptr, 1);
  xTaskCreatePinnedToCore(TaskB,          "TaskB",      3072, nullptr, 2, nullptr, 0);
  xTaskCreatePinnedToCore(SupervisorTask, "Supervisor", 3072, nullptr, 3, nullptr, 1);
}

void loop() {
  while (Serial.available() > 0) {
    char c = static_cast<char>(Serial.read());
    if (c == 'd' || c == 'D') {
      Serial.println("\n>>> BERALIH KE MODE DEADLOCK (urutan mutex terbalik) <<<");
      deadlockMode = true;
    } else if (c == 'f' || c == 'F') {
      Serial.println("\n>>> BERALIH KE MODE FIXED (lock ordering + timeout) <<<");
      deadlockMode = false;
    } else if (c == 'r' || c == 'R') {
      Serial.println("Restarting ESP32...");
      delay(100);
      ESP.restart();
    }
  }
  vTaskDelay(pdMS_TO_TICKS(100));
}
