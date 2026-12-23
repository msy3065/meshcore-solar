// Host-side test of examples/simple_repeater/LowBattSleep.h (the real header, unchanged).
// Mocks millis/delay, the radio state, the battery reading and the board's sleep call,
// then drives lowBattLoop() through voltage scenarios.
// Build: see solar/tests/run.sh. Compiled twice: -DNRF52_PLATFORM (RAK) and without (Heltec/ESP32).
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <functional>
#include <string>
#include <vector>
#include <cstring>
#include <cmath>

// ---- mocks -------------------------------------------------------------------
static unsigned long g_now = 0;
static unsigned long millis() { return g_now; }
static void delay(unsigned long ms) { g_now += ms; }

static int g_dbg_lines = 0;
#define MESH_DEBUG_PRINTLN(...) do { g_dbg_lines++; if (getenv("VERBOSE")) { printf("    dbg: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct SerialMock {
  int sleep_msgs = 0;
  void printf(const char* fmt, ...) {
    sleep_msgs++;
    if (getenv("VERBOSE")) { va_list a; va_start(a, fmt); ::printf("    serial: "); vprintf(fmt, a); va_end(a); }
  }
  void flush() {}
} Serial;

struct RadioMock {
  std::function<bool(unsigned long)> rx = [](unsigned long) { return true; };
  bool isInRecvMode() const { return rx(g_now); }
} radio_driver;

struct SleepCalled { uint32_t wake_secs; uint8_t reason; };
#define SHUTDOWN_REASON_LOW_VOLTAGE 0x4C
#define SHUTDOWN_REASON_POWER_FAIL  0x50

struct BoardMock {
  std::function<uint16_t(unsigned long)> mv = [](unsigned long) { return 4000; };
  bool usb = false;
  int reads = 0;
  bool isExternalPowered() { return usb; }
  int pof_inits = 0;
  bool pof = false;
  void lowBattPofInit() { pof_inits++; }
  bool lowBattPofTripped() const { return pof; }
  uint8_t getShutdownReason() const { return 0; }
  const char* getShutdownReasonString(uint8_t) { return "Low Voltage"; }
  float temp = 12.34f;
  float getMCUTemperature() { return temp; }
  uint16_t getBootVoltage() { return 3790; }
  bool pof_armed = true;
  bool lowBattPofArmed() const { return pof_armed; }
  // Heltec members used by the CLI
  uint8_t low_batt_last_kind = 0;
  uint16_t low_batt_boot_brownouts = 0, low_batt_boot_sleeps = 0, low_batt_boot_mv = 3650;
  uint32_t low_batt_boot_slept_secs = 0;
  uint16_t getBattMilliVolts() { reads++; return mv(g_now); }
#if defined(NRF52_PLATFORM)
  void enterLowBattSleep(uint8_t r = SHUTDOWN_REASON_LOW_VOLTAGE) { throw SleepCalled{0, r}; }
#else
  void enterLowBattSleep(uint32_t s) { throw SleepCalled{s, 0}; }
#endif
} board;

#define LOW_BATT_SLEEP 1
#ifdef NRF52_PLATFORM
  #define LOW_BATT_POFWARN 1
  #define PWRMGT_VOLTAGE_BOOTLOCK 3600
#else
  #define ESP32 1
  #define RTC_DATA_ATTR
  #define LOW_BATT_KIND_LOW      0x4C
  #define LOW_BATT_KIND_BROWNOUT 0x57
  typedef enum { ESP_RST_UNKNOWN, ESP_RST_POWERON, ESP_RST_DEEPSLEEP = 8 } esp_reset_reason_t;
  static esp_reset_reason_t g_reset = ESP_RST_POWERON;
  static esp_reset_reason_t esp_reset_reason() { return g_reset; }
#endif
#ifndef NRF52_PLATFORM
  #define LOW_BATT_WAKE_SECS 900
#endif
#define LOW_BATT_SLEEP_MV 3300
#ifdef NRF52_PLATFORM
  #define LOW_BATT_MIN_VALID_MV 1800   // as in the RAK_3401_repeater env
#endif
#include "../../examples/simple_repeater/LowBattSleep.h"

// ---- harness -----------------------------------------------------------------
static void reset_state(unsigned long start = 0) {
  g_now = start;
  low_batt_next_check = start + (unsigned long)LOW_BATT_CHECK_SECS * 1000UL;
  low_batt_last_tx = start;
  low_batt_count = 0;
  low_batt_started = false;
  low_batt_last_mv = 0; low_batt_last_ms = 0; low_batt_min_mv = low_batt_max_mv = 0;
  low_batt_readings = 0; low_batt_hour_min = 0; low_batt_hour_open = false;
  board.temp = 12.34f; board.pof_armed = true;
#if !defined(ESP32)
  low_batt_hist_magic = 0;   // RAK: RAM starts at zero on every boot
#endif
  board.pof = false;
  board.pof_inits = 0;
  radio_driver.rx = [](unsigned long) { return true; };
  board.mv = [](unsigned long) { return 4000; };
  board.usb = false;
  board.reads = 0;
  Serial.sleep_msgs = 0;
  g_dbg_lines = 0;
}

// run the main loop every 10 ms for `ms`; returns time (ms since start) of sleep, or -1
static uint8_t g_last_reason = 0;
static long run_for(unsigned long ms, uint32_t* wake_secs = nullptr) {
  unsigned long start = g_now, end = g_now + ms;
  try {
    while ((long)(g_now - end) < 0) {
      lowBattLoop();
      g_now += 10;
    }
  } catch (SleepCalled& s) {
    if (wake_secs) *wake_secs = s.wake_secs;
    g_last_reason = s.reason;
    return (long)(g_now - start);
  }
  return -1;
}

static int failures = 0, passes = 0;
static void check(bool ok, const std::string& name, const std::string& detail = "") {
  printf("  %s  %s%s%s\n", ok ? "PASS" : "FAIL", name.c_str(), detail.empty() ? "" : "  -- ", detail.c_str());
  ok ? passes++ : failures++;
}
static std::string fmt(const char* f, ...) {
  char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); return b;
}

int main() {
#if defined(NRF52_PLATFORM)
  printf("LowBattSleep.h host test, NRF52 (RAK3401) build\n");
#else
  printf("LowBattSleep.h host test, ESP32 (Heltec V4) build\n");
#endif
  const unsigned long MIN = 60000UL;

  // 1. healthy battery for a day: never sleeps, reads once a minute
  reset_state();
  long t = run_for(24 * 60 * MIN);
  check(t < 0, "4.0 V for 24 h: no sleep");
  check(board.reads == 1439 * 4 || board.reads == 1440 * 4, "reads once per 60 s (4 samples)", fmt("%d reads", board.reads));

  // 2. steady 3.2 V: sleeps on the 3rd check (~180 s)
  reset_state();
  board.mv = [](unsigned long) { return 3200; };
  uint32_t ws = 12345;
  t = run_for(10 * MIN, &ws);
  check(t >= 179000 && t <= 181000, "3.2 V: sleeps after 3 checks", fmt("slept at %ld ms", t));
  check(Serial.sleep_msgs == 1, "prints one sleep line");
#if !defined(NRF52_PLATFORM)
  check(ws == 900, "ESP32 wake timer = 900 s", fmt("%u", ws));
#endif

  // 3. exactly at the threshold: 3300 is NOT low
  reset_state();
  board.mv = [](unsigned long) { return 3300; };
  check(run_for(30 * MIN) < 0, "3300 mV (= threshold): no sleep");
  reset_state();
  board.mv = [](unsigned long) { return 3299; };
  check(run_for(30 * MIN) > 0, "3299 mV: sleeps");

  // 4. two low readings then one good: count resets, no sleep
  reset_state();
  board.mv = [](unsigned long now) {
    unsigned long m = now / 60000UL;   // minute index
    return (m % 3 == 2) ? 3500 : 3200; // low, low, good, low, low, good ...
  };
  check(run_for(60 * MIN) < 0, "low,low,good repeating: never 3 in a row, no sleep");

  // 5. slow drain 3.40 V -> 3.20 V over 2 h: sleeps 2 checks after crossing 3.3 V
  reset_state();
  board.mv = [](unsigned long now) { return (uint16_t)(3400 - (200.0 * now) / (120.0 * 60000)); };
  t = run_for(3 * 60 * MIN);
  // crosses below 3300 at 60 min; checks at 61,62,63 min -> 3rd low reading at ~62-63 min
  check(t >= 61 * 60000L && t <= 64 * 60000L, "slow drain: sleeps ~3 min after crossing 3.3 V", fmt("slept at %.1f min", t / 60000.0));

  // 6. TX dips: battery reads 3.0 V only while transmitting; reads never happen during TX
  reset_state();
  // TX for 400 ms every 7 s; during TX the battery sags to 3.0 V, otherwise 3.7 V
  radio_driver.rx = [](unsigned long now) { return (now % 7000) >= 400; };
  board.mv = [](unsigned long now) { return ((now % 7000) < 400) ? 3000 : 3700; };
  check(run_for(6 * 60 * MIN) < 0, "TX sag to 3.0 V: never read during TX, no sleep");

  // 7. a read 0.5 s after TX would see recovery sag: must wait 2 s after TX
  reset_state();
  radio_driver.rx = [](unsigned long now) { return (now % 10000) >= 400; };
  board.mv = [](unsigned long now) { unsigned long p = now % 10000; return (p < 2400) ? 3100 : 3700; };
  check(run_for(6 * 60 * MIN) < 0, "sag lasting 2 s after TX: waits it out, no sleep");

  // 8. radio always busy (never RX): no reads, no sleep, keeps retrying
  reset_state();
  radio_driver.rx = [](unsigned long) { return false; };
  board.mv = [](unsigned long) { return 3000; };
  t = run_for(30 * MIN);
  check(t < 0 && board.reads == 0, "radio never in RX: no reads, no sleep", fmt("%d reads", board.reads));

  // 9. TX starts in the middle of the 4 samples (once, at the 2nd check): that check is
  //    discarded, the next one 60 s later counts -> 3rd low reading at 240 s instead of 180 s
  reset_state();
  board.mv = [](unsigned long) { return 3200; };
  radio_driver.rx = [](unsigned long now) { return !(now >= 120010 && now < 120020); };
  t = run_for(10 * MIN);
  check(t >= 239000 && t <= 241000, "TX inside the sample loop: that check dropped, sleeps one check later", fmt("slept at %ld ms", t));

  // 9b. known limit: TX phase-locked to the check, every minute -> never measured
  reset_state();
  board.mv = [](unsigned long) { return 3200; };
  radio_driver.rx = [](unsigned long now) { unsigned long p = now % 60000; return !(p >= 10 && p < 20); };
  t = run_for(30 * MIN);
  printf("  INFO  TX exactly 10 ms after every check, forever: %s\n", t < 0 ? "never sleeps (each check discarded)" : "sleeps");

  // 10. implausible readings (no battery / bad ADC) are ignored, both ways
  reset_state();
  board.mv = [](unsigned long) { return 1200; };
  check(run_for(30 * MIN) < 0, "1.2 V (implausible on both boards): ignored, no sleep");
  reset_state();
  board.mv = [](unsigned long) { return 2300; };
#if defined(NRF52_PLATFORM)
  check(run_for(30 * MIN) > 0, "2.3 V on the RAK (floor 1.8 V): real reading, sleeps");
  reset_state();
  board.mv = [](unsigned long) { return 1799; };
  check(run_for(30 * MIN) < 0, "1799 mV on the RAK: below the floor, ignored");
#else
  check(run_for(30 * MIN) < 0, "2.3 V on the Heltec (floor 2.5 V): ignored, no sleep");
#endif
  reset_state();
  board.mv = [](unsigned long) { return 6000; };
  check(run_for(30 * MIN) < 0, "6.0 V (implausible, >5.0 V): ignored, no sleep");
  // implausible readings don't reset the count either: low, junk, low, low -> sleeps
  reset_state();
  board.mv = [](unsigned long now) { return (now / 60000UL == 2) ? 100 : 3200; };
  t = run_for(10 * MIN);
  check(t >= 239000 && t <= 241000, "low,low,junk,low: junk doesn't reset or count", fmt("slept at %ld ms", t));

  // 11. USB / external power: never sleeps, and resets the count
  reset_state();
  board.usb = true;
  board.mv = [](unsigned long) { return 3000; };
#if defined(NRF52_PLATFORM)
  t = run_for(30 * MIN);
  check(t < 0 && board.reads == 0, "VBUS present: no reads, no sleep", fmt("%d reads", board.reads));
#else
  // ESP32 build: the Heltec board class has no isExternalPowered() override (always false)
  check(true, "ESP32: isExternalPowered() path not used on Heltec (base class returns false)");
#endif

  // 12. averaging: 3 of 4 samples at 3.4 V, one glitch at 2.9 V -> avg 3275, counts as low
  reset_state();
  int n = 0;
  board.mv = [&n](unsigned long) { return (n++ % 4 == 0) ? 2900 : 3400; };
  t = run_for(10 * MIN);
  check(t > 0, "avg of 2900,3400,3400,3400 = 3275 mV: low (averaging, not min/max)", fmt("slept at %ld", t));
  reset_state();
  n = 0;
  board.mv = [&n](unsigned long) { return (n++ % 4 == 0) ? 3000 : 3400; };
  check(run_for(10 * MIN) < 0, "avg of 3000,3400,3400,3400 = 3300 mV: not low");

  // 13. millis() wraparound (49.7 days): checks continue across the wrap
  reset_state(0xFFFFFFFFUL - 5 * 60000UL);
  board.mv = [](unsigned long) { return 3200; };
  t = run_for(10 * MIN);
  check(t >= 179000 && t <= 181000, "millis() wrap: still sleeps after 3 checks", fmt("slept at %ld ms", t));
  reset_state(0xFFFFFFFFUL - 5 * 60000UL);
  t = run_for(20 * MIN);
  check(t < 0 && board.reads >= 19 * 4, "millis() wrap, 4.0 V: keeps checking every minute", fmt("%d reads", board.reads));

  // 14. no read in the first 60 s after boot
  reset_state();
  board.mv = [](unsigned long) { return 3200; };
  run_for(59000);
  check(board.reads == 0, "no reading in the first 60 s after boot");

  // 15. shutdown reason reported once, at the first loop pass
  reset_state();
  run_for(10 * MIN);
  check(g_dbg_lines == 1, "last-shutdown reason printed once at start", fmt("%d debug lines", g_dbg_lines));

#if defined(NRF52_PLATFORM)
  // 16. power-fail warning armed exactly once
  reset_state();
  run_for(10 * MIN);
  check(board.pof_inits == 1, "power-fail warning armed once", fmt("%d", board.pof_inits));

  // 17. power-fail trips 30 s after boot with the battery reading fine: sleeps on the next
  //     loop pass (10 ms), reason Power Fail, without waiting for the 60 s check
  reset_state();
  board.mv = [](unsigned long) { return 3900; };
  {
    long t2 = -1;
    try {
      while (g_now < 10 * MIN) {
        if (g_now == 30000) board.pof = true;
        lowBattLoop();
        g_now += 10;
      }
    } catch (SleepCalled& sc) { t2 = (long)g_now; g_last_reason = sc.reason; }
    check(t2 == 30000, "power-fail at 30 s: sleeps on the same loop pass", fmt("slept at %ld ms", t2));
    check(g_last_reason == SHUTDOWN_REASON_POWER_FAIL, "reason = Power Fail (0x50)", fmt("0x%02X", g_last_reason));
  }
  // 18. power-fail during a transmit and on USB still sleeps (VDD really is below 2.8 V)
  reset_state();
  board.usb = true;
  radio_driver.rx = [](unsigned long) { return false; };
  board.pof = true;
  t = run_for(1000);
  check(t == 0, "power-fail while transmitting / on USB: sleeps at once", fmt("slept at %ld ms", t));
  // 19. normal low-voltage sleep keeps reason Low Voltage
  reset_state();
  board.mv = [](unsigned long) { return 3200; };
  run_for(10 * MIN);
  check(g_last_reason == SHUTDOWN_REASON_LOW_VOLTAGE, "3-reading sleep: reason = Low Voltage (0x4C)", fmt("0x%02X", g_last_reason));
#endif

  // ---- CLI ---------------------------------------------------------------------
  char reply[400];
  auto cli = [&](const char* cmd) -> std::string {
    memset(reply, 'X', sizeof reply); reply[sizeof reply - 1] = 0;
    if (!lowBattCli(cmd, reply)) return "<not ours>";
    return reply;
  };
  auto fits = [&](const std::string& r) { return r.size() <= 158 && reply[r.size()] == 0; };

  // 20. not our commands
  reset_state();
  check(cli("get radio") == "<not ours>", "cli: 'get radio' not ours");
  check(cli("get lowbattx") == "<not ours>", "cli: 'get lowbattx' not ours");
  check(cli("set lowbatt 1") == "<not ours>", "cli: 'set lowbatt 1' not ours");
  check(cli("get lowbatt.foo").rfind("Error: use get lowbatt", 0) == 0, "cli: unknown sub gives the list", cli("get lowbatt.foo"));

  // 21. before the first reading
  run_for(10);   // the loop's first pass runs right after setup(), before any CLI command
  std::string r = cli("get lowbatt");
  check(r.find("no reading yet") != std::string::npos && fits(r), "get lowbatt before 60 s: no reading yet", r);
  r = cli("get lowbatt.history");
  check(r == "> min mV/h, now first, z=asleep: none yet", "history before any reading", r);

  // 22. after readings
  board.mv = [](unsigned long) { return 3712; };
  run_for(150 * 1000);   // checks at 60 s and 120 s
  r = cli("get lowbatt");
#if defined(NRF52_PLATFORM)
  check(r == "> 3712 mV (30s ago), low 0/3, sleep <3300, start >=3600 mV (wakes ~3780), MCU 12.3C", "get lowbatt (RAK)", r);
#else
  check(r == "> 3712 mV (30s ago), low 0/3, sleep <3300, start >=3600 mV, MCU 12.3C", "get lowbatt (Heltec)", r);
#endif
  r = cli("get lowbatt ");
  check(r.rfind("> 3712 mV", 0) == 0, "trailing space accepted");
  board.temp = -3.46f; r = cli("get lowbatt");
  check(r.find("MCU -3.5C") != std::string::npos, "negative temperature", r);
  board.temp = NAN; r = cli("get lowbatt");
  check(r.find("MCU ?") != std::string::npos, "no temperature", r);

  // 23. min / max
  reset_state();
  board.mv = [](unsigned long now) { unsigned long m = now / 60000UL; return m == 5 ? 3500 : (m == 9 ? 4100 : 3800); };
  run_for(12 * MIN + 30000);
  r = cli("get lowbatt.minmax");
  check(r == "> up 12m30s: min 3500 mV (7m30s ago), max 4100 mV (3m30s ago), 12 readings", "minmax", r);

  // 24. history: 3 h at 3900, 3800, 3700 (+ a dip to 3650 in hour 2), now 30 min into hour 3
  reset_state();
  board.mv = [](unsigned long now) {
    unsigned long m = now / 60000UL;
    if (m == 150) return 3650;
    return m < 61 ? 3900 : m < 121 ? 3800 : 3700; };
  run_for(3 * 60 * MIN + 30 * MIN);
  r = cli("get lowbatt.history");
  check(r == "> min mV/h, now first, z=asleep: 3700* 3650 3800 3900", "history 3.5 h", r);

  // 25. 30 h: only 23 full hours + current kept, reply fits
  reset_state();
  board.mv = [](unsigned long now) { return (uint16_t)(3600 + (now / 3600000UL) * 10); };
  run_for(30 * 60 * MIN + 5 * MIN);
  r = cli("get lowbatt.history");
  int nv = 0; for (char c : r) if (c == ' ') nv++;
  check(fits(r) && nv == 5 + 24, "history after 30 h: 24 values, fits 158 chars", fmt("%zu chars, %d values: %s", r.size(), nv - 5, r.c_str()));
  check(r.find("3900* 3890 3880") != std::string::npos, "  newest first", r.substr(0, 60));

  // 26. every reply fits 158 chars in the worst case
  reset_state();
  board.temp = -40.0f;
  board.mv = [](unsigned long now) { return (uint16_t)(4999 - (now / 60000UL) % 7); };
  run_for(60 * 60 * MIN);
  g_now += 49UL * 86400000UL;   // up 50 days, readings long ago
  board.low_batt_last_kind = 0x57; board.low_batt_boot_sleeps = 65535; board.low_batt_boot_brownouts = 65535;
  board.low_batt_boot_slept_secs = 4000000; board.low_batt_boot_mv = 65535;
  bool all = true; std::string worst;
  for (const char* c : {"get lowbatt", "get lowbatt.minmax", "get lowbatt.history", "get lowbatt.sleeps", "get lowbatt.zzz"}) {
    r = cli(c); if (!fits(r)) { all = false; worst = r; }
    if (r.size() > worst.size()) worst = r;
  }
  check(all, "all replies <= 158 chars at extremes", fmt("longest %zu: %s", worst.size(), worst.c_str()));

  // 27. sleeps
  reset_state();
#if defined(NRF52_PLATFORM)
  r = cli("get lowbatt.sleeps");
  check(r == "> last shutdown: Low Voltage, boot 3790 mV, power-fail warn armed, USB no", "sleeps (RAK)", r);
  board.usb = true;
  check(cli("get lowbatt").rfind("> USB power", 0) == 0, "get lowbatt on USB", cli("get lowbatt"));
  board.usb = false; board.pof_armed = false;
  check(cli("get lowbatt.sleeps").find("power-fail warn off (OTA)") != std::string::npos, "sleeps: warning not armed");
#else
  board.low_batt_last_kind = 0x57; board.low_batt_boot_slept_secs = 26100; board.low_batt_boot_sleeps = 3;
  board.low_batt_boot_brownouts = 2; board.low_batt_boot_mv = 3650;
  r = cli("get lowbatt.sleeps");
  check(r == "> last: brownout sleep, slept 7h15m, boot 3650 mV; since power-on: 3 sleeps, 2 brownouts", "sleeps (Heltec)", r);
  board.low_batt_last_kind = 0;
  r = cli("get lowbatt.sleeps");
  check(r == "> last: none, boot 3650 mV; since power-on: 3 sleeps, 2 brownouts", "sleeps (Heltec, normal start)", r);

  // 28. Heltec: history survives the sleep, slept hours shown as z
  reset_state();
  low_batt_hist_magic = 0; g_reset = ESP_RST_POWERON; board.low_batt_boot_slept_secs = 0;
  board.mv = [](unsigned long) { return 3300; };
  run_for(2 * 60 * MIN + 10 * MIN);            // 2 full hours stored at 3300, then sleeps? no: 3300 is not low
  // pretend it went to sleep now and slept 2 h, then woke at 3700
  lowBattBeforeSleep();
  reset_state();                                 // RAM cleared, RTC kept
  g_reset = ESP_RST_DEEPSLEEP; board.low_batt_boot_slept_secs = 2 * 3600;
  board.mv = [](unsigned long) { return 3700; };
  run_for(5 * MIN);
  r = cli("get lowbatt.history");
  check(r == "> min mV/h, now first, z=asleep: 3700* z z 3300 3300 3300", "history across sleep (Heltec)", r);
  reset_state(); g_reset = ESP_RST_POWERON; board.low_batt_boot_slept_secs = 0;
  run_for(5 * MIN);
  r = cli("get lowbatt.history");
  check(r == "> min mV/h, now first, z=asleep: 4000*", "power-on clears history", r);
#endif

  printf("%d passed, %d failed\n", passes, failures);
  return failures ? 1 : 0;
}
