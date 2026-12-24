# Changelog

## 1.6.1 — 2026-12-24

- Fixed, without a current sensor: a load told with `set_load()` (e.g. Wi-Fi) pulls the voltage down, and the percent
  stayed at the lower value after it. For 3 hours after the load the percent may now come back, never above what it
  was before (`load_relax_ms`).
- Struct change: state magic `LiB9`. The counter and what it has learned are kept (flash copy).

## 1.6.0 — 2026-12-23

- The current of a load (`set_load()`, e.g. Wi-Fi) is learned like the currents asleep and awake: the mA given are only
  the start value (+-50 %). `learned().load_k` is how many times more or less it really takes, `discharge().load_h()`
  how long it was on.
- While a load is on, `time_left` is the time left in this mode; `loaded_ma()` is the current in it.
- The counter is also saved before a restart (`esp_restart()`: an update, a reboot). It used to go back to the last
  copy, up to an hour. The deep sleep still does not write to flash.
- Struct change: state magic `LiB8` / `LiC4`, the counter starts over once after the update.

## 1.5.1 — 2026-12-23

- `set_sleep_current(mA)`: if something measured the current during the deep sleep (an INA226 left on), it is counted
  as measured instead of learned. For a device that sleeps most of the time that is nearly all of its consumption:
  on 40 model cells the capacity was off by 2.9 % after one discharge.
- Fixed, counter with a current sensor: the seconds between the last reading and the sleep were lost; after a start
  the time before the first current reading was counted as 0 mA.
- State magic `LiB7` / `LiC3`: the counter starts over once after the update.

## 1.5.0 — 2026-12-23

- `counter:` with a `current` or `power` sensor (INA226): counts the measured charge and energy, and every discharge
  teaches the real capacity of the battery and the current asleep. The percent, `remaining` and `time_left` (at the
  average current) go by them. On 60 model cells: percent off by 3.2 % by the voltage alone, 0.9 % after one
  discharge; capacity off by 1 % after three. Without `counter:` nothing changes.
- New outputs of the counter: `used` (mAh since the charge, also without a current sensor), and with one
  `used_energy` (Wh) and `learned_capacity` (mAh). In lambdas `used_mah()`, `used_wh()`, `learned_capacity_mah()`.
- State magic `LiB6` / `LiC2`: the deep-sleep state and the counter start over once after the update.

## 1.4.0 — 2026-12-23

- Charge counter without a current sensor (voltage only, `charge_detect`): `counter:`. Counts the time asleep and
  awake from charge to charge, compares it with what the battery gave and corrects the two currents after every
  discharge. After the first one the percent is the counter corrected by the voltage, and `time_left` comes from
  the learned consumption. Until then nothing changes. On 100 model cells: percent off by 4.7 % by the voltage
  alone, 2.3 % after one discharge, 2.1 % after two.
- Outputs of the counter: `average_current`, `on_battery` (hours since the charge), `starts`, `start_time` (average
  length of a start), `last_discharge` (percent, days, starts, average current). In lambdas `discharge()`,
  `last_discharge()`, `learned()`, `average_ma()`, `set_load(mA)` for Wi-Fi and the like, `add_charge(mAh)`.
- The counter is kept in flash once an hour: a flat battery clears RTC memory exactly at the end of a discharge.
- ESP32: the clock is the RTC timer itself (ESP-IDF 5.5 and newer), so setting the date no longer ends the full-charge
  hold early or spoils the discharge rate.
- RTC state magic `LiB5` (struct grew): the deep-sleep state starts over once after the update.

## 1.3.0 — 2026-11-24

- Full charge = 100 % (voltage only, `charge_detect`): a charge that reached the top of the charge ends at
  100 % and is held there for `full_hold` (6h). Right after a charge the rest voltage keeps sinking for
  hours, so the curve alone showed 96–97 % for a full cell. After the hold the gap to the curve is closed
  gradually over the discharge (never a step, never rising, equal to the curve at the bottom). More than
  `full_max_gap` (10 %) below 100 during the hold = it was not full: the curve as is. `full_hold: 0s` — off.
- Fix (1.2.1): after a charge ended the cell resting at 4.165–4.18 V (above `charge_voltage`) started
  "charging" again after two readings, and nothing ended it until the 2 h stale timeout. Now, until the rest
  voltage falls under `charge_voltage`, only a jump or a reading at the top of the charge starts a charge.
- The discharge rate (`time_left`) starts after the hold and follows the shown percent — the sinking voltage
  after a charge is not consumption.
- `true_percent()` (curve alone) and `full_holding()` for lambdas; the debug log shows both.
- RTC state magic `LiB4` (struct grew): the deep-sleep state starts over once after the update.

## 1.2.1 — 2026-11-24

- `charge_detect`: charging also ends when the readings have not touched the top of the charge
  (4.195 V per cell) for 10 min and 2 readings. A LiPo taken off the charger near full rests at
  4.16–4.18 V — above the 1.2.0 end line (4.155 V) — and stayed "charging" for hours; a charger that
  has finished is now "not charging" too. Seen on the Move Sensor: on the charger the readings touch
  4.20–4.21 V every 30–80 s, unplugged they do not.
- RTC state magic `LiB3` (struct grew): the deep-sleep state starts over once after the update.

## 1.2.0 — 2026-11-24

- Voltage only: `charge_detect: true` — tells when the battery is on the charger without a
  charge-status pin or a current sensor. Starts on two readings at or above `charge_voltage`
  (lipo / liion 4.165 V per cell) or `charge_jump` (0.04 V) above the smoothed rest voltage; a jump
  that does not keep climbing within 30 min (rebound after a load) is dropped; ends on two readings
  under `charge_voltage` and 0.05 V below the peak. Tuned on a month of Move Sensor BLE history:
  4.17–4.21 V on the charger, 4.15 V at rest right after it (not charging).
- On the charger the percent follows the reading at once; after it the history restarts from the
  first rest reading (no charger voltage left in the average).
- Discharge rate since the last charge (≥ 2 % over ≥ 12 h) → `time_left` and `time_left_h()`
  without a current sensor; `discharge_rate_pct_h()` in lambdas. `charging` and `status` outputs now
  work in voltage-only mode with `charge_detect`.
- RTC state magic is now `LiB2`: after an update the old deep-sleep state is dropped once (the struct grew).

## 1.1.0 — 2026-11-17

- `voltage_for_percent(pct, current)`: with a current, the voltage a meter shows at that load
  (OCV − I·R) — e.g. a modem cut-off taken from a percent.
- Examples for the two real devices it runs on: `move_sensor_a0.yaml` (only A0 with a divider, deep
  sleep, `process_voltage`, divider factor and battery settings from HA) and `hivescale_ina226.yaml`
  (INA226 voltage + current + power, 3 × 18650, capacity number with 0 = not set). Both are built in CI.

## 1.0.0 — 2026-11-17

First release.

- State of charge for LiPo, Li-ion (18650 / 21700), LiFePO4 or a custom curve.
- Voltage only: smoothing, percent only falls unless charging, low / critical levels, averaged voltage for reports.
- Voltage + current or power (INA226 and the like): I·R compensation, charging by the current sign with
  hysteresis and debounce, coulomb counting while charging and 20 min after it.
- Cells in series / parallel, capacity in mAh per cell.
- Every setting can follow a `number` entity; `number: platform: li_battery` creates them (kept in flash).
- `restore: rtc` keeps the state through deep sleep.
- Outputs: percent, rest voltage, report voltage, remaining mAh, time left, power, charging, low, critical, status.
