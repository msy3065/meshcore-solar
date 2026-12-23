#include <Arduino.h>
#include <Wire.h>

#include "RAK3401Board.h"
#include "OnboardRadioSleep.h"

#ifdef NRF52_POWER_MANAGEMENT
// Static configuration for power management
// Values set in variant.h defines
const PowerMgtConfig power_config = {
  .lpcomp_ain_channel = PWRMGT_LPCOMP_AIN,
  .lpcomp_refsel = PWRMGT_LPCOMP_REFSEL,
  .voltage_bootlock = PWRMGT_VOLTAGE_BOOTLOCK
};

void RAK3401Board::initiateShutdown(uint8_t reason) {
  // Disable SKY66122 FEM (CSD+CPS LOW = shutdown, <1 uA)
  digitalWrite(SX126X_POWER_EN, LOW);

  // Disable 3V3 switched peripherals and 5V boost
  digitalWrite(PIN_3V3_EN, LOW);

  if (reason == SHUTDOWN_REASON_LOW_VOLTAGE ||
      reason == SHUTDOWN_REASON_POWER_FAIL ||   // solar-fixes
      reason == SHUTDOWN_REASON_BOOT_PROTECT) {
    configureVoltageWake(power_config.lpcomp_ain_channel, power_config.lpcomp_refsel);
  }

  enterSystemOff(reason);
}
#endif

#if defined(LOW_BATT_SLEEP) && defined(NRF52_POWER_MANAGEMENT) && defined(LOW_BATT_POFWARN)
// solar-fixes: power-fail warning. The nRF52840 comparator fires when VDD drops
// below 2.8 V (the 3.3 V regulator has dropped out: battery about 2.9 V, or a
// collapse during a 1 W transmit). The POWER interrupt belongs to the nrfx_power
// driver (TinyUSB uses it), so we register through nrfx. The handler runs in
// interrupt context: it only cuts the 1 W FEM, the biggest load, and sets a flag;
// lowBattLoop() then does the normal shutdown (radio sleep, SYSTEMOFF, LPCOMP wake).
// With the SoftDevice on (BLE OTA only) the SoftDevice owns the interrupt and this
// handler is not called.
#include <nrfx_power.h>

static volatile bool low_batt_pof_tripped = false;
static bool low_batt_pof_armed = false;

static void lowBattPofHandler(void) {
  digitalWrite(SX126X_POWER_EN, LOW);   // SKY66122 off: stop the 1 W load at once
  nrfx_power_pof_disable();             // one warning is enough
  low_batt_pof_tripped = true;
}

void RAK3401Board::lowBattPofInit() {
  static const nrfx_power_pofwarn_config_t cfg = {
    .handler = lowBattPofHandler,
    .thr = NRF_POWER_POFTHR_V28,
    .thrvddh = NRF_POWER_POFTHRVDDH_V27,   // VDDH is not used on this board
  };
  uint8_t sd_enabled = 0;
  sd_softdevice_is_enabled(&sd_enabled);
  if (sd_enabled) return;                 // SoftDevice owns POWER: not armed
  nrfx_power_pof_init(&cfg);
  nrfx_power_pof_enable(&cfg);
  low_batt_pof_armed = true;
  // The POWER_CLOCK interrupt itself is already enabled (priority 7) by
  // nrfx_power_init(), which TinyUSB calls at startup.
}

bool RAK3401Board::lowBattPofTripped() const { return low_batt_pof_tripped; }
bool RAK3401Board::lowBattPofArmed() const { return low_batt_pof_armed; }
#endif

void RAK3401Board::begin() {
  NRF52BoardDCDC::begin();
  // Voltage protection can enter SYSTEMOFF before radio_init() is reached.
  rak3401::sleepOnboardRadio();
  pinMode(PIN_VBAT_READ, INPUT);
#ifdef PIN_USER_BTN
  pinMode(PIN_USER_BTN, INPUT_PULLUP);
#endif

#ifdef PIN_USER_BTN_ANA
  pinMode(PIN_USER_BTN_ANA, INPUT_PULLUP);
#endif

#if defined(PIN_BOARD_SDA) && defined(PIN_BOARD_SCL)
  Wire.setPins(PIN_BOARD_SDA, PIN_BOARD_SCL);
#endif

  Wire.begin();

  // PIN_3V3_EN (WB_IO2, P0.34) controls the 3V3_S switched peripheral rail
  // AND the 5V boost regulator (U5) on the RAK13302 that powers the SKY66122 PA.
  // Must stay HIGH during radio operation — do not toggle for power saving.
  pinMode(PIN_3V3_EN, OUTPUT);
  digitalWrite(PIN_3V3_EN, HIGH);

  // Enable SKY66122-11 FEM on the RAK13302 module.
  // CSD and CPS are tied together on the RAK13302 PCB, routed to IO3 (P0.21).
  // HIGH = FEM active (LNA for RX, PA path available for TX).
  // TX/RX switching (CTX) is handled by SX1262 DIO2 via SetDIO2AsRfSwitchCtrl.
  pinMode(SX126X_POWER_EN, OUTPUT);
#ifdef NRF52_POWER_MANAGEMENT
  // Boot voltage protection check (may not return if voltage too low)
  // We need to call this after we configure SX126X_POWER_EN as output but before we pull high
  checkBootVoltage(&power_config);
#endif
  digitalWrite(SX126X_POWER_EN, HIGH);
  delay(1);  // SKY66122 turn-on settling time (tON = 3us typ)
}
