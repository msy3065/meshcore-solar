# Testing done without hardware (2026-12-23)

Sections 1-5: tag solar-v1.19.0-1 (f09ce9e8); later sections name their commit. Nothing here was run on a real board.

## 1. Host test of the low-battery logic: `tests/run.sh`

The real `examples/simple_repeater/LowBattSleep.h` is compiled on the PC with a fake clock,
radio and battery (g++, UBSan, -Werror), once as the RAK (nRF52) build and once as the Heltec
(ESP32) build. Result: **21/21 (RAK) and 22/22 (Heltec) pass**. Cases:

- 4.0 V for 24 h: no sleep, one check (4 samples) per minute
- steady 3.2 V: sleeps on the 3rd check (180 s); Heltec wake timer = 900 s
- 3300 mV is not low, 3299 mV is
- low, low, good repeating: never sleeps
- slow drain 3.40 -> 3.20 V over 2 h: sleeps 2 min after crossing 3.3 V
- battery sag during TX, and sag lasting 2 s after TX: never measured, no sleep
- radio never in RX: no readings, no sleep
- TX starting inside the 4 samples: that check is dropped, the next one counts
- readings < 2.5 V or > 5.0 V: ignored, and they neither count nor reset the count
- USB power (RAK): no readings, no sleep
- averaging: 2900/3400/3400/3400 = 3275 -> low; 3000/3400x3 = 3300 -> not low
- millis() wraparound after 49.7 days: still works
- no reading in the first 60 s after boot

Known limit (by design, harmless in practice): a TX that starts exactly 10 ms after every
check, every minute, forever, would keep every check from being measured.

## 2. The built images hold the right values

Checked in the disassembly / data of a fresh build of f09ce9e8:

- RAK `power_config`: AIN3, REFSEL 13 (11/16 VDD), boot lock 0x0E10 = 3600 mV
- RAK `loop()`: sum of 4 samples compared with 13199 (= average < 3300 mV), 2000 ms TX quiet
  time, 2500 mV floor
- Heltec `setup()`: first call is `lowBattBootCheck(3600, 900, 2500)`
- Heltec `loop()`: same 13199 / 2500 / 1999 ms values, count >= 3, `enterLowBattSleep(900)`
- the sleep message is in both solar images and in neither official 1.19.0 image
- a rebuild differs from the released build only in the version and date strings

## 3. Static analysis

PlatformIO cppcheck (1.2110) on main.cpp + LowBattSleep.h, HeltecV4Board.cpp,
RAK3401Board.cpp and NRF52Board.cpp, with the solar flags on: no defects in our code
(2 low style notes, both in upstream lines).

## 4. Rebase dry runs (with a helper script, on a throw-away copy)

- onto today's upstream main (as a pretend new release): rebase clean, both boards build,
  sleep code present in the output
- onto a fake release that edits the same lines of main.cpp: stops with the conflict help,
  nothing built, backup branch kept, recorded base tag unchanged, `git rebase --abort` restores
  the branch exactly
- found and fixed: without a git identity the rebase failed and was reported as a conflict;
  the helper script now checks for an identity first

## 5. Debug build for the bench test

A MESH_DEBUG=1 build (see BENCH-TEST.md; not for the field). Prints over USB serial
(115200), e.g. `DEBUG: LOWBATT: 3250 mV < 3300 mV (2/3)` and the `DEBUG: PWRMGT: ...` boot
voltage / LPCOMP / SYSTEMOFF lines on the RAK. The Heltec boot check runs before serial
starts, so it prints nothing; only the runtime part does.

## 6. Brownout additions (commit 39e09e78)

- `tests/run.sh` now: LowBattSleep.h **27/27 (RAK)** and **23/23 (Heltec)**, plus a new test of
  the Heltec boot check, the `#ifdef LOW_BATT_SLEEP` block cut unchanged out of
  HeltecV4Board.cpp and run against fake pins / SPI / reset reason / sleep: **38/38**.
  - RAK: power-fail warning armed once; when it trips, sleep on the same loop pass with
    reason Power Fail, also during TX and on USB; the 3-reading sleep keeps reason Low Voltage.
  - Heltec: brownout reset sleeps even at 3.9 V (radio SetSleep sent, pins parked, 900 s
    timer); the count goes 1, 2 and is cleared by power-on and by garbage RTC memory; the
    reason string after each case; cold vs wake paths; the saved adc.multiplier; 3599 / 3600 /
    2499 mV edges.
  - Checked that the test can fail: with the brownout rule removed from a copy, 8 cases fail.
- Both boards build without warnings in our files. In the RAK binary the interrupt handler is
  only: FEM pin 21 LOW, `nrfx_power_pof_disable`, set flag; the config holds threshold V28
  (2.8 V). The core's `digitalWrite` is a plain register write (safe in an interrupt).
- Not verified: whether ESP32-S3 RTC memory survives a hardware brownout reset (the count
  then stays at 1; the sleep itself does not depend on it) - bench test section 5.

## 7. CLI commands (commit 5b5bf429)

- `tests/run.sh`: **45/45 (RAK)**, **42/42 (Heltec)**, Heltec boot block **43/43**. New cases:
  not-ours commands (`get radio`, `get lowbattx`, `set lowbatt`), unknown sub-command, before
  the first reading, exact reply texts on both boards, trailing space, negative / missing
  temperature, min/max with ages, hourly history order and the hour-so-far mark, 30 h of
  history (24 values), **every reply <= 158 chars at extreme values** (5 V readings, -40 C,
  up 50 days, 65535 counters), RAK on USB / warning not armed, Heltec sleep text, Heltec
  history across a sleep with `z` hours, power-on clearing it; boot block: sleeps counted
  (cold, brownout and runtime), timer wakes -> time slept, software reset keeps the count.
- Both boards build, 0 warnings. Heltec history and counters sit in RTC memory (0x5000xxxx).
- Tag `solar-v1.19.0-2`.

## 8. RAK floor 1.8 V (commit 73311a10)

- RAK readings are valid from 1800 mV (was 2500). Tests: RAK 47/47 (2.3 V now counts and
  sleeps; 1799 mV ignored), Heltec 43/43 (2.3 V still ignored), boot block 43/43.
- RAK binary: `sub r3, r0, #1800; cmp r3, #3200` (valid 1800-5000 mV).
- Tag `solar-v1.19.0-3`.

## Not tested (needs the bench, BENCH-TEST.md)

That the RAK really wakes at about 3.78 V; that the power-fail warning fires and the Heltec brownout sleep works; real sleep current; that radio and PA come back
after waking; that the original hang after a flat battery is gone; the Heltec pin holds.
