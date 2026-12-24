// Host tests for li_battery_core.h:  make -C tests/host
// The "legacy" functions below are copies of the code li_battery replaces — the Move Sensor BLE
// firmware (voltage only, LiPo) and the HiveScale scales (INA226 voltage + current, Li-ion) —
// and the library must give the same results on the same inputs.
#include "../../components/li_battery/li_battery_core.h"

#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#include <string>
#include <algorithm>

using namespace li_battery_core;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                         \
  do {                                                                   \
    g_checks++;                                                          \
    if (!(c)) {                                                          \
      g_fail++;                                                          \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);           \
    }                                                                    \
  } while (0)
#define CHECK_NEAR(a, b, eps)                                                                 \
  do {                                                                                        \
    g_checks++;                                                                               \
    const double _a = (a), _b = (b);                                                          \
    if (!(std::fabs(_a - _b) <= (eps) || (std::isnan(_a) && std::isnan(_b)))) {               \
      g_fail++;                                                                               \
      std::printf("FAIL %s:%d  %s = %.6f, %s = %.6f\n", __FILE__, __LINE__, #a, _a, #b, _b);  \
    }                                                                                         \
  } while (0)

#include "legacy.h"

// ------------------------------------------------------------------ tests
static Config sensor_cfg() {
  Config c;
  c.curve = builtin_curve(Chemistry::LIPO);
  c.critical_v = 3.50f;
  c.resume_v = 3.65f;
  return c;
}
static Config scales_cfg(float cap) {
  Config c;
  c.curve = builtin_curve(Chemistry::LIION);
  c.capacity_mah = cap;
  c.internal_resistance = 0.14f;
  c.smoothing = 1.0f;
  c.only_falls = false;
  c.round_percent = false;
  return c;
}

static void test_curves() {
  const Curve lipo = builtin_curve(Chemistry::LIPO);
  for (float v = 3.0f; v < 4.4f; v += 0.0007f) CHECK_NEAR(pct_from_voltage(lipo, v), legacy_ms::lipo_pct(v), 1e-4);
  const Curve li = builtin_curve(Chemistry::LIION);
  for (float v = 2.6f; v < 4.4f; v += 0.0007f) CHECK_NEAR(pct_from_voltage(li, v), legacy_hs::calc_soc(v, 0), 1e-4);
  for (Chemistry ch : {Chemistry::LIPO, Chemistry::LIION, Chemistry::LIFEPO4}) {
    const Curve c = builtin_curve(ch);
    for (size_t k = 1; k < c.n; k++) CHECK(c.p[k].v > c.p[k - 1].v && c.p[k].pct >= c.p[k - 1].pct);
    for (float p = 0; p <= 100; p += 0.5f) CHECK_NEAR(pct_from_voltage(c, voltage_from_pct(c, p)), p, 0.02);
  }
  CHECK(std::isnan(pct_from_voltage(lipo, NAN)));
}

// Voltage only: random walks of rest voltage incl. charger jumps, many seeds -> same %, flags, voltages
static void test_sensor_equivalence() {
  std::mt19937 rng(1234);
  std::normal_distribution<float> noise(0, 0.02f);
  std::uniform_real_distribution<float> u(0, 1);
  for (int run = 0; run < 400; run++) {
    legacy_ms::reset();
    State st;
    Estimator e(sensor_cfg(), &st);
    float v = 3.3f + u(rng) * 0.95f;
    for (int k = 0; k < 600; k++) {
      v -= 0.0004f + (u(rng) < 0.01f ? 0.05f : 0);
      if (u(rng) < 0.01f) v += 0.12f + u(rng) * 0.4f;   // charger
      if (v < 3.0f) v = 3.0f;
      if (v > 4.25f) v = 4.25f;
      const float meas = v + noise(rng);
      float tx, rest;
      const int lp = legacy_ms::step(meas, &tx, &rest);
      const float np = e.update_voltage(meas);
      CHECK_NEAR(np, lp, 1e-6);
      CHECK_NEAR(st.vf, rest, 1e-6);
      CHECK_NEAR(e.report_voltage(), tx, 1e-6);
      CHECK(st.low == legacy_ms::bat_low);
      CHECK(st.critical == legacy_ms::bat_crit);
      if (g_fail > 20) return;
    }
  }
}

// Voltage + current: solar days with clouds, charge tail, sleep gaps
static void test_scales_equivalence() {
  std::mt19937 rng(42);
  std::uniform_real_distribution<float> u(0, 1);
  for (int run = 0; run < 200; run++) {
    legacy_hs::reset();
    State st;
    const float cap = u(rng) < 0.15f ? 0 : 8700;
    Estimator e(scales_cfg(cap), &st);
    float soc = 20 + u(rng) * 70;   // "true" charge, only to drive v/i
    uint32_t t = 1000 + (uint32_t) (u(rng) * 5000);
    for (int k = 0; k < 3000; k++) {
      t += 2000;
      const int phase = (k / 300) % 4;   // idle, charge, idle, discharge
      float i = 0.02f;
      if (phase == 1) i = u(rng) < 0.1f ? -0.002f : -0.3f - u(rng) * 0.9f;   // clouds dip to ~0
      if (phase == 3) i = 0.05f + u(rng) * 0.3f;
      if (phase == 0 || phase == 2) i = (u(rng) - 0.5f) * 0.012f;
      soc = fmaxf(0, fminf(100, soc - i * 2 / 3600 * 1000 / 87));
      float v = voltage_from_pct(builtin_curve(Chemistry::LIION), soc) - i * 0.14f + (u(rng) - 0.5f) * 0.004f;
      if (phase == 1 && soc > 97) { v = 4.17f; i = -0.03f; }   // charge taper
      const float lp = legacy_hs::tick(v, i, cap, t);
      const float np = e.update(v, i, (int64_t) t);
      CHECK_NEAR(np, lp, 2e-4);
      CHECK(st.charging == legacy_hs::is_charging_prev);
      CHECK(std::string(status_str(st.status)) == legacy_hs::status(i));
      if (g_fail > 20) return;
    }
  }
}

static void test_series_parallel_power() {
  Config c = scales_cfg(2900);
  c.cells_parallel = 3;
  c.cells_series = 2;
  State st;
  Estimator e(c, &st);
  CHECK_NEAR(e.capacity_total_mah(), 8700, 1e-3);
  const float p = e.update(2 * 3.85f, 0.0f, 1000);
  CHECK_NEAR(p, 50, 1e-3);   // 3.85 V per cell = 50 % on the Li-ion curve
  CHECK_NEAR(e.remaining_mah(), 4350, 0.5);
  CHECK_NEAR(Estimator::power(7.7f, 0.5f), 3.85, 1e-5);
  CHECK_NEAR(Estimator::current_from_power(3.85f, 7.7f), 0.5, 1e-6);
  CHECK(std::isnan(Estimator::current_from_power(1, 0.1f)));
  // time left: 4350 mAh at 0.5 A = 8.7 h
  CHECK_NEAR(e.time_left_h(0.5f), 8.7, 1e-3);
  CHECK(std::isnan(e.time_left_h(-0.2f)));
}

static void test_rescale_and_nan() {
  State st;
  Estimator e(sensor_cfg(), &st);
  e.update_voltage(3.90f);
  e.rescale(1.01f);
  CHECK_NEAR(st.vf, 3.90f * 1.01f, 1e-5);
  const float p = st.percent;
  CHECK_NEAR(e.update_voltage(NAN), p, 0);
  CHECK(st.valid());
  st.magic = 0;
  CHECK(!st.valid());
}


// ---- scenarios with explicit expectations
static void test_voltage_only_rules() {
  State st;
  Estimator e(sensor_cfg(), &st);
  CHECK_NEAR(e.update_voltage(3.85f), 55, 0);           // first reading taken as is
  CHECK_NEAR(e.update_voltage(3.87f), 55, 0);           // small rise without charger: percent stays
  CHECK_NEAR(e.update_voltage(3.84f), 55, 0);           // smoothing: one low reading barely moves it
  for (int k = 0; k < 40; k++) e.update_voltage(3.80f);
  CHECK_NEAR(st.percent, 40, 1);                         // ... a steady fall gets through
  CHECK_NEAR(e.update_voltage(4.00f), 78, 1);           // jump > 0.10 V = charger: accepted at once
  // low / critical with hysteresis
  State s2;
  Estimator e2(sensor_cfg(), &s2);
  e2.update_voltage(3.69f);
  CHECK(s2.low && !s2.critical);                         // 10 %
  e2.update_voltage(3.70f);
  CHECK(s2.low);                                         // 12 %: still low (clears at 15)
  e2.update_voltage(3.49f);
  CHECK(!s2.critical);                                   // one noisy low reading is smoothed away
  for (int k = 0; k < 30; k++) e2.update_voltage(3.49f);
  CHECK(s2.critical);                                    // a steady one gets through
  for (int k = 0; k < 30; k++) e2.update_voltage(3.60f);
  CHECK(s2.critical);                                    // below resume 3.65
  e2.update_voltage(3.80f);                              // recharged (jump)
  CHECK(!s2.critical && !s2.low);
}

static void test_report_voltage() {
  State st;
  Estimator e(sensor_cfg(), &st);
  e.update_voltage(4.00f);
  CHECK_NEAR(e.report_voltage(), 4.00, 1e-6);
  e.update_voltage(4.02f);                               // avg 4.01: change < 0.03 -> keeps 4.00
  CHECK_NEAR(e.report_voltage(), 4.00, 1e-6);
  for (int k = 0; k < 10; k++) e.update_voltage(4.05f);
  CHECK_NEAR(e.report_voltage(), 4.03, 1e-6);            // moved once by >= 0.03, then 4.05 is < 0.03 away
  for (int k = 0; k < 10; k++) e.update_voltage(4.07f);
  CHECK_NEAR(e.report_voltage(), 4.07, 0.0301);          // within one step of the true value
  e.update_voltage(3.80f);                               // jump > 0.15: average restarts
  CHECK_NEAR(e.report_voltage(), 3.80, 1e-6);
}

static void test_charge_cycle() {
  Config c = scales_cfg(2000);
  State st;
  Estimator e(c, &st);
  int64_t t = 1000;
  for (int k = 0; k < 5; k++) e.update(3.80f, 0.0f, t += 2000);   // rest at 40 %
  CHECK_NEAR(st.percent, 40, 0.01);
  CHECK(st.status == Status::IDLE);
  e.update(3.95f, -1.0f, t += 2000);                     // 1 A charge, first update: debounce
  CHECK(!st.charging);
  e.update(3.95f, -1.0f, t += 2000);
  CHECK(st.charging && st.status == Status::CHARGING);
  CHECK_NEAR(st.percent, 40, 0.01);                       // starts from the last rest value, no jump
  for (int k = 0; k < 1800; k++) e.update(3.95f, -1.0f, t += 2000);   // 1 h at 1 A = 1000 mAh
  CHECK_NEAR(st.percent, 90, 0.2);                        // 40 % + 1000/2000 -> 90 %
  e.update(4.16f, -0.03f, t += 2000);                     // tapered off at full voltage
  CHECK_NEAR(st.percent, 100, 0);
  e.update(4.10f, 0.0f, t += 2000);
  e.update(4.10f, 0.0f, t += 2000);
  CHECK(!st.charging);
  CHECK_NEAR(st.percent, 100, 0.01);                      // hold: still counting
  e.update(4.10f, 0.0f, t += 21 * 60 * 1000);             // gap > max_dt: not integrated, hold expired
  CHECK_NEAR(st.percent, 94, 0.01);                       // back to the curve: 4.10 V -> 94 %
  CHECK(st.soc_cc < 0);
}

static void test_sign_trigger_and_no_capacity() {
  Config c = scales_cfg(0);                               // capacity unknown
  c.charge_enter_a = 0;
  c.charge_exit_a = 0;
  c.debounce = 1;
  State st;
  Estimator e(c, &st);
  e.update(3.80f, -0.001f, 1000);
  CHECK(st.charging);                                     // strictly by the sign, at once
  const float p = st.percent;
  e.update(3.85f, -0.5f, 3000);
  CHECK_NEAR(st.percent, p, 0);                           // no capacity: count holds, no integration
  e.update(3.80f, 0.001f, 5000);
  CHECK(!st.charging);
  CHECK(std::isnan(e.remaining_mah()));
}

static void test_ir_compensation_and_lifepo4() {
  Config c = scales_cfg(2900);
  State st;
  Estimator e(c, &st);
  e.update(3.80f - 0.5f * 0.14f, 0.5f, 1000);             // 0.5 A load drops V by I*R
  CHECK_NEAR(st.ocv, 3.80, 1e-4);
  CHECK_NEAR(st.percent, 40, 0.01);
  Config lf;
  lf.curve = builtin_curve(Chemistry::LIFEPO4);
  lf.cells_series = 4;
  lf.critical_v = 2.90f;
  lf.resume_v = 3.10f;
  State s2;
  Estimator e2(lf, &s2);
  CHECK_NEAR(e2.update_voltage(4 * 3.26f), 50, 0);
  CHECK_NEAR(s2.ocv, 13.04, 1e-4);
}

// the scales' GSM Battery Limit: % -> OCV by the same table, then terminal = OCV - I*R
static void test_inverse_like_scales() {
  const float cs[] = { 0.0f, 1.0f, 5.0f,15.0f,25.0f,40.0f,50.0f,60.0f,70.0f,80.0f,88.0f,94.0f,98.0f,100.0f};
  const float cv[] = {2.90f,3.20f,3.40f,3.60f,3.70f,3.80f,3.85f,3.90f,3.95f,4.00f,4.05f,4.10f,4.15f,4.20f};
  const int N = 14;
  const Curve li = builtin_curve(Chemistry::LIION);
  for (float x = 0.5f; x < 100; x += 0.5f) {
    float lim_ocv = cv[N - 1];
    for (int k = 1; k < N; k++)
      if (x <= cs[k]) { lim_ocv = cv[k - 1] + (x - cs[k - 1]) / (cs[k] - cs[k - 1]) * (cv[k] - cv[k - 1]); break; }
    CHECK_NEAR(voltage_from_pct(li, x), lim_ocv, 1e-5);
  }
}

static void test_custom_curve() {
  static const CurvePoint pts[] = {{3.0f, 0}, {3.7f, 50}, {4.2f, 100}};
  Config c;
  c.curve = {pts, 3};
  c.smoothing = 1;
  c.only_falls = false;
  State st;
  Estimator e(c, &st);
  CHECK_NEAR(e.update_voltage(3.35f), 25, 0);
  CHECK_NEAR(e.update_voltage(3.95f), 75, 0);
  CHECK_NEAR(voltage_from_pct(c.curve, 75), 3.95, 1e-5);
}

// ---- voltage-only charge detection (1.2.0), numbers from the Move Sensor BLE history (HA, 14-24.11.2026)
static Config charge_cfg() {
  Config c = sensor_cfg();
  c.charge_detect = true;
  return c;
}
static const int64_t MIN_MS = 60LL * 1000;

static void test_charge_detect_full_cycle() {
  State st;
  Estimator e(charge_cfg(), &st);
  int64_t t = 1000;
  for (int k = 0; k < 30; k++) e.update_voltage(4.07f, t += 5 * MIN_MS);   // resting, 86-88 %
  CHECK(!st.charging);
  CHECK(st.status == Status::DISCHARGING);
  const float before = st.percent;
  e.update_voltage(4.15f, t += 2 * MIN_MS);              // plugged in: +0.08 V, first reading (debounce)
  CHECK(!st.charging);
  e.update_voltage(4.15f, t += 2 * MIN_MS);
  CHECK(st.charging && st.status == Status::CHARGING);
  CHECK(st.percent > before);                             // on the charger the percent may rise
  // real pattern: around 4.17-4.18 V with a reading at the top (4.20+) every few readings
  const float on_charger[] = {4.16f, 4.17f, 4.21f, 4.17f, 4.206f, 4.167f, 4.173f, 4.204f, 4.159f, 4.18f, 4.206f, 4.17f};
  for (float v : on_charger) e.update_voltage(v, t += 2 * MIN_MS);
  CHECK(st.charging);                                     // taper noise (one 4.159) does not end it
  CHECK(!std::isnan(e.time_left_h(NAN)) == false);        // no time left while charging
  e.update_voltage(4.15f, t += 2 * MIN_MS);               // unplugged: rests at 4.15 V for hours
  CHECK(st.charging);
  e.update_voltage(4.15f, t += 2 * MIN_MS);
  CHECK(!st.charging);
  CHECK_NEAR(st.percent, 100, 0);                         // 4.15 V rest = full
  for (int k = 0; k < 100; k++) e.update_voltage(4.15f, t += 5 * MIN_MS);
  CHECK(!st.charging);                                    // 4.15 V rest is NOT charging (old 4.15 threshold was)
}

static void test_charge_detect_rebound_and_partial() {
  // rebound after Wi-Fi load (23.11: 3.98 -> 4.07): looks like a jump, but does not keep rising
  State st;
  Estimator e(charge_cfg(), &st);
  int64_t t = 1000;
  for (int k = 0; k < 40; k++) e.update_voltage(3.98f, t += MIN_MS);
  for (int k = 0; k < 3; k++) e.update_voltage(4.07f, t += MIN_MS);
  CHECK(st.charging);                                     // taken as plugged in at first ...
  for (int k = 0; k < 35; k++) e.update_voltage(4.07f, t += MIN_MS);
  CHECK(!st.charging);                                    // ... dropped after 30 min without a climb
  for (int k = 0; k < 60; k++) e.update_voltage(4.07f, t += MIN_MS);
  CHECK(!st.charging);                                    // and not started again (vf caught up)

  // part charge, unplugged before reaching charge_v
  State s2;
  Estimator e2(charge_cfg(), &s2);
  t = 1000;
  for (int k = 0; k < 20; k++) e2.update_voltage(3.80f, t += 5 * MIN_MS);
  float v = 3.86f;
  for (int k = 0; k < 20; k++, v += 0.01f) e2.update_voltage(v, t += 2 * MIN_MS);   // up to 4.05 V
  CHECK(s2.charging);
  e2.update_voltage(3.99f, t += 2 * MIN_MS);
  e2.update_voltage(3.98f, t += 2 * MIN_MS);
  CHECK(!s2.charging);
  CHECK_NEAR(s2.vf, 3.98f, 1e-5);                         // history restarts from the rest reading
}

static void test_charge_detect_off_and_stale() {
  State st;
  Estimator e(sensor_cfg(), &st);                         // charge_detect off: old behaviour
  for (int k = 0; k < 5; k++) e.update_voltage(4.20f, 1000 + k * MIN_MS);
  CHECK(!st.charging && st.status == Status::UNKNOWN);
  CHECK(std::isnan(e.time_left_h(NAN)));

  State s2;
  Estimator e2(charge_cfg(), &s2);
  e2.update_voltage(4.20f, 1000);
  e2.update_voltage(4.20f, 1000 + MIN_MS);
  CHECK(s2.charging);
  e2.update_voltage(4.10f, 1000 + 4 * 60 * MIN_MS);       // nothing for 4 h: old state dropped, plain reading
  CHECK(!s2.charging);
}

static void test_discharge_rate() {
  State st;
  Estimator e(charge_cfg(), &st);
  int64_t t = 1000;
  e.update_voltage(4.20f, t += MIN_MS);
  e.update_voltage(4.20f, t += MIN_MS);
  CHECK(st.charging);
  e.update_voltage(4.15f, t += MIN_MS);
  e.update_voltage(4.15f, t += MIN_MS);
  CHECK(!st.charging);
  CHECK(std::isnan(e.discharge_rate_pct_h()));
  // 4.15 -> 4.05 V over 36 h (curve 100 -> 85 %). 1.3.0: the first 6 h are the full-charge hold (100 %),
  // the rate is taken from the shown percent after it
  for (int k = 1; k <= 432; k++) e.update_voltage(4.15f - 0.10f * k / 432.0f, t += 5 * MIN_MS);
  CHECK(!std::isnan(e.discharge_rate_pct_h()));
  CHECK_NEAR(e.discharge_rate_pct_h(), (100.0f - st.percent) / 30.0f, 0.02);
  CHECK_NEAR(e.time_left_h(NAN), st.percent / e.discharge_rate_pct_h(), 1e-3);
  CHECK(e.time_left_h(NAN) > 150 && e.time_left_h(NAN) < 500);
  // no clock: rate stays unknown, charge detection still works by readings
  State s2;
  Estimator e2(charge_cfg(), &s2);
  e2.update_voltage(4.20f);
  e2.update_voltage(4.20f);
  CHECK(s2.charging);
  CHECK(std::isnan(e2.discharge_rate_pct_h()));
}

// 1.2.1: unplugged at the top of the charge — the cell rests at 4.16-4.18 V, above the old end line
static void test_charge_detect_off_top() {
  State st;
  Estimator e(charge_cfg(), &st);
  int64_t t = 1000;
  for (int k = 0; k < 10; k++) e.update_voltage(4.07f, t += 5 * MIN_MS);
  e.update_voltage(4.15f, t += 5 * MIN_MS);
  e.update_voltage(4.18f, t += 5 * MIN_MS);
  CHECK(st.charging);
  for (int k = 0; k < 12; k++) e.update_voltage(k % 2 ? 4.20f : 4.21f, t += 5 * MIN_MS);   // constant voltage, 1 h
  CHECK(st.charging);
  e.update_voltage(4.18f, t += 5 * MIN_MS);              // unplugged (24.11, 01:57): settles at 4.16-4.18 V
  CHECK(st.charging);                                     // one reading below the top is not enough
  e.update_voltage(4.17f, t += 5 * MIN_MS);
  CHECK(!st.charging);                                    // 2 readings and 10 min since the last one at the top
  CHECK(st.status == Status::DISCHARGING);

  // Wi-Fi service mode on the charger: a reading every 5 s, 4.17-4.18 V with a 4.20 V spike every 30-80 s
  State s2;
  Estimator e2(charge_cfg(), &s2);
  t = 1000;
  e2.update_voltage(4.20f, t += 5000);
  e2.update_voltage(4.20f, t += 5000);
  CHECK(s2.charging);
  std::mt19937 rng(7);
  std::uniform_int_distribution<int> gap(6, 16);          // 30-80 s
  int next = gap(rng);
  for (int k = 0; k < 720; k++) {                         // 1 h
    const bool spike = --next <= 0;
    if (spike) next = gap(rng);
    e2.update_voltage(spike ? 4.205f : (k % 3 ? 4.175f : 4.18f), t += 5000);
  }
  CHECK(s2.charging);

  // no clock: N readings below the top
  State s3;
  Estimator e3(charge_cfg(), &s3);
  e3.update_voltage(4.20f);
  e3.update_voltage(4.20f);
  CHECK(s3.charging);
  for (int k = 0; k < 5; k++) e3.update_voltage(4.17f);
  CHECK(s3.charging);
  e3.update_voltage(4.17f);
  CHECK(!s3.charging);
}

// 1.3.0: full charge = 100 %, the sinking rest voltage after it does not show as 96 %
static Config full_cfg() {
  Config c = charge_cfg();
  return c;
}
static int64_t charge_to_top(Estimator &e, int64_t t) {
  for (int k = 0; k < 10; k++) e.update_voltage(4.07f, t += 5 * MIN_MS);
  e.update_voltage(4.18f, t += 5 * MIN_MS);
  e.update_voltage(4.19f, t += 5 * MIN_MS);
  for (int k = 0; k < 12; k++) e.update_voltage(k % 2 ? 4.20f : 4.21f, t += 5 * MIN_MS);
  return t;
}

static void test_full_hold() {
  State st;
  Estimator e(full_cfg(), &st);
  int64_t t = charge_to_top(e, 1000);
  CHECK(st.charging);
  // unplugged: 4.17 -> 4.11 V over 6 h (surface charge), the curve alone falls to ~97 %
  float shown_prev = 101;
  bool ended = false;
  for (int k = 0; k < 72; k++) {
    const float v = 4.17f - 0.06f * k / 71.0f;
    e.update_voltage(v, t += 5 * MIN_MS);
    if (!st.charging) {
      ended = true;
      CHECK_NEAR(st.percent, 100, 0);                     // held at 100
    }
  }
  CHECK(ended);
  CHECK(!st.charging);                                    // 4.16-4.17 V rest after the charge is not "charging" again
  CHECK(e.true_percent() < 98);                           // the curve alone would show 96-97
  // hold over: the gap is closed gradually, never a step, never rising, never below the curve
  int64_t t_end = t;
  int steps_big = 0;
  for (float v = 4.11f; v > 3.40f; v -= 0.001f) {
    e.update_voltage(v, t += 20 * MIN_MS);
    if (st.percent > shown_prev) CHECK(false);
    if (shown_prev <= 100 && shown_prev - st.percent > 2) steps_big++;
    CHECK(st.percent >= e.true_percent());
    shown_prev = st.percent;
    if (t - t_end == 20 * MIN_MS) CHECK(st.percent >= 99);  // first reading after the hold
  }
  CHECK(steps_big == 0);
  CHECK(st.percent - e.true_percent() < 0.5f);            // closed at the bottom
  CHECK(!e.full_holding());
}

static void test_full_hold_not_full() {
  // part charge (never at the top): no hold, the curve as is
  State st;
  Estimator e(full_cfg(), &st);
  int64_t t = 1000;
  for (int k = 0; k < 20; k++) e.update_voltage(3.80f, t += 5 * MIN_MS);
  float v = 3.86f;
  for (int k = 0; k < 20; k++, v += 0.01f) e.update_voltage(v, t += 2 * MIN_MS);
  CHECK(st.charging);
  e.update_voltage(3.99f, t += 2 * MIN_MS);
  e.update_voltage(3.98f, t += 2 * MIN_MS);
  CHECK(!st.charging);
  CHECK(!e.full_holding());
  CHECK_NEAR(st.percent, e.true_percent(), 0);

  // reached the top, but the rest voltage falls far (old / weak cell): hold dropped, curve shown
  State s2;
  Estimator e2(full_cfg(), &s2);
  t = charge_to_top(e2, 1000);
  e2.update_voltage(4.17f, t += 5 * MIN_MS);
  e2.update_voltage(4.16f, t += 5 * MIN_MS);
  CHECK(!s2.charging && e2.full_holding());
  for (int k = 0; k < 30; k++) e2.update_voltage(4.02f, t += 5 * MIN_MS);   // 80 %: gap > 10
  CHECK(!e2.full_holding());
  CHECK_NEAR(s2.percent, e2.true_percent(), 0);

  // option off: old behaviour
  Config c = full_cfg();
  c.full_anchor = false;
  State s3;
  Estimator e3(c, &s3);
  t = charge_to_top(e3, 1000);
  for (int k = 0; k < 72; k++) e3.update_voltage(4.17f - 0.06f * k / 71.0f, t += 5 * MIN_MS);
  CHECK(s3.percent < 98);
  CHECK(!e3.full_holding());
}

static void test_full_hold_recharge_and_no_clock() {
  // plugged in again during the hold: charging, then a new hold
  State st;
  Estimator e(full_cfg(), &st);
  int64_t t = charge_to_top(e, 1000);
  e.update_voltage(4.17f, t += 5 * MIN_MS);
  e.update_voltage(4.16f, t += 5 * MIN_MS);
  CHECK(e.full_holding());
  e.update_voltage(4.20f, t += 5 * MIN_MS);
  e.update_voltage(4.20f, t += 5 * MIN_MS);
  CHECK(st.charging && !e.full_holding());

  // no clock: the hold lasts full_relax_n readings
  State s2;
  Estimator e2(full_cfg(), &s2);
  e2.update_voltage(4.20f);
  e2.update_voltage(4.20f);
  CHECK(s2.charging);
  for (int k = 0; k < 6; k++) e2.update_voltage(4.15f);
  CHECK(!s2.charging && e2.full_holding());
  for (int k = 0; k < 80; k++) e2.update_voltage(4.12f);
  CHECK(!e2.full_holding());
  CHECK(s2.percent >= 99);                                // closing starts from 100, not a step to 97
}

// 1.3.0 regression: after the charge the rest at 4.165-4.17 V (above charge_v) restarted "charging" in 1.2.1,
// and nothing ended it until the stale timeout
static void test_no_restart_after_charge() {
  State st;
  Estimator e(charge_cfg(), &st);
  int64_t t = charge_to_top(e, 1000);
  for (int k = 0; k < 4; k++) e.update_voltage(4.17f, t += 5 * MIN_MS);
  CHECK(!st.charging);
  for (int k = 0; k < 20; k++) e.update_voltage(k % 2 ? 4.168f : 4.172f, t += 5 * MIN_MS);
  CHECK(!st.charging);
  e.update_voltage(4.205f, t += 5 * MIN_MS);              // plugged in again: back at the top
  e.update_voltage(4.205f, t += 5 * MIN_MS);
  CHECK(st.charging);
  // the flag clears once the rest falls under charge_v: the level starts a charge again
  State s2;
  Estimator e2(charge_cfg(), &s2);
  t = charge_to_top(e2, 1000);
  for (int k = 0; k < 4; k++) e2.update_voltage(4.17f, t += 5 * MIN_MS);
  for (int k = 0; k < 40; k++) e2.update_voltage(4.14f, t += 5 * MIN_MS);
  CHECK(!s2.chg_after);
}

// ------------------------------------------------------------------ 1.4.0 charge counter
static Config counter_cfg() {
  Config c = charge_cfg();
  c.counter = true;
  c.capacity_mah = 920;
  c.critical_v = 3.30f;
  c.resume_v = 3.45f;
  c.sleep_ma = 0.06f;
  c.awake_ma = 35;
  return c;
}

// A board that sleeps and wakes every 5 min on a battery whose rest voltage follows the curve exactly.
struct Board {
  Estimator &e;
  int64_t t = 1000;
  float soc = 100, cap = 920;
  float sleep_ma = 0.6f, awake_ma = 50;
  float awake_s = 4, load_ma = 0, sag_v = 0;
  float load_said = 1;                    // what the config says of the load, as a part of the truth
  float period_s = 300;

  explicit Board(Estimator &est) : e(est) {}
  float v() const { return voltage_from_pct(e.cfg.curve, soc) - sag_v; }
  // one start: sleep, boot (the clock of the program starts after it), measure, stay awake
  float start(float volt) {
    e.count_sleep((int64_t) ((period_s - awake_s) * 1000) + e.cfg.boot_ms);
    t += (int64_t) (period_s * 1000);
    const float p = e.update_voltage(volt, t);
    e.count_awake((int64_t) (awake_s * 1000) - e.cfg.boot_ms);
    if (load_ma > 0) e.count_load(load_ma * load_said, (int64_t) (awake_s * 1000));
    soc -= (sleep_ma * (period_s - awake_s) + (awake_ma + load_ma) * awake_s) / 3600 / cap * 100;
    if (soc < 0) soc = 0;
    return p;
  }
  float start() { return start(v()); }
  float average_ma() const { return (sleep_ma * (period_s - awake_s) + awake_ma * awake_s) / period_s; }
  void charge() {
    for (float x = v() + 0.08f; x < 4.2f; x += 0.02f) start(x);
    for (int k = 0; k < 12; k++) start(k % 2 ? 4.205f : 4.20f);
    soc = 100;
  }
  void discharge(float to) {
    while (soc > to) start();
  }
};

static void test_counter_times() {
  State st;
  Estimator e(counter_cfg(), &st);
  Board b(e);
  b.charge();
  for (int k = 0; k < 4; k++) b.start();                  // off the charger: a new discharge
  CHECK(!st.charging && e.running().running());
  const uint32_t w0 = e.running().wakes;
  const float h0 = e.running().hours(), a0 = e.running().awake_h();
  for (int k = 0; k < 12 * 24; k++) b.start();            // a day
  CHECK(e.running().wakes - w0 == 12 * 24);
  CHECK_NEAR(e.running().hours() - h0, 24, 0.01);
  CHECK_NEAR(e.running().awake_h() - a0, 12 * 24 * 4.0 / 3600, 0.001);   // the boot time is in it
  CHECK_NEAR(e.running().awake_s(), 4, 0.1);
  e.count_sleep(-5000);                                   // a clock that went back
  e.count_awake(-5000);
  CHECK(e.running().wakes - w0 == 12 * 24);
}

// The start values are 10 times off asleep: one discharge fixes the average, and the forecast with it.
static void test_counter_learns() {
  State st;
  Estimator e(counter_cfg(), &st);
  Board b(e);
  b.charge();
  b.discharge(2);
  CHECK(e.learned().cycles == 0);                         // counted until the battery is charged again
  b.charge();
  CHECK(e.learned().cycles == 1);
  const Cycle &last = e.learned().last;
  CHECK_NEAR(last.p0, 100, 1);
  CHECK_NEAR(last.p, 2, 1);
  CHECK_NEAR(last.hours(), 920 * 0.98f / b.average_ma(), 5);
  CHECK_NEAR(last.awake_s(), 4, 0.1);
  // the next discharge: known from the first day, the percent stays on the battery
  for (int k = 0; k < 12 * 24; k++) b.start();
  CHECK_NEAR(e.average_ma(), b.average_ma(), 0.05 * b.average_ma());
  CHECK_NEAR(e.time_left_h(NAN), b.soc / 100 * 920 / b.average_ma(), 0.05 * 920 / b.average_ma());
  while (b.soc > 3) {
    const float soc = b.soc;
    CHECK_NEAR(b.start(), soc, 2);
  }
  // it moves twice as often now: the average follows without a new discharge
  b.charge();
  CHECK(e.learned().cycles == 2);
  b.awake_s = 12;
  b.discharge(2);
  b.charge();
  CHECK(e.learned().cycles == 3);
  CHECK_NEAR(e.learned().sleep_ma, 0.6, 0.12);            // two rhythms tell the two currents apart
  CHECK_NEAR(e.learned().awake_ma, 50, 5);
}

// Real case — Move Sensor BLE, 920 mAh: percent by the voltage over a whole discharge, hours since the charge.
static void test_counter_real_discharge() {
  static const float D[][2] = {
      {0, 93},   {1, 87},   {14, 86},  {17, 80},  {89, 79},  {105, 78}, {108, 74}, {201, 73}, {202, 71}, {211, 70},
      {226, 69}, {242, 68}, {249, 67}, {264, 66}, {272, 65}, {279, 64}, {317, 63}, {321, 61}, {353, 60}, {355, 59},
      {357, 58}, {359, 49}, {360, 48}, {395, 47}, {402, 46}, {405, 45}, {407, 44}, {414, 43}, {419, 42}, {425, 41},
      {426, 35}, {436, 34}, {442, 29}, {453, 24}, {468, 26}, {488, 25}, {489, 24}, {490, 23}, {496, 22}, {500, 21},
      {501, 20}, {502, 19}, {503, 18}, {505, 17}, {506, 16}, {508, 15}, {509, 14}, {510, 12}, {511, 11}, {512, 10},
      {514, 9},  {515, 8},  {516, 7},  {518, 7}};
  State st;
  Estimator e(counter_cfg(), &st);
  Board b(e);
  b.period_s = 180;
  b.awake_s = 2.3f;
  b.charge();
  const int64_t t0 = b.t;
  for (size_t i = 1; i < sizeof(D) / sizeof(D[0]);) {
    const float h = (float) (b.t - t0) / 3600000.0f;
    if (h >= D[i][0]) {
      i++;
      continue;
    }
    const float k = (h - D[i - 1][0]) / (D[i][0] - D[i - 1][0]);
    b.start(voltage_from_pct(e.cfg.curve, D[i - 1][1] + k * (D[i][1] - D[i - 1][1])));
  }
  CHECK(e.learned().cycles == 0);
  b.soc = 7;
  b.charge();
  const Learned &l = e.learned();
  CHECK(l.cycles == 1);
  CHECK_NEAR(l.last.hours() / 24, 21.6, 0.3);
  CHECK_NEAR(l.last.p, 7, 1.5);                           // the end is the lowest point, not the first charger readings
  CHECK(l.last.p0 >= 85);
  for (int k = 0; k < 20 * 24; k++) b.start(4.12f);       // right after the charge
  CHECK(e.average_ma() > 1.2f && e.average_ma() < 1.6f);
  CHECK(e.time_left_h(NAN) / 24 > 23 && e.time_left_h(NAN) / 24 < 31);
}

// Flat battery: RTC memory is gone, the flash copy goes on. Charged while it was off or not.
static void test_counter_restore() {
  Saved flash;
  State st;
  Estimator e(counter_cfg(), &st);
  Board b(e);
  int saves = 0;
  b.charge();
  while (b.soc > 0) {
    b.start();
    if (e.save_due()) {
      flash = e.to_save();
      saves++;
    }
  }
  CHECK(saves > 600 && saves < 800);                      // once an hour, 731 h
  const uint32_t wakes = e.running().wakes;
  CHECK(flash.run.wakes + 14 > wakes);

  State s2;                                               // power is back with the charger
  Estimator e2(counter_cfg(), &s2);
  CHECK(e2.restore(flash));
  e2.count_start();
  Board b2(e2);
  b2.soc = 10;
  b2.charge();
  CHECK(e2.learned().cycles == 1);
  CHECK(e2.learned().last.wakes == flash.run.wakes || e2.learned().last.wakes == flash.run.wakes + 1);
  CHECK(e2.learned().last.p < 2);
  CHECK(e2.save_due());

  State s3;                                               // charged with the board off: full at the first reading
  Estimator e3(counter_cfg(), &s3);
  CHECK(e3.restore(flash));
  e3.count_start();
  e3.update_voltage(4.13f, 5000);
  CHECK(e3.learned().cycles == 1);
  CHECK(e3.running().running() && e3.running().p0 > 95);

  Saved half;                                             // only a restart halfway: goes on
  State s4;
  Estimator e4(counter_cfg(), &s4);
  Board b4(e4);
  b4.charge();
  b4.discharge(50);
  half = e4.to_save();
  State s5;
  Estimator e5(counter_cfg(), &s5);
  CHECK(e5.restore(half));
  e5.count_start();
  const float p = e5.update_voltage(b4.v() + 0.015f, 5000);   // not smoothed yet
  CHECK_NEAR(p, 57, 1);                                   // by the voltage: nothing learned yet
  CHECK(e5.learned().cycles == 0 && e5.running().wakes == half.run.wakes + 1);

  Saved junk;
  CHECK(!e5.restore(junk));
  CHECK(e5.running().wakes == half.run.wakes + 1);
}

// Wi-Fi pulls the voltage down for an hour and it comes back: still the same discharge.
static void test_counter_sag() {
  State st;
  Estimator e(counter_cfg(), &st);
  Board b(e);
  b.charge();
  for (int d = 0; b.soc > 3; d++) {
    for (int k = 0; k < 12 * 24 && b.soc > 3; k++) {
      b.sag_v = (d % 3 == 1 && k < 12) ? 0.05f : (k < 24 && d % 3 == 1 ? 0.02f : 0);
      b.start();
    }
  }
  CHECK(e.learned().cycles == 0);
  CHECK(e.running().p0 > 98);
  CHECK_NEAR(e.running().hours(), 920 * 0.97 / b.average_ma(), 8);
}

// A load the device knows about does not spoil the sleep current.
static void test_counter_load() {
  float learned[2];
  for (int known = 0; known < 2; known++) {
    State st;
    Estimator e(counter_cfg(), &st);
    Board b(e);
    b.charge();
    for (int k = 0; b.soc > 2; k++) {
      const bool wifi = k % (12 * 24 * 3) == 100;         // 5 min of Wi-Fi every 3 days
      b.awake_s = wifi ? 299 : 4;
      if (wifi && known) {
        b.load_ma = 100;
        b.start();
        b.load_ma = 0;
      } else if (wifi) {
        b.awake_ma = 150;
        b.start();
        b.awake_ma = 50;
      } else {
        b.start();
      }
    }
    b.charge();
    CHECK(e.learned().cycles == 1);
    b.awake_s = 4;
    learned[known] = (e.learned().sleep_ma * 296 + e.learned().awake_ma * 4) / 300;
  }
  CHECK_NEAR(learned[1], (0.6 * 296 + 50 * 4) / 300, 0.04);
  CHECK(learned[0] > learned[1]);
}

// The current of a load is learned too: Wi-Fi takes 100 mA, the config says 60. And with it on the time left is hours.
static void test_counter_load_learned() {
  State st;
  Estimator e(counter_cfg(), &st);
  Board b(e);
  b.load_said = 0.6f;
  for (int cycle = 0; cycle < 4; cycle++) {
    b.charge();
    for (int k = 0; b.soc > 2; k++) {
      const bool wifi = k % (12 * 24 * 4) < 12;           // an hour of Wi-Fi every 4 days
      b.load_ma = wifi ? 100 : 0;
      b.awake_s = wifi ? 299 : 4;
      b.start();
    }
    b.load_ma = 0;
    b.awake_s = 4;
  }
  b.charge();
  const Learned &l = e.learned();
  printf("load learned: %.3f mA asleep, %.1f awake, x%.2f (1.67)\n", l.sleep_ma, l.awake_ma, l.load_k);
  CHECK(l.cycles == 4);
  CHECK(l.load_k > 1.2f && l.load_k < 2.1f);
  CHECK_NEAR(l.awake_ma + l.load_k * 60, 150, 25);
  for (int k = 0; k < 12 * 48; k++) b.start();            // two days on the battery
  CHECK(std::isnan(e.loaded_ma()));
  const float days = e.time_left_h(NAN) / 24;
  e.load_ma = 60;
  const float hours = e.time_left_h(NAN);
  CHECK_NEAR(hours, e.st->percent / 100 * b.cap / 150, 1.5);
  CHECK(days * 24 > hours * 5);
  e.load_ma = 0;
  CHECK_NEAR(e.time_left_h(NAN) / 24, days, 0.01);
}

// 2026-12-23, Move Sensor: 92 %, Wi-Fi on for some minutes, the voltage sags to 89 %, Wi-Fi off, the voltage is
// back — and the percent stayed at 89. It must come back, but never above what it was, and not much later.
static void test_percent_after_load() {
  for (int late = 0; late < 2; late++) {
    State st;
    Estimator e(counter_cfg(), &st);
    const float v92 = voltage_from_pct(e.cfg.curve, 92), v88 = voltage_from_pct(e.cfg.curve, 88);
    int64_t t = 1000;
    auto read = [&](float v, int n, int64_t step) {
      float p = 0;
      for (int k = 0; k < n; k++) p = e.update_voltage(v, t += step);
      return p;
    };
    CHECK_NEAR(read(v92, 30, 600000), 92, 0.6);
    e.load_ma = 60;
    CHECK_NEAR(read(v88, 60, 5000), 88, 0.6);               // five minutes of Wi-Fi
    CHECK_NEAR(read(v92, 3, 5000), 88, 0.6);                // Wi-Fi still on: no rise
    e.load_ma = 0;
    if (late) t += 4 * 3600000LL;                           // nothing read for hours: the old rule again
    CHECK_NEAR(read(v92, 16, 600000), late ? 88 : 92, 0.6);
    CHECK(!st.charging);
    if (!late) {
      CHECK_NEAR(read(voltage_from_pct(e.cfg.curve, 95), 1, 600000), 92, 0.6);
      CHECK_NEAR(read(voltage_from_pct(e.cfg.curve, 95), 30, 600000), 92, 0.6);   // not above the percent before
    }
  }
}

// Without loads their current stays as it was set, also when a discharge is far off.
static void test_counter_load_unused() {
  State st;
  Estimator e(counter_cfg(), &st);
  Board b(e);
  b.sleep_ma = 5;
  for (int cycle = 0; cycle < 3; cycle++) {
    b.charge();
    while (b.soc > 2) b.start();
  }
  b.charge();
  CHECK(e.learned().cycles == 3);
  CHECK_NEAR(e.learned().load_k, 1, 1e-6);
  CHECK(e.learned().v_kk < 0.3f);
}

// Noise and a curve that is off: the percent never rises between charges and stays closer than the curve alone.
static void test_counter_percent() {
  std::mt19937 rng(7);
  std::normal_distribution<float> noise(0, 0.006f);
  State st;
  Estimator e(counter_cfg(), &st);
  Board b(e);
  auto off = [](float soc) { return 0.025f * std::sin(soc / 100 * 2 * 3.14159f); };   // this cell is not the table
  double err = 0, err_curve = 0;
  for (int c = 0; c < 3; c++) {
    b.charge();
    float prev = 101;
    int k = 0;
    while (b.soc > 1) {
      const float soc = b.soc, p = b.start(b.v() + off(soc) + noise(rng));
      if (++k > 6) {
        CHECK(p <= prev);
        prev = p;
      }
      if (c == 2) {
        err += (p - soc) * (p - soc);
        err_curve += (e.true_percent() - soc) * (e.true_percent() - soc);
      }
    }
  }
  CHECK(e.learned().cycles == 2);
  CHECK(err < 0.4 * err_curve);

  Config c = counter_cfg();                               // counted, but the percent is left alone
  c.counter_percent = false;
  Config plain = c;
  plain.counter = false;
  State s1, s2;
  Estimator e1(c, &s1), e2(plain, &s2);
  Board b1(e1), b2(e2);
  b1.charge();
  b2.charge();
  while (b1.soc > 1) CHECK(b1.start() == b2.start());
  CHECK(s1.run.wakes > 1000 && s2.run.wakes == 0);
}

// 100 different boards and cells: the curve of the cell is not the table, the capacity is not the label, the
// currents are not the start values, some days Wi-Fi is on. The counter must halve the error of the percent.
static void test_counter_cells() {
  static const int CELLS = 100, CYCLES = 3;
  std::mt19937 rng(5);
  std::uniform_real_distribution<float> U(0, 1);
  std::normal_distribution<float> N(0, 1);
  const Curve curve = builtin_curve(Chemistry::LIPO);
  double err[CYCLES] = {0}, err_curve[CYCLES] = {0};
  int n[CYCLES] = {0};
  for (int cell = 0; cell < CELLS; cell++) {
    float a[4];
    auto rest_v = [&](float soc) {
      float off = 0;
      for (int k = 0; k < 4; k++) off += a[k] * std::sin((float) (k + 1) * 3.14159f * soc / 100);
      return voltage_from_pct(curve, soc) + off * std::min(1.0f, std::min(soc / 8, (100 - soc) / 5 + 0.3f));
    };
    for (bool falls = false; !falls;) {                   // the rest voltage of a real cell only falls
      for (float &x : a) x = 0.016f * N(rng);
      falls = true;
      for (int p = 0; p < 100; p++) falls = falls && rest_v(p + 1) - rest_v(p) > 0.0004f;
    }
    State st;
    Estimator e(counter_cfg(), &st);
    Board b(e);
    b.cap = 920 * (0.85f + 0.2f * U(rng));
    b.sleep_ma = 0.05f * std::pow(24.0f, U(rng));         // 0.05-1.2 mA
    const float awake_ma = 30 + 40 * U(rng), awake_s = 2 + 6 * U(rng);
    b.charge();
    for (int c = 0; c < CYCLES; c++) {
      float relax = 0.03f, sag = 0, busy = 1;
      int wifi = 0, k = 0;
      while (b.soc > 0) {
        if (k % 288 == 0) {                               // a new day
          busy = 0.7f + 0.6f * U(rng);
          if (U(rng) < 0.15f) wifi = 2 + (int) (10 * U(rng));
        }
        b.awake_s = wifi > 0 ? 299 : awake_s * busy;
        b.awake_ma = awake_ma;
        b.load_ma = wifi > 0 ? 60 : 0;
        if (wifi > 0) sag = 0.04f;
        if (wifi > 0) wifi--;
        const float soc = b.soc, p = b.start(rest_v(soc) + relax - sag + 0.006f * N(rng));
        relax *= 0.96f;
        sag *= 0.92f;
        if (++k > 24) {
          err[c] += (p - soc) * (p - soc);
          err_curve[c] += (e.true_percent() - soc) * (e.true_percent() - soc);
          n[c]++;
        }
      }
      b.load_ma = 0;
      b.awake_s = 4;
      b.charge();
      CHECK((int) e.learned().cycles == c + 1);
    }
  }
  for (int c = 0; c < CYCLES; c++) {
    err[c] = std::sqrt(err[c] / n[c]);
    err_curve[c] = std::sqrt(err_curve[c] / n[c]);
    std::printf("counter, %d cells, discharge %d: percent off by %.1f (voltage alone %.1f)\n", CELLS, c + 1, err[c],
                err_curve[c]);
  }
  CHECK(err[0] < 1.05 * err_curve[0]);                    // nothing learned yet: as good as before
  CHECK(err[1] < 0.6 * err_curve[1]);
  CHECK(err[2] < 0.55 * err_curve[2]);
}

// Start values that were measured: the counter is used from the first discharge.
static void test_counter_measured() {
  Config c = counter_cfg();
  c.sleep_ma = 0.65f;
  c.awake_ma = 46;
  c.start_err = 0.15f;
  State st;
  Estimator e(c, &st);
  Board b(e);
  b.charge();
  for (int k = 0; k < 12 * 24 + 6; k++) b.start();
  CHECK_NEAR(e.average_ma(), b.average_ma(), 0.08 * b.average_ma());
  CHECK_NEAR(e.time_left_h(NAN), b.soc / 100 * 920 / b.average_ma(), 0.08 * 920 / b.average_ma());
  double err = 0, err_curve = 0;
  while (b.soc > 1) {
    const float soc = b.soc, p = b.start(b.v() + 0.02f);   // a cell 20 mV above the table
    err += (p - soc) * (p - soc);
    err_curve += (e.true_percent() - soc) * (e.true_percent() - soc);
  }
  CHECK(err < 0.4 * err_curve);

  // a guess is not shown and not used while the fall of the percent is known
  State s2;
  Estimator e2(counter_cfg(), &s2);
  Board b2(e2);
  b2.charge();
  while (b2.soc > 50) {
    const float p = b2.start();
    CHECK(p == s2.pct_volt);
  }
  CHECK_NEAR(e2.time_left_h(NAN), s2.percent / s2.rate_pct_h, 1e-3);
}

static void test_counter_without() {
  // no capacity or no clock: the curve, and the rate since the charge for the time left
  Config c = counter_cfg();
  c.capacity_mah = 0;
  Config plain = c;
  plain.counter = false;
  State s1, s2;
  Estimator e1(c, &s1), e2(plain, &s2);
  Board b1(e1), b2(e2);
  b1.charge();
  b2.charge();
  while (b1.soc > 60) CHECK(b1.start() == b2.start());
  CHECK(std::isnan(e1.average_ma()));
  CHECK(e1.time_left_h(NAN) > 0);
  CHECK_NEAR(e1.time_left_h(NAN), e2.time_left_h(NAN), 1e-3);
  CHECK(!e2.save_due());

  State s3;
  Estimator e3(counter_cfg(), &s3);
  for (int k = 0; k < 50; k++) e3.update_voltage(3.9f);
  CHECK_NEAR(s3.percent, 64, 1);
  CHECK(!e3.running().running());

  // other start values in the config: learned anew
  State s4;
  Estimator e4(counter_cfg(), &s4);
  Board b4(e4);
  b4.charge();
  b4.discharge(5);
  b4.charge();
  CHECK(e4.learned().cycles == 1);
  e4.cfg.sleep_ma = 0.3f;
  b4.start();
  CHECK(e4.learned().cycles == 0 && e4.learned().sleep_ma == 0.3f);
}

// ------------------------------------------------------------------ 1.5.0 the counter with a current sensor
static Config meter_cfg() {
  Config c;
  c.curve = builtin_curve(Chemistry::LIION);
  c.capacity_mah = 3000;
  c.internal_resistance = 0.1f;
  c.smoothing = 1;
  c.only_falls = false;
  c.round_percent = false;
  c.counter = c.counter_current = true;
  return c;
}

// An always-on (or sleeping) device with a meter; the real cell is not the one in the config.
struct Meter {
  Estimator &e;
  int64_t t = 1000;
  float soc = 50, cap = 2500, r = 0.1f, gain = 1, a[3] = {0, 0, 0};
  explicit Meter(Estimator &est) : e(est) {}
  float rest_v() const {
    float off = 0;
    for (int k = 0; k < 3; k++) off += a[k] * std::sin((float) (k + 1) * 3.14159f * soc / 100);
    return voltage_from_pct(e.cfg.curve, soc) + off;
  }
  float tick(float i, float s = 5) {
    t += (int64_t) (s * 1000);
    e.count_awake((int64_t) (s * 1000));
    soc = std::min(100.0f, std::max(0.0f, soc - i * 1000 * s / 3600 / cap * 100));
    return e.update(rest_v() - i * r, i * gain, t);
  }
  void sleep(float s, float ma) {
    t += (int64_t) (s * 1000);
    e.count_sleep((int64_t) (s * 1000));
    soc = std::max(0.0f, soc - ma * s / 3600 / cap * 100);
  }
  void charge() {
    while (soc < 99.9f) tick(-0.8f);
    for (int k = 0; k < 10; k++) tick(-0.03f);              // tapered off: full
  }
};

static void test_meter_capacity() {
  static const int CELLS = 60, CYCLES = 3;
  std::mt19937 rng(11);
  std::uniform_real_distribution<float> U(0, 1);
  std::normal_distribution<float> N(0, 1);
  double err[CYCLES] = {0}, volt[CYCLES] = {0}, cap_err = 0;
  long n[CYCLES] = {0};
  for (int cell = 0; cell < CELLS; cell++) {
    State st;
    Estimator e(meter_cfg(), &st);
    Meter m(e);
    m.cap = 3000 * (0.65f + 0.4f * U(rng));
    m.gain = 1 + 0.007f * N(rng);
    for (float &x : m.a) x = 0.015f * N(rng);
    m.charge();
    for (int c = 0; c < CYCLES; c++) {
      while (m.soc > 0.5f) {
        const float p = m.tick(U(rng) < 0.1f ? 0.5f : 0.06f);
        err[c] += (p - m.soc) * (p - m.soc);
        volt[c] += (st.pct_true - m.soc) * (st.pct_true - m.soc);
        n[c]++;
      }
      m.charge();
      CHECK((int) e.learned().cycles == c + 1);
    }
    CHECK_NEAR(e.learned_capacity_mah(), m.cap, 0.12 * m.cap);
    cap_err += std::fabs(e.learned().cap_mah / m.cap - 1);
  }
  for (int c = 0; c < CYCLES; c++)
    std::printf("meter, %d cells, discharge %d: percent off by %.1f (voltage alone %.1f)\n", CELLS, c + 1,
                std::sqrt(err[c] / n[c]), std::sqrt(volt[c] / n[c]));
  std::printf("meter: capacity off by %.1f %% after %d discharges\n", cap_err / CELLS * 100, CYCLES);
  CHECK(cap_err / CELLS < 0.05);
  CHECK(err[2] / n[2] < 0.36 * volt[2] / n[2]);
}

static void test_meter_counts() {
  State st;
  Estimator e(meter_cfg(), &st);
  Meter m(e);
  m.charge();
  for (int k = 0; k < 720 * 5; k++) m.tick(0.1f);           // 5 h at 100 mA
  CHECK_NEAR(e.used_mah(e.running()), 500, 2);
  CHECK_NEAR(e.used_wh(e.running()), 0.5 * 4.1, 0.1);
  CHECK_NEAR(e.average_ma(), 100, 1);
  CHECK_NEAR(e.time_left_h(3.0f), e.remaining_mah() / 100, 0.5);   // the average, not this second
  // a short charge is given back, it is the same discharge
  for (int k = 0; k < 360; k++) m.tick(-0.2f);
  CHECK(std::isnan(e.time_left_h(-0.2f)));
  for (int k = 0; k < 10; k++) m.tick(0.1f);
  CHECK_NEAR(e.used_mah(e.running()), 401, 3);
  CHECK(e.running().p0 == 100 && e.learned().cycles == 0);
  // nobody read the meter for an hour while awake: not counted
  const float u = e.running().extra_mah;
  m.tick(0.1f, 3600);
  CHECK(e.running().extra_mah == u);
  // restart: goes on from flash
  while (m.soc > 60) m.tick(0.1f);
  const Saved flash = e.to_save();
  State s2;
  Estimator e2(meter_cfg(), &s2);
  CHECK(e2.restore(flash));
  e2.count_start();
  Meter m2(e2);
  m2.soc = m.soc;
  m2.tick(0.1f);
  CHECK(e2.running().p0 == 100 && e2.learned().cap_mah == e.learned().cap_mah);
  // another capacity in the config: learned anew
  e2.cfg.capacity_mah = 5000;
  m2.tick(0.1f);
  CHECK(e2.learned().cfg_cap == 5000);
  e2.cfg.capacity_mah = 0;                                  // not set: the voltage
  CHECK_NEAR(m2.tick(0.1f), s2.pct_true, 1e-3);
}

// Mostly asleep with something left on: hours of work show the capacity, hours of sleep the current asleep.
static void test_meter_sleep() {
  State st;
  Estimator e(meter_cfg(), &st);
  Meter m(e);
  m.charge();
  while (m.soc > 60) m.tick(0.2f);
  while (m.soc > 0.5f) {
    for (int k = 0; k < 12; k++) m.tick(0.2f);
    m.sleep(3600, 8);
  }
  CHECK_NEAR(e.learned().cap_mah, 2500, 125);
  CHECK_NEAR(e.learned().sleep_ma, 8, 1.5);
  CHECK_NEAR(e.used_mah(e.running()), 2500, 150);
  m.soc = 70;                                               // charged by the sun while asleep
  m.sleep(3600, 0);
  m.tick(0.2f);
  CHECK(e.learned().cycles == 1 && e.running().running());
}

// 1.5.1: a scale: 2 h asleep at 30 mA with the meter on, a minute awake. Nearly all of it is used asleep.
static void test_meter_measured_sleep() {
  std::mt19937 rng(5);
  std::uniform_real_distribution<float> U(0, 1);
  std::normal_distribution<float> N(0, 1);
  double cap_err = 0;
  for (int cell = 0; cell < 40; cell++) {
    State st;
    Estimator e(meter_cfg(), &st);
    Meter m(e);
    m.cap = 3000 * (0.65f + 0.4f * U(rng));
    m.gain = 1 + 0.007f * N(rng);
    for (float &x : m.a) x = 0.015f * N(rng);
    m.charge();
    while (m.soc > 0.5f) {
      const float ma = 30 + 2 * N(rng);
      m.sleep(7200, ma);
      e.sleep_measured(7200000 - e.cfg.boot_ms, ma * m.gain + 0.5f * N(rng));
      for (int k = 0; k < 12; k++) m.tick(0.2f);
    }
    CHECK(e.running().sleep_h() < 0.01f && e.running().slept_ms > 0);
    CHECK_NEAR(e.used_mah(e.running()), m.cap, 0.04 * m.cap);
    CHECK_NEAR(e.average_ma(), 31.4, 1.5);
    CHECK_NEAR(e.learned_capacity_mah(), m.cap, 0.15 * m.cap);
    cap_err += std::fabs(e.learned().cap_mah / m.cap - 1);
  }
  std::printf("meter, asleep measured: capacity off by %.1f %% after 1 discharge\n", cap_err / 40 * 100);
  CHECK(cap_err / 40 < 0.06);
}

// The seconds between the last reading and the sleep are counted too, at that current.
static void test_meter_before_sleep() {
  State st;
  Estimator e(meter_cfg(), &st);
  Meter m(e);
  m.charge();
  for (int k = 0; k < 3; k++) m.tick(0.36f);                // the end of the charge takes two readings
  const float u = e.running().extra_mah;
  e.count_awake(10000);
  e.count_sleep(60000);
  CHECK_NEAR(e.running().extra_mah - u, 1.0, 1e-3);
  e.sleep_measured(61000, 5);                               // longer than the sleep: refused
  CHECK(e.running().slept_ms == 0);
  e.sleep_measured(50000, NAN);
  CHECK(e.running().slept_ms == 0);
}

// Anything in any order: the numbers stay sane.
static void test_fuzz() {
  std::mt19937 rng(17);
  std::uniform_real_distribution<float> U(0, 1);
  for (int run = 0; run < 400; run++) {
    State st;
    Config cfg = run % 2 ? meter_cfg() : counter_cfg();
    Estimator e(cfg, &st);
    int64_t t = 1000;
    float v = 3.0f + 1.2f * U(rng);
    Saved flash;
    for (int k = 0; k < 400; k++) {
      const float r = U(rng);
      const int64_t dt = (int64_t) (r < 0.9f ? 5000 * U(rng) : 4e7f * U(rng));
      t += dt;
      if (U(rng) < 0.2f) {
        e.count_sleep(dt);
        if (U(rng) < 0.5f) e.sleep_measured((int64_t) (dt * 1.2f * U(rng)), 200 * (U(rng) - 0.3f));
      } else {
        e.count_awake(dt);
      }
      v = std::min(4.3f, std::max(0.0f, v + 0.4f * (U(rng) - 0.5f)));
      const float q = U(rng), vv = q < 0.02f ? NAN : v, i = q > 0.98f ? NAN : 3 * (U(rng) - 0.4f);
      if (run % 2 && !std::isnan(i)) e.update(vv, i, t);
      else e.update_voltage(vv, t);
      if (U(rng) < 0.02f) t -= 100000;                      // the clock went back
      if (e.save_due()) flash = e.to_save();
      if (U(rng) < 0.01f) {
        st.reset();
        e.restore(flash);
        e.count_start();
      }
      if (U(rng) < 0.005f) e.cfg.capacity_mah = 4000 * U(rng);
      const Learned &l = st.learned;
      CHECK(std::isnan(st.percent) || (st.percent >= 0 && st.percent <= 100));
      CHECK(std::isfinite(l.cap_mah) && std::isfinite(l.sleep_ma) && std::isfinite(l.awake_ma));
      CHECK(l.v_ss >= 0 && l.v_cc >= 0 && std::isfinite(l.v_sc) && std::isfinite(l.v_ss) && std::isfinite(l.v_cc));
      CHECK(std::isfinite(st.run.extra_mah) && std::isfinite(st.run.wh) && st.run.sleep_ms >= 0 && st.run.slept_ms >= 0);
      const float ma = e.average_ma(), left = e.time_left_h(0.1f);
      CHECK(std::isnan(ma) || (ma > 0 && std::isfinite(ma)));
      CHECK(std::isnan(left) || (left >= 0 && std::isfinite(left)));
    }
  }
}

int main() {
  test_curves();
  test_sensor_equivalence();
  test_scales_equivalence();
  test_series_parallel_power();
  test_rescale_and_nan();
  test_voltage_only_rules();
  test_report_voltage();
  test_charge_cycle();
  test_sign_trigger_and_no_capacity();
  test_ir_compensation_and_lifepo4();
  test_custom_curve();
  test_inverse_like_scales();
  test_charge_detect_full_cycle();
  test_charge_detect_rebound_and_partial();
  test_charge_detect_off_and_stale();
  test_discharge_rate();
  test_charge_detect_off_top();
  test_no_restart_after_charge();
  test_full_hold();
  test_full_hold_not_full();
  test_full_hold_recharge_and_no_clock();
  test_counter_times();
  test_counter_learns();
  test_counter_real_discharge();
  test_counter_restore();
  test_counter_sag();
  test_counter_load();
  test_counter_load_learned();
  test_counter_load_unused();
  test_percent_after_load();
  test_counter_percent();
  test_counter_cells();
  test_counter_measured();
  test_counter_without();
  test_meter_capacity();
  test_meter_counts();
  test_meter_sleep();
  test_meter_measured_sleep();
  test_meter_before_sleep();
  test_fuzz();
  std::printf("%s: %d checks, %d failed\n", g_fail ? "FAILED" : "OK", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
