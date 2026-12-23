// Host test of the Heltec V4 low-battery / brownout code: the `#ifdef LOW_BATT_SLEEP` block
// of variants/heltec_v4/HeltecV4Board.cpp, cut out unchanged by run.sh into
// build/heltec_block.inc, compiled against fake ESP32 pins, SPI, reset reason and sleep.
// "RTC memory" = the block's static variables, which keep their values between calls,
// like RTC memory across deep sleep.
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <map>
#include <string>
#include <vector>

// ---- fake ESP32 / Arduino ------------------------------------------------------
#define RTC_DATA_ATTR
#define LOW_BATT_SLEEP 1
#define ADC_MULTIPLIER 5.42f
enum { LOW = 0, HIGH = 1, INPUT = 0x01, OUTPUT = 0x03, MSBFIRST = 1, SPI_MODE0 = 0 };
// Heltec V4 pins (variants/heltec_v4/platformio.ini)
#define P_LORA_PA_POWER 7
#define P_LORA_GC1109_PA_EN 2
#define PIN_ADC_CTRL 37
#define PIN_VBAT_READ 1
#define PIN_VEXT_EN 36
#define P_LORA_NSS 8
#define P_LORA_BUSY 13
#define P_LORA_SCLK 9
#define P_LORA_MISO 11
#define P_LORA_MOSI 10
#define P_LORA_TX_LED 35

typedef int gpio_num_t;
struct Pin { int mode = -1; int level = -1; bool rtc_hold = false; bool hold = false; };
static std::map<int, Pin> pins;
static bool deep_sleep_hold = false;
static std::vector<uint8_t> spi_bytes;
static uint64_t timer_us = 0;
static unsigned long fake_ms = 0;

static void pinMode(int p, int m) { pins[p].mode = m; }
static void digitalWrite(int p, int v) { pins[p].level = v; }
static int digitalRead(int p) { return p == P_LORA_BUSY ? LOW : pins[p].level; }
static unsigned long millis() { return fake_ms++; }
static void rtc_gpio_hold_en(gpio_num_t p) { pins[p].rtc_hold = true; }
static void rtc_gpio_hold_dis(gpio_num_t p) { pins[p].rtc_hold = false; }
static void gpio_hold_en(gpio_num_t p) { pins[p].hold = true; }
static void gpio_hold_dis(gpio_num_t p) { pins[p].hold = false; }
static void gpio_deep_sleep_hold_en() { deep_sleep_hold = true; }
static void gpio_deep_sleep_hold_dis() { deep_sleep_hold = false; }

struct SPISettings { SPISettings(uint32_t, int, int) {} };
struct SPIMock {
  void begin(int, int, int) {}
  void end() {}
  void beginTransaction(SPISettings) {}
  void endTransaction() {}
  uint8_t transfer(uint8_t b) { if (pins[P_LORA_NSS].level == LOW) spi_bytes.push_back(b); return 0; }
} SPI;

typedef enum { ESP_RST_UNKNOWN, ESP_RST_POWERON, ESP_RST_EXT, ESP_RST_SW, ESP_RST_PANIC, ESP_RST_INT_WDT,
               ESP_RST_TASK_WDT, ESP_RST_WDT, ESP_RST_DEEPSLEEP, ESP_RST_BROWNOUT, ESP_RST_SDIO } esp_reset_reason_t;
static esp_reset_reason_t g_reset = ESP_RST_POWERON;
static esp_reset_reason_t esp_reset_reason() { return g_reset; }
#define ESP_SLEEP_WAKEUP_ALL 0
static void esp_sleep_disable_wakeup_source(int) {}
static void esp_sleep_enable_timer_wakeup(uint64_t us) { timer_us = us; }
struct DeepSleep { int how; };   // thrown: deep sleep does not return
static void esp_deep_sleep_start() { throw DeepSleep{1}; }

// the parts of HeltecV4Board the block uses
class HeltecV4Board {
public:
  float adc_mult = ADC_MULTIPLIER;
  uint16_t batt_mv = 4000;
  float mult_seen = 0;
  uint32_t deep_sleep_secs = 0;
  uint16_t getBattMilliVolts() { mult_seen = adc_mult; return batt_mv; }
  void enterDeepSleep(uint32_t secs) { deep_sleep_secs = secs; throw DeepSleep{2}; }
  #define LOW_BATT_KIND_LOW      0x4C
  #define LOW_BATT_KIND_BROWNOUT 0x57
  uint8_t low_batt_last_kind = 0;
  uint16_t low_batt_boot_brownouts = 0;
  uint16_t low_batt_boot_sleeps = 0, low_batt_boot_mv = 0;
  uint32_t low_batt_boot_slept_secs = 0;
  uint8_t getShutdownReason() const { return low_batt_last_kind; }
  void lowBattBootCheck(uint16_t resume_mv, uint32_t wake_secs, uint16_t min_valid_mv);
  void enterLowBattSleep(uint32_t wake_secs);
  const char* getShutdownReasonString(uint8_t reason);
};

#include "build/heltec_block.inc"

// ---- harness -----------------------------------------------------------------
static int passes = 0, failures = 0;
static void check(bool ok, const std::string& name, const std::string& detail = "") {
  printf("  %s  %s%s%s\n", ok ? "PASS" : "FAIL", name.c_str(), detail.empty() ? "" : "  -- ", detail.c_str());
  ok ? passes++ : failures++;
}
static std::string fmt(const char* f, ...) {
  char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); return b;
}

static HeltecV4Board* board;
// one boot: returns true if it went back to sleep
static bool boot(esp_reset_reason_t why, uint16_t mv) {
  delete board; board = new HeltecV4Board();   // RAM is fresh on every boot, RTC statics are not
  g_reset = why; board->batt_mv = mv;
  spi_bytes.clear(); timer_us = 0; deep_sleep_hold = false;
  try { board->lowBattBootCheck(3600, 900, 2500); }
  catch (DeepSleep&) { return true; }
  return false;
}
static bool radio_sleep_cmd() { return spi_bytes.size() == 2 && spi_bytes[0] == 0x84 && spi_bytes[1] == 0x00; }
static bool pins_parked() {
  return pins[7].level == LOW && pins[7].rtc_hold && pins[2].level == LOW && pins[2].rtc_hold &&
         pins[37].level == LOW && pins[37].hold && pins[36].mode == INPUT && deep_sleep_hold;
}
static std::string reason() { return board->getShutdownReasonString(board->getShutdownReason()); }

int main() {
  printf("Heltec V4 boot check / brownout host test\n");

  // A. cold start, good battery: boots, nothing parked
  check(!boot(ESP_RST_POWERON, 3900), "power-on at 3.9 V: boots");
  check(spi_bytes.empty() && !deep_sleep_hold, "  radio and pins untouched");
  check(reason() == "None (brownouts since power-on: 0)", "  reason", reason());

  // B. cold start, low battery: raw radio sleep, pins parked, 900 s timer
  check(boot(ESP_RST_POWERON, 3400), "power-on at 3.4 V: back to sleep");
  check(radio_sleep_cmd(), "  SX1262 SetSleep (0x84 0x00) sent", fmt("%zu SPI bytes", spi_bytes.size()));
  check(pins_parked(), "  GPIO7/2/37 LOW + held, GPIO36 input, deep-sleep hold on");
  check(pins[8].level == HIGH && pins[8].rtc_hold, "  NSS held HIGH");
  check(timer_us == 900ULL * 1000000ULL, "  timer wake 900 s", fmt("%llu us", (unsigned long long)timer_us));

  // C. timer wake, still 3.5 V: sleeps again, no second SPI command
  check(boot(ESP_RST_DEEPSLEEP, 3500), "wake at 3.5 V: back to sleep");
  check(spi_bytes.empty(), "  radio already asleep: no SPI");

  // D. wake at 3.7 V: boots, reason = low-battery sleep
  check(!boot(ESP_RST_DEEPSLEEP, 3700), "wake at 3.7 V: boots");
  check(reason() == "Low-battery sleep (brownouts since power-on: 0)", "  reason", reason());
  check(!deep_sleep_hold && pins[37].hold == false, "  holds released");

  // E. brownout reset with the battery reading fine at rest: sleeps anyway
  check(boot(ESP_RST_BROWNOUT, 3900), "brownout reset at 3.9 V: sleeps (breaks the loop)");
  check(radio_sleep_cmd(), "  radio put to sleep (state unknown after brownout)");
  check(pins_parked() && timer_us == 900ULL * 1000000ULL, "  pins parked, 900 s timer");

  // F. wake after the brownout sleep, battery fine: boots, reason = brownout sleep, count 1
  check(!boot(ESP_RST_DEEPSLEEP, 3900), "wake after brownout sleep at 3.9 V: boots");
  check(reason() == "Brownout sleep (brownouts since power-on: 1)", "  reason", reason());

  // G. brownout, wake still low (3.5 V), then recovered: kind stays brownout, count 2
  check(boot(ESP_RST_BROWNOUT, 3700), "2nd brownout: sleeps");
  check(boot(ESP_RST_DEEPSLEEP, 3500), "  wake at 3.5 V: sleeps again");
  check(!boot(ESP_RST_DEEPSLEEP, 3650), "  wake at 3.65 V: boots");
  check(reason() == "Brownout sleep (brownouts since power-on: 2)", "  reason", reason());

  // H. a normal boot after that (watchdog, crash): reason None, count kept
  check(!boot(ESP_RST_TASK_WDT, 3900), "watchdog reset at 3.9 V: boots");
  check(reason() == "None (brownouts since power-on: 2)", "  reason", reason());

  // I. power-on clears the count
  check(!boot(ESP_RST_POWERON, 3900), "power-on: boots");
  check(reason() == "None (brownouts since power-on: 0)", "  count cleared", reason());

  // J. brownout with no plausible battery reading (e.g. USB only, 0 mV): still sleeps once
  check(boot(ESP_RST_BROWNOUT, 0), "brownout with 0 mV reading: sleeps 15 min");
  check(!boot(ESP_RST_DEEPSLEEP, 0), "  wake with 0 mV (no battery): boots (reading ignored)");

  // K. RTC memory lost (garbage magic) on a brownout: count starts again at 1
  low_batt_stats_magic = 0xDEADBEEF; low_batt_brownouts = 999;
  boot(ESP_RST_BROWNOUT, 3900);
  boot(ESP_RST_DEEPSLEEP, 3900);
  check(reason() == "Brownout sleep (brownouts since power-on: 1)", "garbage RTC memory: count restarts at 1", reason());

  // L. runtime low-battery sleep: kind low, magic set, user adc multiplier kept for the wake check
  boot(ESP_RST_POWERON, 3900);
  board->adc_mult = 5.80f;
  try { board->enterLowBattSleep(900); } catch (DeepSleep&) {}
  check(board->deep_sleep_secs == 900 && pins_parked(), "runtime sleep: pins parked, enterDeepSleep(900)");
  boot(ESP_RST_DEEPSLEEP, 3700);
  check(board->mult_seen == 5.80f, "  wake check used the saved adc.multiplier", fmt("%.2f", board->mult_seen));
  check(board->adc_mult == ADC_MULTIPLIER, "  then reset to the default for MyMesh::begin()");
  check(reason() == "Low-battery sleep (brownouts since power-on: 0)", "  reason", reason());

  // M. deep-sleep wake without our magic (e.g. a user powerOff()), low battery: treated as cold
  low_batt_magic = 0;
  check(boot(ESP_RST_DEEPSLEEP, 3400), "foreign deep-sleep wake at 3.4 V: sleeps");
  check(radio_sleep_cmd(), "  radio put to sleep (not ours, state unknown)");

  // N. thresholds: 3599 sleeps, 3600 boots, 2499 (implausible) boots
  check(boot(ESP_RST_POWERON, 3599), "3599 mV: sleeps");
  check(!boot(ESP_RST_POWERON, 3600), "3600 mV: boots");
  check(!boot(ESP_RST_POWERON, 2499), "2499 mV (below the valid floor): boots");

  // O. sleep counters for get lowbatt.sleeps
  boot(ESP_RST_POWERON, 3900);
  check(board->low_batt_boot_sleeps == 0 && board->low_batt_boot_slept_secs == 0 && board->low_batt_boot_mv == 3900,
        "power-on: 0 sleeps, 0 s slept, boot mV recorded");
  boot(ESP_RST_POWERON, 3400);                   // sleep 1 starts
  boot(ESP_RST_DEEPSLEEP, 3500);                 // wake 1, still low
  boot(ESP_RST_DEEPSLEEP, 3550);                 // wake 2, still low
  boot(ESP_RST_DEEPSLEEP, 3700);                 // wake 3: boots
  check(board->low_batt_boot_sleeps == 1 && board->low_batt_boot_slept_secs == 3 * 900,
        "1 sleep, 3 timer wakes = 45 min slept", fmt("%u sleeps, %u s", board->low_batt_boot_sleeps, board->low_batt_boot_slept_secs));
  boot(ESP_RST_BROWNOUT, 3900);                  // sleep 2 (brownout)
  boot(ESP_RST_DEEPSLEEP, 3900);
  check(board->low_batt_boot_sleeps == 2 && board->low_batt_boot_slept_secs == 900, "brownout sleep: 2 sleeps, 15 min slept",
        fmt("%u sleeps, %u s", board->low_batt_boot_sleeps, board->low_batt_boot_slept_secs));
  try { board->enterLowBattSleep(900); } catch (DeepSleep&) {}   // sleep 3 (runtime)
  boot(ESP_RST_DEEPSLEEP, 3800);
  check(board->low_batt_boot_sleeps == 3 && board->low_batt_boot_slept_secs == 900, "runtime sleep counted: 3 sleeps");
  boot(ESP_RST_SW, 3800);
  check(board->low_batt_boot_sleeps == 3 && board->low_batt_boot_slept_secs == 0, "software reset: count kept, 0 s slept");

  printf("%d passed, %d failed\n", passes, failures);
  delete board;
  return failures ? 1 : 0;
}
