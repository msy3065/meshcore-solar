#pragma once
// solar-fixes: runtime low-battery sleep for solar repeaters.
// Built only with -D LOW_BATT_SLEEP=1 (set per env in the variant platformio.ini).
//
// Every LOW_BATT_CHECK_SECS the battery is read (several samples, never during
// or just after a transmit). After LOW_BATT_LOW_COUNT readings in a row below
// LOW_BATT_SLEEP_MV the board goes to its low-battery sleep:
//  - nRF52 (RAK3401): SYSTEMOFF, wake by LPCOMP (battery recovered) or VBUS,
//    then the boot lock (PWRMGT_VOLTAGE_BOOTLOCK) decides whether it starts.
//  - ESP32-S3 (Heltec V4): deep sleep, timer wake every LOW_BATT_WAKE_SECS;
//    lowBattBootCheck() at the top of setup() sleeps again until the battery
//    reads LOW_BATT_RESUME_MV or more.
//
// Brownout additions:
//  - RAK3401 (-D LOW_BATT_POFWARN): the nRF52840 power-fail warning (VDD < 2.8 V)
//    cuts the 1 W FEM from its interrupt; the next loop pass enters the same
//    SYSTEMOFF sleep (shutdown reason "Power Fail").
//  - Heltec V4: after a brownout reset, lowBattBootCheck() goes straight to the
//    timed deep sleep (breaks a boot / transmit / brownout loop) and counts it.
//  - Both: `get pwrmgt.bootreason` says why the board last slept.

#ifdef LOW_BATT_SLEEP

#ifndef LOW_BATT_SLEEP_MV
  #define LOW_BATT_SLEEP_MV 3300      // sleep below this (mV)
#endif
#ifndef LOW_BATT_RESUME_MV
  #define LOW_BATT_RESUME_MV 3600     // start again at or above this (mV)
#endif
#ifndef LOW_BATT_CHECK_SECS
  #define LOW_BATT_CHECK_SECS 60      // runtime check interval
#endif
#ifndef LOW_BATT_LOW_COUNT
  #define LOW_BATT_LOW_COUNT 3        // consecutive low readings before sleeping
#endif
#ifndef LOW_BATT_WAKE_SECS
  #define LOW_BATT_WAKE_SECS 900      // ESP32: timer wake to re-check (15 min)
#endif
#ifndef LOW_BATT_MIN_VALID_MV
  #define LOW_BATT_MIN_VALID_MV 2500  // below: no battery / bad reading, ignore
#endif
#ifndef LOW_BATT_MAX_VALID_MV
  #define LOW_BATT_MAX_VALID_MV 5000  // above: not a 1S Li-ion reading, ignore
#endif
#define LOW_BATT_TX_QUIET_MS 2000     // no reading within this time after a TX
#define LOW_BATT_SAMPLES 4            // each getBattMilliVolts() already averages 8

static unsigned long low_batt_next_check = (unsigned long)LOW_BATT_CHECK_SECS * 1000UL;
static unsigned long low_batt_last_tx = 0;
static uint8_t low_batt_count = 0;
static bool low_batt_started = false;

static void lowBattLoop() {
  if (!low_batt_started) {   // first pass: report why we last slept, arm the power-fail warning
    low_batt_started = true;
    MESH_DEBUG_PRINTLN("LOWBATT: last shutdown: %s", board.getShutdownReasonString(board.getShutdownReason()));
#ifdef LOW_BATT_POFWARN
    board.lowBattPofInit();
#endif
  }
#ifdef LOW_BATT_POFWARN
  if (board.lowBattPofTripped()) {   // VDD fell below 2.8 V: the FEM is already off
    Serial.printf("Power-fail warning: entering low-battery sleep\n");
    Serial.flush();
    board.enterLowBattSleep(SHUTDOWN_REASON_POWER_FAIL);
  }
#endif

  unsigned long now = millis();
  if (!radio_driver.isInRecvMode()) low_batt_last_tx = now;   // TX (or not yet in RX)

  if ((long)(now - low_batt_next_check) < 0) return;
  if (now - low_batt_last_tx < LOW_BATT_TX_QUIET_MS) {        // too soon after TX, retry shortly
    low_batt_next_check = now + 1000;
    return;
  }
  low_batt_next_check = now + (unsigned long)LOW_BATT_CHECK_SECS * 1000UL;

  if (board.isExternalPowered()) {   // nRF52: USB VBUS present (ESP32: always false)
    low_batt_count = 0;
    return;
  }

  uint32_t sum = 0;
  for (int i = 0; i < LOW_BATT_SAMPLES; i++) {
    if (!radio_driver.isInRecvMode()) return;   // a TX started: discard, try next interval
    sum += board.getBattMilliVolts();
    delay(5);
  }
  if (!radio_driver.isInRecvMode()) return;
  uint32_t mv = sum / LOW_BATT_SAMPLES;

  if (mv < LOW_BATT_MIN_VALID_MV || mv > LOW_BATT_MAX_VALID_MV) {
    MESH_DEBUG_PRINTLN("LOWBATT: implausible reading %u mV, ignored", (unsigned)mv);
    return;   // don't count it either way
  }
  if (mv >= LOW_BATT_SLEEP_MV) {
    low_batt_count = 0;
    return;
  }
  low_batt_count++;
  MESH_DEBUG_PRINTLN("LOWBATT: %u mV < %u mV (%u/%u)", (unsigned)mv, (unsigned)LOW_BATT_SLEEP_MV,
                     (unsigned)low_batt_count, (unsigned)LOW_BATT_LOW_COUNT);
  if (low_batt_count >= LOW_BATT_LOW_COUNT) {
    Serial.printf("Low battery (%u mV): entering low-battery sleep\n", (unsigned)mv);
    Serial.flush();
#if defined(NRF52_PLATFORM)
    board.enterLowBattSleep();
#else
    board.enterLowBattSleep(LOW_BATT_WAKE_SECS);
#endif
  }
}

#endif // LOW_BATT_SLEEP
