#pragma once
// li_battery — state of charge for lithium batteries (LiPo / Li-ion / LiFePO4).
// Pure C++, no ESPHome dependency: the same code runs in firmware and in host tests.
//
// Two modes, picked by whether a current reading is available:
//  * voltage only  — rest voltage measured with little load (e.g. ADC divider before the radio
//                    starts). Smoothing, "percent only falls unless charging", low / critical.
//                    Optional (charge_detect): charging guessed from the voltage alone — a jump
//                    above the smoothed rest voltage or a near-full voltage, until it falls again —
//                    and the discharge rate since the last charge (time left without a current sensor).
//                    Optional (counter): charge counted from what the board does — sleep, awake, known
//                    loads — with currents that every discharge corrects (see Cycle / Learned).
//  * voltage + current (e.g. INA226) — open-circuit voltage = V + I·R (I > 0 discharge, I < 0
//                    charge), charging state with hysteresis + debounce, coulomb counting while
//                    charging and for a hold time after it, then back to the voltage curve.
//                    Optional (counter): the current is counted all the time, and every discharge
//                    teaches the real capacity of the battery and the current asleep.
//
// Conventions: voltages are for the whole pack (cells_series cells in series); the curve is per
// cell. Capacity is in mAh per cell, multiplied by cells_parallel. Current in amperes.

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace li_battery_core {

struct CurvePoint {
  float v;    // rest (open-circuit) voltage of one cell, V
  float pct;  // state of charge, %
};

enum class Chemistry : uint8_t { LIPO = 0, LIION = 1, LIFEPO4 = 2, CUSTOM = 3 };

// LiPo pouch, rest voltage at low current. Top: 4.14 V rest = 100 % (after charge ends at 4.20 V
// the cell settles to ~4.15-4.17 V within an hour or two — still full).
static const CurvePoint CURVE_LIPO[] = {
    {3.30f, 0},  {3.50f, 2},  {3.61f, 5},  {3.69f, 10}, {3.71f, 15}, {3.73f, 20}, {3.75f, 25},
    {3.77f, 30}, {3.79f, 35}, {3.80f, 40}, {3.82f, 45}, {3.84f, 50}, {3.85f, 55}, {3.87f, 60},
    {3.91f, 65}, {3.95f, 70}, {3.98f, 75}, {4.02f, 80}, {4.06f, 87}, {4.10f, 94}, {4.14f, 100}};

// Li-ion 18650 / 21700 (NMC, LCO), open-circuit voltage.
static const CurvePoint CURVE_LIION[] = {
    {2.90f, 0},  {3.20f, 1},  {3.40f, 5},  {3.60f, 15}, {3.70f, 25}, {3.80f, 40}, {3.85f, 50},
    {3.90f, 60}, {3.95f, 70}, {4.00f, 80}, {4.05f, 88}, {4.10f, 94}, {4.15f, 98}, {4.20f, 100}};

// LiFePO4, open-circuit voltage (very flat middle — voltage-only estimates are rough there).
static const CurvePoint CURVE_LIFEPO4[] = {
    {2.50f, 0},  {2.90f, 5},  {3.10f, 10}, {3.20f, 20}, {3.22f, 30}, {3.25f, 40}, {3.26f, 50},
    {3.27f, 60}, {3.28f, 70}, {3.30f, 80}, {3.32f, 90}, {3.35f, 95}, {3.40f, 99}, {3.45f, 100}};

struct Curve {
  const CurvePoint *p = nullptr;
  size_t n = 0;
};

inline Curve builtin_curve(Chemistry c) {
  switch (c) {
    case Chemistry::LIION:
      return {CURVE_LIION, sizeof(CURVE_LIION) / sizeof(CURVE_LIION[0])};
    case Chemistry::LIFEPO4:
      return {CURVE_LIFEPO4, sizeof(CURVE_LIFEPO4) / sizeof(CURVE_LIFEPO4[0])};
    case Chemistry::LIPO:
    default:
      return {CURVE_LIPO, sizeof(CURVE_LIPO) / sizeof(CURVE_LIPO[0])};
  }
}

// Cell voltage -> %, linear between points, clamped to the first / last point.
inline float pct_from_voltage(const Curve &c, float v) {
  if (c.n == 0 || std::isnan(v)) return NAN;
  if (v <= c.p[0].v) return c.p[0].pct;
  if (v >= c.p[c.n - 1].v) return c.p[c.n - 1].pct;
  for (size_t i = 1; i < c.n; i++) {
    if (v < c.p[i].v) {
      const float t = (v - c.p[i - 1].v) / (c.p[i].v - c.p[i - 1].v);
      return c.p[i - 1].pct + t * (c.p[i].pct - c.p[i - 1].pct);
    }
  }
  return c.p[c.n - 1].pct;
}

// % -> cell voltage (inverse of the curve), e.g. to turn "stop the modem below 30 %" into a voltage.
inline float voltage_from_pct(const Curve &c, float pct) {
  if (c.n == 0 || std::isnan(pct)) return NAN;
  if (pct <= c.p[0].pct) return c.p[0].v;
  if (pct >= c.p[c.n - 1].pct) return c.p[c.n - 1].v;
  for (size_t i = 1; i < c.n; i++) {
    if (pct <= c.p[i].pct) {
      const float span = c.p[i].pct - c.p[i - 1].pct;
      if (span <= 0) return c.p[i].v;
      const float t = (pct - c.p[i - 1].pct) / span;
      return c.p[i - 1].v + t * (c.p[i].v - c.p[i - 1].v);
    }
  }
  return c.p[c.n - 1].v;
}

struct Config {
  Curve curve = builtin_curve(Chemistry::LIPO);
  uint8_t cells_series = 1;
  uint8_t cells_parallel = 1;
  float capacity_mah = 0;          // per cell; 0 = unknown (no coulomb counting, no remaining)
  float internal_resistance = 0;   // whole pack, ohm

  // voltage-only mode
  float smoothing = 0.15f;         // EMA factor for the rest voltage, 1 = off
  float jump_up_v = 0.10f;         // per cell: a rise bigger than this is accepted at once (charger)
  bool only_falls = true;          // without a jump the percent may only fall ...
  float rise_accept_pct = 10;      // ... unless it rises by this much at once
  // 1.6.1: a load told with set_load() (Wi-Fi) pulls the voltage down, and it comes back only some readings
  // after the load is off: this long the percent may rise again, up to where it was before the load.
  uint32_t load_relax_ms = 3UL * 3600UL * 1000UL;
  bool round_percent = true;       // whole percents (also used for only_falls)

  // levels (both modes)
  float low_pct = 10, low_clear_pct = 15;
  float critical_v = NAN, resume_v = NAN;   // per cell rest voltage; NAN = off

  // reported voltage (voltage-only): average of the last N, new value only on a change >= step
  uint8_t report_avg_n = 10;
  float report_step_v = 0.03f;
  float report_reset_v = 0.15f;    // pack: a jump bigger than this restarts the average

  // voltage only: charging from the voltage alone (no charge-status pin, no current sensor).
  // Real case (Move Sensor BLE, XIAO ESP32-C3 + LiPo): on the charger 4.17-4.21 V, right after
  // unplugging it rests at 4.15 V for hours, a part-charged cell on the charger reads 4.10-4.15 V.
  bool charge_detect = false;
  float charge_v = 4.165f;         // per cell: at or above this -> on the charger
  float charge_jump_v = 0.04f;     // per cell: this much above the smoothed rest voltage -> plugged in
  float charge_drop_v = 0.05f;     // per cell: below charge_v - charge_hyst_v and this much under the peak ...
  float charge_hyst_v = 0.01f;     //   (a reading at the charger's taper end may dip just under charge_v)
  uint8_t charge_drop_n = 2;       // ... this many readings in a row -> unplugged
  float charge_rise_v = 0.02f;     // after the start it must climb this much more (or reach charge_v) ...
  uint32_t charge_confirm_ms = 30UL * 60UL * 1000UL;   // ... within this time, else it was a rebound
  uint32_t charge_stale_ms = 2UL * 3600UL * 1000UL;    // no reading this long -> charging state dropped
  // 1.2.1: at the top of the charge (constant voltage) readings keep touching charge_top_v; a cell taken
  // off the charger — or one the charger has finished — settles at 4.15-4.18 V and does not come back.
  // Seen on the Move Sensor: on the charger 4.20-4.21 V (every 30-80 s with Wi-Fi on), unplugged 4.16-4.18 V.
  float charge_top_v = 4.195f;     // per cell
  uint32_t charge_top_hold_ms = 10UL * 60UL * 1000UL;  // no reading at the top this long (and 2 readings) -> ended
  uint8_t charge_top_hold_n = 6;   //   without a clock: this many readings in a row below the top
  // discharge rate (voltage only, charge_detect): from the percent drop since the last charge
  float rate_min_drop_pct = 2;     // need at least this drop ...
  uint32_t rate_min_ms = 12UL * 3600UL * 1000UL;       // ... over at least this time
  // 1.3.0 full charge = 100 % (voltage only, charge_detect), as fuel-gauge ICs do: the charge that reached
  // the top of the charge (constant voltage) ends at 100 %. Right after it the rest voltage keeps sinking
  // for hours (surface charge), so the curve alone shows 96-97 % for a cell that is full. The percent is
  // held at 100 for full_relax_ms, the gap 100 - curve is then taken as the curve error at the top and
  // closed gradually: shown = curve + gap * (curve - full_blend_to_pct) / (curve at the end of the hold -
  // full_blend_to_pct), never rising — no 100 -> 96 step, it reaches the curve at the bottom.
  bool full_anchor = true;
  uint32_t full_relax_ms = 6UL * 3600UL * 1000UL;
  uint8_t full_relax_n = 72;       //   without a clock: this many readings
  float full_max_gap_pct = 10;     // the curve this far below 100 -> it was not full: no hold, the curve as is
  float full_blend_to_pct = 0;     // the gap is gone when the curve gets here

  // 1.4.0 charge counter (voltage only, charge_detect): there is no current to measure, so the charge is
  // counted as time asleep x sleep_ma + time awake x awake_ma + known loads. sleep_ma / awake_ma are only
  // start values: every discharge shows how much the battery really gave, and the currents are corrected.
  bool counter = false;
  bool counter_percent = true;     // show the percent of the counter (corrected by the voltage), not of the curve
  float sleep_ma = 0.05f;
  float awake_ma = 40;
  float start_err = 0;             // error of the start values, share; 0 = a guess: not used until the first
                                   // discharge has corrected them (the percent stays by the voltage)
  uint32_t boot_ms = 200;          // per start: ROM + bootloader, before millis() begins to run
  // Real case (Move Sensor BLE, 27.11-21.12.2026): 3.83 V was 48 % by the curve and ~35 % by the days left.
  float curve_err_v = 0.035f;      // per cell: how far the curve of a real cell may be off
  float counter_err = 0.08f;       // consumption the counted times do not explain (temperature, radio), share
  float learn_min_pct = 20;        // a shorter discharge teaches nothing
  float recharged_pct = 8;         // this much above everything seen in the last day = it was charged
  // 1.5.0 the counter with a current sensor: awake the current is measured; the capacity in the config is only
  // a start value, and so is sleep_ma (nothing is measured asleep).
  bool counter_current = false;
  float capacity_err = 0.2f;       // error of the capacity in the config, share
  float shunt_err = 0.01f;         // error of the measured charge, share
  uint32_t rest_ms = 10UL * 60UL * 1000UL;   // smoothing of the percent by the voltage
  uint32_t awake_gap_ms = 60000;   // awake without a reading longer than this is not counted

  // voltage + current mode
  float charge_enter_a = -0.008f;  // I below this -> charging
  float charge_exit_a = -0.004f;   // charging until I rises above this
  float discharge_a = 0.008f;      // I above this -> discharging (status only)
  uint8_t debounce = 2;            // updates in a row before the charging state flips
  float full_v = 4.15f;            // per cell: at or above this ...
  float full_a = -0.05f;           // ... with I above this (charge current tapered off) -> 100 %
  uint32_t hold_after_charge_ms = 20UL * 60UL * 1000UL;
  float max_dt_s = 10;             // longer gaps (sleep) are not integrated
};

enum class Status : uint8_t { UNKNOWN = 0, CHARGING, DISCHARGING, IDLE };

inline const char *status_str(Status s) {
  switch (s) {
    case Status::CHARGING: return "Charging";
    case Status::DISCHARGING: return "Discharging";
    case Status::IDLE: return "Idle";
    default: return "No data";
  }
}

// ---- 1.4.0 charge counter
// One discharge: from the end of a charge to the next charge (or to a flat battery).
struct Cycle {
  float p0 = -1;                   // percent at the start, -1 = nothing is being counted
  float s0 = 0;                    // its error, %
  float p = -1;                    // the last percent by the voltage
  float extra_mah = 0;             // known one-off consumption; with a current sensor: all it measured
  float load_mah = 0;              // loads on top of the awake current (1.6.0), at the currents the config says
  float wh = 0;                    // with a current sensor: energy it measured
  float sleep_vh = 0;              //   and volts x hours asleep (the energy of the sleep current)
  float cp = -1;                   //   percent of the last point the capacity was learned from
  float slept_mah = 0;             //   measured asleep (1.5.1), part of extra_mah
  uint32_t wakes = 0;              // starts of the board
  int64_t sleep_ms = 0, awake_ms = 0;
  int64_t slept_ms = 0;            // asleep with the current measured: not in sleep_ms
  int64_t load_ms = 0;             // awake with a load on, part of awake_ms

  bool running() const { return p0 >= 0; }
  float hours() const { return (float) ((double) (sleep_ms + awake_ms + slept_ms) / 3600000.0); }
  float sleep_h() const { return (float) ((double) sleep_ms / 3600000.0); }
  float awake_h() const { return (float) ((double) awake_ms / 3600000.0); }
  float load_h() const { return (float) ((double) load_ms / 3600000.0); }
  float awake_s() const { return wakes ? (float) ((double) awake_ms / 1000.0 / wakes) : NAN; }   // one start, average
};

// What the discharges have taught: the currents and how well they are known.
struct Learned {
  float sleep_ma = -1, awake_ma = -1;       // -1 = not set yet
  float v_ss = 0, v_sa = 0, v_aa = 0;       // covariance, mA^2
  float load_k = 1;                         // loads really take this many times what set_load() says
  float v_kk = 0, v_sk = 0, v_ak = 0;       //   its variance and covariances
  float cfg_sleep = -1, cfg_awake = -1;     // start values they came from; other values in the config = start over
  uint32_t cycles = 0;                      // discharges learned from
  float cap_mah = 0, cfg_cap = 0;           // with a current sensor: real capacity; 0 = not in use
  float v_cc = 0, v_sc = 0;                 //   its variance and covariance with sleep_ma
  Cycle last;                               // the last of them
};

// Kept in flash: the battery goes flat exactly at the end of a discharge, and RTC memory with it.
static constexpr uint32_t SAVED_MAGIC = 0x4C694334u;  // "LiC4"
struct Saved {
  uint32_t magic = 0;
  Learned learned;
  Cycle run;
};

// Everything that has to survive deep sleep (kept in RTC memory with `restore: rtc`).
// 1.2.0: "LiB2" — the struct grew (charge detection); 1.2.1: "LiB3" (top-of-charge tracking);
// 1.3.0: "LiB4" (full-charge hold); 1.4.0: "LiB5" (charge counter);
// 1.5.0: "LiB6" (counter with a current sensor); 1.5.1: "LiB7" (measured current asleep);
// 1.6.0: "LiB8" (learned loads); 1.6.1: "LiB9" (percent before a load).
// An old RTC copy after an OTA is dropped once.
static constexpr uint32_t STATE_MAGIC = 0x4C694239u;  // "LiB9"
static constexpr uint8_t REPORT_MAX_N = 16;
static constexpr int64_t HALF_DAY_MS = 12LL * 3600 * 1000;

struct State {
  uint32_t magic = STATE_MAGIC;
  // voltage-only
  float vf = 0;                    // smoothed rest voltage per cell, 0 = no history
  int16_t pct_last = -1;           // last whole percent, -1 = none
  int64_t sag_ms = 0;              // 1.6.1: last reading with a load on, 0 = no load lately
  float sag_top = 100, sag_top_cnt = 100;   // percent before the load: by the voltage, by the counter
  float ring[REPORT_MAX_N] = {0};
  uint8_t ring_n = 0, ring_i = 0;
  float report_v = 0;              // last reported pack voltage, 0 = none
  // levels
  bool low = false, critical = false;
  // voltage + current
  bool charging = false;
  uint8_t debounce_cnt = 0;
  float soc_cc = -1;               // coulomb-counted %, -1 = not counting
  float last_idle_soc = -1;        // last % from the curve at rest, -1 = unknown
  int64_t charge_end_ms = 0;
  int64_t last_ms = 0;             // time of the previous update, 0 = none
  // voltage-only charge detection (charging / debounce_cnt above are shared with the current mode)
  int64_t chg_since_ms = 0;
  float chg_start_v = 0;           // per cell, first reading on the charger
  float chg_peak_v = 0;            // per cell, highest reading on the charger
  uint8_t chg_drops = 0;
  bool chg_confirmed = false;
  int64_t chg_top_ms = 0;          // last reading at the top of the charge (>= charge_top_v), 0 = never
  uint8_t chg_below_top = 0;       // readings since then
  bool chg_reached_top = false;
  bool chg_after = false;          // 1.3.0: charge just ended and the rest is still >= charge_v: no restart by the level
  // discharge rate: percent and time at the anchor (charge end or first reading)
  float rate_pct0 = -1;
  int64_t rate_ms0 = 0;
  float rate_pct_h = NAN;          // %/h, > 0 = discharging; NAN = not known yet
  // full-charge hold (1.3.0)
  bool full_relax = false;         // holding 100 % after a full charge
  int64_t full_ms = 0;             // time the hold started
  uint8_t full_n = 0;              // readings since then
  float full_gap = -1;             // 100 - curve at the end of the hold, being closed; -1 = none
  float full_p0 = -1;              // curve percent at the end of the hold
  float pct_true = NAN;            // percent from the curve alone (percent = what is shown)
  float pct_volt = NAN;            // percent by the voltage: the curve with the full-charge hold
  // charge counter (1.4.0)
  Learned learned;
  Cycle run;                       // the discharge being counted
  float pct_cnt = NAN;             // percent by the counter
  int64_t cnt_ms = 0;              // time is counted up to here, 0 = not known (power was lost)
  // the end of a discharge is its lowest point: by the time a charger is recognised the voltage is up already
  Cycle bottom;                    // `run` at its lowest point
  float bottom_top = 0;            // the highest percent of the day before it (a load can pull it down for a while)
  int64_t bottom_ms = 0;
  float top[2] = {-1, -1};         // the highest percent of this half-day and of the one before
  int64_t top_ms = 0;
  bool save = false;               // something worth keeping happened since the last save
  float saved_pct = -1;            // percent and hours of the discharge at the last save
  float saved_h = 0;
  // counter with a current sensor (1.5.0)
  int64_t pend_ms = 0;             // awake, waiting for a reading of the current
  float last_i = NAN;              // the last reading, A
  float rest_pct = -1;             // smoothed percent by the voltage, -1 = none
  int64_t rest_at = 0;
  float bottom_pct = 101;          // the lowest percent of the discharge
  bool was_full = false;           // the charge has reached 100 %
  // last results
  float percent = NAN;
  float ocv = NAN;                 // pack, after smoothing / I·R compensation
  Status status = Status::UNKNOWN;

  void reset() { *this = State(); }
  bool valid() const { return magic == STATE_MAGIC; }
};

class Estimator {
 public:
  Config cfg;
  State *st = nullptr;

  Estimator() = default;
  Estimator(const Config &c, State *s) : cfg(c), st(s) {}

  float capacity_total_mah() const { return cfg.capacity_mah * (cfg.cells_parallel ? cfg.cells_parallel : 1); }
  uint8_t series() const { return cfg.cells_series ? cfg.cells_series : 1; }

  // Voltage-only update: v_pack = rest voltage of the pack. Returns the percent.
  // now_ms: a clock that keeps running through deep sleep (needed for charge_detect timing and the
  // discharge rate; 0 = no clock: the time-based rules are skipped).
  float update_voltage(float v_pack, int64_t now_ms = 0) {
    if (std::isnan(v_pack)) return st->percent;
    report_filter_(v_pack);
    const float v = v_pack / series();
    bool charge_ended = false;
    if (cfg.charge_detect) charge_ended = charge_voltage_(v, now_ms);
    const bool jump = st->vf > 0 && v - st->vf > cfg.jump_up_v;
    // on the charger the reading follows the charger at once; just unplugged -> start over from it
    if (st->vf <= 0 || jump || st->charging || charge_ended) st->vf = v;
    else st->vf += cfg.smoothing * (v - st->vf);
    const float curve = pct_from_voltage(cfg.curve, st->vf);
    float p = curve;
    if (cfg.round_percent) p = roundf(p);
    load_sag_(now_ms);
    if (after_load_() && st->pct_last >= 0 && p > st->pct_last && !st->charging && !charge_ended && !jump)
      st->pct_last = (int16_t) lroundf(fmaxf(st->pct_last, fminf(p, st->sag_top)));   // the sag passes: not a charge
    if (cfg.only_falls && st->pct_last >= 0 && p > st->pct_last && !jump && !st->charging && !charge_ended &&
        p < st->pct_last + cfg.rise_accept_pct)
      p = st->pct_last;
    st->pct_last = (int16_t) lroundf(p);
    st->pct_true = p;
    st->ocv = st->vf * series();
    st->status = cfg.charge_detect ? (st->charging ? Status::CHARGING : Status::DISCHARGING) : Status::UNKNOWN;
    const bool was_held = st->full_relax;
    const float volt = full_hold_(p, now_ms, charge_ended);
    st->pct_volt = volt;
    float shown = volt;
    if (cfg.counter && cfg.charge_detect) {
      // the hold was dropped halfway: the charge was not full after all
      const bool not_full = was_held && !st->full_relax && st->full_gap < 0;
      const float c = counter_(clamp_pct_(curve + (volt - p)), volt, now_ms, charge_ended, not_full);
      if (cfg.counter_percent && trusted_()) shown = c;
    }
    levels_(shown, st->vf);
    st->percent = shown;
    // the rate starts after the hold: the sinking voltage right after the charge is not consumption
    if (cfg.charge_detect) rate_(shown, now_ms, charge_ended || st->full_relax);
    return shown;
  }

  // percent from the curve alone (voltage only); percent() is what is shown (full-charge hold)
  float true_percent() const { return st->pct_true; }
  // holding 100 % right after a full charge
  bool full_holding() const { return st->full_relax; }

  // %/h of discharge since the last charge (voltage only, charge_detect), NAN while unknown
  float discharge_rate_pct_h() const { return st->rate_pct_h; }

  // ---- charge counter (1.4.0): how the time was spent
  // the board slept `ms` and has just started
  void count_sleep(int64_t ms) {
    if (!cfg.counter || ms < 0) return;
    const int64_t boot = ms < (int64_t) cfg.boot_ms ? ms : (int64_t) cfg.boot_ms;
    // awake since the last reading before the sleep: at the current of that reading
    if (cfg.counter_current) take_(std::isnan(st->last_i) ? 0 : st->last_i, std::isnan(st->ocv) ? 0 : st->ocv);
    st->run.wakes++;
    st->run.sleep_ms += ms - boot;
    st->run.awake_ms += boot;
    if (cfg.counter_current) {
      if (!std::isnan(st->ocv)) st->run.sleep_vh += st->ocv * (float) (ms - boot) / 3600000.0f;
      st->pend_ms = boot;
      st->soc_cc = -1;             // nobody saw what happened meanwhile (a solar panel): start from the voltage
    }
  }
  // 1.5.1: the last `ms` asleep were measured (a meter that works while the board sleeps), mA, + discharge
  void sleep_measured(int64_t ms, float ma) {
    Cycle &c = st->run;
    if (!cfg.counter || !cfg.counter_current || std::isnan(ma) || ms <= 0 || ms > c.sleep_ms) return;
    const float h = (float) ((double) ms / 3600000.0), v = std::isnan(st->ocv) ? 0 : st->ocv;
    c.sleep_ms -= ms;
    c.sleep_vh = c.sleep_ms > 0 ? fmaxf(c.sleep_vh - v * h, 0) : 0;
    c.slept_ms += ms;
    c.slept_mah += fabsf(ma) * h;
    c.extra_mah += ma * h;
    c.wh += v * ma * h / 1000;
  }
  // a start after a power loss or a reset: nobody knows how long it was off
  void count_start() {
    if (cfg.counter) st->run.wakes++;
  }
  void count_awake(int64_t ms) {
    if (!cfg.counter || ms <= 0) return;
    st->run.awake_ms += ms;
    if (cfg.counter_current) st->pend_ms += ms;
  }
  // `ms` awake with a load of `ma` on top of the awake current (part of the time count_awake() got)
  void count_load(float ma, int64_t ms) {
    if (!cfg.counter || cfg.counter_current || !(ma > 0) || ms <= 0) return;
    st->run.load_ms += ms;
    st->run.load_mah += ma * (float) ((double) ms / 3600000.0);
  }
  // the load that is on now, mA (as set, not corrected); 0 = off
  float load_ma = 0;
  // The current while a load is on, mA: awake + the load, as the discharges have corrected them. NAN without one.
  float loaded_ma() const {
    if (!cfg.counter || cfg.counter_current || !(load_ma > 0) || st->learned.sleep_ma < 0) return NAN;
    const Learned l = corrected_();
    return l.awake_ma + l.load_k * load_ma;
  }
  // a known one-off consumption
  void count_mah(float mah) {
    if (cfg.counter && !cfg.counter_current && mah > 0) st->run.extra_mah += mah;
  }

  // The average current of the device, mA: the currents, corrected by the running discharge, times how the
  // device lives — in this discharge, and in the last one while this one is young. NAN = still a guess.
  float average_ma() const {
    if (!cfg.counter || st->learned.sleep_ma < 0) return NAN;
    const Cycle &c = st->run, &z = st->learned.last;
    const float t = c.running() ? c.hours() : 0, tz = z.hours();
    const float w = tz < 72 ? tz : 72;                 // the last discharge weighs as much as 3 days of this one
    if (t + w < (cfg.counter_current ? 1 : 24)) return NAN;
    float awake = c.running() ? c.awake_h() : 0, extra = c.running() ? c.extra_mah : 0;
    float asleep = c.running() ? c.sleep_h() : 0;    // where the current was not measured
    float load = c.running() ? c.load_mah : 0;
    if (tz > 0) {
      awake += w * z.awake_h() / tz;
      asleep += w * z.sleep_h() / tz;
      extra += w * z.extra_mah / tz;
      load += w * z.load_mah / tz;
    }
    awake /= t + w;
    asleep /= t + w;
    extra /= t + w;
    load /= t + w;
    const Learned l = corrected_();
    const float ma = l.sleep_ma * asleep + l.awake_ma * awake + l.load_k * load + extra;
    const float var = state_var_(l, asleep, awake, load);
    return ma > 0 && var < 0.25f * ma * ma ? ma : NAN;   // known to better than 50 %
  }
  // taken from the battery in a discharge, mAh and Wh (Wh: with a current sensor)
  float used_mah(const Cycle &c) const { return c.running() && st->learned.sleep_ma >= 0 ? count_mah_(st->learned, c) : NAN; }
  float used_wh(const Cycle &c) const {
    return cfg.counter_current && c.running() && st->learned.sleep_ma >= 0
               ? c.wh + st->learned.sleep_ma * c.sleep_vh / 1000 : NAN;
  }
  // the capacity in use: with a current sensor and the counter the learned one, else from the config
  float capacity_now_mah() const {
    return cfg.counter && cfg.counter_current && st->learned.cap_mah > 0 && capacity_total_mah() > 0
               ? st->learned.cap_mah : capacity_total_mah();
  }
  // the learned capacity, NAN until it is known to better than 10 %
  float learned_capacity_mah() const {
    const Learned &l = st->learned;
    return cfg.counter_current && l.cap_mah > 0 && l.v_cc < 0.01f * l.cap_mah * l.cap_mah ? l.cap_mah : NAN;
  }
  const Cycle &running() const { return st->run; }
  const Learned &learned() const { return st->learned; }

  // Flash copy: `save_due()` after a start or an end of a discharge, every hour and every percent in between
  // (a restart loses what was counted since the last copy).
  bool save_due() const { return cfg.counter && st->save; }
  Saved to_save() {
    st->save = false;
    st->saved_pct = st->pct_cnt;
    st->saved_h = st->run.hours();
    Saved s;
    s.magic = SAVED_MAGIC;
    s.learned = st->learned;
    s.run = st->run;
    return s;
  }
  // after a power loss: the counter goes on from the flash copy
  bool restore(const Saved &s) {
    if (s.magic != SAVED_MAGIC) return false;
    st->learned = s.learned;
    st->run = st->bottom = s.run;
    // The first reading after a restart is not smoothed and may be a few percent up: only well above that
    // (recharged_pct more) it was charged while the board was off.
    st->bottom_top = st->top[0] = st->top[1] = s.run.p + 7;
    st->bottom_pct = s.run.p;
    return true;
  }

  // Voltage + current update (call at a steady rate, e.g. every 2 s). i > 0 discharge, i < 0 charge.
  float update(float v_pack, float i, int64_t now_ms) {
    if (std::isnan(i)) return update_voltage(v_pack);
    if (std::isnan(v_pack)) return st->percent;
    float dt = 0;
    if (st->last_ms > 0 && now_ms > st->last_ms) dt = (float) (now_ms - st->last_ms) / 1000.0f;
    if (dt > cfg.max_dt_s) dt = 0;
    st->last_ms = now_ms;

    const float ocv_pack = v_pack + i * cfg.internal_resistance;
    const float ocv_cell = ocv_pack / series();
    const float v_cell = v_pack / series();
    const float soc_ocv = pct_from_voltage(cfg.curve, ocv_cell);
    const bool counting = cfg.counter && cfg.counter_current && capacity_total_mah() > 0 && now_ms > 0;
    if (counting) learned_init_();
    const float cap = capacity_now_mah();
    const bool cap_valid = !std::isnan(cap) && cap > 100.0f;

    const bool candidate = st->charging ? (i < cfg.charge_exit_a) : (i < cfg.charge_enter_a);
    bool charging = st->charging;
    if (candidate == st->charging) {
      st->debounce_cnt = 0;
    } else if (++st->debounce_cnt >= cfg.debounce) {
      st->debounce_cnt = 0;
      charging = candidate;
    }

    if (charging) {
      if (!st->charging) {
        // charge start: keep a running count (short dip), else start from the last rest value
        if (st->soc_cc >= 0) {
        } else if (counting && !std::isnan(st->percent) && fabsf(st->percent - soc_ocv) < 15) {
          st->soc_cc = st->percent;
        } else if (counting) {
          st->soc_cc = soc_ocv;
        } else if (st->last_idle_soc >= 0) {
          st->soc_cc = st->last_idle_soc;
        } else {
          st->soc_cc = soc_ocv;
        }
        st->charging = true;
      } else if (counting && st->soc_cc < 0) {
        st->soc_cc = soc_ocv;      // slept while charging
      } else if (cap_valid && st->soc_cc >= 0) {
        if (v_cell >= cfg.full_v && i > cfg.full_a) {
          st->soc_cc = 100.0f;
          st->was_full = true;
        } else {
          const float dq = (-i * 1000.0f) * dt / 3600.0f;
          st->soc_cc = fminf(100.0f, st->soc_cc + dq / cap * 100.0f);
        }
      }
    } else {
      if (st->charging) st->charge_end_ms = now_ms;
      st->charging = false;
      if (st->soc_cc >= 0) {
        if (now_ms - st->charge_end_ms < (int64_t) cfg.hold_after_charge_ms) {
          if (cap_valid) {
            const float dq = (-i * 1000.0f) * dt / 3600.0f;
            st->soc_cc = fmaxf(0.0f, fminf(100.0f, st->soc_cc + dq / cap * 100.0f));
          }
        } else {
          st->soc_cc = -1.0f;   // hold expired — back to the voltage curve
        }
      } else if (!candidate) {
        st->last_idle_soc = soc_ocv;
      }
    }

    float p = st->soc_cc >= 0 ? st->soc_cc : soc_ocv;
    if (counting) {
      const float c = counter_current_(p, soc_ocv, v_pack, i, now_ms);
      if (cfg.counter_percent) p = c;
    }
    st->pct_true = soc_ocv;
    st->ocv = ocv_pack;
    st->status = st->charging ? Status::CHARGING : (i > cfg.discharge_a ? Status::DISCHARGING : Status::IDLE);
    levels_(p, ocv_cell);
    st->percent = p;
    return p;
  }

  // Voltage scale changed (e.g. a divider factor was edited): rescale the history instead of
  // treating the new reading as a jump.
  void rescale(float ratio) {
    if (!(ratio > 0) || std::isnan(ratio)) return;
    if (st->vf > 0) st->vf *= ratio;
  }

  float remaining_mah() const {
    const float cap = capacity_now_mah();
    if (!(cap > 0) || std::isnan(st->percent)) return NAN;
    return cap * st->percent / 100.0f;
  }

  // hours left at the given discharge current (A); NAN when not discharging.
  // Without a current (NAN) in voltage-only mode with charge_detect: from the discharge rate.
  float time_left_h(float i) const {
    if (std::isnan(i)) {
      if (st->charging || std::isnan(st->percent)) return NAN;
      const float on = loaded_ma();                // Wi-Fi is on: hours, not days — as long as it stays on
      if (on > 0) return st->percent / 100 * capacity_total_mah() / on;
      // the counter, once a discharge has taught it; until then the fall of the percent says more than start values
      const float ma = average_ma();
      if (ma > 0 && (trusted_() || !(st->rate_pct_h > 0)))
        return st->percent / 100 * capacity_total_mah() / ma;
      if (!(st->rate_pct_h > 0)) return NAN;
      // shown percent: during the hold / closing the gap it is the better guess of what is left
      return st->percent / st->rate_pct_h;
    }
    const float rem = remaining_mah();
    if (cfg.counter && cfg.counter_current) {      // the average says more than the current of this second
      const float ma = average_ma();
      if (st->charging) return NAN;
      if (ma > 0 && !std::isnan(rem)) return rem / ma;
    }
    if (std::isnan(rem) || i <= cfg.discharge_a) return NAN;
    return rem / (i * 1000.0f);
  }

  float report_voltage() const { return st->report_v > 0 ? st->report_v : NAN; }

  // Signed power (W, > 0 discharge) -> current (A) when there is a power sensor but no current sensor.
  static float current_from_power(float p_w, float v_pack) {
    if (std::isnan(p_w) || std::isnan(v_pack) || v_pack < 0.5f) return NAN;
    return p_w / v_pack;
  }
  // Pack power, W (> 0 discharge, < 0 charge)
  static float power(float v_pack, float i) {
    if (std::isnan(v_pack) || std::isnan(i)) return NAN;
    return v_pack * i;
  }

 protected:
  // 1.6.1: remember the percent before a load; forget it when the voltage has had the time to come back
  void load_sag_(int64_t now_ms) {
    if (now_ms <= 0) return;
    if (st->charging || (st->sag_ms > 0 && now_ms - st->sag_ms > (int64_t) cfg.load_relax_ms)) st->sag_ms = 0;
    if (!(load_ma > 0) || st->charging) return;
    if (st->sag_ms <= 0) {
      st->sag_top = st->pct_last >= 0 ? st->pct_last : 100;
      st->sag_top_cnt = std::isnan(st->pct_cnt) ? 100 : st->pct_cnt;
    }
    st->sag_ms = now_ms;
  }
  bool after_load_() const { return st->sag_ms > 0 && !(load_ma > 0); }

  void levels_(float p, float v_cell) {
    if (!std::isnan(p)) {
      if (p <= cfg.low_pct) st->low = true;
      else if (p >= cfg.low_clear_pct) st->low = false;
    }
    if (!std::isnan(cfg.critical_v) && v_cell > 0) {
      if (v_cell <= cfg.critical_v) st->critical = true;
      else if (!std::isnan(cfg.resume_v) && v_cell >= cfg.resume_v) st->critical = false;
      else if (std::isnan(cfg.resume_v) && v_cell > cfg.critical_v) st->critical = false;
    }
  }

  // Charging from the voltage alone. v = cell reading, compared with the smoothed rest voltage
  // before it is updated. Returns true on the reading where charging ended.
  bool charge_voltage_(float v, int64_t now_ms) {
    const bool clock = now_ms > 0;
    if (clock && st->last_ms > 0 && now_ms - st->last_ms > (int64_t) cfg.charge_stale_ms && st->charging) {
      st->charging = false;   // nothing heard for hours: do not keep "charging" from back then
      st->debounce_cnt = 0;
    }
    if (clock) st->last_ms = now_ms;
    if (!st->charging) {
      // 1.3.0: right after a charge a full cell rests at 4.16-4.18 V — above charge_v — for hours; that
      // level must not start "charging" again (1.2.1 did, and then nothing ended it). Until the rest
      // voltage falls under charge_v only a jump or a reading at the top of the charge is a charger.
      if (st->chg_after && v < cfg.charge_v - cfg.charge_hyst_v) st->chg_after = false;
      const bool level = st->chg_after ? v >= cfg.charge_top_v : v >= cfg.charge_v;
      const bool cand = level || (st->vf > 0 && v - st->vf >= cfg.charge_jump_v);
      if (!cand) {
        st->debounce_cnt = 0;
        return false;
      }
      if (++st->debounce_cnt < (cfg.debounce ? cfg.debounce : 1)) return false;
      st->debounce_cnt = 0;
      st->charging = true;
      st->chg_since_ms = now_ms;
      st->chg_start_v = v;   // a rebound after a load jumps once and stays; a charger keeps climbing
      st->chg_peak_v = v;
      st->chg_drops = 0;
      st->chg_confirmed = v >= cfg.charge_v;
      st->chg_reached_top = v >= cfg.charge_top_v;
      st->chg_top_ms = st->chg_reached_top ? now_ms : 0;
      st->chg_below_top = 0;
      return false;
    }
    if (v > st->chg_peak_v) st->chg_peak_v = v;
    if (v >= cfg.charge_top_v) {
      st->chg_reached_top = true;
      st->chg_top_ms = now_ms;
      st->chg_below_top = 0;
    } else if (st->chg_below_top < 255) {
      st->chg_below_top++;
    }
    if (v >= cfg.charge_v || st->chg_peak_v >= st->chg_start_v + cfg.charge_rise_v - 1e-4f)
      st->chg_confirmed = true;
    if (v < cfg.charge_v - cfg.charge_hyst_v && v <= st->chg_peak_v - cfg.charge_drop_v + 1e-4f) st->chg_drops++;
    else st->chg_drops = 0;
    // left the top of the charge: unplugged, or the charger has finished (full, not charging any more)
    bool off_top = false;
    if (st->chg_reached_top && st->chg_below_top >= 2) {
      if (clock && st->chg_top_ms > 0) off_top = now_ms - st->chg_top_ms >= (int64_t) cfg.charge_top_hold_ms;
      else off_top = st->chg_below_top >= cfg.charge_top_hold_n;
    }
    const bool unplugged = off_top || st->chg_drops >= (cfg.charge_drop_n ? cfg.charge_drop_n : 1);
    const bool rebound = !st->chg_confirmed && clock && st->chg_since_ms > 0 &&
                         now_ms - st->chg_since_ms >= (int64_t) cfg.charge_confirm_ms;
    if (!unplugged && !rebound) return false;
    st->charging = false;
    st->chg_drops = 0;
    st->chg_after = true;
    return unplugged;   // a rebound changes nothing in the history
  }

  // Full charge = 100 %, then the gap to the curve is closed gradually (see Config::full_anchor).
  float full_hold_(float p, int64_t now_ms, bool charge_ended) {
    if (!cfg.charge_detect || !cfg.full_anchor || std::isnan(p)) return p;
    if (st->charging) {
      st->full_relax = false;
      st->full_gap = -1;
      return p;
    }
    if (charge_ended && st->chg_reached_top) {   // the charge reached constant voltage: full
      st->full_relax = true;
      st->full_ms = now_ms;
      st->full_n = 0;
      st->full_gap = -1;
    }
    if (st->full_relax) {
      if (st->full_n < 255) st->full_n++;
      const float gap = 100.0f - p;
      if (gap > cfg.full_max_gap_pct) {   // far below full: unplugged early / wrong guess — show the curve
        st->full_relax = false;
        return p;
      }
      const bool over = (now_ms > 0 && st->full_ms > 0) ? now_ms - st->full_ms >= (int64_t) cfg.full_relax_ms
                                                         : st->full_n >= cfg.full_relax_n;
      if (!over) return 100.0f;
      st->full_relax = false;
      st->full_gap = gap;
      st->full_p0 = p;
    }
    if (st->full_gap > 0) {
      const float span = st->full_p0 - cfg.full_blend_to_pct;
      float k = span > 0 ? (p - cfg.full_blend_to_pct) / span : 0;
      k = k < 0 ? 0 : (k > 1 ? 1 : k);
      float s = p + st->full_gap * k;
      if (cfg.round_percent) s = roundf(s);
      if (s > 100.0f) s = 100.0f;
      if (!std::isnan(st->pct_volt) && s > st->pct_volt && !after_load_()) s = st->pct_volt;   // never rises while closing
      if (s < p) s = p;
      if (s - p < 0.5f) st->full_gap = -1;   // closed
      return s;
    }
    return p;
  }

  // ---- charge counter
  bool trusted_() const { return cfg.counter && (st->learned.cycles > 0 || cfg.start_err > 0); }
  static float clamp_pct_(float p) { return p < 0 ? 0 : (p > 100 ? 100 : p); }

  // How far the percent by the voltage may be off: the curve of a real cell is not exactly the curve in the
  // table, so where the curve is flat the same millivolts are many percent.
  float curve_err_(float p, float more_v = 0) const {
    const float v = voltage_from_pct(cfg.curve, p), d = cfg.curve_err_v + more_v;
    const float e = (pct_from_voltage(cfg.curve, v + d) - pct_from_voltage(cfg.curve, v - d)) / 2;
    return sqrtf(e * e + 1.5f * 1.5f);
  }
  // charge taken from the battery in a discharge by the voltage, mAh, and its error squared
  float volt_mah_(const Cycle &c) const { return capacity_total_mah() * (c.p0 - c.p) / 100; }
  float volt_var_(const Cycle &c) const {
    const float e = curve_err_(c.p), k = capacity_total_mah() / 100;
    return k * k * (c.s0 * c.s0 + e * e);
  }
  // ... by the counter, and the part of its error that the currents do not explain
  static float count_mah_(const Learned &l, const Cycle &c) {
    return l.sleep_ma * c.sleep_h() + l.awake_ma * c.awake_h() + l.load_k * c.load_mah + c.extra_mah;
  }
  static float state_var_(const Learned &l, float ts, float ta, float tk) {
    return l.v_ss * ts * ts + l.v_aa * ta * ta + l.v_kk * tk * tk +
           2 * (l.v_sa * ts * ta + l.v_sk * ts * tk + l.v_ak * ta * tk);
  }
  float count_var_(float mah, const Cycle &c) const {
    // a load is not the same all the time (Wi-Fi connecting, sending)
    const float a = cfg.counter_err * mah, b = 0.2f * c.extra_mah, d = 0.1f * c.load_mah;
    return a * a + b * b + d * d;
  }

  // Start values from the config; other values than last time = the currents are learned anew.
  void learned_init_() {
    Learned &l = st->learned;
    if (cfg.counter_current) {
      const float cap = capacity_total_mah();
      if (l.sleep_ma >= 0 && l.cfg_sleep == cfg.sleep_ma && l.cfg_cap == cap) return;
      l = Learned();
      l.sleep_ma = l.cfg_sleep = cfg.sleep_ma;
      l.awake_ma = l.cfg_awake = 0;                 // measured
      l.cap_mah = l.cfg_cap = cap;
      // asleep nothing is measured, and modems, amplifiers and converters left on take far more than the chip
      const float s = cfg.start_err > 0 ? cfg.start_err * cfg.sleep_ma : fmaxf(cfg.sleep_ma, cap / 300);
      l.v_ss = s * s;
      l.v_cc = cfg.capacity_err * cap * cfg.capacity_err * cap;
      return;
    }
    if (l.sleep_ma >= 0 && l.cfg_sleep == cfg.sleep_ma && l.cfg_awake == cfg.awake_ma) return;
    l.sleep_ma = l.cfg_sleep = cfg.sleep_ma;
    l.awake_ma = l.cfg_awake = cfg.awake_ma;
    // a guess: a board that should sleep at 50 uA often takes 0.5 mA more; awake the data sheet is close
    const float s = cfg.start_err > 0 ? cfg.start_err * cfg.sleep_ma : (cfg.sleep_ma > 0.5f ? cfg.sleep_ma : 0.5f);
    const float a = (cfg.start_err > 0 ? cfg.start_err : 0.5f) * cfg.awake_ma;
    l.v_ss = s * s;
    l.v_sa = 0;
    l.v_aa = a * a;
    l.load_k = 1;
    l.v_kk = 0.25f;                // +-50 %
    l.v_sk = l.v_ak = 0;
    l.cycles = 0;
  }

  // One discharge took `mah` (error squared `var`) from the battery: move the currents so that
  // sleep_ma x hours asleep + awake_ma x hours awake + load_k x the loads explains it — the less certain one
  // moves more (a Kalman step).
  static void learn_(Learned &l, const Cycle &c, float mah, float var) {
    const float ts = c.sleep_h(), ta = c.awake_h(), tk = c.load_mah;
    const float y = mah - count_mah_(l, c);
    float hs = l.v_ss * ts + l.v_sa * ta + l.v_sk * tk, ha = l.v_sa * ts + l.v_aa * ta + l.v_ak * tk,
          hk = l.v_sk * ts + l.v_ak * ta + l.v_kk * tk;
    float q = hs * ts + ha * ta + hk * tk;
    if (!(q > 0)) return;
    // more than 3 sigma off: the device is not what it was (or runs a load nobody counted) — believe the battery
    const float far = y * y / 9 - var;
    if (far > q) {
      const float k = far / q, r = sqrtf(k);
      l.v_ss *= k; l.v_sa *= k; l.v_aa *= k;
      if (tk > 0) {
        l.v_sk *= k; l.v_ak *= k; l.v_kk *= k;
      } else {                       // the loads were off: nothing against them
        l.v_sk *= r; l.v_ak *= r;
      }
      hs = l.v_ss * ts + l.v_sa * ta + l.v_sk * tk;
      ha = l.v_sa * ts + l.v_aa * ta + l.v_ak * tk;
      hk = l.v_sk * ts + l.v_ak * ta + l.v_kk * tk;
      q = hs * ts + ha * ta + hk * tk;
    }
    const float sum = q + var;
    l.sleep_ma += hs / sum * y;
    l.awake_ma += ha / sum * y;
    l.load_k += hk / sum * y;
    l.v_ss = fmaxf(l.v_ss - hs * hs / sum, 0);
    l.v_sa -= hs * ha / sum;
    l.v_aa = fmaxf(l.v_aa - ha * ha / sum, 0);
    l.v_sk -= hs * hk / sum;
    l.v_ak -= ha * hk / sum;
    l.v_kk = fmaxf(l.v_kk - hk * hk / sum, 0);
    // none of them can be below zero: what one cannot give, the others take
    const float min_s = 0.001f, min_a = 0.1f * l.cfg_awake, min_k = 0.1f;
    if (l.load_k < min_k) {
      const float d = (l.load_k - min_k) * tk;    // < 0
      l.load_k = min_k;
      if (ta > 0) l.awake_ma += d / ta;
    }
    const float total = l.sleep_ma * ts + l.awake_ma * ta;
    if (l.sleep_ma < min_s) {
      l.sleep_ma = min_s;
      if (ta > 0) l.awake_ma = (total - min_s * ts) / ta;
    }
    if (l.awake_ma < min_a) {
      l.awake_ma = min_a;
      if (ts > 0) l.sleep_ma = fmaxf((total - min_a * ta) / ts, min_s);
    }
  }
  // the currents as the running discharge shows them so far (nothing is stored)
  Learned corrected_() const {
    Learned l = st->learned;
    const Cycle &c = st->run;
    if (!cfg.counter_current && c.running() && c.p0 - c.p > 3) {
      const float mah = volt_mah_(c);
      learn_(l, c, mah, volt_var_(c) + count_var_(mah, c));
    }
    return l;
  }

  // The discharge is over: learn from it.
  void finish_() {
    const Cycle c = st->bottom;
    if (c.p0 - c.p >= cfg.learn_min_pct && c.hours() >= 1) {
      Learned &l = st->learned;
      const float mah = volt_mah_(c);
      learn_(l, c, mah, volt_var_(c) + count_var_(mah, c));
      l.v_ss += 0.0025f * l.sleep_ma * l.sleep_ma;   // currents drift, 5 % per discharge
      l.v_aa += 0.0025f * l.awake_ma * l.awake_ma;
      l.v_kk += 0.0025f * l.load_k * l.load_k;
      l.cycles++;
      l.last = c;
    }
    st->run = Cycle();
    st->save = true;
  }

  // Percent left: what the counter says, corrected by the voltage — each as far as it can be trusted.
  float left_(const Cycle &c) const {
    const Learned &l = st->learned;
    const float ts = c.sleep_h(), ta = c.awake_h(), used = count_mah_(l, c), ve = volt_var_(c);
    const float y = volt_mah_(c) - used, far = y * y / 9 - ve;
    float vc = state_var_(l, ts, ta, c.load_mah) + count_var_(used, c);
    if (far > vc) vc = far;
    if (vc < 0) vc = 0;
    return clamp_pct_(c.p0 - (used + vc / (vc + ve) * y) / capacity_total_mah() * 100);
  }

  // by_volt: percent by the voltage without rounding and without "only falls"; volt: as it is shown.
  float counter_(float by_volt, float volt, int64_t now_ms, bool charge_ended, bool not_full) {
    if (!(capacity_total_mah() > 0) || now_ms <= 0) return volt;      // capacity not set / no clock
    learned_init_();
    Cycle &c = st->run;
    // Charged: a voltage only a charger gives, or a percent above everything seen in the last day. `charging`
    // alone is not enough — it also starts on a rebound after a load.
    const bool charged = c.running() && ((st->charging && st->chg_peak_v >= cfg.charge_v) ||
                                         by_volt > st->bottom_top + cfg.recharged_pct);
    if (charged) finish_();
    if (st->charging && !c.running()) return st->pct_cnt = volt;   // on the charger the voltage is all there is
    if (not_full) c = Cycle();     // taken as full by mistake and just started
    bool fresh = false;
    if (!c.running()) {
      c = Cycle();
      c.wakes = 1;
      c.p0 = st->full_relax ? 100 : by_volt;
      // right after a charger the voltage is still sinking: less certain than the curve
      c.s0 = st->full_relax ? 1 : (charge_ended || charged || not_full ? 8 : curve_err_(by_volt));
      st->top[0] = st->top[1] = by_volt;
      st->top_ms = now_ms;
      st->save = fresh = true;
    }
    c.p = by_volt;
    if (now_ms - st->top_ms >= HALF_DAY_MS) {
      st->top[1] = st->top[0];
      st->top[0] = by_volt;
      st->top_ms = now_ms;
    } else if (by_volt > st->top[0]) {
      st->top[0] = by_volt;
    }
    // a new low; or the last one was a sag after a load and has passed
    if (fresh || by_volt <= st->bottom.p || now_ms - st->bottom_ms >= HALF_DAY_MS / 2) {
      st->bottom = c;
      st->bottom_ms = now_ms;
      st->bottom_top = fmaxf(st->top[0], st->top[1]);
    }
    float s = left_(c);
    if (cfg.round_percent) s = roundf(s);
    if (after_load_() && !fresh && s > st->pct_cnt) st->pct_cnt = fmaxf(st->pct_cnt, fminf(s, st->sag_top_cnt));
    if (cfg.only_falls && !fresh && !std::isnan(st->pct_cnt) && s > st->pct_cnt && s < st->pct_cnt + cfg.rise_accept_pct)
      s = st->pct_cnt;
    if (!(fabsf(s - st->saved_pct) < 1) || fabsf(c.hours() - st->saved_h) >= 1) st->save = true;
    return st->pct_cnt = s;
  }

  // ---- counter with a current sensor. Unknown: the capacity and the current asleep.
  // At a point of a discharge: measured mAh = capacity x percent drop - sleep_ma x hours asleep.
  // Hours of work tell the capacity, hours of sleep the current asleep (a Kalman step per point).
  void learn_point_(Learned &l, const Cycle &c) const {
    const float d = (c.p0 - c.p) / 100, ts = c.sleep_h();
    const float e = curve_err_(c.p), k = l.cap_mah / 100;
    const float var = k * k * (c.s0 * c.s0 + e * e) + meter_var_(c);
    const float y = c.extra_mah - (l.cap_mah * d - l.sleep_ma * ts);
    float hs = -l.v_ss * ts + l.v_sc * d, hc = -l.v_sc * ts + l.v_cc * d;
    float q = -hs * ts + hc * d;
    if (!(q > 0)) return;
    const float far = y * y / 9 - var;
    if (far > q) {                                  // not the battery or the device it was
      const float f = far / q;
      l.v_ss *= f; l.v_sc *= f; l.v_cc *= f;
      hs *= f; hc *= f;
      q = far;
    }
    const float sum = q + var;
    l.sleep_ma = fmaxf(l.sleep_ma + hs / sum * y, 0);
    l.cap_mah = fminf(fmaxf(l.cap_mah + hc / sum * y, 0.1f * l.cfg_cap), 3 * l.cfg_cap);
    l.v_ss = fmaxf(l.v_ss - hs * hs / sum, 0);
    l.v_sc -= hs * hc / sum;
    l.v_cc = fmaxf(l.v_cc - hc * hc / sum, 0);
  }

  // error of the measured charge squared: the shunt, and asleep one reading stands for the whole sleep
  float meter_var_(const Cycle &c) const {
    const float a = cfg.shunt_err * c.extra_mah, b = 0.1f * c.slept_mah;
    return a * a + b * b;
  }
  // the time awake since the last reading, at current i
  void take_(float i, float v) {
    const float h = st->pend_ms <= (int64_t) cfg.awake_gap_ms ? (float) st->pend_ms / 3600000.0f : 0;
    st->pend_ms = 0;
    if (!st->run.running()) return;
    st->run.extra_mah += i * 1000 * h;              // a short charge is given back
    st->run.wh += v * i * h;
  }

  // p: percent without the counter, volt: percent by the voltage at this moment.
  float counter_current_(float p, float volt, float v_pack, float i, int64_t now_ms) {
    Cycle &c = st->run;
    Learned &l = st->learned;
    take_(i, v_pack);
    st->last_i = i;
    bool charged = false;
    if (st->charging) {
      st->rest_pct = -1;
      charged = c.running() && (st->was_full || p > st->bottom_pct + cfg.recharged_pct);
      if (!charged) {
        if (c.running()) st->pct_cnt = p;
        return p;
      }
    } else {
      const float dt = (float) (now_ms - st->rest_at);
      if (st->rest_pct < 0 || dt < 0) st->rest_pct = volt;
      else st->rest_pct += (1 - expf(-dt / cfg.rest_ms)) * (volt - st->rest_pct);
      st->rest_at = now_ms;
      charged = c.running() && st->rest_pct > st->bottom_top + cfg.recharged_pct;   // charged while asleep
    }
    if (charged) {
      const Cycle z = st->bottom;
      if (z.p0 - z.p >= cfg.learn_min_pct && z.hours() >= 1) {
        l.v_ss += 0.0025f * l.sleep_ma * l.sleep_ma;
        l.v_cc += 0.0004f * l.cap_mah * l.cap_mah;   // the capacity drifts slower
        l.cycles++;
        l.last = z;
      }
      c = Cycle();
      st->save = true;
      if (st->charging) return p;
    }
    bool fresh = false;
    if (!c.running()) {
      c = Cycle();
      c.wakes = 1;
      c.p0 = c.cp = st->was_full ? 100 : (st->soc_cc >= 0 ? st->soc_cc : volt);
      const float e = curve_err_(c.p0);
      c.s0 = st->was_full ? 1 : sqrtf(e * e + 9);   // not full: the voltage is still sinking after the charge
      st->top[0] = st->top[1] = c.p0;
      st->top_ms = now_ms;
      st->rest_pct = c.p0;
      st->save = fresh = true;
    }
    st->was_full = false;
    st->soc_cc = -1;
    c.p = st->rest_pct;
    if (now_ms - st->top_ms >= HALF_DAY_MS) {
      st->top[1] = st->top[0];
      st->top[0] = c.p;
      st->top_ms = now_ms;
    } else if (c.p > st->top[0]) {
      st->top[0] = c.p;
    }
    if (c.p <= c.cp - (c.cp > 15 ? 10 : 4) && fabsf(i) * 1000 < l.cap_mah / 5) {   // not under a heavy load
      learn_point_(l, c);
      c.cp = c.p;
      st->save = true;
    }
    // what is left: the counter, corrected by the voltage
    const float cap = l.cap_mah, ts = c.sleep_h(), used = count_mah_(l, c), d = used / cap;
    const float vc = c.s0 * c.s0 +
        fmaxf(l.v_ss * ts * ts + l.v_cc * d * d - 2 * l.v_sc * ts * d + meter_var_(c), 0) / (cap * cap) * 10000;
    const float load_v = 0.3f * fabsf(i) * (cfg.internal_resistance > 0 ? cfg.internal_resistance : 0.1f) / series();
    const float e = curve_err_(c.p, load_v), byc = c.p0 - d * 100;
    float s = clamp_pct_(byc + vc / (vc + e * e) * (c.p - byc));
    if (fresh) st->bottom_pct = 101;
    if (fresh || s <= st->bottom_pct || now_ms - st->bottom_ms >= HALF_DAY_MS / 2) {
      st->bottom = c;
      st->bottom_pct = s;
      st->bottom_ms = now_ms;
      st->bottom_top = fmaxf(st->top[0], st->top[1]);
    }
    if (!(fabsf(s - st->saved_pct) < 1) || fabsf(c.hours() - st->saved_h) >= 1) st->save = true;
    return st->pct_cnt = s;
  }

  // Discharge rate since the anchor (charge end / first reading / a rise of the percent).
  void rate_(float p, int64_t now_ms, bool charge_ended) {
    if (now_ms <= 0 || std::isnan(p)) return;
    if (st->charging) {
      st->rate_pct0 = -1;   // new anchor after the charge
      return;
    }
    if (charge_ended || st->rate_pct0 < 0 || p > st->rate_pct0 || now_ms < st->rate_ms0) {
      // the old rate stays until the new anchor has enough data
      st->rate_pct0 = p;
      st->rate_ms0 = now_ms;
      return;
    }
    const float drop = st->rate_pct0 - p;
    const int64_t dt = now_ms - st->rate_ms0;
    if (drop >= cfg.rate_min_drop_pct && dt >= (int64_t) cfg.rate_min_ms)
      st->rate_pct_h = drop / ((float) dt / 3600000.0f);
  }

  void report_filter_(float v) {
    if (v <= 0.5f) return;
    uint8_t n_max = cfg.report_avg_n;
    if (n_max < 1) n_max = 1;
    if (n_max > REPORT_MAX_N) n_max = REPORT_MAX_N;
    if (st->report_v > 0 && fabsf(v - st->report_v) > cfg.report_reset_v) {
      st->ring_n = 0;
      st->ring_i = 0;
    }
    st->ring[st->ring_i] = v;
    st->ring_i = (uint8_t) ((st->ring_i + 1) % n_max);
    if (st->ring_n < n_max) st->ring_n++;
    float sum = 0;
    for (uint8_t k = 0; k < st->ring_n; k++) sum += st->ring[k];
    const float avg = sum / st->ring_n;
    if (st->report_v <= 0 || fabsf(avg - st->report_v) >= cfg.report_step_v) st->report_v = roundf(avg * 100.0f) / 100.0f;
  }
};

}  // namespace li_battery_core
