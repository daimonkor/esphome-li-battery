# Как пользоваться li_battery

[English](usage.md) · **Русский** · [Українська](usage.uk.md)

## 1. Hello world

Самый короткий рабочий конфиг. Шаблонный сенсор стоит вместо настоящего напряжения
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
    lambda: return 3.85;          # здесь твой настоящий сенсор

li_battery:
  voltage: battery_voltage
  chemistry: lipo
  percent:
    name: Battery
```

В логе после прошивки:

```
[C][li_battery]: Li battery:
[C][li_battery]:   Chemistry: lipo (21 curve points), 1S1P
[C][li_battery]:   Mode: voltage only
[D][li_battery]: V 3.850 I nan -> rest 3.850 V, 55.0 %
```

## 2. Режим выбирается по тому, что ты меряешь

| Что есть | Что дать li_battery | Что получишь |
|---|---|---|
| АЦП + делитель | `voltage` | процент, low / critical, усреднённое напряжение (+ зарядка и время работы с `charge_detect: true`, + расход с `counter:`) |
| INA226 / INA219 (V и I) | `voltage`, `current` | + зарядка, статус, счёт кулонов, оставшееся время, мощность |
| V и мощность со знаком | `voltage`, `power` | то же, I = P / V |
| своя логика напряжения покоя | ничего — вызывай `id(bat).process_voltage(v)` | процент, уровни |

**Твой сенсор уже должен отдавать вольты / амперы / ватты.** Коэффициент делителя, шунт, поправки —
всё это остаётся в твоём сенсоре (`filters: multiply: 2.03`). Ток и мощность: **плюс — разряд, минус — заряд**.
`chemistry` только выбирает кривую и пороги по умолчанию, на режим не влияет.

## 3. Меряй напряжение в покое

Под нагрузкой напряжение ниже, процент прыгает. В режиме «только напряжение» лучше всего брать замер
до запуска Wi-Fi / BLE, например в `on_boot` с приоритетом 550:

```yaml
esphome:
  on_boot:
    - priority: 550                # АЦП готов, радио ещё нет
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
  restore: rtc                     # deep sleep: история сохраняется
```

С током это делает `internal_resistance`: напряжение покоя = V + I·R.

## 4. Настройки из Home Assistant

Любая числовая настройка — число или id `number`:

```yaml
number:
  - platform: template             # свой number
    id: cap
    optimistic: true
    restore_value: true
    min_value: 0
    max_value: 30000
    step: 100
    initial_value: 2900

li_battery:
  capacity: cap                    # берётся из number
```

или пусть li_battery создаст его сам (хранится во флеше, в HA — настройка устройства):

```yaml
number:
  - platform: li_battery
    li_battery_id: bat
    type: capacity                 # capacity, internal_resistance, cells_series,
    name: Battery Capacity         # cells_parallel, low, critical, resume
    initial_value: 2900
```

## 5. В своей логике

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
            # 30 % по кривой в виде напряжения — например порог для GSM
            lambda: return id(bat_voltage).state > id(bat).voltage_for_percent(30);
          then:
            - switch.turn_on: modem_power
```

Доступно: `percent()`, `is_low()`, `is_critical()`, `is_charging()`, `discharge_rate_pct_h()`, `time_left_h()`, `rest_voltage()`,
`report_voltage()`, `remaining_mah()`, `voltage_for_percent(p, ток)`, `process_voltage(v)`,
`rescale(ratio)`, `reset()`; с `counter:` — см. раздел 7.

## 6. Поменяли коэффициент делителя из HA

Сглаженная история посчитана со старым коэффициентом. Скажи об этом li_battery — и процент сразу
встанет на новое значение, а не будет сползать несколько замеров:

```yaml
number:
  - platform: template
    id: vbat_factor
    # ...
    set_action:
      - lambda: |-
          if (id(vbat_factor).state > 0) id(bat).rescale(x / id(vbat_factor).state);
```

Проверено на датчике движения: коэффициент 2.03 → 1.95 — на следующем же пробуждении 100 % → 77 %,
4.16 → 3.99 В; обратно 2.03 — сразу 100 %, 4.17 В.

## 7. Счёт расхода без датчика тока

```yaml
li_battery:
  id: bat
  capacity: 920
  restore: rtc
  charge_detect: true
  counter:
    sleep_current: 70uA      # по даташиту или на глаз: только для начала
    awake_current: 35mA
    average_current: {name: Battery average current}
    on_battery: {name: Battery time since charge}
    starts: {name: Battery starts since charge}
    start_time: {name: Battery length of a start}
    last_discharge: {name: Battery last discharge}   # 100 -> 3 %, 23.5 d, 11500 starts x 2.3 s, 1.58 mA
```

Счётчик складывает время сна и работы от зарядки до зарядки и поправляет оба тока после каждого разряда, поэтому
судить о цифрах можно после первого полного разряда. Если Wi-Fi включается только иногда (сервисный режим,
обновление), сообщи о нём, иначе его расход запишется на сон:

```yaml
wifi:
  on_connect:
    - lambda: id(bat).set_load(60);   # мА сверх awake_current
  on_disconnect:
    - lambda: id(bat).set_load(0);
```

В лямбде, например чтобы отправить своим протоколом:

```cpp
const auto &now = id(bat).discharge();        // с последней зарядки
ESP_LOGI("bat", "%.1f h, %u starts, %.1f s each", now.hours(), (unsigned) now.wakes, now.awake_s());
const auto &last = id(bat).last_discharge();  // прошлый, уже законченный разряд
if (last.running()) ESP_LOGI("bat", "%.0f -> %.0f %% in %.1f d", last.p0, last.p, last.hours() / 24);
```

С датчиком тока или мощности (INA226) `charge_detect` и токи не нужны. Счётчик измеряет и узнаёт настоящую ёмкость:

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

## 8. Сборки

| Сборка | Конфиг |
|---|---|
| один LiPo 920 мА·ч | `chemistry: lipo`, `capacity: 920` |
| 3 × 18650 по 2900 мА·ч параллельно | `chemistry: liion`, `cells_parallel: 3`, `capacity: 2900` |
| 2S Li-ion | `chemistry: liion`, `cells_series: 2` — напряжение всей сборки |
| 4S LiFePO4 | `chemistry: lifepo4`, `cells_series: 4` |
| своя банка | `chemistry: custom`, `curve: [{voltage: 3.0V, percent: 0}, …]` |

Ёмкость — всегда мА·ч **одной банки**, просто числом.

## 9. Проверка

```bash
make -C tests/host               # ядро: кривые, оба режима, совпадение со старым кодом
python3 -m pytest tests/config   # проверка конфигов ESPHome: правильные и ошибочные
make -C tests/host replay        # 6 дней настоящих данных INA226 с весов
```

Как устроено внутри, с диаграммами: [how-it-works.ru.md](how-it-works.ru.md).
