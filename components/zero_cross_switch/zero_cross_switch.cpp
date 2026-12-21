#include "zero_cross_switch.h"

#include <cmath>

#include "esphome/core/defines.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include "esp_timer.h"

namespace esphome {
namespace zero_cross_switch {

static const char *const TAG = "zero_cross_switch";

// A request that no zero-cross edge picked up after this long is switched directly (the signal is probably gone).
static constexpr uint32_t REQUEST_TIMEOUT_MS = 60;
static constexpr uint32_t DIAG_INTERVAL_MS = 5000;

static inline __attribute__((always_inline)) uint32_t now_us() { return static_cast<uint32_t>(esp_timer_get_time()); }

void ZeroCrossSwitch::setup() {
  // Without a relay_pin this is a zero-cross monitor: it follows the signal (frequency, lock, chip setup) and switches nothing.
  if (this->relay_pin_ != nullptr) {
    bool held = false;
#ifdef USE_GPIO_HOLD
    held = this->relay_pin_->is_held();  // hold_state: the relay kept its state across the restart, leave it to the restore below
#endif
    if (!held)
      this->relay_pin_->digital_write(false);  // before setup() too: an inverted pin must not start with the relay on
    this->relay_pin_->setup();
    this->relay_isr_pin_ = this->relay_pin_->to_isr();
    if (!held)
      this->relay_pin_->digital_write(false);
  }

  // Edge intervals of a real zero-cross signal lie between the half periods of max_frequency and min_frequency.
  const uint32_t min_hp = half_period_us_from_mhz(static_cast<uint32_t>(this->max_frequency_ * 1000.0f));
  const uint32_t max_hp = half_period_us_from_mhz(static_cast<uint32_t>(this->min_frequency_ * 1000.0f));
  this->estimator_ = new ZxEstimator(min_hp, max_hp, this->edges_needed_, 3 * max_hp, this->edges_per_period_,
                                     this->max_asymmetry_us_ == 0 ? ZxEstimator::NO_ASYMMETRY_CHECK : this->max_asymmetry_us_);

  // One-shot timer with 1 us resolution that moves the relay at the right moment.
  if (this->relay_pin_ != nullptr) {
    gptimer_config_t timer_config{};
    timer_config.clk_src = GPTIMER_CLK_SRC_DEFAULT;
    timer_config.direction = GPTIMER_COUNT_UP;
    timer_config.resolution_hz = 1000000;
    if (gptimer_new_timer(&timer_config, &this->timer_) == ESP_OK) {
      gptimer_event_callbacks_t callbacks{};
      callbacks.on_alarm = &ZeroCrossSwitch::timer_isr_;
      if (gptimer_register_event_callbacks(this->timer_, &callbacks, this) == ESP_OK &&
          gptimer_enable(this->timer_) == ESP_OK) {
        this->timer_ok_ = true;
      }
    }
    if (!this->timer_ok_) {
      ESP_LOGW(TAG, "Hardware timer not available: switching without zero-cross synchronisation");
    }
  }

  if (this->chip_ != nullptr)
    this->chip_->setup();

  // Restore the relay like ESPHome's gpio switch does (restore_mode). No zero-cross lock exists yet, so this switches at once.
  const bool initial_state = this->get_initial_state_with_restore_mode().value_or(false);
  const bool closes_relay = initial_state != this->inverted_;  // the level write_state() gets; "inverted" flips it
  if (closes_relay && this->relay_pin_ != nullptr && this->restore_sync_timeout_ms_ > 0) {
    // restore_sync_timeout: keep the relay off and switch it on at a zero crossing once the signal is locked (see loop()).
    // Nothing is published meanwhile: publish_state() would save the not yet restored state over the stored one.
    this->restore_pending_ = true;
    this->restore_start_ms_ = millis();
  } else if (initial_state) {
    this->turn_on();
  } else {
    this->turn_off();
  }
  this->booted_ = true;

  this->zx_pin_->setup();
  this->zx_pin_->attach_interrupt(&ZeroCrossSwitch::zx_isr_, this, this->zx_edge_);
}

// Consistent copy of the estimator: the zero-cross ISR updates several fields, so the main task must not read them piecemeal.
ZxEstimator ZeroCrossSwitch::snapshot_() const {
  InterruptLock lock;
  return *this->estimator_;
}

void ZeroCrossSwitch::cancel_armed_() {
  if (this->armed_) {
    gptimer_stop(this->timer_);
    this->armed_ = false;
  }
}

void ZeroCrossSwitch::apply_now_(bool state) {
  if (this->relay_pin_ == nullptr)
    return;  // monitor mode: nothing to switch
  portENTER_CRITICAL(&this->lock_);
  this->pending_ = false;
  this->cancel_armed_();
  this->relay_pin_->digital_write(state);
  portEXIT_CRITICAL(&this->lock_);
}

bool ZeroCrossSwitch::switch_overdue_() {
  portENTER_CRITICAL(&this->lock_);
  const bool overdue = this->armed_ && alarm_overdue(now_us(), this->armed_us_, this->last_delay_us_);
  if (overdue) {
    this->cancel_armed_();
    this->relay_pin_->digital_write(this->armed_state_);
  }
  portEXIT_CRITICAL(&this->lock_);
  return overdue;
}

// Zero-cross edge (IRAM_ATTR is set on the declaration in the header). Every call stands for ONE zero crossing of the mains voltage.
void ZeroCrossSwitch::zx_isr_(ZeroCrossSwitch *self) {
  const uint32_t now = now_us();
  const bool accepted = self->estimator_->on_edge(now);
  if (!accepted || !self->pending_)  // a glitch is no reference edge: the request waits for the next real one
    return;
  portENTER_CRITICAL_ISR(&self->lock_);
  if (self->pending_) {
    self->pending_ = false;
    const bool state = self->request_state_;

    uint32_t delay = 0;
    if (self->timer_ok_ && self->estimator_->locked(now)) {
      const uint32_t relay_time = state ? self->on_time_us_ : self->off_time_us_;
      const uint32_t hp = self->estimator_->half_period_us();
      delay = corrected_delay_us(start_delay_us(relay_time, hp), self->isr_offset_us_, hp);
    }
    if (delay != 0) {
      // The delay counts from the edge, but the timer starts a few us later: take the time spent here off the delay.
      const uint32_t start = now_us();
      const uint32_t spent = start - now;
      if (delay > spent + 1)
        delay -= spent;

      gptimer_alarm_config_t alarm{};
      alarm.alarm_count = delay;
      alarm.reload_count = 0;
      alarm.flags.auto_reload_on_alarm = false;
      self->armed_state_ = state;
      self->armed_us_ = start;
      self->last_delay_us_ = delay;
      // The timer is stopped here: whoever clears armed_ stops it, and a request is only pending while nothing is armed.
      self->armed_ = gptimer_set_raw_count(self->timer_, 0) == ESP_OK &&
                     gptimer_set_alarm_action(self->timer_, &alarm) == ESP_OK && gptimer_start(self->timer_) == ESP_OK;
    }
    if (!self->armed_) {  // no lock or the timer refused: switch now
      self->relay_isr_pin_.digital_write(state);
      self->isr_unsynced_count_ = self->isr_unsynced_count_ + 1;
    }
  }
  portEXIT_CRITICAL_ISR(&self->lock_);
}

bool ZeroCrossSwitch::timer_isr_(gptimer_handle_t timer, const gptimer_alarm_event_data_t *event, void *arg) {
  auto *self = static_cast<ZeroCrossSwitch *>(arg);
  portENTER_CRITICAL_ISR(&self->lock_);
  // Skip an alarm of a switch that was cancelled or replaced while this interrupt was already on its way.
  if (self->armed_ && !alarm_too_early(now_us(), self->armed_us_, self->last_delay_us_)) {
    self->relay_isr_pin_.digital_write(self->armed_state_);
    gptimer_stop(timer);
    self->armed_ = false;
    self->synced_count_ = self->synced_count_ + 1;
  }
  portEXIT_CRITICAL_ISR(&self->lock_);
  return false;  // no higher-priority task was woken
}

void ZeroCrossSwitch::write_state(bool state) {
  this->restore_pending_ = false;  // any command replaces a pending restore
  if (this->relay_pin_ == nullptr) {  // monitor mode: the switch entity does nothing
    this->publish_state(state);
    return;
  }
  bool locked = false;
  if (this->timer_ok_ && this->estimator_ != nullptr) {
    const ZxEstimator snap = this->snapshot_();
    locked = snap.locked(now_us());
  }
  if (locked) {
    // Synchronised: hand the request to the next zero-cross edge. The newest request wins, so drop a switch that is already
    // armed (it could otherwise move the relay to the old state first).
    const uint32_t ms = millis();
    portENTER_CRITICAL(&this->lock_);
    this->cancel_armed_();
    this->request_state_ = state;
    this->request_ms_ = ms;
    this->pending_ = true;
    portEXIT_CRITICAL(&this->lock_);
  } else {
    this->apply_now_(state);
    if (this->booted_) {
      this->unsynced_count_ = this->unsynced_count_ + 1;
      ESP_LOGD(TAG, "Switched immediately: no usable zero-cross signal");
    }
  }
  this->publish_state(state);
}

void ZeroCrossSwitch::loop() {
  const uint32_t ms = millis();
  if (this->chip_ != nullptr)
    this->chip_->service(ms);
  const ZxEstimator est = this->snapshot_();
  const uint32_t t_us = now_us();
  if (this->restore_pending_) {
    const bool locked_now = est.locked(t_us);
    if (locked_now || static_cast<int32_t>(ms - this->restore_start_ms_) >= static_cast<int32_t>(this->restore_sync_timeout_ms_)) {
      if (locked_now) {
        ESP_LOGI(TAG, "Restoring the relay state at a zero crossing");
      } else {
        ESP_LOGW(TAG, "No zero-cross lock within %u ms: restoring the relay state immediately",
                 (unsigned) this->restore_sync_timeout_ms_);
      }
      this->write_state(true);  // clears restore_pending_
    }
  }
  if (est.locked(t_us)) {
    if (!this->was_locked_) {
      ESP_LOGI(TAG, "Zero-cross signal locked: %.2f Hz, edge asymmetry %u us", (double) (est.frequency_mhz() / 1000.0f),
               (unsigned) est.asymmetry_us());
      if (this->chip_ != nullptr)
        this->chip_->on_signal_restored();
    }
    this->was_locked_ = true;
    this->asym_reported_ = false;
  } else if (est.stale(t_us)) {
    if (this->was_locked_) {
      this->was_locked_ = false;  // report a lost signal once per lock
      ESP_LOGW(TAG, "Zero-cross signal lost");
      if (this->frequency_sensor_ != nullptr)
        this->frequency_sensor_->publish_state(NAN);  // do not leave the last value standing
      if (this->chip_ != nullptr)
        this->chip_->on_signal_lost(ms);
    }
  } else if (est.asymmetric() && !this->asym_reported_) {
    ESP_LOGW(TAG,
             "Zero-cross edges are not half a period apart (asymmetry %u us > %u us): not locking. Use zx_edge FALLING "
             "(or RISING) with zx_edges_per_period: 1",
             (unsigned) est.asymmetry_us(), (unsigned) this->max_asymmetry_us_);
    this->asym_reported_ = true;
  }
  if (this->switch_overdue_()) {
    this->unsynced_count_ = this->unsynced_count_ + 1;
    ESP_LOGW(TAG, "The hardware timer did not fire: switched immediately");
  }
  // Signed difference: a request made after "ms" was read must not look 49 days old.
  if (this->pending_ && static_cast<int32_t>(ms - this->request_ms_) > static_cast<int32_t>(REQUEST_TIMEOUT_MS)) {
    this->apply_now_(this->request_state_);
    this->unsynced_count_ = this->unsynced_count_ + 1;
    ESP_LOGW(TAG, "No zero-cross edge within %u ms: switched immediately", (unsigned) REQUEST_TIMEOUT_MS);
  }

  if (ms - this->last_publish_ms_ < DIAG_INTERVAL_MS)
    return;
  this->last_publish_ms_ = ms;
  if (this->frequency_sensor_ != nullptr && est.locked(now_us())) {
    this->frequency_sensor_->publish_state(est.frequency_mhz() / 1000.0f);
  }
  const uint32_t synced = this->synced_count_;
  const uint32_t unsynced = this->unsynced_count_ + this->isr_unsynced_count_;
  if (synced != this->reported_synced_ || unsynced != this->reported_unsynced_) {
    ESP_LOGI(TAG, "Switches so far: %u synchronised, %u immediate; last delay %u us; zero-cross %s", (unsigned) synced,
             (unsigned) unsynced, (unsigned) this->last_delay_us_,
             est.locked(now_us()) ? "locked" : "NOT locked");
    this->reported_synced_ = synced;
    this->reported_unsynced_ = unsynced;
  }
}

void ZeroCrossSwitch::dump_config() {
  LOG_SWITCH("", "Zero-cross relay", this);
  if (this->relay_pin_ != nullptr) {
    LOG_PIN("  Relay pin: ", this->relay_pin_);
  } else {
    ESP_LOGCONFIG(TAG, "  No relay pin: zero-cross monitor only, nothing is switched");
  }
  LOG_PIN("  Zero-cross pin: ", this->zx_pin_);
  if (this->relay_pin_ != nullptr) {
    ESP_LOGCONFIG(TAG, "  Relay time: on %u us, off %u us, offset %d us", (unsigned) this->on_time_us_,
                  (unsigned) this->off_time_us_, (int) this->isr_offset_us_);
  }
  ESP_LOGCONFIG(TAG, "  Accepted mains frequency: %.1f - %.1f Hz, %u clean edges to lock, %u edge(s) per mains period",
                (double) this->min_frequency_, (double) this->max_frequency_, (unsigned) this->edges_needed_,
                (unsigned) this->edges_per_period_);
  if (this->edges_per_period_ == 2) {
    if (this->max_asymmetry_us_ == 0) {
      ESP_LOGCONFIG(TAG, "  Edge asymmetry check: off");
    } else {
      ESP_LOGCONFIG(TAG, "  Edge asymmetry check: max %u us", (unsigned) this->max_asymmetry_us_);
    }
  }
  if (this->chip_ != nullptr) {
    this->chip_->dump_config();
  } else {
    ESP_LOGCONFIG(TAG, "  Chip: none (zero-cross signal is provided by the hardware)");
  }
  if (this->relay_pin_ != nullptr && this->restore_sync_timeout_ms_ > 0)
    ESP_LOGCONFIG(TAG, "  Restore that closes the relay waits up to %u ms for the zero-cross lock", (unsigned) this->restore_sync_timeout_ms_);
  if (this->relay_pin_ != nullptr)
    ESP_LOGCONFIG(TAG, "  Hardware timer: %s", this->timer_ok_ ? "ok" : "NOT available (immediate switching)");
  LOG_SENSOR("  ", "Frequency", this->frequency_sensor_);
}

}  // namespace zero_cross_switch
}  // namespace esphome
