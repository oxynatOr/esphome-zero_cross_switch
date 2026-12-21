#pragma once
// Minimal stand-ins for the ESPHome / ESP-IDF parts zero_cross_switch.cpp uses, so tests/switch_check.cpp can run it on a PC.
// Time only moves when the test says so; the timer alarm is delivered by the test.
#include <cstddef>
#include <cstdint>
#include <cstdio>

#define IRAM_ATTR
#define USE_GPIO_HOLD
#define USE_ZERO_CROSS_BL0942
#define ESP_LOGE(...) ((void) TAG)
#define ESP_LOGW(...) ((void) TAG)
#define ESP_LOGI(...) ((void) TAG)
#define ESP_LOGD(...) ((void) TAG)
#define ESP_LOGCONFIG(...) ((void) TAG)
#define LOG_SWITCH(...)
#define LOG_PIN(...)
#define LOG_SENSOR(...)

namespace fake {
inline int64_t time_us = 0;
inline int lock_depth = 0;
}  // namespace fake
inline int64_t esp_timer_get_time() { return fake::time_us; }

struct portMUX_TYPE {};
#define portMUX_INITIALIZER_UNLOCKED \
  {}
#define portENTER_CRITICAL(m) ((void) (m), fake::lock_depth++)
#define portEXIT_CRITICAL(m) ((void) (m), fake::lock_depth--)
#define portENTER_CRITICAL_ISR(m) portENTER_CRITICAL(m)
#define portEXIT_CRITICAL_ISR(m) portEXIT_CRITICAL(m)

// --- gptimer ---
using esp_err_t = int;
constexpr esp_err_t ESP_OK = 0;
constexpr esp_err_t ESP_ERR_INVALID_STATE = 0x103;
struct gptimer_t {
  bool running;
  bool refuse_start;
  uint64_t alarm;
};
using gptimer_handle_t = gptimer_t *;
struct gptimer_alarm_event_data_t {
  uint64_t count_value, alarm_value;
};
struct gptimer_config_t {
  int clk_src, direction;
  uint32_t resolution_hz;
};
struct gptimer_alarm_config_t {
  uint64_t alarm_count, reload_count;
  struct {
    uint32_t auto_reload_on_alarm : 1;
  } flags;
};
struct gptimer_event_callbacks_t {
  bool (*on_alarm)(gptimer_handle_t, const gptimer_alarm_event_data_t *, void *);
};
constexpr int GPTIMER_CLK_SRC_DEFAULT = 0;
constexpr int GPTIMER_COUNT_UP = 0;
namespace fake {
inline gptimer_t timer{};
}
inline esp_err_t gptimer_new_timer(const gptimer_config_t *, gptimer_handle_t *t) {
  *t = &fake::timer;
  return ESP_OK;
}
inline esp_err_t gptimer_register_event_callbacks(gptimer_handle_t, const gptimer_event_callbacks_t *, void *) { return ESP_OK; }
inline esp_err_t gptimer_enable(gptimer_handle_t) { return ESP_OK; }
inline esp_err_t gptimer_set_raw_count(gptimer_handle_t, uint64_t) { return ESP_OK; }
inline esp_err_t gptimer_set_alarm_action(gptimer_handle_t t, const gptimer_alarm_config_t *c) {
  t->alarm = c->alarm_count;
  return ESP_OK;
}
inline esp_err_t gptimer_start(gptimer_handle_t t) {
  if (t->refuse_start)
    return ESP_ERR_INVALID_STATE;
  t->running = true;
  return ESP_OK;
}
inline esp_err_t gptimer_stop(gptimer_handle_t t) {
  t->running = false;
  return ESP_OK;
}

namespace esphome {
inline uint32_t millis() { return static_cast<uint32_t>(fake::time_us / 1000); }
struct InterruptLock {
  InterruptLock() {}
  ~InterruptLock() {}
};
namespace setup_priority {
constexpr float HARDWARE = 800.0f;
}
namespace gpio {
enum InterruptType { INTERRUPT_RISING_EDGE, INTERRUPT_FALLING_EDGE, INTERRUPT_ANY_EDGE };
}

// A pin with a pad hold: a register write alone does not reach the pad while the hold is on.
struct ISRInternalGPIOPin;
struct InternalGPIOPin {
  bool inverted{false}, hold{false}, held_at_boot{false};
  bool reg{false}, pad{false};
  bool on_at_setup{false};
  int writes{0};
  void setup() { on_at_setup = on(); }
  void digital_write(bool v) {
    reg = v != inverted;
    pad = reg;  // the ESPHome call refreshes the hold
    writes++;
  }
  bool is_held() const { return hold && held_at_boot; }
  bool is_inverted() const { return inverted; }
  uint8_t get_pin() const { return 0; }
  bool on() const { return pad != inverted; }
  inline ISRInternalGPIOPin to_isr();
  template<typename T> void attach_interrupt(void (*)(T *), T *, gpio::InterruptType) {}
};
struct ISRInternalGPIOPin {
  InternalGPIOPin *pin{nullptr};
  void digital_write(bool v) { pin->digital_write(v); }
};
inline ISRInternalGPIOPin InternalGPIOPin::to_isr() { return ISRInternalGPIOPin{this}; }

class Component {
 public:
  virtual ~Component() = default;
  virtual void setup() {}
  virtual void loop() {}
  virtual void dump_config() {}
  virtual float get_setup_priority() const { return 0; }
};
namespace sensor {
struct Sensor {
  void publish_state(float) {}
};
}  // namespace sensor
namespace uart {
struct UARTDevice {
  int frames{0};
  uint8_t last[6]{};
  void write_array(const uint8_t *data, size_t len) {
    frames++;
    for (size_t i = 0; i < len && i < sizeof(last); i++)
      last[i] = data[i];
  }
};
}  // namespace uart
namespace switch_ {
template<typename T> struct Opt {
  T v;
  T value_or(T) const { return v; }
};
class Switch {
 public:
  virtual ~Switch() = default;
  bool state{false}, has_state{false}, initial{false}, inverted_{false};
  void turn_on() { write_state(!inverted_); }
  void turn_off() { write_state(inverted_); }
  void publish_state(bool s) {
    state = s != inverted_;
    has_state = true;
  }
  Opt<bool> get_initial_state_with_restore_mode() { return {initial}; }

 protected:
  virtual void write_state(bool state) = 0;
};
}  // namespace switch_
}  // namespace esphome
