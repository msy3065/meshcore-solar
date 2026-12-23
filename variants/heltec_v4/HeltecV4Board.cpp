#include "HeltecV4Board.h"

void HeltecV4Board::begin() {
    ESP32Board::begin();


    pinMode(PIN_ADC_CTRL, OUTPUT);
    digitalWrite(PIN_ADC_CTRL, LOW); // Initially inactive

    loRaFEMControl.init();

    periph_power.begin();
    esp_reset_reason_t reason = esp_reset_reason();
    if (reason == ESP_RST_DEEPSLEEP) {
      long wakeup_source = esp_sleep_get_ext1_wakeup_status();
      if (wakeup_source & (1 << P_LORA_DIO_1)) {  // received a LoRa packet (while in deep sleep)
        startup_reason = BD_STARTUP_RX_PACKET;
    }

      rtc_gpio_hold_dis((gpio_num_t)P_LORA_NSS);
      rtc_gpio_deinit((gpio_num_t)P_LORA_DIO_1);
    }
  }

  void HeltecV4Board::onBeforeTransmit(void) {
    digitalWrite(P_LORA_TX_LED, HIGH);   // turn TX LED on
    loRaFEMControl.setTxModeEnable();
  }

  void HeltecV4Board::onAfterTransmit(void) {
    digitalWrite(P_LORA_TX_LED, LOW);   // turn TX LED off
    loRaFEMControl.setRxModeEnable();
  }

  void HeltecV4Board::powerOff() {
    // Turn off PA
    digitalWrite(P_LORA_PA_POWER, LOW);
    rtc_gpio_hold_en((gpio_num_t)P_LORA_PA_POWER);

    ESP32Board::powerOff();
  }

  uint16_t HeltecV4Board::getBattMilliVolts()  {
    analogReadResolution(10);
    digitalWrite(PIN_ADC_CTRL, HIGH);
    delay(10);
    uint32_t raw = 0;
    for (int i = 0; i < 8; i++) {
      raw += analogRead(PIN_VBAT_READ);
    }
    raw = raw / 8;

    digitalWrite(PIN_ADC_CTRL, LOW);

    return (adc_mult * (3.3 / 1024.0) * raw) * 1000;
  }

  const char* HeltecV4Board::getManufacturerName() const {
#ifdef HELTEC_LORA_V4_TFT
    return loRaFEMControl.getFEMType() == KCT8103L_PA ? "Heltec V4.3 TFT" : "Heltec V4 TFT";
#else
    return loRaFEMControl.getFEMType() == KCT8103L_PA ? "Heltec V4.3 OLED" : "Heltec V4 OLED";
#endif
  }

  bool HeltecV4Board::setLoRaFemLnaEnabled(bool enable) {
    if (!loRaFEMControl.isLnaCanControl()) {
      return false;
    }

    loRaFEMControl.setLNAEnable(enable);
    loRaFEMControl.setRxModeEnable();
    return true;
  }

  bool HeltecV4Board::isLoRaFemLnaEnabled() const {
    return loRaFEMControl.isLNAEnabled();
  }

void HeltecV4Board::attachDynamicPrefs(KeyValueStore* prefs) {
  _prefs = prefs;

  char radio_fem_rxgain[8] = { 0 };
  _prefs->getByKey("fem_rxgain", radio_fem_rxgain, 7);  // get initial values

  setLoRaFemLnaEnabled(strcmp(radio_fem_rxgain, "1") == 0);
}

bool HeltecV4Board::handleCommand(const char* command, uint32_t sender_timestamp, char* reply) {
#ifdef LOW_BATT_SLEEP
  if (lowBattCli(command, reply)) return true;   // solar-fixes: read-only "get lowbatt*"
#endif
  if (strcmp(command, "get radio.fem.rxgain") == 0) {
    if (!loRaFEMControl.isLnaCanControl()) {
      strcpy(reply, "Error: unsupported");
    } else {
      sprintf(reply, "> %s", isLoRaFemLnaEnabled() ? "on" : "off");
    }
    return true;
  }
  if (memcmp(command, "set radio.fem.rxgain ", 21) == 0) {
    if (!loRaFEMControl.isLnaCanControl()) {
      strcpy(reply, "Error: unsupported");
    } else if (memcmp(&command[21], "on", 2) == 0) {
      if (setLoRaFemLnaEnabled(true)) {
        if (_prefs) _prefs->setByKey("fem_rxgain", "1");
        strcpy(reply, "OK - LoRa FEM RX gain on");
      } else {
        strcpy(reply, "Error: failed to apply LoRa FEM RX gain");
      }
    } else if (memcmp(&command[21], "off", 3) == 0) {
      if (setLoRaFemLnaEnabled(false)) {
        if (_prefs) _prefs->setByKey("fem_rxgain", "0");
        strcpy(reply, "OK - LoRa FEM RX gain off");
      } else {
        strcpy(reply, "Error: failed to apply LoRa FEM RX gain");
      }
    } else {
      strcpy(reply, "Error: state must be on or off");
    }
    return true;
  }

  return false; // not handled
}

#ifdef LOW_BATT_SLEEP
// ---------------------------------------------------------------------------
// solar-fixes: low-battery deep sleep for solar repeaters (build flag LOW_BATT_SLEEP).
// The ESP32-S3 cannot wake on a voltage, so it sleeps with a timer and
// lowBattBootCheck() re-checks the battery first thing in setup().
// ---------------------------------------------------------------------------
#include <SPI.h>
#include <esp_sleep.h>
#include <target.h>   // display, radio pins

#define LOW_BATT_MAGIC 0x4C424154UL   // "LBAT": set while in low-battery sleep
RTC_DATA_ATTR static uint32_t low_batt_magic = 0;
RTC_DATA_ATTR static float low_batt_adc_mult = 0;   // user's adc.multiplier, for the early check
// Brownout record. RTC memory is not cleared by a deep-sleep wake; whether it survives
// the S3's hardware brownout reset is not verified, so it is guarded by its own magic.
#define LOW_BATT_STATS_MAGIC 0x4C425354UL   // "LBST"
RTC_DATA_ATTR static uint32_t low_batt_stats_magic = 0;
RTC_DATA_ATTR static uint16_t low_batt_brownouts = 0;   // brownout resets since power-on
RTC_DATA_ATTR static uint8_t low_batt_sleep_kind = 0;   // why the current sleep began
RTC_DATA_ATTR static uint16_t low_batt_sleeps = 0;      // low-battery / brownout sleeps since power-on
RTC_DATA_ATTR static uint16_t low_batt_wakes = 0;       // timer wakes in the current sleep

// Park the pins that would otherwise draw current in deep sleep (research-heltec-v4-sleep.md §2):
//  GPIO7  VFEM_Ctrl: R41 pulls the FEM LDO enable HIGH, so it must be held LOW.
//  GPIO2  FEM CSD: held LOW (chip disabled).
//  GPIO37 ADC_Ctrl: no pull-down on V4.2, held LOW (battery divider off).
//         Not an RTC pad: gpio_hold_en + gpio_deep_sleep_hold_en, which holds ALL digital
//         pads in their current state, so GPIO36 (Vext_Ctrl) is first made an input
//         and R8 keeps Vext off.
static void lowBattParkPins() {
  rtc_gpio_hold_dis((gpio_num_t)P_LORA_PA_POWER);
  pinMode(P_LORA_PA_POWER, OUTPUT);
  digitalWrite(P_LORA_PA_POWER, LOW);
  rtc_gpio_hold_en((gpio_num_t)P_LORA_PA_POWER);

  rtc_gpio_hold_dis((gpio_num_t)P_LORA_GC1109_PA_EN);   // = P_LORA_KCT8103L_PA_CSD (GPIO2)
  pinMode(P_LORA_GC1109_PA_EN, OUTPUT);
  digitalWrite(P_LORA_GC1109_PA_EN, LOW);
  rtc_gpio_hold_en((gpio_num_t)P_LORA_GC1109_PA_EN);

  gpio_hold_dis((gpio_num_t)PIN_ADC_CTRL);
  pinMode(PIN_ADC_CTRL, OUTPUT);
  digitalWrite(PIN_ADC_CTRL, LOW);
  gpio_hold_en((gpio_num_t)PIN_ADC_CTRL);

  pinMode(PIN_VEXT_EN, INPUT);
  gpio_deep_sleep_hold_en();
}

// Put an SX1262 that was never initialised (cold boot) into sleep with a raw
// SetSleep command, so it does not sit in STDBY_RC (~0.6 mA) while we sleep.
static void lowBattRadioSleepRaw() {
  rtc_gpio_hold_dis((gpio_num_t)P_LORA_NSS);
  pinMode(P_LORA_NSS, OUTPUT);
  digitalWrite(P_LORA_NSS, HIGH);
  pinMode(P_LORA_BUSY, INPUT);
  SPI.begin(P_LORA_SCLK, P_LORA_MISO, P_LORA_MOSI);
  uint32_t start = millis();
  while (digitalRead(P_LORA_BUSY) == HIGH && millis() - start < 20) { }
  SPI.beginTransaction(SPISettings(2000000, MSBFIRST, SPI_MODE0));
  digitalWrite(P_LORA_NSS, LOW);
  SPI.transfer(0x84);   // SetSleep
  SPI.transfer(0x00);   // cold start, no RTC wake
  digitalWrite(P_LORA_NSS, HIGH);
  SPI.endTransaction();
  SPI.end();
  pinMode(P_LORA_NSS, OUTPUT);
  digitalWrite(P_LORA_NSS, HIGH);
  rtc_gpio_hold_en((gpio_num_t)P_LORA_NSS);   // NSS must stay HIGH while the radio sleeps
}

void HeltecV4Board::lowBattBootCheck(uint16_t resume_mv, uint32_t wake_secs, uint16_t min_valid_mv) {
  esp_reset_reason_t rst = esp_reset_reason();
  bool from_low_batt_sleep = (rst == ESP_RST_DEEPSLEEP && low_batt_magic == LOW_BATT_MAGIC);
  bool brownout = (rst == ESP_RST_BROWNOUT);

  if (low_batt_stats_magic != LOW_BATT_STATS_MAGIC || rst == ESP_RST_POWERON) {
    low_batt_stats_magic = LOW_BATT_STATS_MAGIC;   // first start, or RTC memory lost
    low_batt_brownouts = 0;
    low_batt_sleep_kind = 0;
    low_batt_sleeps = 0;
    low_batt_wakes = 0;
  }
  if (from_low_batt_sleep && low_batt_wakes < 0xFFFF) low_batt_wakes++;
  if (brownout && low_batt_brownouts < 0xFFFF) low_batt_brownouts++;

  // Read the battery. ADC_Ctrl may still be held LOW from the last sleep.
  gpio_hold_dis((gpio_num_t)PIN_ADC_CTRL);
  pinMode(PIN_ADC_CTRL, OUTPUT);
  pinMode(PIN_VBAT_READ, INPUT);
  if (from_low_batt_sleep && low_batt_adc_mult > 0.0f && low_batt_adc_mult <= 10.0f) {
    adc_mult = low_batt_adc_mult;   // prefs are not loaded yet; use the value saved before sleeping
  }
  uint16_t mv = getBattMilliVolts();
  adc_mult = ADC_MULTIPLIER;        // MyMesh::begin() applies the user's value later

  // After a brownout reset, sleep even if the battery reads fine at rest: a pack that
  // collapses under the transmit load would otherwise loop boot -> TX -> brownout.
  if (brownout || (mv >= min_valid_mv && mv < resume_mv)) {
    // still low: straight back to sleep, without starting radio, display or mesh
    if (!from_low_batt_sleep) {
      lowBattRadioSleepRaw();       // cold boot / brownout: radio state unknown, put it to sleep
      low_batt_adc_mult = 0;        // unknown until the firmware has run once
      low_batt_sleep_kind = brownout ? LOW_BATT_KIND_BROWNOUT : LOW_BATT_KIND_LOW;
      if (low_batt_sleeps < 0xFFFF) low_batt_sleeps++;
      low_batt_wakes = 0;
    }
    // else: radio is still asleep from the last sleep, NSS still held HIGH
    low_batt_magic = LOW_BATT_MAGIC;
    lowBattParkPins();
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_sleep_enable_timer_wakeup((uint64_t)wake_secs * 1000000ULL);
    esp_deep_sleep_start();         // does not return
  }

  // battery OK (or no plausible reading, e.g. USB only): boot normally
  low_batt_last_kind = from_low_batt_sleep ? low_batt_sleep_kind : 0;   // for get pwrmgt.bootreason
  low_batt_boot_brownouts = low_batt_brownouts;
  low_batt_boot_sleeps = low_batt_sleeps;
  low_batt_boot_mv = mv;
  low_batt_boot_slept_secs = from_low_batt_sleep ? (uint32_t)low_batt_wakes * wake_secs : 0;
  low_batt_magic = 0;
  gpio_deep_sleep_hold_dis();
  digitalWrite(PIN_ADC_CTRL, LOW);
  // GPIO7/GPIO2/GPIO5 holds are released by LoRaFEMControl::init(), NSS by begin().
}

void HeltecV4Board::enterLowBattSleep(uint32_t wake_secs) {
  low_batt_magic = LOW_BATT_MAGIC;
  low_batt_sleep_kind = LOW_BATT_KIND_LOW;
  if (low_batt_sleeps < 0xFFFF) low_batt_sleeps++;
  low_batt_wakes = 0;
  low_batt_adc_mult = adc_mult;
#ifdef DISPLAY_CLASS
  display.turnOff();                // releases Vext before GPIO36 is made an input
#endif
  digitalWrite(P_LORA_TX_LED, LOW);
  lowBattParkPins();
  // display off, SX1262 sleep + NSS held HIGH, GPS off, timer wake, deep sleep
  enterDeepSleep(wake_secs);
}

const char* HeltecV4Board::getShutdownReasonString(uint8_t reason) {
  static char buf[64];
  const char* what = reason == LOW_BATT_KIND_LOW      ? "Low-battery sleep"
                   : reason == LOW_BATT_KIND_BROWNOUT ? "Brownout sleep"
                   : "None";
  snprintf(buf, sizeof(buf), "%s (brownouts since power-on: %u)", what, (unsigned)low_batt_boot_brownouts);
  return buf;
}
#endif
