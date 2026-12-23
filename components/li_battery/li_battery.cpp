#include "li_battery.h"
#include "esphome/core/log.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"

#include <sys/time.h>

#include <cinttypes>
#include <cstdio>

#ifdef USE_ESP32
#include <esp_attr.h>
#include <esp_system.h>
#if __has_include(<esp_rtc_time.h>)
#include <esp_rtc_time.h>
#define LI_BATTERY_RTC_CLOCK
#endif
#endif

namespace esphome {
namespace li_battery {

static const char *const TAG = "li_battery";

#ifdef USE_ESP32
// State kept through deep sleep (restore: rtc). One slot per li_battery instance.
static constexpr uint8_t RTC_SLOTS = 2;
static RTC_DATA_ATTR State rtc_states[RTC_SLOTS];
// State must stay a constant: with a constructor that runs at the start it would be wiped at every wake-up.
static constexpr State STATE_DEFAULT{};
static_assert(STATE_DEFAULT.magic == ::li_battery_core::STATE_MAGIC, "State is not constant-initialized");
static uint8_t rtc_used = 0;
#endif

// Time that keeps running through deep sleep on ESP32 (RTC timer); elsewhere millis().
static int64_t now_ms() {
#if defined(LI_BATTERY_RTC_CLOCK)
  return (int64_t) (esp_rtc_get_time_us() / 1000);   // setting the date (SNTP, Home Assistant) does not move it
#elif defined(USE_ESP32)
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  return (int64_t) tv.tv_sec * 1000 + tv.tv_usec / 1000;
#else
  return (int64_t) millis();
#endif
}

static const char *chem_str(Chemistry c) {
  switch (c) {
    case Chemistry::LIION: return "liion";
    case Chemistry::LIFEPO4: return "lifepo4";
    case Chemistry::CUSTOM: return "custom";
    default: return "lipo";
  }
}

void LiBattery::setup() {
  this->state_ = &this->ram_state_;
#ifdef USE_ESP32
  if (this->restore_ == Restore::RTC) {
    if (rtc_used < RTC_SLOTS) {
      this->state_ = &rtc_states[rtc_used++];
      if (!this->state_->valid()) this->state_->reset();
    } else {
      ESP_LOGW(TAG, "restore: rtc — only %u instances can keep RTC state, this one uses RAM", RTC_SLOTS);
    }
  }
#endif
  if (this->chemistry_ == Chemistry::CUSTOM && this->custom_curve_.size() >= 2) {
    this->est_.cfg.curve = {this->custom_curve_.data(), this->custom_curve_.size()};
  } else {
    this->est_.cfg.curve = ::li_battery_core::builtin_curve(this->chemistry_);
  }
  this->est_.st = this->state_;
  this->apply_params_();
  this->est_.cfg.counter_current = this->has_current_input_();

  if (this->est_.cfg.counter) {
    this->counter_pref_ = global_preferences->make_preference<Saved>(this->counter_key_, true);
    const int64_t started = now_ms() - millis();
    if (this->state_->cnt_ms > 0) {   // woke up from deep sleep
      this->slept_ = started - this->state_->cnt_ms - (int64_t) this->est_.cfg.boot_ms;
      this->est_.count_sleep(started - this->state_->cnt_ms);
      this->est_.sleep_measured(this->slept_, this->slept_ma_);
    } else {                          // power on or a restart: go on from flash
      Saved saved;
      if (this->counter_pref_.load(&saved)) this->est_.restore(saved);
      this->est_.count_start();
    }
    this->count_();
#ifdef USE_ESP32
    this->register_restart_();
#endif
  }

  if (this->voltage_ != nullptr && !this->has_current_input_()) {
    // voltage only: every new reading is processed at once
    this->voltage_->add_on_state_callback([this](float v) {
      this->process_(v, NAN);
      this->publish_();
    });
  }
  // restored values from before the sleep
  if (!std::isnan(this->state_->percent)) this->publish_();
}

void LiBattery::update() {
  if (this->voltage_ == nullptr || !this->has_current_input_()) return;
  if (!this->voltage_->has_state()) return;
  const float v = this->voltage_->state;
  float i = NAN;
  if (this->current_ != nullptr && this->current_->has_state()) {
    i = this->current_->state;
  } else if (this->power_in_ != nullptr && this->power_in_->has_state()) {
    i = Estimator::current_from_power(this->power_in_->state, v);
  }
  if (std::isnan(i)) {
    if (this->est_.cfg.counter) return;   // the time waits for the first reading
    i = 0;   // no current reading yet: treat as rest
  }
  this->process_(v, i);
  this->publish_();
}

float LiBattery::process_voltage(float v) {
  if (this->state_ == nullptr) return NAN;
  this->process_(v, NAN);
  this->publish_();
  return this->state_->percent;
}

void LiBattery::reset() {
  if (this->state_ == nullptr) return;
  this->state_->reset();
  if (this->est_.cfg.counter) {
    this->count_();
    this->save_();
  }
  ESP_LOGI(TAG, "state reset");
}

// ---- charge counter: how long the board has been awake, and with what on
void LiBattery::count_() {
  if (!this->est_.cfg.counter || this->state_ == nullptr) return;
  const uint32_t now = millis(), dt = now - this->counted_;
  this->counted_ = now;
  this->est_.count_awake(dt);
  this->est_.count_load(this->est_.load_ma, dt);
  this->state_->cnt_ms = now_ms();
}

void LiBattery::save_() {
  const Saved saved = this->est_.to_save();
  this->counter_pref_.save(&saved);
}

void LiBattery::set_load(float ma) {
  this->count_();   // up to now with the old load
  this->est_.load_ma = ma > 0 ? ma : 0;
  if (this->time_left_s_ != nullptr && this->state_ != nullptr && this->est_.cfg.charge_detect)
    this->time_left_s_->publish_state(this->est_.time_left_h(this->last_i_));   // another mode, another time
}

void LiBattery::set_sleep_current(float ma) {
  const bool first = std::isnan(this->slept_ma_);
  this->slept_ma_ = ma;
  if (this->state_ != nullptr && first) this->est_.sleep_measured(this->slept_, ma);   // else setup() does it
}

void LiBattery::add_charge(float mah) {
  if (this->state_ != nullptr) this->est_.count_mah(mah);
}

#ifdef USE_ESP32
// Before a restart (an update, a reboot): the counter goes to flash, whatever was counted since the last copy.
// Called by esp_restart(), not by the deep sleep — that keeps RTC memory and would only wear the flash.
static LiBattery *restart_list = nullptr;
void LiBattery::before_restart_() {
  for (LiBattery *b = restart_list; b != nullptr; b = b->next_) {
    b->count_();
    b->save_();
  }
  global_preferences->sync();
}
void LiBattery::register_restart_() {
  if (restart_list == nullptr && esp_register_shutdown_handler(&LiBattery::before_restart_) != ESP_OK)
    ESP_LOGW(TAG, "counter: a restart will lose what was counted since the last copy");
  this->next_ = restart_list;
  restart_list = this;
}
#endif

void LiBattery::on_safe_shutdown() {
  if (this->state_ == nullptr) return;   // safe mode: setup() was not called
  this->count_();
  if (this->est_.save_due()) this->save_();
}

std::string LiBattery::cycle_str_(const Cycle &c) const {
  char buf[128];
  const float h = c.hours();
  int n = snprintf(buf, sizeof(buf), "%.0f -> %.0f %%, %.1f d", c.p0, c.p, h / 24);
  float mah = (c.p0 - c.p) / 100 * this->est_.capacity_total_mah();
  if (this->est_.cfg.counter_current) {
    mah = this->est_.used_mah(c);
    n += snprintf(buf + n, sizeof(buf) - n, ", %.0f mAh, %.1f Wh", mah, this->est_.used_wh(c));
  } else {
    n += snprintf(buf + n, sizeof(buf) - n, ", %" PRIu32 " starts x %.1f s", c.wakes, c.wakes ? c.awake_s() : 0.0f);
  }
  snprintf(buf + n, sizeof(buf) - n, ", %.2f mA", h > 0 ? mah / h : 0.0f);
  return buf;
}

void LiBattery::apply_params_() {
  Config &c = this->est_.cfg;
  const float cap = this->capacity_.get();
  c.capacity_mah = std::isnan(cap) ? 0 : cap;
  const float r = this->r_int_.get();
  c.internal_resistance = std::isnan(r) ? 0 : r;
  const float s = this->cells_series_.get();
  c.cells_series = (std::isnan(s) || s < 1) ? 1 : (uint8_t) lroundf(s);
  const float p = this->cells_parallel_.get();
  c.cells_parallel = (std::isnan(p) || p < 1) ? 1 : (uint8_t) lroundf(p);
  const float lo = this->low_.get();
  if (!std::isnan(lo)) {
    c.low_pct = lo;
    c.low_clear_pct = lo + 5;
  }
  c.critical_v = this->critical_.get();
  c.resume_v = this->resume_.get();
}

void LiBattery::process_(float v, float i) {
  this->apply_params_();
  this->count_();
  const bool was_low = this->state_->low, was_crit = this->state_->critical, was_chg = this->state_->charging;
  const uint32_t was_cycles = this->state_->learned.cycles;
  if (std::isnan(i)) {
    this->est_.update_voltage(v, now_ms());
  } else {
    this->est_.update(v, i, now_ms());
  }
  this->last_i_ = i;
  const State &st = *this->state_;
  if (st.low != was_low) ESP_LOGW(TAG, "battery low %s (%.0f %%)", st.low ? "ON" : "OFF", st.percent);
  if (st.critical != was_crit)
    ESP_LOGW(TAG, "battery critical %s (%.3f V)", st.critical ? "ON" : "OFF", st.ocv);
  if (st.charging != was_chg) ESP_LOGI(TAG, "charging %s", st.charging ? "started" : "ended");
  if (st.learned.cycles != was_cycles) {
    ESP_LOGI(TAG, "discharge over: %s", this->cycle_str_(st.learned.last).c_str());
    if (this->est_.cfg.counter_current) {
      ESP_LOGI(TAG, "learned: capacity %.0f mAh, %.3f mA asleep", st.learned.cap_mah, st.learned.sleep_ma);
    } else {
      ESP_LOGI(TAG, "learned: %.3f mA asleep, %.1f mA awake, loads x%.2f", st.learned.sleep_ma, st.learned.awake_ma,
               st.learned.load_k);
    }
  }
  if (this->est_.save_due()) this->save_();
  ESP_LOGD(TAG, "V %.3f I %.3f -> rest %.3f V, %.1f %% (curve %.1f %%)%s%s%s%s", v, i, st.ocv, st.percent, st.pct_true,
           st.low ? " LOW" : "", st.critical ? " CRITICAL" : "", st.charging ? " CHARGING" : "",
           st.full_relax ? " FULL-HOLD" : "");
  if (st.run.running())
    ESP_LOGD(TAG, "counter %.1f %%: %s", st.pct_cnt, this->cycle_str_(st.run).c_str());
}

void LiBattery::publish_() {
  const State &st = *this->state_;
  if (this->percent_s_ != nullptr && !std::isnan(st.percent)) this->percent_s_->publish_state(st.percent);
  if (this->voltage_s_ != nullptr && !std::isnan(st.ocv)) this->voltage_s_->publish_state(st.ocv);
  if (this->report_s_ != nullptr) {
    const float rv = this->est_.report_voltage();
    if (!std::isnan(rv) && (!this->report_s_->has_state() || this->report_s_->state != rv))
      this->report_s_->publish_state(rv);
  }
  if (this->remaining_s_ != nullptr) {
    const float r = this->est_.remaining_mah();
    if (!std::isnan(r)) this->remaining_s_->publish_state(r);
  }
  // with a current: at that current; voltage only with charge_detect: at the discharge rate
  if (this->time_left_s_ != nullptr && (!std::isnan(this->last_i_) || this->est_.cfg.charge_detect))
    this->time_left_s_->publish_state(this->est_.time_left_h(this->last_i_));
  if (this->power_s_ != nullptr) {
    // a power sensor given as input is passed through as is; otherwise V x I
    if (this->power_in_ != nullptr && this->power_in_->has_state()) {
      this->power_s_->publish_state(this->power_in_->state);
    } else if (!std::isnan(this->last_i_) && this->voltage_ != nullptr && this->voltage_->has_state()) {
      this->power_s_->publish_state(Estimator::power(this->voltage_->state, this->last_i_));
    }
  }
#ifdef USE_BINARY_SENSOR
  if (this->charging_s_ != nullptr && (!std::isnan(this->last_i_) || this->est_.cfg.charge_detect))
    this->charging_s_->publish_state(st.charging);
  if (this->low_s_ != nullptr && !std::isnan(st.percent)) this->low_s_->publish_state(st.low);
  if (this->critical_s_ != nullptr && !std::isnan(st.ocv)) this->critical_s_->publish_state(st.critical);
#endif
#ifdef USE_TEXT_SENSOR
  if (this->status_s_ != nullptr && (!std::isnan(this->last_i_) || this->est_.cfg.charge_detect)) {
    const std::string s = ::li_battery_core::status_str(st.status);
    if (!this->status_s_->has_state() || this->status_s_->state != s) this->status_s_->publish_state(s);
  }
  if (this->last_s_ != nullptr && st.learned.last.running()) {
    const std::string s = this->cycle_str_(st.learned.last);
    if (!this->last_s_->has_state() || this->last_s_->state != s) this->last_s_->publish_state(s);
  }
#endif
  if (this->average_s_ != nullptr) this->average_s_->publish_state(this->est_.average_ma());
  const Cycle &c = st.run;
  if (this->on_battery_s_ != nullptr) this->on_battery_s_->publish_state(c.running() ? c.hours() : 0);
  if (this->starts_s_ != nullptr) this->starts_s_->publish_state(c.running() ? c.wakes : 0);
  if (this->used_s_ != nullptr) this->used_s_->publish_state(c.running() ? this->used_mah() : 0);
  if (this->used_energy_s_ != nullptr) this->used_energy_s_->publish_state(c.running() ? this->used_wh() : 0);
  if (this->learned_capacity_s_ != nullptr) this->learned_capacity_s_->publish_state(this->learned_capacity_mah());
  if (this->start_time_s_ != nullptr) this->start_time_s_->publish_state(c.running() ? c.awake_s() : NAN);
}

void LiBattery::dump_config() {
  const Config &c = this->est_.cfg;
  ESP_LOGCONFIG(TAG, "Li battery:");
  ESP_LOGCONFIG(TAG, "  Chemistry: %s (%u curve points), %uS%uP", chem_str(this->chemistry_), (unsigned) c.curve.n,
                c.cells_series, c.cells_parallel);
  ESP_LOGCONFIG(TAG, "  Mode: %s", this->has_current_input_() ? "voltage + current" : "voltage only");
  ESP_LOGCONFIG(TAG, "  Capacity: %.0f mAh per cell (%.0f mAh total)", c.capacity_mah, this->est_.capacity_total_mah());
  ESP_LOGCONFIG(TAG, "  Internal resistance: %.3f ohm", c.internal_resistance);
  ESP_LOGCONFIG(TAG, "  Low: %.0f %% (clears at %.0f %%), critical: %.2f V, resume: %.2f V", c.low_pct, c.low_clear_pct,
                c.critical_v, c.resume_v);
  if (!this->has_current_input_())
    ESP_LOGCONFIG(TAG, "  Charge detect: %s (charging at %.3f V per cell, jump %.3f V)", YESNO(c.charge_detect), c.charge_v,
                  c.charge_jump_v);
  if (!this->has_current_input_() && c.charge_detect)
    ESP_LOGCONFIG(TAG, "  Full hold: %s (%.1f h, max gap %.0f %%)", YESNO(c.full_anchor), c.full_relax_ms / 3600000.0f,
                  c.full_max_gap_pct);
  if (c.counter && this->state_ != nullptr) {
    const Learned &l = this->state_->learned;
    if (c.counter_current) {
      ESP_LOGCONFIG(TAG, "  Counter: measured current, %.3f mA asleep, learned capacity %.0f mAh", l.sleep_ma, l.cap_mah);
    } else {
      ESP_LOGCONFIG(TAG, "  Counter: starts from %.3f mA asleep, %.1f mA awake, boot %" PRIu32 " ms", c.sleep_ma, c.awake_ma,
                    c.boot_ms);
    }
    if (l.cycles > 0) {
      if (c.counter_current) {
        ESP_LOGCONFIG(TAG, "    Learned from %" PRIu32 " discharges", l.cycles);
      } else {
        ESP_LOGCONFIG(TAG, "    Learned from %" PRIu32 " discharges: %.3f mA asleep, %.1f mA awake, loads x%.2f", l.cycles,
                      l.sleep_ma, l.awake_ma, l.load_k);
      }
      ESP_LOGCONFIG(TAG, "    Last discharge: %s", this->cycle_str_(l.last).c_str());
    }
    if (this->state_->run.running())
      ESP_LOGCONFIG(TAG, "    This discharge: %s", this->cycle_str_(this->state_->run).c_str());
  }
  ESP_LOGCONFIG(TAG, "  Restore: %s", this->restore_ == Restore::RTC ? "rtc" : "none");
  if (this->has_current_input_()) LOG_UPDATE_INTERVAL(this);
  LOG_SENSOR("  ", "Percent", this->percent_s_);
  LOG_SENSOR("  ", "Rest voltage", this->voltage_s_);
  LOG_SENSOR("  ", "Report voltage", this->report_s_);
  LOG_SENSOR("  ", "Remaining", this->remaining_s_);
  LOG_SENSOR("  ", "Time left", this->time_left_s_);
  LOG_SENSOR("  ", "Power", this->power_s_);
  LOG_SENSOR("  ", "Average current", this->average_s_);
  LOG_SENSOR("  ", "On battery", this->on_battery_s_);
  LOG_SENSOR("  ", "Starts", this->starts_s_);
  LOG_SENSOR("  ", "Start time", this->start_time_s_);
  LOG_SENSOR("  ", "Used", this->used_s_);
  LOG_SENSOR("  ", "Used energy", this->used_energy_s_);
  LOG_SENSOR("  ", "Learned capacity", this->learned_capacity_s_);
}

#ifdef USE_NUMBER
void LiBatteryNumber::setup() {
  float value = this->initial_value_;
  if (std::isnan(value)) value = this->traits.get_min_value();
  if (this->restore_value_) {
    this->pref_ = this->make_entity_preference<float>();
    float stored;
    if (this->pref_.load(&stored)) value = stored;
  }
  this->publish_state(value);
}

void LiBatteryNumber::control(float value) {
  if (this->restore_value_) this->pref_.save(&value);
  this->publish_state(value);
}
#endif

}  // namespace li_battery
}  // namespace esphome
