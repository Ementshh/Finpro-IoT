#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
#include "med_logic.h"

namespace {

bool strEq(const char* a, const char* b) {
  if (a == nullptr && b == nullptr) return true;
  if (a == nullptr || b == nullptr) return false;
  return std::strcmp(a, b) == 0;
}

void testScheduleTriggerAndDoubleTriggerGuard() {
  MedTracker t;
  t.schedule = {8, 0};

  // Mismatch time does nothing
  MedAction a0 = medOnScheduleTick(t, 1, 7, 59);
  assert(t.state == MED_IDLE);
  assert(a0.publishEvent == nullptr);

  // Match triggers REMIND_L1
  MedAction a1 = medOnScheduleTick(t, 1, 8, 0);
  assert(t.state == MED_REMIND_L1);
  assert(t.totalScheduled == 1);
  assert(a1.startEscalation && a1.startMissed);
  assert(strEq(a1.publishEvent, "REMIND_L1"));

  // Confirm quickly via remote override within the same minute
  MedAction ac = medOnRemoteConfirm(t);
  assert(t.state == MED_IDLE);
  assert(t.totalTaken == 1);
  assert(ac.sendStopAlarmMesh);
  assert(strEq(ac.publishEvent, "TAKEN"));

  // Next tick in the SAME minute of the SAME day must NOT re-trigger
  MedAction a2 = medOnScheduleTick(t, 1, 8, 0);
  assert(t.state == MED_IDLE);
  assert(t.totalScheduled == 1);
  assert(a2.publishEvent == nullptr);

  // Same hour:minute on the NEXT day DOES trigger
  MedAction a3 = medOnScheduleTick(t, 2, 8, 0);
  assert(t.state == MED_REMIND_L1);
  assert(t.totalScheduled == 2);
  assert(strEq(a3.publishEvent, "REMIND_L1"));
}

void testPhysicalConfirmSequenceStrictness() {
  MedTracker t;
  MedAction trig = medOnTriggerNow(t);
  assert(t.state == MED_REMIND_L1);
  assert(strEq(trig.publishEvent, "REMIND_L1"));

  // Pressing confirm button BEFORE opening lid must be rejected
  MedAction earlyBtn = medOnPhysicalConfirm(t);
  assert(t.state == MED_REMIND_L1);
  assert(earlyBtn.publishEvent == nullptr);
  assert(t.totalTaken == 0);

  // Opening lid starts confirm window
  MedAction opened = medOnReedChanged(t, true);
  assert(opened.startConfirmWindow);
  assert(strEq(opened.publishEvent, "OPENED"));

  // Pressing confirm while lid is STILL open must be rejected
  MedAction whileOpen = medOnPhysicalConfirm(t);
  assert(t.state == MED_REMIND_L1);
  assert(whileOpen.publishEvent == nullptr);

  // Closing lid then pressing confirm succeeds -> TAKEN
  MedAction closed = medOnReedChanged(t, false);
  assert(closed.publishEvent == nullptr);
  MedAction confirmed = medOnPhysicalConfirm(t);
  assert(t.state == MED_IDLE);
  assert(t.totalTaken == 1);
  assert(confirmed.stopConfirmWindow && confirmed.stopEscalation && confirmed.stopMissed);
  assert(confirmed.sendStopAlarmMesh);
  assert(strEq(confirmed.publishEvent, "TAKEN"));
}

void testOpenedNotConfirmedAndLateConfirmOrMissed() {
  MedTracker t;
  medOnTriggerNow(t);

  // Open and close without pressing confirm
  medOnReedChanged(t, true);
  medOnReedChanged(t, false);

  MedAction winExp = medOnConfirmWindowExpired(t);
  assert(t.state == MED_OPENED_NOT_CONFIRMED);
  assert(strEq(winExp.publishEvent, "OPENED_NOT_CONFIRMED"));

  // Late physical confirm before missedTimer expires should still succeed
  MedAction lateConfirm = medOnPhysicalConfirm(t);
  assert(t.state == MED_IDLE);
  assert(t.totalTaken == 1);
  assert(strEq(lateConfirm.publishEvent, "TAKEN"));

  // Second cycle: escalate L1 -> L2 -> MISSED
  medOnTriggerNow(t);
  MedAction esc = medOnEscalationExpired(t);
  assert(t.state == MED_REMIND_L2);
  assert(esc.sendEscalateMesh);
  assert(strEq(esc.publishEvent, "REMIND_L2"));

  MedAction missed = medOnMissedExpired(t);
  assert(t.state == MED_IDLE);
  assert(missed.sendStopAlarmMesh);
  assert(strEq(missed.publishEvent, "MISSED"));
  assert(t.totalScheduled == 2);
  assert(t.totalTaken == 1);
  assert(std::fabs(medCompliancePercent(t) - 50.0) < 0.001);
}

void testOpenedOutsideSchedule() {
  MedTracker t;
  assert(t.state == MED_IDLE);
  MedAction out = medOnReedChanged(t, true);
  assert(t.state == MED_IDLE);
  assert(strEq(out.publishEvent, "OPENED_OUTSIDE_SCHEDULE"));
  medOnReedChanged(t, false);
}

void testBlePayloadParser() {
  uint8_t h = 0, m = 0;

  const char* s1 = "08:30";
  assert(parseBleSchedulePayload(reinterpret_cast<const uint8_t*>(s1), std::strlen(s1), h, m));
  assert(h == 8 && m == 30);

  const char* s2 = "7:5\r\n";
  assert(parseBleSchedulePayload(reinterpret_cast<const uint8_t*>(s2), std::strlen(s2), h, m));
  assert(h == 7 && m == 5);

  const uint8_t bin[2] = {21, 45};
  assert(parseBleSchedulePayload(bin, 2, h, m));
  assert(h == 21 && m == 45);

  const char* bad1 = "25:00";
  assert(!parseBleSchedulePayload(reinterpret_cast<const uint8_t*>(bad1), std::strlen(bad1), h, m));

  const char* bad2 = "12:60";
  assert(!parseBleSchedulePayload(reinterpret_cast<const uint8_t*>(bad2), std::strlen(bad2), h, m));

  const char* bad3 = "hello";
  assert(!parseBleSchedulePayload(reinterpret_cast<const uint8_t*>(bad3), std::strlen(bad3), h, m));
}

void testOfflineRingBuffer() {
  OfflineRingIndex ring;
  for (uint8_t i = 0; i < 16; ++i) {
    assert(ring.pushSlot() == i);
  }
  assert(ring.count == 16);
  // 17th push overwrites slot 0 and advances head to 1
  assert(ring.pushSlot() == 0);
  assert(ring.count == 16);
  assert(ring.head == 1);

  uint8_t slot = 255;
  assert(ring.popSlot(slot));
  assert(slot == 1);
  assert(ring.count == 15);
}

}  // namespace

int main() {
  testScheduleTriggerAndDoubleTriggerGuard();
  testPhysicalConfirmSequenceStrictness();
  testOpenedNotConfirmedAndLateConfirmOrMissed();
  testOpenedOutsideSchedule();
  testBlePayloadParser();
  testOfflineRingBuffer();

  std::cout << "All med_logic unit tests passed!" << std::endl;
  return 0;
}
