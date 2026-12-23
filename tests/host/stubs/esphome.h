#pragma once
// The few pieces of ESPHome that li_battery.h / li_battery.cpp use, for test_component.cpp: time, RTC memory
// and flash are plain variables the test moves by hand. The real headers are compiled in CI (examples).
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#define USE_ESP32
#define USE_BINARY_SENSOR
#define USE_TEXT_SENSOR
#define USE_NUMBER
#define RTC_DATA_ATTR

namespace world {
inline uint32_t millis = 0;                                   // since the start of the program
inline uint64_t rtc_us = 0;                                   // since power-on, goes on in deep sleep
inline std::map<uint32_t, std::vector<uint8_t>> flash;        // preferences
inline int flash_writes = 0;
inline void (*on_restart)() = nullptr;                       // what esp_restart() calls
}  // namespace world

using esp_err_t = int;
static constexpr esp_err_t ESP_OK = 0;
inline esp_err_t esp_register_shutdown_handler(void (*f)()) {
  world::on_restart = f;
  return ESP_OK;
}
inline uint64_t esp_rtc_get_time_us() { return world::rtc_us; }

#define ESP_LOGD(tag, ...) (void) (tag)
#define ESP_LOGI(tag, ...) (void) (tag)
#define ESP_LOGW(tag, ...) (void) (tag)
#define ESP_LOGCONFIG(tag, ...) (void) (tag)
#define LOG_SENSOR(prefix, type, obj) (void) (obj)
#define LOG_UPDATE_INTERVAL(obj) (void) (obj)
#define YESNO(b) ((b) ? "YES" : "NO")

namespace esphome {

inline uint32_t millis() { return world::millis; }

namespace setup_priority {
inline constexpr float DATA = 600;
}

class Component {
 public:
  virtual ~Component() = default;
  virtual void setup() {}
  virtual void dump_config() {}
  virtual void on_safe_shutdown() {}
  virtual float get_setup_priority() const { return 0; }
};
class PollingComponent : public Component {
 public:
  virtual void update() = 0;
};

class ESPPreferenceObject {
 public:
  ESPPreferenceObject() = default;
  explicit ESPPreferenceObject(uint32_t key) : key_(key) {}
  template<typename T> bool save(const T *src) {
    const auto *p = reinterpret_cast<const uint8_t *>(src);
    world::flash[this->key_] = std::vector<uint8_t>(p, p + sizeof(T));
    world::flash_writes++;
    return true;
  }
  template<typename T> bool load(T *dest) {
    const auto it = world::flash.find(this->key_);
    if (it == world::flash.end() || it->second.size() != sizeof(T)) return false;
    std::memcpy(reinterpret_cast<uint8_t *>(dest), it->second.data(), sizeof(T));
    return true;
  }

 protected:
  uint32_t key_{0};
};
struct ESPPreferences {
  template<typename T> ESPPreferenceObject make_preference(uint32_t key, bool) { return ESPPreferenceObject(key); }
  bool sync() { return true; }
};
inline ESPPreferences preferences;
inline ESPPreferences *global_preferences = &preferences;

template<typename T> class Entity {
 public:
  T state{};
  bool has_state() const { return this->has_state_; }
  void publish_state(const T &x) {
    this->state = x;
    this->has_state_ = true;
    for (auto &f : this->callbacks_) f(x);
  }
  void add_on_state_callback(std::function<void(T)> f) { this->callbacks_.push_back(std::move(f)); }

 protected:
  bool has_state_{false};
  std::vector<std::function<void(T)>> callbacks_;
};
namespace sensor {
class Sensor : public Entity<float> {};
}  // namespace sensor
namespace binary_sensor {
class BinarySensor : public Entity<bool> {};
}  // namespace binary_sensor
namespace text_sensor {
class TextSensor : public Entity<std::string> {};
}  // namespace text_sensor
namespace number {
struct Traits {
  float get_min_value() const { return 0; }
};
class Number : public Entity<float> {
 public:
  Traits traits;
  template<typename T> ESPPreferenceObject make_entity_preference() { return ESPPreferenceObject(1); }

 protected:
  virtual void control(float value) = 0;
};
}  // namespace number

}  // namespace esphome
