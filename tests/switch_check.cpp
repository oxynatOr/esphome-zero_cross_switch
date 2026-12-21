// Runs the real zero_cross_switch.cpp on a PC against fakes of the timer and the pins (tests/fakes). From this folder:
//   g++ -std=gnu++17 -Ifakes -I../components/zero_cross_switch switch_check.cpp ../components/zero_cross_switch/*.cpp -o /tmp/switch_check && /tmp/switch_check
#include "zero_cross_switch.h"
#include "bl0942.h"

#include <initializer_list>

using namespace esphome;

static int failures = 0;
#define CHECK(cond) \
  do { \
    if (!(cond)) { \
      printf("FAILED %s:%d: %s\n", __func__, __LINE__, #cond); \
      failures++; \
    } \
  } while (0)

struct Rig : zero_cross_switch::ZeroCrossSwitch {
  InternalGPIOPin relay, zx;
  Rig() {
    fake::timer = {};
    fake::time_us = 1000000;
    set_relay_pin(&relay);
    set_zx_pin(&zx);
  }
  ~Rig() { CHECK(fake::lock_depth == 0); }
  void wait(int64_t us) { fake::time_us += us; }
  void edge() { zx_isr_(this); }
  void alarm() {
    gptimer_alarm_event_data_t e{};
    timer_isr_(&fake::timer, &e, this);
  }
  void lock_signal() {
    for (int i = 0; i < 12; i++) {
      wait(10000);
      edge();
    }
  }
  uint32_t synced() const { return synced_count_; }
  uint32_t immediate() const { return unsynced_count_ + isr_unsynced_count_; }
};

static void synchronised_switch() {
  Rig r;
  r.setup();
  r.lock_signal();
  r.turn_on();
  CHECK(r.state && !r.relay.on());
  r.wait(10000);
  r.edge();
  CHECK(fake::timer.running && fake::timer.alarm == 3500);
  r.wait(3500);
  r.alarm();
  CHECK(r.relay.on() && r.synced() == 1 && r.immediate() == 0 && !fake::timer.running);
  r.wait(20000);
  r.loop();  // the watchdog has nothing to do
  CHECK(r.synced() == 1 && r.immediate() == 0);
}

static void missing_alarm_is_switched_by_the_loop() {
  Rig r;
  r.setup();
  r.lock_signal();
  r.turn_on();
  r.wait(10000);
  r.edge();
  r.wait(3500 + 4000);
  r.loop();
  CHECK(!r.relay.on());  // still within the tolerance
  r.wait(2000);
  r.loop();
  CHECK(r.relay.on() && r.immediate() == 1 && !fake::timer.running);
  r.turn_off();
  r.alarm();  // the late alarm must not undo or repeat anything
  CHECK(r.synced() == 0 && r.relay.on());
}

static void timer_refuses_to_start() {
  Rig r;
  r.setup();
  r.lock_signal();
  fake::timer.refuse_start = true;
  r.turn_on();
  r.wait(10000);
  r.edge();
  CHECK(r.relay.on() && r.immediate() == 1);
}

static void cancelled_switch_ignores_its_alarm() {
  Rig r;
  r.setup();
  r.lock_signal();
  r.turn_on();
  r.wait(10000);
  r.edge();
  r.wait(3500);
  r.turn_off();  // the alarm interrupt is already on its way
  r.alarm();
  CHECK(!r.relay.on() && r.synced() == 0);
  r.wait(6500);
  r.edge();
  CHECK(fake::timer.running && fake::timer.alarm == 2200);
  r.alarm();  // a leftover alarm right after arming: too early
  CHECK(fake::timer.running && r.synced() == 0);
  r.wait(2200);
  r.alarm();
  CHECK(!r.relay.on() && r.synced() == 1);
}

static void fallbacks() {
  Rig r;
  r.setup();
  r.turn_on();  // no signal
  CHECK(r.relay.on() && r.immediate() == 1);
  r.lock_signal();
  r.turn_off();
  r.wait(3000);
  r.edge();  // glitch: no reference edge
  CHECK(r.relay.on() && !fake::timer.running);
  r.wait(59000);
  r.loop();
  CHECK(!r.relay.on() && r.immediate() == 2);
}

static void held_relay_survives_the_restart() {
  Rig r;
  r.relay.hold = r.relay.held_at_boot = true;
  r.relay.pad = r.relay.reg = true;
  r.initial = true;
  r.set_restore_sync_timeout_ms(6000);
  r.setup();
  CHECK(r.relay.on() && r.relay.writes == 0);
}

static void restore_waits_for_the_lock() {
  for (bool inverted : {false, true}) {
    Rig r;
    r.inverted_ = inverted;
    r.initial = !inverted;
    r.set_restore_sync_timeout_ms(6000);
    r.setup();
    CHECK(!r.relay.on() && !r.has_state);
    r.lock_signal();
    r.loop();
    r.wait(10000);
    r.edge();
    r.wait(3500);
    r.alarm();
    CHECK(r.relay.on() && r.state == !inverted && r.synced() == 1);
  }
}

static void inverted_pin_starts_off() {
  Rig r;
  r.relay.inverted = true;  // the register starts low, which means "on" here
  r.setup();
  CHECK(!r.relay.on_at_setup && !r.relay.on());
}

static void bl0942_repeats_a_lost_first_write() {
  for (bool signal : {false, true}) {
    zero_cross_switch::Bl0942ZxChip chip;
    chip.set_address(2);
    for (uint32_t ms = 0; ms < 30000; ms += 10) {
      chip.service(ms);
      if (signal && ms == 3500)
        chip.on_signal_restored();
    }
    // unlock + OT_FUNX: once if the signal appears, else three more attempts and then only the regular refresh
    CHECK(chip.frames == (signal ? 2 : 8));
    CHECK(chip.last[0] == 0xAA && chip.last[1] == 0x18 && chip.last[2] == 2);
    for (uint32_t ms = 30000; ms < 70000; ms += 10)
      chip.service(ms);
    CHECK(chip.frames == (signal ? 4 : 10));
  }
}

int main() {
  inverted_pin_starts_off();
  bl0942_repeats_a_lost_first_write();
  synchronised_switch();
  missing_alarm_is_switched_by_the_loop();
  timer_refuses_to_start();
  cancelled_switch_ignores_its_alarm();
  fallbacks();
  held_relay_survives_the_restart();
  restore_waits_for_the_lock();
  printf(failures == 0 ? "switch_check: OK\n" : "switch_check: %d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
}
