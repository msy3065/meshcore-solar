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
//
// Read-only CLI (works remotely; via the board's handleCommand hook):
//   get lowbatt          last resting reading, low count, thresholds, MCU temperature
//   get lowbatt.minmax   lowest / highest resting reading since start
//   get lowbatt.history  lowest reading per hour, last 24 h (Heltec: kept across its sleep)
//   get lowbatt.sleeps   why it last slept, boot voltage, counters
// A remote CLI reply has room for 160 characters: every reply is cut at LOW_BATT_REPLY_MAX.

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

// ---- readings kept for the CLI ----------------------------------------------------
#define LOW_BATT_REPLY_MAX 158        // remote reply buffer is 160 chars after the prefix
#define LOW_BATT_HIST 23              // full hours kept (+ the current hour = 24 shown)
#define LOW_BATT_HIST_ASLEEP 1        // history marker: the board was asleep that hour
#define LOW_BATT_HOUR_MS 3600000UL

#if defined(ESP32)
  #include <esp_system.h>
  #define LOW_BATT_KEEP RTC_DATA_ATTR  // Heltec: history survives the low-battery deep sleep
#else
  #define LOW_BATT_KEEP                // RAK: SYSTEMOFF clears RAM, history starts again
#endif
#define LOW_BATT_HIST_MAGIC 0x4C424849UL   // "LBHI"
LOW_BATT_KEEP static uint32_t low_batt_hist_magic = 0;
LOW_BATT_KEEP static uint16_t low_batt_hist[LOW_BATT_HIST];   // newest at [low_batt_hist_head - 1]
LOW_BATT_KEEP static uint8_t low_batt_hist_head = 0;
LOW_BATT_KEEP static uint8_t low_batt_hist_len = 0;

static uint16_t low_batt_last_mv = 0;          // last plausible resting reading (0: none yet)
static unsigned long low_batt_last_ms = 0;
static uint16_t low_batt_min_mv = 0, low_batt_max_mv = 0;
static unsigned long low_batt_min_ms = 0, low_batt_max_ms = 0;
static uint32_t low_batt_readings = 0;
static uint16_t low_batt_hour_min = 0;          // lowest this hour (0: none yet)
static unsigned long low_batt_hour_start = 0;
static bool low_batt_hour_open = false;

static void lowBattHistPush(uint16_t v) {
  low_batt_hist[low_batt_hist_head] = v;
  low_batt_hist_head = (low_batt_hist_head + 1) % LOW_BATT_HIST;
  if (low_batt_hist_len < LOW_BATT_HIST) low_batt_hist_len++;
}

static void lowBattHistStart() {
  bool keep = (low_batt_hist_magic == LOW_BATT_HIST_MAGIC && low_batt_hist_head < LOW_BATT_HIST &&
               low_batt_hist_len <= LOW_BATT_HIST);
#if defined(ESP32)
  if (esp_reset_reason() == ESP_RST_POWERON) keep = false;
#endif
  if (!keep) {
    memset(low_batt_hist, 0, sizeof(low_batt_hist));
    low_batt_hist_head = low_batt_hist_len = 0;
    low_batt_hist_magic = LOW_BATT_HIST_MAGIC;
  }
#if defined(ESP32)
  // hours spent in the low-battery sleep before this start
  uint32_t hours = (board.low_batt_boot_slept_secs + 1800UL) / 3600UL;
  for (uint32_t h = 0; h < hours && h < LOW_BATT_HIST; h++) lowBattHistPush(LOW_BATT_HIST_ASLEEP);
#endif
}

static void lowBattRecord(uint16_t mv, unsigned long now) {
  low_batt_last_mv = mv;
  low_batt_last_ms = now;
  low_batt_readings++;
  if (low_batt_min_mv == 0 || mv < low_batt_min_mv) { low_batt_min_mv = mv; low_batt_min_ms = now; }
  if (mv > low_batt_max_mv) { low_batt_max_mv = mv; low_batt_max_ms = now; }
  if (!low_batt_hour_open) { low_batt_hour_open = true; low_batt_hour_start = now; }
  while (now - low_batt_hour_start >= LOW_BATT_HOUR_MS) {   // hour(s) over: store them
    lowBattHistPush(low_batt_hour_min);
    low_batt_hour_min = 0;
    low_batt_hour_start += LOW_BATT_HOUR_MS;
  }
  if (low_batt_hour_min == 0 || mv < low_batt_hour_min) low_batt_hour_min = mv;
}

static void lowBattBeforeSleep() {   // keep the hour we are in (Heltec history survives)
  if (low_batt_hour_open && low_batt_hour_min != 0) lowBattHistPush(low_batt_hour_min);
  low_batt_hour_open = false;
}

static void lowBattFmtDur(char* b, size_t n, unsigned long ms) {
  unsigned long s = ms / 1000UL;
  if (s < 60) snprintf(b, n, "%lus", s);
  else if (s < 3600) snprintf(b, n, "%lum%02lus", s / 60, s % 60);
  else if (s < 86400UL) snprintf(b, n, "%luh%02lum", s / 3600, (s % 3600) / 60);
  else snprintf(b, n, "%lud%02luh", s / 86400UL, (s % 86400UL) / 3600);
}

static void lowBattTemp(char* b, size_t n) {
  float t = board.getMCUTemperature();   // no %f: newlib-nano printf has no float
  if (t != t) { snprintf(b, n, "?"); return; }   // NAN
  int t10 = (int)(t * 10.0f + (t < 0 ? -0.5f : 0.5f));
  int a = t10 < 0 ? -t10 : t10;
  snprintf(b, n, "%s%d.%dC", t10 < 0 ? "-" : "", a / 10, a % 10);
}

// Read-only CLI. Returns true if the command was ours. Called from the board's handleCommand().
bool lowBattCli(const char* command, char* reply) {
  if (strncmp(command, "get lowbatt", 11) != 0) return false;
  char sub[16];
  size_t k = 0;
  for (const char* c = command + 11; *c && k < sizeof(sub) - 1; c++) sub[k++] = *c;
  while (k > 0 && (sub[k - 1] == ' ' || sub[k - 1] == '\r' || sub[k - 1] == '\n')) k--;
  sub[k] = 0;
  if (sub[0] != 0 && sub[0] != '.') return false;   // e.g. "get lowbattx": not ours
  const size_t N = LOW_BATT_REPLY_MAX + 1;
  unsigned long now = millis();
  char d1[16], d2[16], d3[16];

  if (sub[0] == 0) {
    lowBattTemp(d2, sizeof(d2));
#if defined(NRF52_PLATFORM)
    if (board.isExternalPowered()) {
      snprintf(reply, N, "> USB power: battery not checked, MCU %s", d2);
      return true;
    }
    const unsigned resume = PWRMGT_VOLTAGE_BOOTLOCK;
    const char* wake = " (wakes ~3780)";
#else
    const unsigned resume = LOW_BATT_RESUME_MV;
    const char* wake = "";
#endif
    if (low_batt_last_mv == 0) {
      snprintf(reply, N, "> no reading yet (every %us, not during TX), sleep <%u, start >=%u mV%s, MCU %s",
               (unsigned)LOW_BATT_CHECK_SECS, (unsigned)LOW_BATT_SLEEP_MV, resume, wake, d2);
    } else {
      lowBattFmtDur(d1, sizeof(d1), now - low_batt_last_ms);
      snprintf(reply, N, "> %u mV (%s ago), low %u/%u, sleep <%u, start >=%u mV%s, MCU %s",
               (unsigned)low_batt_last_mv, d1, (unsigned)low_batt_count, (unsigned)LOW_BATT_LOW_COUNT,
               (unsigned)LOW_BATT_SLEEP_MV, resume, wake, d2);
    }
  } else if (strcmp(sub, ".minmax") == 0) {
    lowBattFmtDur(d1, sizeof(d1), now);
    if (low_batt_readings == 0) {
      snprintf(reply, N, "> up %s: no reading yet", d1);
    } else {
      lowBattFmtDur(d2, sizeof(d2), now - low_batt_min_ms);
      lowBattFmtDur(d3, sizeof(d3), now - low_batt_max_ms);
      snprintf(reply, N, "> up %s: min %u mV (%s ago), max %u mV (%s ago), %lu readings", d1,
               (unsigned)low_batt_min_mv, d2, (unsigned)low_batt_max_mv, d3, (unsigned long)low_batt_readings);
    }
  } else if (strcmp(sub, ".history") == 0) {
    int len = snprintf(reply, N, "> min mV/h, now first, z=asleep:");
    if (low_batt_hour_open && low_batt_hour_min != 0 && len < (int)N)
      len += snprintf(reply + len, N - len, " %u*", (unsigned)low_batt_hour_min);
    for (int i = 0; i < low_batt_hist_len && len < (int)N; i++) {
      uint16_t v = low_batt_hist[(low_batt_hist_head + LOW_BATT_HIST - 1 - i) % LOW_BATT_HIST];
      if (v == LOW_BATT_HIST_ASLEEP) len += snprintf(reply + len, N - len, " z");
      else if (v == 0) len += snprintf(reply + len, N - len, " -");
      else len += snprintf(reply + len, N - len, " %u", (unsigned)v);
    }
    if (low_batt_hist_len == 0 && !(low_batt_hour_open && low_batt_hour_min != 0) && len < (int)N)
      snprintf(reply + len, N - len, " none yet");
  } else if (strcmp(sub, ".sleeps") == 0) {
#if defined(NRF52_PLATFORM)
    snprintf(reply, N, "> last shutdown: %s, boot %u mV, power-fail warn %s, USB %s",
             board.getShutdownReasonString(board.getShutdownReason()), (unsigned)board.getBootVoltage(),
  #ifdef LOW_BATT_POFWARN
             board.lowBattPofArmed() ? (board.lowBattPofTripped() ? "tripped" : "armed") : "off (OTA)",
  #else
             "not built",
  #endif
             board.isExternalPowered() ? "yes" : "no");
#else
    const char* kind = board.low_batt_last_kind == LOW_BATT_KIND_LOW      ? "low-battery sleep"
                     : board.low_batt_last_kind == LOW_BATT_KIND_BROWNOUT ? "brownout sleep"
                     : "none";
    if (board.low_batt_last_kind != 0) {
      lowBattFmtDur(d1, sizeof(d1), (unsigned long)board.low_batt_boot_slept_secs * 1000UL);
      snprintf(reply, N, "> last: %s, slept %s, boot %u mV; since power-on: %u sleeps, %u brownouts",
               kind, d1, (unsigned)board.low_batt_boot_mv, (unsigned)board.low_batt_boot_sleeps,
               (unsigned)board.low_batt_boot_brownouts);
    } else {
      snprintf(reply, N, "> last: %s, boot %u mV; since power-on: %u sleeps, %u brownouts", kind,
               (unsigned)board.low_batt_boot_mv, (unsigned)board.low_batt_boot_sleeps,
               (unsigned)board.low_batt_boot_brownouts);
    }
#endif
  } else {
    snprintf(reply, N, "Error: use get lowbatt, get lowbatt.minmax, get lowbatt.history or get lowbatt.sleeps");
  }
  return true;
}

static void lowBattSleepNow(
#if defined(NRF52_PLATFORM)
    uint8_t reason
#endif
) {
  lowBattBeforeSleep();
#if defined(NRF52_PLATFORM)
  board.enterLowBattSleep(reason);
#else
  board.enterLowBattSleep(LOW_BATT_WAKE_SECS);
#endif
}

static void lowBattLoop() {
  if (!low_batt_started) {   // first pass: report why we last slept, arm the power-fail warning
    low_batt_started = true;
    lowBattHistStart();
    MESH_DEBUG_PRINTLN("LOWBATT: last shutdown: %s", board.getShutdownReasonString(board.getShutdownReason()));
#ifdef LOW_BATT_POFWARN
    board.lowBattPofInit();
#endif
  }
#ifdef LOW_BATT_POFWARN
  if (board.lowBattPofTripped()) {   // VDD fell below 2.8 V: the FEM is already off
    Serial.printf("Power-fail warning: entering low-battery sleep\n");
    Serial.flush();
    lowBattSleepNow(SHUTDOWN_REASON_POWER_FAIL);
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
  lowBattRecord((uint16_t)mv, now);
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
    lowBattSleepNow(SHUTDOWN_REASON_LOW_VOLTAGE);
#else
    lowBattSleepNow();
#endif
  }
}

#endif // LOW_BATT_SLEEP
