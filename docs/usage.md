# Using li_battery

**English** · [Русский](usage.ru.md) · [Українська](usage.uk.md)

## 1. Hello world

The smallest config that works — a template sensor stands in for your real voltage
([`examples/hello_world.yaml`](../examples/hello_world.yaml)):

```yaml
external_components:
  - source: github://daimonkor/esphome-li-battery@v1.6.0
    components: [li_battery]

sensor:
  - platform: template
    id: battery_voltage
    unit_of_measurement: V
    update_interval: 10s
    lambda: return 3.85;          # your real sensor goes here

li_battery:
  voltage: battery_voltage
  chemistry: lipo
  percent:
    name: Battery
```

Log after flashing:

```
[C][li_battery]: Li battery:
[C][li_battery]:   Chemistry: lipo (21 curve points), 1S1P
[C][li_battery]:   Mode: voltage only
[D][li_battery]: V 3.850 I nan -> rest 3.850 V, 55.0 %
```

## 2. Pick the mode by what you measure

| You have | Give li_battery | You get |
|---|---|---|
| ADC + divider | `voltage` | percent, low / critical, averaged voltage (+ charging and time left with `charge_detect: true`, + consumption with `counter:`) |
| INA226 / INA219 (V and I) | `voltage`, `current` | + charging, status, coulomb counting, time left, power |
| V and signed power | `voltage`, `power` | same, I = P / V |
| your own rest-voltage logic | nothing — call `id(bat).process_voltage(v)` | percent, levels |

**Your sensor must already give volts / amperes / watts.** The divider factor, shunt, offsets — all of
that stays in your sensor (`filters: multiply: 2.03`). Current and power: **+ discharge, − charge**.

## 3. Measure voltage at rest

Voltage under load is lower and the percent jumps. Voltage only mode works best with a reading taken
before Wi-Fi / BLE start, e.g. in `on_boot` with priority 550:

```yaml
esphome:
  on_boot:
    - priority: 550                # ADC is up, radio is not
      then:
        - component.update: vbat

sensor:
  - platform: adc
    id: vbat
    pin: GPIO2
    attenuation: 12db
    samples: 64
    update_interval: never
    filters:
      - multiply: 2.03

li_battery:
  id: bat
  voltage: vbat
  chemistry: lipo
  restore: rtc                     # deep sleep: keep the history
```

With current, `internal_resistance` does this for you: OCV = V + I·R.

## 4. Settings from Home Assistant

Any number setting takes a value or the id of a `number`:

```yaml
number:
  - platform: template             # your own number
    id: cap
    optimistic: true
    restore_value: true
    min_value: 0
    max_value: 30000
    step: 100
    initial_value: 2900

li_battery:
  capacity: cap                    # follows the number
```

or let li_battery create it (kept in flash, shown in HA as a config entity):

```yaml
number:
  - platform: li_battery
    li_battery_id: bat
    type: capacity                 # capacity, internal_resistance, cells_series,
    name: Battery Capacity         # cells_parallel, low, critical, resume
    initial_value: 2900
```

## 5. Use it in your logic

```yaml
interval:
  - interval: 1min
    then:
      - if:
          condition:
            lambda: return id(bat).is_critical();
          then:
            - deep_sleep.enter: {id: ds, sleep_duration: 6h}

script:
  - id: modem_on
    then:
      - if:
          condition:
            # 30 % on the curve, as a voltage — e.g. a GSM cut-off
            lambda: return id(bat_voltage).state > id(bat).voltage_for_percent(30);
          then:
            - switch.turn_on: modem_power
```

Available: `percent()`, `is_low()`, `is_critical()`, `is_charging()`, `discharge_rate_pct_h()`, `time_left_h()`, `rest_voltage()`,
`report_voltage()`, `remaining_mah()`, `voltage_for_percent(p, current)`, `process_voltage(v)`,
`rescale(ratio)`, `reset()`; with `counter:` see section 7.

## 6. Divider factor changed from HA

The smoothed history was computed with the old factor. Tell li_battery, and the percent moves to the
new value at once instead of drifting over several readings:

```yaml
number:
  - platform: template
    id: vbat_factor
    # ...
    set_action:
      - lambda: |-
          if (id(vbat_factor).state > 0) id(bat).rescale(x / id(vbat_factor).state);
```

## 7. Count the charge without a current sensor

```yaml
li_battery:
  id: bat
  capacity: 920
  restore: rtc
  charge_detect: true
  counter:
    sleep_current: 70uA      # data sheet or a guess: only to start from
    awake_current: 35mA
    average_current: {name: Battery average current}
    on_battery: {name: Battery time since charge}
    starts: {name: Battery starts since charge}
    start_time: {name: Battery length of a start}
    last_discharge: {name: Battery last discharge}   # 100 -> 3 %, 23.5 d, 11500 starts x 2.3 s, 1.58 mA
```

The counter adds up the time asleep and awake from charge to charge and corrects the two currents after every
discharge, so give it one full discharge before you judge the numbers. Tell it about Wi-Fi if it is on only
sometimes (a service mode, an update), else its charge is taken for sleep:

```yaml
wifi:
  on_connect:
    - lambda: id(bat).set_load(60);   # mA on top of awake_current
  on_disconnect:
    - lambda: id(bat).set_load(0);
```

In a lambda, e.g. to send it with your own protocol:

```cpp
const auto &now = id(bat).discharge();        // since the charge
ESP_LOGI("bat", "%.1f h, %u starts, %.1f s each", now.hours(), (unsigned) now.wakes, now.awake_s());
const auto &last = id(bat).last_discharge();  // the last finished one
if (last.running()) ESP_LOGI("bat", "%.0f -> %.0f %% in %.1f d", last.p0, last.p, last.hours() / 24);
```

With a current or power sensor (INA226) leave out `charge_detect` and the currents. The counter then measures, and learns the real capacity:

```yaml
li_battery:
  voltage: bat_voltage
  current: bat_current             # or power: bat_power
  capacity: 2900                   # the label: only to start from
  internal_resistance: 0.14
  counter:
    used: {name: Battery used}                       # mAh since the charge
    used_energy: {name: Battery used energy}         # Wh
    learned_capacity: {name: Battery real capacity}  # mAh
    average_current: {name: Battery average current}
```

## 8. Packs

| Pack | Config |
|---|---|
| one LiPo 920 mAh | `chemistry: lipo`, `capacity: 920` |
| 3 × 18650 2900 mAh in parallel | `chemistry: liion`, `cells_parallel: 3`, `capacity: 2900` |
| 2S Li-ion | `chemistry: liion`, `cells_series: 2` — voltage is the whole pack |
| 4S LiFePO4 | `chemistry: lifepo4`, `cells_series: 4` |
| your own cell | `chemistry: custom`, `curve: [{voltage: 3.0V, percent: 0}, …]` |

## 9. Check it

```bash
make -C tests/host          # core: curves, both modes, equivalence with the code it replaced
python3 -m pytest tests/config   # ESPHome config validation, good and bad configs
make -C tests/host replay        # 6 days of real INA226 data from a scale
```

How it works inside, with diagrams: [how-it-works.md](how-it-works.md).
