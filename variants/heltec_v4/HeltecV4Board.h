#pragma once

#include <Arduino.h>
#include <helpers/RefCountedDigitalPin.h>
#include <helpers/ESP32Board.h>
#include "LoRaFEMControl.h"

#ifndef ADC_MULTIPLIER
  #define ADC_MULTIPLIER 5.42
#endif

#ifdef LOW_BATT_SLEEP
bool lowBattCli(const char* command, char* reply);   // solar-fixes: examples/simple_repeater/LowBattSleep.h
#endif

class HeltecV4Board : public ESP32Board {
  KeyValueStore* _prefs = NULL;

  bool setLoRaFemLnaEnabled(bool enable);
  bool isLoRaFemLnaEnabled() const;

protected:
  float adc_mult = ADC_MULTIPLIER;

public:
  RefCountedDigitalPin periph_power;
  LoRaFEMControl loRaFEMControl;
  HeltecV4Board() : periph_power(PIN_VEXT_EN,PIN_VEXT_EN_ACTIVE) { }

  void begin();
  void attachDynamicPrefs(KeyValueStore* prefs);
  bool handleCommand(const char* command, uint32_t sender_timestamp, char* reply) override;

  void onBeforeTransmit(void) override;
  void onAfterTransmit(void) override;
  void powerOff() override;
  uint16_t getBattMilliVolts() override;
  bool setAdcMultiplier(float multiplier) override {
    if (multiplier == 0.0f) {
      adc_mult = ADC_MULTIPLIER;
    } else {
      adc_mult = multiplier;
    }
    return true;
  }
  float getAdcMultiplier() const override { return adc_mult; }
  const char* getManufacturerName() const override;

#ifdef LOW_BATT_SLEEP
  // solar-fixes: low-battery deep sleep with timer wake (see examples/simple_repeater/LowBattSleep.h)
  void lowBattBootCheck(uint16_t resume_mv, uint32_t wake_secs, uint16_t min_valid_mv);
  void enterLowBattSleep(uint32_t wake_secs);
  // why the board last slept, for get pwrmgt.bootreason (set by lowBattBootCheck)
  #define LOW_BATT_KIND_LOW      0x4C   // 'L'
  #define LOW_BATT_KIND_BROWNOUT 0x57   // 'W'
  uint8_t low_batt_last_kind = 0;
  uint16_t low_batt_boot_brownouts = 0;
  uint16_t low_batt_boot_sleeps = 0;     // low-battery / brownout sleeps since power-on
  uint16_t low_batt_boot_mv = 0;         // battery at this start (boot check)
  uint32_t low_batt_boot_slept_secs = 0; // time in the sleep that ended with this start
  uint8_t getShutdownReason() const override { return low_batt_last_kind; }
  const char* getShutdownReasonString(uint8_t reason) override;
#endif
};
