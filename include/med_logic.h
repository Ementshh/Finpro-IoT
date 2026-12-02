#pragma once

#include <stddef.h>
#include <stdint.h>

enum MedState : uint8_t {
  MED_IDLE = 0,
  MED_REMIND_L1,
  MED_REMIND_L2,
  MED_TAKEN,
  MED_OPENED_NOT_CONFIRMED,
  MED_MISSED
};

inline const char* medStateToString(MedState s) {
  switch (s) {
    case MED_IDLE: return "IDLE";
    case MED_REMIND_L1: return "REMIND_L1";
    case MED_REMIND_L2: return "REMIND_L2";
    case MED_TAKEN: return "TAKEN";
    case MED_OPENED_NOT_CONFIRMED: return "OPENED_NOT_CONFIRMED";
    case MED_MISSED: return "MISSED";
    default: return "UNKNOWN";
  }
}

struct ScheduleConfig {
  uint8_t hour;
  uint8_t minute;
};

struct MedAction {
  bool startConfirmWindow = false;
  bool stopConfirmWindow = false;
  bool startEscalation = false;
  bool stopEscalation = false;
  bool startMissed = false;
  bool stopMissed = false;
  bool sendEscalateMesh = false;
  bool sendStopAlarmMesh = false;
  const char* publishEvent = nullptr;
};

struct MedTracker {
  MedState state = MED_IDLE;
  ScheduleConfig schedule = {8, 0};
  bool lidCurrentlyOpen = false;
  bool lidOpenedInCycle = false;
  bool lidClosedAfterOpen = false;
  int32_t lastTriggeredMinuteKey = -1;
  uint32_t totalScheduled = 0;
  uint32_t totalTaken = 0;
};

inline bool isActiveReminderState(MedState s) {
  return s == MED_REMIND_L1 || s == MED_REMIND_L2 || s == MED_OPENED_NOT_CONFIRMED;
}

inline void resetCycleFlags(MedTracker& t) {
  t.lidOpenedInCycle = false;
  t.lidClosedAfterOpen = false;
}

inline MedAction medOnScheduleTick(MedTracker& t, int32_t dayKey, uint8_t hour, uint8_t minute) {
  MedAction act;
  if (hour != t.schedule.hour || minute != t.schedule.minute) {
    return act;
  }
  const int32_t minuteKey = dayKey * 1440 + static_cast<int32_t>(hour) * 60 + static_cast<int32_t>(minute);
  if (t.state == MED_IDLE && minuteKey != t.lastTriggeredMinuteKey) {
    t.lastTriggeredMinuteKey = minuteKey;
    t.state = MED_REMIND_L1;
    resetCycleFlags(t);
    t.totalScheduled++;
    act.startEscalation = true;
    act.startMissed = true;
    act.publishEvent = "REMIND_L1";
  }
  return act;
}

inline MedAction medOnTriggerNow(MedTracker& t) {
  MedAction act;
  if (t.state != MED_IDLE) {
    return act;
  }
  t.state = MED_REMIND_L1;
  resetCycleFlags(t);
  t.totalScheduled++;
  act.startEscalation = true;
  act.startMissed = true;
  act.publishEvent = "REMIND_L1";
  return act;
}

inline MedAction medOnReedChanged(MedTracker& t, bool isOpen) {
  MedAction act;
  t.lidCurrentlyOpen = isOpen;

  if (isOpen) {
    if (t.state == MED_IDLE) {
      act.publishEvent = "OPENED_OUTSIDE_SCHEDULE";
    } else if (isActiveReminderState(t.state)) {
      if (!t.lidOpenedInCycle) {
        t.lidOpenedInCycle = true;
        t.lidClosedAfterOpen = false;
        act.startConfirmWindow = true;
        act.publishEvent = "OPENED";
      } else {
        // Re-opened before confirmation: require closing again before physical confirm
        t.lidClosedAfterOpen = false;
      }
    }
  } else {
    if (isActiveReminderState(t.state) && t.lidOpenedInCycle) {
      t.lidClosedAfterOpen = true;
    }
  }

  return act;
}

inline MedAction medCompleteTaken(MedTracker& t) {
  MedAction act;
  t.totalTaken++;
  resetCycleFlags(t);
  t.state = MED_IDLE;
  act.stopConfirmWindow = true;
  act.stopEscalation = true;
  act.stopMissed = true;
  act.sendStopAlarmMesh = true;
  act.publishEvent = "TAKEN";
  return act;
}

inline MedAction medOnPhysicalConfirm(MedTracker& t) {
  if (!isActiveReminderState(t.state)) {
    return MedAction{};
  }
  if (!(t.lidOpenedInCycle && t.lidClosedAfterOpen && !t.lidCurrentlyOpen)) {
    return MedAction{};
  }
  return medCompleteTaken(t);
}

inline MedAction medOnRemoteConfirm(MedTracker& t) {
  if (!isActiveReminderState(t.state)) {
    return MedAction{};
  }
  return medCompleteTaken(t);
}

inline MedAction medOnConfirmWindowExpired(MedTracker& t) {
  MedAction act;
  if (t.state == MED_REMIND_L1 || t.state == MED_REMIND_L2) {
    t.state = MED_OPENED_NOT_CONFIRMED;
    act.publishEvent = "OPENED_NOT_CONFIRMED";
  }
  return act;
}

inline MedAction medOnEscalationExpired(MedTracker& t) {
  MedAction act;
  if (t.state == MED_REMIND_L1) {
    t.state = MED_REMIND_L2;
    act.sendEscalateMesh = true;
    act.publishEvent = "REMIND_L2";
  }
  return act;
}

inline MedAction medOnMissedExpired(MedTracker& t) {
  MedAction act;
  if (isActiveReminderState(t.state)) {
    resetCycleFlags(t);
    t.state = MED_IDLE;
    act.stopConfirmWindow = true;
    act.stopEscalation = true;
    act.sendStopAlarmMesh = true;
    act.publishEvent = "MISSED";
  }
  return act;
}

inline double medCompliancePercent(const MedTracker& t) {
  if (t.totalScheduled == 0) {
    return 100.0;
  }
  return (100.0 * static_cast<double>(t.totalTaken)) / static_cast<double>(t.totalScheduled);
}

inline bool parseBleSchedulePayload(const uint8_t* data, size_t len, uint8_t& outHour, uint8_t& outMin) {
  if (data == nullptr || len == 0) {
    return false;
  }

  // Raw 2-byte binary format: [hour, minute]
  if (len == 2 && data[0] <= 23 && data[1] <= 59) {
    outHour = data[0];
    outMin = data[1];
    return true;
  }

  // ASCII format: "HH:MM" or "H:M" (optional whitespace/newline)
  char buf[16];
  size_t copyLen = len < (sizeof(buf) - 1) ? len : (sizeof(buf) - 1);
  for (size_t i = 0; i < copyLen; ++i) {
    buf[i] = static_cast<char>(data[i]);
  }
  buf[copyLen] = '\0';

  while (copyLen > 0 && (buf[copyLen - 1] == '\n' || buf[copyLen - 1] == '\r' || buf[copyLen - 1] == ' ')) {
    buf[--copyLen] = '\0';
  }

  size_t i = 0;
  while (i < copyLen && buf[i] == ' ') {
    ++i;
  }
  if (i >= copyLen || buf[i] < '0' || buf[i] > '9') {
    return false;
  }

  uint32_t h = 0;
  while (i < copyLen && buf[i] >= '0' && buf[i] <= '9') {
    h = h * 10 + static_cast<uint32_t>(buf[i] - '0');
    if (h > 23) return false;
    ++i;
  }

  if (i >= copyLen || buf[i] != ':') {
    return false;
  }
  ++i;

  if (i >= copyLen || buf[i] < '0' || buf[i] > '9') {
    return false;
  }

  uint32_t m = 0;
  while (i < copyLen && buf[i] >= '0' && buf[i] <= '9') {
    m = m * 10 + static_cast<uint32_t>(buf[i] - '0');
    if (m > 59) return false;
    ++i;
  }

  if (i != copyLen) {
    return false;
  }

  outHour = static_cast<uint8_t>(h);
  outMin = static_cast<uint8_t>(m);
  return true;
}

struct OfflineRingIndex {
  static constexpr uint8_t kCapacity = 16;
  uint8_t head = 0;
  uint8_t count = 0;

  uint8_t pushSlot() {
    if (count < kCapacity) {
      const uint8_t slot = static_cast<uint8_t>((head + count) % kCapacity);
      count++;
      return slot;
    }
    const uint8_t slot = head;
    head = static_cast<uint8_t>((head + 1) % kCapacity);
    return slot;
  }

  bool peekSlot(uint8_t& outSlot) const {
    if (count == 0) {
      return false;
    }
    outSlot = head;
    return true;
  }

  bool popSlot(uint8_t& outSlot) {
    if (count == 0) {
      return false;
    }
    outSlot = head;
    head = static_cast<uint8_t>((head + 1) % kCapacity);
    count--;
    return true;
  }
};
