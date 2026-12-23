#pragma once

#include <MeshCore.h>
#include <Arduino.h>
#include <helpers/NRF52Board.h>

// built-ins
#define  PIN_VBAT_READ    5
#define  ADC_MULTIPLIER   (3 * 1.73 * 1.187 * 1000)

#define PIN_3V3_EN (34)

#if defined(LOW_BATT_SLEEP) && defined(NRF52_POWER_MANAGEMENT)
bool lowBattCli(const char* command, char* reply);   // solar-fixes: LowBattSleep.h
#endif
#define WB_IO2 PIN_3V3_EN

class RAK3401Board : public NRF52BoardDCDC {
protected:
#ifdef NRF52_POWER_MANAGEMENT
  void initiateShutdown(uint8_t reason) override;
#endif
public:
  RAK3401Board() : NRF52Board("RAK3401_OTA") {}
  void begin();

#if defined(LOW_BATT_SLEEP) && defined(NRF52_POWER_MANAGEMENT)
  // solar-fixes: runtime low-battery sleep. Display off, SX1262 to sleep, GPS off,
  // then initiateShutdown(): FEM (IO3) and PA boost/3V3_S (WB_IO2) LOW,
  // LPCOMP + VBUS wake armed, SYSTEMOFF. Does not return.
  void enterLowBattSleep(uint8_t reason = SHUTDOWN_REASON_LOW_VOLTAGE) {
    shutdownPeripherals();
    initiateShutdown(reason);
  }
#ifdef LOW_BATT_POFWARN
  // solar-fixes: power-fail warning at VDD < 2.8 V (RAK3401Board.cpp)
  void lowBattPofInit();
  bool lowBattPofTripped() const;
  bool lowBattPofArmed() const;
#endif
  // solar-fixes: read-only "get lowbatt*" CLI, defined in examples/simple_repeater/LowBattSleep.h
  bool handleCommand(const char* command, uint32_t sender_timestamp, char* reply) override {
    (void)sender_timestamp;
    return lowBattCli(command, reply);
  }
#endif

  #define BATTERY_SAMPLES 8

  uint16_t getBattMilliVolts() override {
    analogReadResolution(12);

    uint32_t raw = 0;
    for (int i = 0; i < BATTERY_SAMPLES; i++) {
      raw += analogRead(PIN_VBAT_READ);
    }
    raw = raw / BATTERY_SAMPLES;

    return (ADC_MULTIPLIER * raw) / 4096;
  }

  const char* getManufacturerName() const override {
    return "RAK 3401";
  }

  // TX/RX switching is handled by SX1262 DIO2 -> SKY66122 CTX (hardware-timed).
  // No onBeforeTransmit/onAfterTransmit overrides needed.
};
