# solar-fixes patches

Branch `solar-fixes` of this fork, on top of the upstream tag `repeater-v1.19.0` (a292187).
Scope: the battery fix only. No TX power or other setting changes. Untested on real hardware.

Each patch is behind build flags in the variant's `platformio.ini`, and only the
`RAK_3401_repeater` and `heltec_v4_repeater` envs set them. Every other env builds as upstream.

| # | Commit title | Boards |
|---|---|---|
| 1 | rak3401 repeater: enable nRF52 boot-voltage protection | RAK |
| 2 | repeater: runtime low-battery sleep (LOW_BATT_SLEEP), RAK3401 SYSTEMOFF path | both (code), RAK (enabled) |
| 3 | heltec_v4 repeater: low-battery deep sleep with 15 min timer wake | Heltec |

## Thresholds (build flags, defaults in `examples/simple_repeater/LowBattSleep.h`)

| Flag | Default | Meaning |
|---|---|---|
| `LOW_BATT_SLEEP` | unset | turns on patches 2 and 3 |
| `LOW_BATT_SLEEP_MV` | 3300 | sleep after `LOW_BATT_LOW_COUNT` readings in a row below this |
| `LOW_BATT_RESUME_MV` | 3600 | Heltec: start again at or above this |
| `PWRMGT_VOLTAGE_BOOTLOCK` | 3300 upstream, **3600** in our RAK env | RAK: the resume voltage (boot lock) |
| `PWRMGT_LPCOMP_REFSEL` | 4 upstream, **13** in our RAK env | RAK: LPCOMP wake reference (see below) |
| `LOW_BATT_CHECK_SECS` | 60 | runtime check interval |
| `LOW_BATT_LOW_COUNT` | 3 | consecutive low readings before sleeping |
| `LOW_BATT_WAKE_SECS` | 900 | Heltec: timer wake to re-check (15 min) |
| `LOW_BATT_MIN_VALID_MV` / `LOW_BATT_MAX_VALID_MV` | 2500 / 5000 (RAK env: 1800 / 5000) | readings outside are ignored (no battery, bad read) |

No CLI get/set for the thresholds (left out on purpose, scope). To change them, edit the env and rebuild.

The voltages are what the firmware *reads*, so they are only as good as the ADC calibration.
The boot-time checks (RAK boot lock, Heltec early check after a cold boot) use the compiled
`ADC_MULTIPLIER`, not a value set with `set adc.multiplier`. The Heltec keeps the user's
multiplier in RTC memory across its own low-battery sleeps. Reports say the Heltec
default (5.42) may read ~10 % high. Compare with a multimeter on the bench.

---

## 1. RAK3401: boot-voltage protection

**Why.** Upstream switched `NRF52_POWER_MANAGEMENT` off for all nRF52 boards in v1.18.0
(PR #2377, the fixed 3.3 V broke LiFePO4/LTO). Without it a RAK that resets at low voltage boots
straight into full operation and browns out again on the first 1 W TX. This fork is for Li-ion
(18650) packs, where the upstream reason doesn't apply.

**What.** `RAK_3401_repeater` gets `-D NRF52_POWER_MANAGEMENT -D PWRMGT_VOLTAGE_BOOTLOCK=3600
-D PWRMGT_LPCOMP_REFSEL=13`. At boot, `checkBootVoltage()` (existing code) reads the battery
and, if it is 1000–3599 mV and there is no USB VBUS, calls `initiateShutdown(BOOT_PROTECT)`:
FEM (IO3) and WB_IO2 (3V3_S + RAK13302 5 V boost) LOW, LPCOMP + VBUS wake, SYSTEMOFF.
`get pwrmgt.support|bootreason|bootmv` work again.

**LPCOMP wake voltage.** LPCOMP compares AIN3 (battery through the RAK19007 1 M / 1.5 M divider,
ratio 0.6) with a fraction of VDD. Assuming VDD = 3.3 V:

| REFSEL | Fraction | Wake at battery |
|---|---|---|
| 4 (upstream) | 5/8 | 3.44 V |
| **13 (ours)** | **11/16** | **3.78 V** (≈3.67–3.90 V for VDD 3.2–3.4 V) |
| 5 | 6/8 | 4.13 V (too close to full) |

3.60 V itself is not available (steps are 1/16 VDD ≈ 0.34 V of battery). We pick 11/16 because
the wake **must be above the boot lock**: LPCOMP only wakes on an upward crossing
(`ANADETECT = Up`). With 5/8 a board that boot-locked between 3.44 and 3.60 V would already be
above the reference and would never wake (until USB power). With 11/16 the board wakes at ~3.78 V,
then the 3.60 V boot lock passes. Fractions below 0.6 (e.g. 9/16) must never be used: when the
3.3 V regulator drops out VDD follows the battery, AIN3 > reference and it would wake at once.
Not measured: the real VDD of the RAK19007/RAK3401 and the exact wake voltage (bench test).

**Files.** `variants/rak3401/platformio.ini` (env flags), `variants/rak3401/variant.h`
(`PWRMGT_VOLTAGE_BOOTLOCK` and `PWRMGT_LPCOMP_REFSEL` wrapped in `#ifndef`).

**Turn off.** Delete the three `-D` lines in the env.

**When rebasing.** Check whether upstream re-enabled power management for rak3401 itself,
renamed `PWRMGT_*`, or changed `checkBootVoltage()/initiateShutdown()` in
`src/helpers/NRF52Board.cpp` and `variants/rak3401/RAK3401Board.cpp` (we rely on them unchanged).
Upstream PR #2088 (configurable chemistry) would replace this patch if it is merged.

## 2. Runtime low-battery sleep (both boards; RAK path)

**Why.** Upstream has no runtime cut-off (Phase 2 of nrf52_power_management is "planned"). The
repeater runs the pack down until it browns out and hangs (#3883).

**What.** `examples/simple_repeater/LowBattSleep.h` (new), called from `loop()` in `main.cpp`:
- every 60 s: skip if the radio is not in RX or was not in RX in the last 2 s (TX sag);
  skip on USB/VBUS power (`isExternalPowered()`, nRF only);
- average 4 × `getBattMilliVolts()` (each already 8 samples), abandon if a TX starts;
- ignore readings outside 2500–5000 mV (RAK: 1800–5000, set in its env since 73311a10: the nRF52840 runs down to ~1.8 V);
- 3 readings in a row below 3300 mV → `board.enterLowBattSleep()`.

RAK: `RAK3401Board::enterLowBattSleep()` (header, inline) = `shutdownPeripherals()` (display off,
SX1262 reset + sleep, GPS off) + `initiateShutdown(SHUTDOWN_REASON_LOW_VOLTAGE)` (FEM and WB_IO2 LOW,
LPCOMP + VBUS wake, SYSTEMOFF). The reason is stored by the existing code in GPREGRET2 and shows
as "Low Voltage" in `get pwrmgt.bootreason` after the wake; no new logging code.

**Files.** `examples/simple_repeater/LowBattSleep.h` (new), `examples/simple_repeater/main.cpp`
(include + `lowBattLoop()` in loop + Heltec early check in setup, all `#ifdef LOW_BATT_SLEEP`),
`variants/rak3401/RAK3401Board.h`, `variants/rak3401/platformio.ini`.

**Turn off.** Remove `-D LOW_BATT_SLEEP=1` from the env.

**When rebasing.** `main.cpp` changes often upstream: re-check the three hook points (include
after `MyMesh.h`, first line of `setup()`, after `rtc_clock.tick()` in `loop()`). Check that
`radio_driver.isInRecvMode()`, `board.isExternalPowered()`, `NRF52Board::shutdownPeripherals()`
and `initiateShutdown()` still exist with the same meaning. If upstream adds its own runtime
cut-off, drop this patch rather than run both.

## 3. Heltec V4: low-battery deep sleep with timer wake

**Why.** The ESP32-S3 can't wake on a voltage, so it sleeps with a timer and checks on each wake.
`ESP32Board::enterDeepSleep()` does not hold GPIO7, and R41 then turns the FEM LDO on during sleep
(Heltec V4.2 schematic).

**What.** `HeltecV4Board::enterLowBattSleep(900)`: display off; GPIO7 (VFEM_Ctrl) and GPIO2 (FEM CSD)
LOW + `rtc_gpio_hold_en`; GPIO37 (ADC_Ctrl, not an RTC pad) LOW + `gpio_hold_en` +
`gpio_deep_sleep_hold_en()` — that last call holds **all** digital pads in their current state,
so GPIO36 (Vext_Ctrl) is set to input first and R8 keeps Vext off; then `enterDeepSleep(900)`
(SX1262 sleep, NSS held HIGH, GPS off, timer wake).
`HeltecV4Board::lowBattBootCheck()` runs as the first line of `setup()` (before `Serial.begin`,
the 1 s delay, radio, display, filesystem): releases the GPIO37 hold, reads the battery, and if it
is 2500–3599 mV goes straight back to deep sleep (pins parked again; on a cold boot it first sends
a raw SX1262 SetSleep over SPI, since the radio was never initialised). Otherwise it clears the
marker and `gpio_deep_sleep_hold_dis()`, and boot continues; `LoRaFEMControl::init()` releases
the GPIO7/2 holds and `begin()` the NSS hold, as upstream. Wake reason: the existing
`esp_reset_reason()` ("Wake from deep sleep"); no new logging code.

**Files.** `variants/heltec_v4/HeltecV4Board.cpp`, `HeltecV4Board.h`, `platformio.ini`.

**Turn off.** Remove `-D LOW_BATT_SLEEP=1` (and the other `LOW_BATT_*` lines) from `heltec_v4_repeater`.

**When rebasing.** Check `HeltecV4Board::begin()` and `LoRaFEMControl::init()` still release the
GPIO7/GPIO2/NSS holds on a deep-sleep wake; that the pin names (`P_LORA_PA_POWER`,
`P_LORA_GC1109_PA_EN`, `PIN_ADC_CTRL`, `PIN_VEXT_EN`) and `getBattMilliVolts()` are unchanged;
that `ESP32Board::enterDeepSleep(secs)` still sleeps the radio and holds NSS; and the ESP-IDF
version (written against Arduino-ESP32 2.0.17 / IDF 4.4, where `gpio_deep_sleep_hold_en`
holds all digital pads).

## 4. Brownout handling (commit 39e09e78)

**RAK3401 power-fail warning** (`-D LOW_BATT_POFWARN=1` in `RAK_3401_repeater`).
`RAK3401Board::lowBattPofInit()` (RAK3401Board.cpp), called on the first `lowBattLoop()` pass,
arms the nRF52840 power-fail comparator at VDD < 2.8 V through `nrfx_power_pof_init/enable`.
The POWER interrupt belongs to nrfx_power (TinyUSB calls `nrfx_power_init`, which enables it at
priority 7), so we register a handler there instead of defining `POWER_CLOCK_IRQHandler`. The
handler only does `digitalWrite(SX126X_POWER_EN, LOW)` (FEM off), disables the warning and sets
a flag; the next `lowBattLoop()` pass calls `enterLowBattSleep(SHUTDOWN_REASON_POWER_FAIL)`.
New reason `SHUTDOWN_REASON_POWER_FAIL` 0x50 'P' (NRF52Board.h/.cpp, "Power Fail"); it also
arms the LPCOMP wake in `RAK3401Board::initiateShutdown()`. Not armed while the SoftDevice is
on (BLE OTA). VDD is regulated at 3.3 V, so this fires only at a battery of about 2.9 V or in
a sudden collapse: a last resort behind the 3.3 V check.

**Heltec V4 brownout sleep.** In `lowBattBootCheck()`: `esp_reset_reason() == ESP_RST_BROWNOUT`
sleeps (timer wake, raw radio sleep, pins parked) even when the battery reads fine at rest.
The Arduino-ESP32 2.0.17 S3 build has the brownout detector on at level 7 and resets in
hardware (no ISR in libesp_system). Brownouts since power-on are counted in RTC memory with
their own magic (`low_batt_stats_magic`), cleared on `ESP_RST_POWERON`. Whether RTC memory
survives the hardware brownout reset is not verified: if it does not, the count stays at 1.

**Record.** Heltec overrides `getShutdownReason()/getShutdownReasonString()`, so
`get pwrmgt.bootreason` shows e.g. `Shutdown: Brownout sleep (brownouts since power-on: 2)`.
The RAK shows `Shutdown: Power Fail` / `Low Voltage` / `Boot Protection` as before. Both print
`DEBUG: LOWBATT: last shutdown: ...` once at start in a MESH_DEBUG build.

**Turn off.** RAK: remove `-D LOW_BATT_POFWARN=1`. Heltec: no separate flag (part of LOW_BATT_SLEEP).

**When rebasing.** Check `nrfx_power` is still what TinyUSB uses for the POWER interrupt, the
`SHUTDOWN_REASON_*` list in NRF52Board.h, and `ESP32Board::getResetReason*`.

## 5. Read-only CLI: `get lowbatt*` (commit 5b5bf429)

| Command | Reply (example) |
|---|---|
| `get lowbatt` | `> 3712 mV (30s ago), low 0/3, sleep <3300, start >=3600 mV (wakes ~3780), MCU 12.3C` |
| `get lowbatt.minmax` | `> up 12m30s: min 3500 mV (7m30s ago), max 4100 mV (3m30s ago), 12 readings` |
| `get lowbatt.history` | `> min mV/h, now first, z=asleep: 3700* z z 3300 3300` (`*` = hour so far, `-` = no reading) |
| `get lowbatt.sleeps` | RAK: `> last shutdown: Power Fail, boot 3790 mV, power-fail warn armed, USB no` |
| | Heltec: `> last: brownout sleep, slept 7h15m, boot 3650 mV; since power-on: 3 sleeps, 2 brownouts` |

`lowBattCli()` is in LowBattSleep.h. It is reached through the board's `handleCommand()` hook,
which `CommonCLI::handleCommand()` calls before its own commands, for the remote CLI and serial:
RAK3401Board.h overrides `handleCommand()`, HeltecV4Board.cpp calls it at the top of its own.
The remote reply buffer is 160 characters (MyMesh.cpp, `temp[169]`), so every reply is
`snprintf`ed with `LOW_BATT_REPLY_MAX` 158 + NUL. No `%f`: newlib-nano printf has no float.
Values come from the readings the low-battery check already takes (resting, outside TX).
Heltec: history (`low_batt_hist`, 23 h + current) and counters are `RTC_DATA_ATTR`, cleared on
power-on; hours spent asleep are added as `z` at the next start. RAK: plain RAM, starts again
after each SYSTEMOFF. The IRC bridge needs no change: `get` is in its `CLI_READ_ONLY` list.

**When rebasing.** Check the `CommonCLI` board hook, the reply buffer size in MyMesh.cpp, and
that no upstream command starts with `get lowbatt`.

## Updating to a new upstream release

```sh
git fetch upstream --tags
git branch -f solar-fixes-before-<new-tag> solar-fixes          # backup
git rebase --onto <new-tag> <old-tag> solar-fixes               # e.g. repeater-v1.19.0 -> repeater-v1.20.0
solar/tests/run.sh                                              # host tests
FIRMWARE_VERSION=v1.20.0-solar ./build.sh build-firmware RAK_3401_repeater heltec_v4_repeater
```
On a conflict, use the "When rebasing" notes above for what each patch touches, then
`git rebase --continue` (or `--abort`). Bench-test (BENCH-TEST.md) before flashing a repeater,
then `git push --force-with-lease origin solar-fixes` and tag the build `solar-v<version>-<n>`.
