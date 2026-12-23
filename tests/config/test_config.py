"""ESPHome config validation: the examples pass, wrong configs fail with a clear message.

    python3 -m pytest tests/config      (needs `pip install esphome pytest`)
"""
import pathlib
import subprocess
import textwrap

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[2]
EXAMPLES = sorted((ROOT / "examples").glob("*.yaml"))

HEAD = f"""
esphome:
  name: t
esp32:
  board: esp32dev
external_components:
  - source:
      type: local
      path: {ROOT / "components"}
sensor:
  - platform: template
    id: v
    lambda: return 3.8;
  - platform: template
    id: i
    lambda: return 0.1;
"""


def esphome_config(path: pathlib.Path) -> subprocess.CompletedProcess:
    return subprocess.run(["esphome", "config", str(path)], capture_output=True, text=True, timeout=300)


@pytest.mark.parametrize("example", EXAMPLES, ids=lambda p: p.name)
def test_examples_valid(example):
    r = esphome_config(example)
    assert r.returncode == 0, r.stdout[-2000:] + r.stderr[-2000:]


GOOD = {
    "voltage_only": "li_battery:\n  voltage: v\n",
    "no_input_process_voltage": "li_battery:\n  id: b\n  chemistry: liion\n",
    "current_and_power": "li_battery:\n  voltage: v\n  current: i\n  power: i\n",
    "lifepo4_4s": "li_battery:\n  voltage: v\n  chemistry: lifepo4\n  cells_series: 4\n",
    "charge_detect": "li_battery:\n  voltage: v\n  charge_detect: true\n  charge_voltage: 4.17\n  charging:\n    name: c\n  time_left:\n    name: t\n",
    "counter": "li_battery:\n  voltage: v\n  charge_detect: true\n  capacity: 920\n  counter:\n",
    "counter_current": textwrap.dedent("""\
        li_battery:
          voltage: v
          current: i
          capacity: 2900
          counter:
            used: {name: a}
            used_energy: {name: b}
            learned_capacity: {name: c}
            last_discharge: {name: d}
        """),
    "counter_all": textwrap.dedent("""\
        deep_sleep:
          sleep_duration: 5min
        li_battery:
          voltage: v
          charge_detect: true
          capacity: 920
          restore: rtc
          counter:
            sleep_current: 60uA
            awake_current: 35mA
            measured: true
            boot_time: 300ms
            correct_percent: false
            average_current: {name: a}
            on_battery: {name: b}
            starts: {name: c}
            start_time: {name: d}
            last_discharge: {name: e}
        """),
    "custom_curve": textwrap.dedent("""\
        li_battery:
          voltage: v
          chemistry: custom
          curve:
            - {voltage: 3.0V, percent: 0}
            - {voltage: 4.2V, percent: 100}
        """),
}

BAD = {
    "custom_without_curve": ("li_battery:\n  voltage: v\n  chemistry: custom\n", "needs a 'curve'"),
    "curve_not_custom": (
        "li_battery:\n  voltage: v\n  curve:\n    - {voltage: 3.0V, percent: 0}\n    - {voltage: 4.2V, percent: 100}\n",
        "only used with chemistry: custom",
    ),
    "curve_not_increasing": (
        "li_battery:\n  voltage: v\n  chemistry: custom\n  curve:\n    - {voltage: 4.0V, percent: 0}\n"
        "    - {voltage: 3.0V, percent: 100}\n",
        "strictly increasing",
    ),
    "unknown_chemistry": ("li_battery:\n  voltage: v\n  chemistry: nimh\n", "nimh"),
    "zero_cells": ("li_battery:\n  voltage: v\n  cells_series: 0\n", "cells_series"),
    "voltage_not_a_sensor": ("li_battery:\n  voltage: nope\n", "nope"),
    "charge_detect_with_current": (
        "li_battery:\n  voltage: v\n  current: i\n  charge_detect: true\n",
        "'charge_detect' is for voltage only",
    ),
    "counter_awake_with_current": (
        "li_battery:\n  voltage: v\n  current: i\n  capacity: 920\n  counter:\n    awake_current: 35mA\n",
        "'awake_current' is for boards without a current sensor",
    ),
    "counter_energy_without_current": (
        "li_battery:\n  voltage: v\n  charge_detect: true\n  capacity: 920\n  counter:\n    used_energy: {name: a}\n",
        "'used_energy' needs a 'current' or 'power' sensor",
    ),
    "counter_without_charge_detect": (
        "li_battery:\n  voltage: v\n  capacity: 920\n  counter:\n",
        "'counter' needs charge_detect: true",
    ),
    "counter_without_capacity": (
        "li_battery:\n  voltage: v\n  charge_detect: true\n  counter:\n",
        "'counter' needs the 'capacity'",
    ),
    "counter_sleep_without_rtc": (
        "deep_sleep:\n  sleep_duration: 5min\n"
        "li_battery:\n  voltage: v\n  charge_detect: true\n  capacity: 920\n  counter:\n",
        "needs restore: rtc",
    ),
    "counter_current_in_amperes": (
        "li_battery:\n  voltage: v\n  charge_detect: true\n  capacity: 920\n  counter:\n    awake_current: 35\n",
        "awake_current",
    ),
}


@pytest.mark.parametrize("name", GOOD)
def test_good(tmp_path, name):
    f = tmp_path / "c.yaml"
    f.write_text(HEAD + GOOD[name])
    r = esphome_config(f)
    assert r.returncode == 0, r.stdout[-2000:]


@pytest.mark.parametrize("name", BAD)
def test_bad(tmp_path, name):
    body, needle = BAD[name]
    f = tmp_path / "c.yaml"
    f.write_text(HEAD + body)
    r = esphome_config(f)
    assert r.returncode != 0
    assert needle in (r.stdout + r.stderr), (r.stdout + r.stderr)[-2000:]
