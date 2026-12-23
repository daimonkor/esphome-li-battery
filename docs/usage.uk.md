# Як користуватися li_battery

[English](usage.md) · [Русский](usage.ru.md) · **Українська**

## 1. Hello world

Найкоротший робочий конфіг. Шаблонний сенсор стоїть замість справжньої напруги
([`examples/hello_world.yaml`](../examples/hello_world.yaml)):

```yaml
external_components:
  - source: github://daimonkor/esphome-li-battery@v1.5.0
    components: [li_battery]

sensor:
  - platform: template
    id: battery_voltage
    unit_of_measurement: V
    update_interval: 10s
    lambda: return 3.85;          # тут твій справжній сенсор

li_battery:
  voltage: battery_voltage
  chemistry: lipo
  percent:
    name: Battery
```

У лозі після прошивки:

```
[C][li_battery]: Li battery:
[C][li_battery]:   Chemistry: lipo (21 curve points), 1S1P
[C][li_battery]:   Mode: voltage only
[D][li_battery]: V 3.850 I nan -> rest 3.850 V, 55.0 %
```

## 2. Режим обирається за тим, що ти вимірюєш

| Що є | Що дати li_battery | Що отримаєш |
|---|---|---|
| АЦП + дільник | `voltage` | відсоток, low / critical, усереднена напруга (+ заряджання і час роботи з `charge_detect: true`, + витрата з `counter:`) |
| INA226 / INA219 (V та I) | `voltage`, `current` | + заряджання, статус, лічба кулонів, час, що лишився, потужність |
| V і потужність зі знаком | `voltage`, `power` | те саме, I = P / V |
| своя логіка напруги спокою | нічого — викликай `id(bat).process_voltage(v)` | відсоток, рівні |

**Твій сенсор уже має віддавати вольти / ампери / вати.** Коефіцієнт дільника, шунт, поправки — усе
це лишається у твоєму сенсорі (`filters: multiply: 2.03`). Струм і потужність: **плюс — розряд,
мінус — заряд**. `chemistry` лише обирає криву та пороги за замовчуванням, на режим не впливає.

## 3. Вимірюй напругу у спокої

Під навантаженням напруга нижча, відсоток стрибає. У режимі «лише напруга» найкраще брати вимір до
запуску Wi-Fi / BLE, наприклад в `on_boot` із пріоритетом 550:

```yaml
esphome:
  on_boot:
    - priority: 550                # АЦП готовий, радіо ще ні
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
  restore: rtc                     # deep sleep: історія зберігається
```

Зі струмом це робить `internal_resistance`: напруга спокою = V + I·R.

## 4. Налаштування з Home Assistant

Будь-яке числове налаштування — число або id `number`:

```yaml
number:
  - platform: template             # свій number
    id: cap
    optimistic: true
    restore_value: true
    min_value: 0
    max_value: 30000
    step: 100
    initial_value: 2900

li_battery:
  capacity: cap                    # береться з number
```

або нехай li_battery створить його сам (зберігається у флеші, в HA — налаштування пристрою):

```yaml
number:
  - platform: li_battery
    li_battery_id: bat
    type: capacity                 # capacity, internal_resistance, cells_series,
    name: Battery Capacity         # cells_parallel, low, critical, resume
    initial_value: 2900
```

## 5. У своїй логіці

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
            # 30 % за кривою у вигляді напруги — наприклад поріг для GSM
            lambda: return id(bat_voltage).state > id(bat).voltage_for_percent(30);
          then:
            - switch.turn_on: modem_power
```

Доступно: `percent()`, `is_low()`, `is_critical()`, `is_charging()`, `discharge_rate_pct_h()`, `time_left_h()`, `rest_voltage()`,
`report_voltage()`, `remaining_mah()`, `voltage_for_percent(p, струм)`, `process_voltage(v)`,
`rescale(ratio)`, `reset()`; з `counter:` — див. розділ 7.

## 6. Змінили коефіцієнт дільника з HA

Згладжена історія порахована зі старим коефіцієнтом. Скажи про це li_battery — і відсоток одразу
стане на нове значення, а не сповзатиме кілька вимірів:

```yaml
number:
  - platform: template
    id: vbat_factor
    # ...
    set_action:
      - lambda: |-
          if (id(vbat_factor).state > 0) id(bat).rescale(x / id(vbat_factor).state);
```

Перевірено на датчику руху: коефіцієнт 2.03 → 1.95 — на наступному ж пробудженні 100 % → 77 %,
4.16 → 3.99 В; назад 2.03 — одразу 100 %, 4.17 В.

## 7. Лічба витрати без датчика струму

```yaml
li_battery:
  id: bat
  capacity: 920
  restore: rtc
  charge_detect: true
  counter:
    sleep_current: 70uA      # за даташитом або на око: лише для початку
    awake_current: 35mA
    average_current: {name: Battery average current}
    on_battery: {name: Battery time since charge}
    starts: {name: Battery starts since charge}
    start_time: {name: Battery length of a start}
    last_discharge: {name: Battery last discharge}   # 100 -> 3 %, 23.5 d, 11500 starts x 2.3 s, 1.58 mA
```

Лічильник додає час сну й роботи від зарядки до зарядки та виправляє обидва струми після кожного розряду, тож
судити про цифри можна після першого повного розряду. Якщо Wi-Fi вмикається лише інколи (сервісний режим,
оновлення), повідом про нього, інакше його витрата запишеться на сон:

```yaml
wifi:
  on_connect:
    - lambda: id(bat).set_load(60);   # мА понад awake_current
  on_disconnect:
    - lambda: id(bat).set_load(0);
```

У лямбді, наприклад щоб надіслати своїм протоколом:

```cpp
const auto &now = id(bat).discharge();        // від останньої зарядки
ESP_LOGI("bat", "%.1f h, %u starts, %.1f s each", now.hours(), (unsigned) now.wakes, now.awake_s());
const auto &last = id(bat).last_discharge();  // минулий, уже закінчений розряд
if (last.running()) ESP_LOGI("bat", "%.0f -> %.0f %% in %.1f d", last.p0, last.p, last.hours() / 24);
```

Із датчиком струму або потужності (INA226) `charge_detect` і струми не потрібні. Лічильник вимірює і дізнається справжню ємність:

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

## 8. Збірки

| Збірка | Конфіг |
|---|---|
| один LiPo 920 мА·год | `chemistry: lipo`, `capacity: 920` |
| 3 × 18650 по 2900 мА·год паралельно | `chemistry: liion`, `cells_parallel: 3`, `capacity: 2900` |
| 2S Li-ion | `chemistry: liion`, `cells_series: 2` — напруга всієї збірки |
| 4S LiFePO4 | `chemistry: lifepo4`, `cells_series: 4` |
| своя банка | `chemistry: custom`, `curve: [{voltage: 3.0V, percent: 0}, …]` |

Ємність — завжди мА·год **однієї банки**, просто числом.

## 9. Перевірка

```bash
make -C tests/host               # ядро: криві, обидва режими, збіг зі старим кодом
python3 -m pytest tests/config   # перевірка конфігів ESPHome: правильні та помилкові
make -C tests/host replay        # 6 днів справжніх даних INA226 з ваг
```

Як влаштовано всередині, з діаграмами: [how-it-works.uk.md](how-it-works.uk.md).
