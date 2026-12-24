# esphome-li-battery

**English** · [Русский](README.ru.md) · [Українська](README.uk.md)

ESPHome external component: state of charge for **LiPo / Li-ion (18650, 21700) / LiFePO4** batteries.

- **Voltage only** — an ADC divider measured at rest (before the radio starts). Smoothing, the percent
  only falls unless the battery is charging, low / critical levels that survive deep sleep.
  With `charge_detect: true` it also tells when the battery is on the charger (no charge-status pin
  needed) and how fast it discharges, so `time_left` works without a current sensor.
  With `counter:` it counts the charge from the time asleep and awake and learns the real consumption
  from every discharge.
- **Voltage + current (or power)** — INA226 and the like. Open-circuit voltage `V + I·R`, charging
  detected by the current sign with hysteresis and debounce, coulomb counting while charging and
  for 20 min after it, then back to the voltage curve.

`chemistry` only picks the curve and default levels — the mode follows the sensors you give. All inputs are your own sensors; every setting is a number or the id of a `number` entity, so it can
be changed from Home Assistant.

```yaml
external_components:
  - source: github://daimonkor/esphome-li-battery@v1.6.1
    components: [li_battery]
```

**Docs:** [how to use](docs/usage.md) · [how it works, with diagrams](docs/how-it-works.md)

## Hello world

```yaml
sensor:
  - platform: template
    id: battery_voltage
    unit_of_measurement: V
    lambda: return 3.85;          # your real sensor goes here (adc, ina226, ...)

li_battery:
  voltage: battery_voltage        # volts, divider already applied
  chemistry: lipo
  percent:
    name: Battery                 # -> 55 %
```

## Voltage only (LiPo on an ADC divider)

```yaml
sensor:
  - platform: adc
    id: vbat
    pin: GPIO2
    attenuation: 12db
    samples: 64
    filters:
      - multiply: 2.03

li_battery:
  id: bat
  voltage: vbat
  chemistry: lipo
  capacity: 920          # mAh
  restore: rtc           # keep the history through deep sleep
  percent:
    name: Battery
  low_alarm:
    name: Battery low
```

No input sensor at all is fine too — feed the rest voltage yourself:
`id(bat).process_voltage(v)` returns the percent.

## Voltage + current (INA226, 3 × 18650 in parallel)

```yaml
li_battery:
  id: bat
  voltage: bat_voltage   # V
  current: bat_current   # A, + discharge, − charge   (or  power: W, same sign)
  chemistry: liion
  cells_parallel: 3
  capacity: 2900         # mAh per cell -> 8700 mAh
  internal_resistance: 0.14
  percent:
    name: Battery Level
  charging:
    name: Battery Charging
  status:
    name: Battery Status   # Charging / Discharging / Idle
  time_left:
    name: Battery Time Left
  power_out:
    name: Battery Power

number:
  - platform: li_battery   # or capacity: <id of your own number>
    li_battery_id: bat
    type: capacity
    name: Battery Capacity
    initial_value: 2900
```

More in [`examples/`](examples) — including the two real devices li_battery runs on:
[`move_sensor_a0.yaml`](examples/move_sensor_a0.yaml) (only A0 with a divider) and
[`hivescale_ina226.yaml`](examples/hivescale_ina226.yaml) (INA226, 3 × 18650).

## Configuration

**Inputs**

| Key | | |
|---|---|---|
| `voltage` | sensor id | pack voltage, V. Optional if you call `process_voltage()` |
| `current` | sensor id | A, **+ discharge, − charge** |
| `power` | sensor id | W, same sign. With `current` too: passed to `power_out` as is; without `current`: I = P / V |

**Battery** — values marked *(n)* take a number or the id of a `number` entity

| Key | Default | |
|---|---|---|
| `chemistry` | `lipo` | `lipo` (3.30–4.14 V) · `liion` (2.90–4.20 V) · `lifepo4` (2.50–3.45 V) · `custom` |
| `curve` | — | `custom` only: list of `{voltage: 3.7V, percent: 50}`, per cell |
| `cells_series` *(n)* | 1 | cells in series — the pack voltage is divided by this |
| `cells_parallel` *(n)* | 1 | cells in parallel — capacity is multiplied by this |
| `capacity` *(n)* | — | mAh **per cell** (a plain number, always mAh). If your number already holds the whole pack, keep `cells_parallel: 1` |
| `internal_resistance` *(n)* | 0 | pack, Ω — `OCV = V + I·R` |
| `restore` | `none` | `rtc`: history and levels survive deep sleep (ESP32, up to 2 instances) |
| `low` *(n)* | 10 | %, clears 5 % higher |
| `critical` / `resume` *(n)* | by chemistry | V per cell, rest. lipo 3.50 / 3.65 · liion 3.20 / 3.40 · lifepo4 2.90 / 3.10 |

**Voltage only tuning:** `smoothing` (0.15, 1 = off), `only_falls` (true), `jump_up` (0.10 V per cell — a
rise this big is a charger and is taken at once), `report_average` (10), `report_step` (0.03 V).

**Charging without a current sensor** (voltage only): `charge_detect: true`. Charging starts when two
readings in a row are at or above `charge_voltage` (lipo / liion 4.165 V per cell, lifepo4 3.50 V) or
`charge_jump` (0.04 V per cell) above the smoothed rest voltage; a jump that does not keep climbing
within 30 min (a rebound after a load) is dropped. It ends when two readings in a row are under
`charge_voltage` and 0.05 V below the peak on the charger, or when the readings have not touched the top of
the charge (4.195 V per cell) for 10 min — unplugged near full, or the charger has finished. The discharge rate is taken from the percent
drop since the last charge (at least 2 % over 12 h) and gives `time_left`. Needs a clock that runs
through deep sleep (ESP32 RTC — built in).

**Full charge = 100 %** (with `charge_detect`, 1.3.0): a charge that reached the top (constant voltage)
ends at 100 %. Right after it the rest voltage keeps sinking for hours, so the curve alone would show
96–97 % for a full cell. The percent is held at 100 for `full_hold` (6h, `0s` = off), then the gap to the
curve is closed gradually over the discharge — never a step, never rising, equal to the curve at the
bottom (as fuel-gauge ICs smooth SOC). If the curve falls more than `full_max_gap` (10 %) below 100
during the hold, the cell was not full and the curve is shown as is. `true_percent()` gives the curve
alone, `full_holding()` whether 100 % is being held.

**Charge counter without a current sensor** (with `charge_detect`, 1.4.0): `counter:`. There is nothing to
measure the current with, but the board knows how long it sleeps and how long it is awake. From charge to
charge the counter adds up `sleep_current × hours asleep + awake_current × hours awake`; when the battery is
charged again, it compares the sum with what the battery really gave (`capacity` × the percent drop) and
corrects both currents. From then on the percent is the counter corrected by the voltage, each as far as it
can be trusted, and `time_left` comes from the learned consumption, right after the charge. On a model of
100 different LiPo cells the percent was off by 4.7 % by the voltage alone, 2.3 % after one discharge and
2.1 % after two. Until the first discharge is over everything works as before, by the voltage.

| Key in `counter:` | Default | |
|---|---|---|
| `sleep_current` | `50uA` | deep sleep, a value to start from |
| `awake_current` | `40mA` | awake, a value to start from |
| `measured` | `false` | `true`: both currents were measured — the counter is used from the first discharge |
| `boot_time` | `200ms` | per start: ROM and bootloader, before the program runs |
| `correct_percent` | `true` | `false`: the percent stays by the voltage, the counter only counts |
| `average_current` | — | sensor, mA: the whole device, on average; unknown until it is known well enough |
| `on_battery` | — | sensor, h since the charge |
| `starts` / `start_time` | — | sensors: starts since the charge, average length of one start in seconds |
| `last_discharge` | — | text: `100 -> 3 %, 23.5 d, 11500 starts x 2.3 s, 1.58 mA` |

It is a calculation, not a measurement. The mA are as right as `capacity` is; the percent and the time left
hardly depend on it. A big load that is on now and then has to be reported: `id(bat).set_load(60)` when Wi-Fi
comes on (mA on top of `awake_current`), `set_load(0)` when it goes off. What it really takes is learned too, and
while it is on, `time_left` is the time in this mode. A discharge of less than 20 % teaches nothing. The data is
kept in flash (once an hour and before a restart), because a flat battery clears RTC memory. ESP32 only; with
`deep_sleep` it needs `restore: rtc`.

**Charge counter with a current or power sensor** (1.5.0): the same `counter:`, without `charge_detect`. The
current is counted all the time (with `power` alone, as power / voltage), and the discharge teaches the **real
capacity** of the battery: `capacity` is only a value to start from. Percent, `remaining` and `time_left` (at the
average current) go by it. Asleep nothing is measured, so that current is learned too, from the hours of sleep.
On a model of 60 cells the percent was off by 3.2 % by the voltage alone and 0.9 % after one discharge, the learned
capacity by 1 %. A charge under 8 % is given back to the same discharge; a charge while asleep is seen by the voltage only.

| Key in `counter:` | |
|---|---|
| `used` | sensor, mAh since the charge (works without a current sensor too, calculated) |
| `used_energy` | sensor, Wh since the charge |
| `learned_capacity` | sensor, mAh of the whole pack; unknown until it is known to better than 10 % |
| `sleep_current` | a value to start from, only for `deep_sleep`; with `measured: true` it is trusted |
| `last_discharge` | text: `100 -> 3 %, 4.3 d, 6480 mAh, 24.5 Wh, 62.80 mA` |

A device that sleeps most of the time needs more than one discharge: on a real one of a scale (105 h, mostly asleep)
the capacity came out as 6460 ± 720 mAh with 8700 on the label, so `learned_capacity` stayed unknown.

If the meter keeps measuring while the board sleeps, tell the result after the start: `id(bat).set_sleep_current(30)`
(mA). Then nothing has to be learned about the sleep, and one discharge is enough for the capacity.

`awake_current`, `set_load()` and `add_charge()` are not needed here: all of it is measured. `internal_resistance`
matters: without it a load looks like an empty battery. `average_current`, `on_battery`, `starts` work as above.

**Current tuning (A):** `charge_enter_current` (−0.008), `charge_exit_current` (−0.004),
`discharge_current` (0.008), `debounce` (2 updates), `full_voltage` (4.15 V per cell, by chemistry),
`full_current` (−0.05: above it at full voltage = 100 %), `hold_after_charge` (20min),
`update_interval` (2s). Charging strictly by the sign: `charge_enter_current: 0`,
`charge_exit_current: 0`, `debounce: 1`.

**Outputs** (all optional): `percent`, `rest_voltage` (smoothed / I·R-compensated), `report_voltage`
(average of the last readings, changes in 0.03 V steps — good for BLE packets), `remaining` (mAh),
`time_left` (h, while discharging; voltage only — with `charge_detect`), `power_out` (W), `charging`, `low_alarm`, `critical_alarm`
(binary), `status` (text).

**In lambdas:** `id(bat).percent()`, `is_low()`, `is_critical()`, `is_charging()`, `rest_voltage()`,
`report_voltage()`, `remaining_mah()`, `discharge_rate_pct_h()`, `time_left_h()`, `voltage_for_percent(30, current)` (pack voltage for a percent, with a current — what a meter
shows under that load; e.g. a modem cut-off), `process_voltage(v)`, `rescale(ratio)` (divider factor changed), `reset()`.
With `counter:` — `set_load(mA)`, `add_charge(mAh)`, `average_ma()`, `discharge()` and `last_discharge()` (`.hours()`,
`.wakes`, `.awake_s()`, `.awake_h()`, `.p0`, `.p`), `learned()` (`.sleep_ma`, `.awake_ma`, `.cycles`).

## Tests

The core (`li_battery_core.h`) has no ESPHome dependency.

- `make -C tests/host` — ~3 million checks: scenarios with explicit expectations, plus equivalence runs
  against the code li_battery replaced in two real devices (a BLE motion sensor on a LiPo and a solar
  beehive scale with an INA226 and 18650 cells); the charge counter on a real discharge of the motion sensor
  and on 100 model cells; the component itself through deep sleep, restarts and a flat battery;
- `make -C tests/host replay` — 6 days of real INA226 data from the scale: 26 080 ticks, the same result as
  the scale's own code on every tick, within 0.74 % of what it reported to Home Assistant;
- `python3 -m pytest tests/config` — good and bad ESPHome configs.

CI runs all of it and builds the examples. Also tested on a real device.

## Changelog

[CHANGELOG.md](CHANGELOG.md)
