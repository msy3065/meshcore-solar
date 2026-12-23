# Bench test: solar-fixes firmware

Do this for every new build before it goes on a mast. Nothing here has been tested yet.

**You need:**
- an adjustable bench PSU with a current readout (or a µA-capable meter in series) in place of the battery, on the same input the battery uses;
- a multimeter on the battery terminals;
- the antenna fitted (never TX into no load);
- USB unplugged unless a step says otherwise. On the RAK, USB VBUS skips the checks.

Thresholds: sleep below **3.30 V** (3 readings, ~3 min), start at **3.60 V**.
RAK only: LPCOMP wakes at **~3.78 V** (calculated, not measured).

Debug build (prints the battery readings and sleep decisions on USB serial, 115200):
`PLATFORMIO_BUILD_FLAGS="-D MESH_DEBUG=1" pio run -e RAK_3401_repeater` (or `-e heltec_v4_repeater`).
Not for a repeater in the field.

## 0. Calibrate first
1. Set the PSU to 3.90 V and boot. Compare `get stats` / the battery reading with the multimeter.
2. If it is off by more than ~30 mV, `set adc.multiplier` and re-check.
3. Note that the boot-time checks use the compiled default multiplier. If yours differs a lot, change `ADC_MULTIPLIER` for the build.

## 1. Going to sleep (each board)
1. Start at 3.90 V. Note the normal current (RX idle).
2. Lower the voltage in 0.05 V steps, waiting ~1 min per step.
3. At 3.25 V, wait about 3–4 min. It should go dark: OLED off, no adverts. Note the time and voltage.
4. Sleep current:

   | Board | Expect | Investigate if |
   |---|---|---|
   | Heltec V4.2 | ~15–30 µA (datasheet 20 µA) | ~50 µA (FEM LDO on) or ~0.4 mA (ADC_Ctrl) |
   | RAK | a few µA to tens of µA | — |

   Also check the Heltec current blip every 15 min: wake, ~1 s, back to sleep.
5. Hold 3.40 V for 20 min. It must stay asleep. On the Heltec, watch a 15-min wake: it must go back to sleep without showing anything on the OLED.

## 2. Waking up
- **Heltec**
  1. Raise to 3.55 V and wait for a 15-min wake: it must stay asleep.
  2. Raise to 3.65 V: it must boot normally at the next wake (within 15 min).
  3. Check the radio works: adverts, a login. `get pwrmgt.bootreason` should say "Reset: Wake from deep sleep".
  4. Check the OLED works.
- **RAK**
  1. Raise slowly (0.02 V/min or slower) from 3.40 V. Note the voltage where it boots. Expected ~3.7–3.9 V.
  2. After it boots, log in. `get pwrmgt.bootreason` should say "Wake from LPCOMP" with shutdown "Low Voltage", and `get pwrmgt.bootmv` should be ≥ 3600.
  3. Test the boot lock: set 3.50 V, then press RESET. It must not start: dark, µA current.
  4. Raise past ~3.8 V: it must start by itself, with no button press.
  5. Check TX at 1 W still works after the wake: send an advert. Watch the voltage dip on the PSU.

## 3. Slow ramp from 0 V (the real solar case)
1. Board fully off: PSU at 0 V for a minute.
2. Ramp 0 → 4.1 V very slowly (about 0.1 V per minute, or as slow as the PSU allows), noting the current.
3. Expected:
   - **RAK:** boots once at ~3.78 V (LPCOMP) or on a boot attempt above 3.60 V.
   - **Heltec:** sleeps while below 3.60 V, boots at the first 15-min wake above 3.60 V.
4. Check:
   - it never ends up hung with mA current draw and no activity;
   - it starts without a button press.
5. Repeat once with a fast ramp: switch the PSU on directly at 3.9 V.

## 4. TX dip check (no false sleep)
1. Set 3.40 V with the PSU current limit at ~2 A.
2. Force several transmits: adverts or pings.
3. Watch for 10 min. It must not sleep: readings during and just after TX are skipped, and it needs 3 low readings in a row.

## 5. Brownout handling (use a MESH_DEBUG=1 build, see the top)
RAK, power-fail warning:
1. Run at 3.8 V, USB data only (no USB power: cut the 5 V wire or use a data-only adapter;
   with USB power the board never sees a low VDD).
2. Drop the PSU quickly (seconds, not minutes) to 2.7 V.
3. Expect `Power-fail warning: entering low-battery sleep` and SYSTEMOFF before the 60 s check.
4. Raise to 3.9 V: it should wake, and `get pwrmgt.bootreason` should say `Shutdown: Power Fail`.

Heltec, brownout sleep:
1. Run at 3.8 V with the PSU current limit set low (try 150 mA), so a transmit pulls the
   voltage down and browns the board out. Force a transmit (advert).
2. Expect a reset, then nothing on serial for 15 min (brownout sleep, about 20 uA).
3. After the wake, `get pwrmgt.bootreason` should say `Brownout sleep (brownouts since power-on: 1)`.
   If it says 0 or the count never rises, RTC memory does not survive the brownout reset: note it.

Both, where does it really stop: with the debug build running,
lower the PSU in 0.05 V steps below 3.3 V right after a boot (before the third
check) and note the last voltage it still prints and answers the CLI at.

## 6. CLI commands
Over USB serial and once over the mesh (phone app or IRC bridge `cli`), on each board:
`get lowbatt`, `get lowbatt.minmax`, `get lowbatt.history`, `get lowbatt.sleeps`.
Check the voltage matches the PSU (within ~50 mV), and that after a low-battery sleep
`get lowbatt.sleeps` gives the reason (and on the Heltec the time slept and `z` hours in the history).

## 7. Write down
For each board, note:
- sleep current;
- the voltage where it went to sleep;
- the voltage where it woke (RAK);
- the slow-ramp result;
- the brownout results (section 5) and the lowest working voltage.

Record them, so PATCHES.md can give the measured RAK wake voltage.
