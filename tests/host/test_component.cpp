// The component itself (li_battery.cpp) through the life of a board with the charge counter: deep sleep,
// restarts, a flat battery. ESPHome is replaced by stubs/ — time, RTC memory and flash move by hand.
#include "../../components/li_battery/li_battery.cpp"

#include <cstdio>
#include <memory>

using namespace esphome;
using namespace esphome::li_battery;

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
    if (!(std::fabs(_a - _b) <= (eps))) {                                                     \
      g_fail++;                                                                               \
      std::printf("FAIL %s:%d  %s = %.6f, %s = %.6f\n", __FILE__, __LINE__, #a, _a, #b, _b);  \
    }                                                                                         \
  } while (0)

struct Board {
  static constexpr uint32_t BOOT_MS = 200;
  float soc = 100;
  bool counter = true;
  std::unique_ptr<LiBattery> bat;
  sensor::Sensor percent, average, on_battery, starts, start_time, time_left;
  text_sensor::TextSensor last;

  // a start of the program; RTC memory lives only through deep sleep
  void boot(bool from_sleep) {
    if (!from_sleep)
      for (auto &s : rtc_states) s = State();
    rtc_used = 0;
    restart_list = nullptr;   // a new program
    pass(BOOT_MS);
    world::millis = 0;
    bat = std::make_unique<LiBattery>();
    bat->set_restore(Restore::RTC);
    bat->capacity().value = 920;
    bat->low().value = 10;
    bat->critical().value = 3.30f;
    bat->resume().value = 3.45f;
    Config &c = bat->core_config();
    c.charge_detect = true;
    c.counter = counter;
    c.sleep_ma = 0.06f;
    c.awake_ma = 35;
    bat->set_counter_key(42);
    bat->set_percent_sensor(&percent);
    bat->set_average_current_sensor(&average);
    bat->set_on_battery_sensor(&on_battery);
    bat->set_starts_sensor(&starts);
    bat->set_start_time_sensor(&start_time);
    bat->set_time_left_sensor(&time_left);
    bat->set_last_discharge_text_sensor(&last);
    pass(30);
    bat->setup();
  }
  void pass(uint32_t ms) {
    world::millis += ms;
    world::rtc_us += ms * 1000ULL;
  }
  void sleep(uint32_t ms) {
    bat->on_safe_shutdown();
    bat.reset();
    pass(ms);
    boot(true);
  }
  void restart() {
    bat->on_safe_shutdown();
    if (counter) world::on_restart();
    boot(false);
  }
  void power_loss() {   // no goodbye; the RTC clock starts over
    bat.reset();
    world::rtc_us = 0;
    boot(false);
  }
  // 5 min: awake 4 s in all (0.2 s of it the boot), the rest asleep at 0.6 mA
  void start(float v) {
    pass(500);
    bat->process_voltage(v);
    pass(4000 - BOOT_MS - 530);
    sleep(296000);
    soc -= (0.6f * 296 + 50 * 4) / 3600 / 920 * 100;
    if (soc < 0) soc = 0;
  }
  float v() const { return ::li_battery_core::voltage_from_pct(::li_battery_core::builtin_curve(Chemistry::LIPO), soc); }
  void discharge(float to) {
    while (soc > to) start(v());
  }
  void charge() {
    for (float x = v() + 0.08f; x < 4.2f; x += 0.02f) start(x);
    for (int k = 0; k < 12; k++) start(k % 2 ? 4.205f : 4.20f);
    soc = 100;
  }
};

static void test_sleep_and_awake() {
  world::flash.clear();
  Board b;
  b.boot(false);
  b.charge();
  for (int k = 0; k < 4; k++) b.start(b.v());
  const Cycle c0 = b.bat->discharge();
  CHECK(c0.running());
  for (int k = 0; k < 288; k++) b.start(b.v());
  const Cycle c1 = b.bat->discharge();
  CHECK(c1.wakes - c0.wakes == 288);
  CHECK_NEAR(c1.hours() - c0.hours(), 24, 0.01);
  CHECK_NEAR(c1.awake_h() - c0.awake_h(), 288 * 4.0 / 3600, 0.01);
  CHECK_NEAR(b.starts.state, c1.wakes, 1);
  CHECK_NEAR(b.on_battery.state, c1.hours(), 0.1);
  CHECK_NEAR(b.start_time.state, 4, 0.1);
}

static void test_life() {
  world::flash.clear();
  Board b;
  b.boot(false);
  b.charge();
  b.discharge(50);
  // a restart (update over the air): RTC memory is lost, the counting goes on from flash
  const Cycle before = b.bat->discharge();
  b.restart();
  b.bat->process_voltage(b.v());
  const Cycle after = b.bat->discharge();
  CHECK(after.running() && after.p0 == before.p0);
  CHECK(after.wakes <= before.wakes + 1 && after.wakes + 14 > before.wakes);   // saved every hour: 12 starts
  CHECK(!b.last.has_state());

  // to the end: the battery cuts off, days later the charger brings the board back
  b.discharge(0.5f);
  const uint32_t wakes = b.bat->discharge().wakes;
  b.power_loss();
  b.charge();
  CHECK(b.bat->learned().cycles == 1);
  const Cycle &last = b.bat->last_discharge();
  CHECK(last.running() && last.p0 > 98 && last.p < 2);
  CHECK(last.wakes <= wakes + 2 && last.wakes + 14 > wakes);
  CHECK_NEAR(last.hours(), 0.995 * 920 / ((0.6 * 296 + 50 * 4) / 300), 8);
  CHECK(b.last.has_state());
  std::printf("last discharge: %s\n", b.last.state.c_str());

  // the next discharge: average current and time left are known after a day, through one more restart
  for (int k = 0; k < 300; k++) b.start(b.v());
  b.restart();
  b.bat->process_voltage(b.v());
  const float ma = (0.6f * 296 + 50 * 4) / 300;
  CHECK_NEAR(b.average.state, ma, 0.05 * ma);
  CHECK_NEAR(b.time_left.state, b.soc / 100 * 920 / ma, 0.06 * 920 / ma);
  CHECK(b.bat->learned().cycles == 1);
  CHECK(world::flash_writes < 1000);                      // once an hour, 33 days

  b.bat->reset();
  CHECK(b.bat->learned().cycles == 0 && !b.bat->discharge().running());
  b.restart();
  CHECK(b.bat->learned().cycles == 0);
}

static void test_load() {
  world::flash.clear();
  Board b;
  b.boot(false);
  b.bat->process_voltage(3.9f);
  b.pass(1000);
  b.bat->set_load(60);
  b.pass(1800000);                                        // half an hour of Wi-Fi
  b.bat->process_voltage(3.9f);
  b.pass(1800000);
  b.bat->set_load(0);
  b.pass(1800000);
  b.bat->process_voltage(3.9f);
  CHECK_NEAR(b.bat->discharge().load_mah, 60, 0.1);
  CHECK_NEAR(b.bat->discharge().load_h(), 1, 0.01);
  CHECK_NEAR(b.bat->discharge().awake_h(), 1.5, 0.01);
  b.bat->add_charge(5);
  CHECK_NEAR(b.bat->discharge().extra_mah, 5, 0.1);
}

// An update of the firmware loses nothing; going to sleep does not write to flash.
static void test_restart_keeps() {
  world::flash.clear();
  Board b;
  b.boot(false);
  b.charge();
  for (int k = 0; k < 5; k++) b.start(b.v());
  const int writes = world::flash_writes;
  b.start(b.v());
  b.start(b.v());
  CHECK(world::flash_writes == writes);
  const float h = b.bat->discharge().hours();
  const uint32_t wakes = b.bat->discharge().wakes;
  CHECK(h > 0.4f);
  b.pass(60000);
  b.restart();
  CHECK_NEAR(b.bat->discharge().hours(), h + 60.0 / 3600, 0.001);
  CHECK(b.bat->discharge().wakes == wakes + 1);
}

// With Wi-Fi on the time left is the time in this mode.
static void test_time_left_in_mode() {
  world::flash.clear();
  Board b;
  b.boot(false);
  b.charge();
  b.discharge(80);
  CHECK(std::isnan(b.bat->loaded_ma()));
  const float days = b.time_left.state;
  b.bat->set_load(60);
  CHECK_NEAR(b.time_left.state, b.percent.state / 100 * 920 / b.bat->loaded_ma(), 0.01);
  CHECK(b.time_left.state < days / 3);
  b.bat->set_load(0);
  CHECK_NEAR(b.time_left.state, days, 0.5);
}

static void test_off_and_safe_mode() {
  world::flash.clear();
  world::flash_writes = 0;
  Board b;
  b.counter = false;
  b.boot(false);
  b.charge();
  b.discharge(80);
  CHECK(world::flash_writes == 0);
  CHECK(!b.bat->discharge().running() && std::isnan(b.bat->average_ma()));

  LiBattery idle;                                         // safe mode: setup() is never called
  idle.core_config().counter = true;
  idle.set_load(60);
  idle.add_charge(1);
  idle.on_safe_shutdown();
  CHECK(!idle.discharge().running() && idle.learned().cycles == 0 && std::isnan(idle.average_ma()));
  CHECK(world::flash_writes == 0);
}

// INA226: only a power sensor, so the current is P / V.
static void test_meter() {
  world::flash.clear();
  world::millis = 0;
  sensor::Sensor v, p, used, energy, cap;
  LiBattery bat;
  bat.set_voltage_sensor(&v);
  bat.set_power_sensor(&p);
  bat.capacity().value = 3000;
  bat.core_config().counter = true;
  bat.core_config().sleep_ma = 0.05f;
  bat.set_counter_key(43);
  bat.set_used_sensor(&used);
  bat.set_used_energy_sensor(&energy);
  bat.set_learned_capacity_sensor(&cap);
  bat.setup();
  for (int k = 0; k < 1801; k++) {
    world::millis += 2000;
    world::rtc_us += 2000000ULL;
    v.publish_state(4.0f);
    p.publish_state(0.8f);                                  // 200 mA
    bat.update();
  }
  bat.set_load(60);                                         // measured already
  bat.add_charge(5);
  CHECK_NEAR(used.state, 200, 1);
  CHECK_NEAR(energy.state, 0.8, 0.01);
  CHECK_NEAR(bat.average_ma(), 200, 1);
  CHECK(std::isnan(cap.state));
}

// 1.5.1: the current asleep read from the meter at the start, before or after setup().
static void test_sleep_current() {
  for (int order = 0; order < 2; order++) {
    world::flash.clear();
    world::millis = 0;
    sensor::Sensor v, i, used;
    LiBattery bat;
    bat.set_voltage_sensor(&v);
    bat.set_current_sensor(&i);
    bat.capacity().value = 3000;
    bat.core_config().counter = true;
    bat.core_config().sleep_ma = 0.05f;
    bat.set_counter_key(44 + order);
    bat.set_used_sensor(&used);
    if (order == 0) bat.set_sleep_current(30);              // nothing slept yet: must not count
    bat.setup();
    if (order == 1) bat.set_sleep_current(30);
    v.publish_state(4.0f);
    bat.update();                                           // no current yet: waits
    CHECK(!bat.discharge().running());
    i.publish_state(0.1f);
    bat.update();
    CHECK(bat.discharge().running());
    CHECK(bat.discharge().slept_ms == 0);
  }
}

int main() {
  test_sleep_and_awake();
  test_life();
  test_load();
  test_meter();
  test_sleep_current();
  test_restart_keeps();
  test_time_left_in_mode();
  test_off_and_safe_mode();
  std::printf("%s: component, %d checks, %d failed\n", g_fail ? "FAILED" : "OK", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
