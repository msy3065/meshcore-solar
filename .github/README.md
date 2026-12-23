# meshcore-solar

> [!WARNING]
> **Untested on real hardware.** These changes have only been built, never run on a real board. Sleep, wake, sleep current and the voltage readings are all unverified. Bench-test with an adjustable power supply before flashing a repeater you can't easily reach, and use at your own risk.

A fork of [MeshCore](https://github.com/meshcore-dev/MeshCore) with one change: **repeaters that survive a flat battery**.

Solar-powered MeshCore repeaters can hang when the battery runs flat. When the sun brings the voltage back, the board often doesn't restart properly and needs a manual power cycle (see upstream issue [#3883](https://github.com/meshcore-dev/MeshCore/issues/3883)). This fork makes the repeater go to sleep before the battery gets that low, and start again only when the battery has recovered.

Everything else is unchanged MeshCore.

## Status

**Experimental. Built, not yet tested on real hardware.** This section will be updated once the bench test has been done.

## Boards

| Board | Build (PlatformIO env) |
|---|---|
| RAK WisMesh 1W Booster (RAK3401 + RAK13302) | `RAK_3401_repeater` |
| Heltec V4 (V4.2 / V4.3) | `heltec_v4_repeater` |

Only the repeater firmware for these two boards is changed.

## What it does

- **RAK3401:** turns MeshCore's nRF52 boot-voltage protection back on (disabled upstream since v1.18.0 because a fixed limit breaks LiFePO4 cells). Below the resume voltage the board won't start; it sleeps and wakes by itself when the voltage rises.
- **Both boards, while running:** the battery is checked every 60 s, averaged and never during transmit. After 3 readings in a row below the sleep voltage, the repeater goes to deep sleep.
  - RAK: radio and 1 W amplifier off, nRF52 SYSTEMOFF, wakes on rising voltage or USB power.
  - Heltec V4: radio asleep, amplifier supply and battery-measurement pins held off, ESP32-S3 deep sleep, wakes every 15 min and checks the battery first thing.
- **Brownouts:**
  - RAK: the nRF52840 power-fail warning (supply below 2.8 V) switches the 1 W amplifier off at once and puts the board in the same sleep, without waiting for the next check.
  - Heltec V4: after a brownout reset the board sleeps 15 min before trying again, even if the battery looks fine at rest. This stops a boot, transmit, brownout loop on a weak pack.
  - `get pwrmgt.bootreason` shows why the board last slept (and on the Heltec, how many brownouts since power-on).
- **Read-only CLI** (remote or serial, no app update needed):
  - `get lowbatt`: last battery reading, low count, thresholds, chip temperature
  - `get lowbatt.minmax`: lowest and highest reading since start
  - `get lowbatt.history`: lowest reading per hour for the last 24 h (Heltec: kept through its sleep, sleeping hours shown as `z`)
  - `get lowbatt.sleeps`: why it last slept, boot voltage, sleep and brownout counts

Defaults are for Li-ion (18650) cells and are build flags:

| Flag | Default |
|---|---|
| `LOW_BATT_SLEEP_MV` | 3300 (sleep below 3.30 V) |
| `LOW_BATT_RESUME_MV` (Heltec) / `PWRMGT_VOLTAGE_BOOTLOCK` (RAK) | 3600 (start at 3.60 V or more) |
| `LOW_BATT_POFWARN` (RAK) | on (power-fail warning at 2.8 V) |

On the RAK the hardware wake comparator only has fixed steps; it wakes at about 3.78 V.
**For LiFePO4 or other chemistries, change these before building.**

## Notes and tests

The `solar/` folder has what is needed to check and maintain the changes:

- `solar/PATCHES.md`: what each patch does, why, and what to check when rebasing onto a new MeshCore release
- `solar/TESTING.md`: what was tested without hardware, and what was not
- `solar/BENCH-TEST.md`: the bench test to do with an adjustable power supply before a build goes on a repeater
- `solar/tests/run.sh`: host tests of the low-battery code (g++ on a PC, no board needed)

## Branches

- `solar-fixes` (default): our changes on top of the latest MeshCore repeater release.
- `main`: unchanged copy of upstream MeshCore.

## Credits

- MeshCore by Scott Powell and the MeshCore contributors, MIT license (see `license.txt`).
- Changes in this fork written by **Claude** (Anthropic's AI coding assistant) for **[msy3065](https://github.com/msy3065)**, who runs the repeaters and decided what to change.
