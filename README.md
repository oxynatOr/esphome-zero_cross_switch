<h1 align="center">zero_cross_switch</h1>

<p align="center">
  Relays that switch at the zero crossing of the mains voltage: less inrush current, less arcing, longer relay life.<br>
  An ESPHome external component, like the stock Shelly firmware does it.
</p>

<p align="center">
  <img alt="ESPHome" src="https://img.shields.io/badge/ESPHome-external%20component-0969da">
  <img alt="ESP-IDF" src="https://img.shields.io/badge/ESP--IDF-5.5%20%7C%206.1-555">
  <a href="https://github.com/oxynatOr/esphome-zero_cross_switch/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/oxynatOr/esphome-zero_cross_switch/actions/workflows/ci.yml/badge.svg?branch=main"></a>
  <img alt="Status" src="https://img.shields.io/badge/status-experimental-d29922">
  <img alt="Tested" src="https://img.shields.io/badge/tested-Shelly%20Plug%20M%20Gen3-1a7f37">
</p>

<p align="center"><img src="docs/zero-cross-timing.svg" alt="A zero-cross edge starts a delay, the relay is driven, and the contacts move at the next zero crossing" width="640"></p>

<p align="center">
  <a href="#install">Install</a> ·
  <a href="#usage">Usage</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="#limits">Limits</a> ·
  <a href="TESTING.md">Test plan</a>
</p>

| Measured on a Plug M Gen3 (first version, October 2026) | |
|---|---|
| Mains frequency | 50.00-50.02 Hz |
| Switches synchronised | 6 of 6 |
| Delays (on / off) | 3505 us / 2198-2208 us (3500 / 2200 expected) |
| No usable signal | switches immediately, like a plain `gpio` switch |

An ESPHome external component (platform `zero_cross_switch`) for relays that should move their contacts at a zero crossing of the mains voltage, like the stock Shelly firmware does.

It follows a zero-cross signal on a GPIO, measures the mains frequency, and delays the relay switch so the contacts move at the following zero crossing. If the signal is missing or implausible it switches immediately, like a plain `gpio` switch. Some power meter ICs need a setup write before their pin carries the zero crossing; that is done per `chip_type`.

**Status: experimental.** Tested on exactly one device (see below). Not confirmed: the contact timing itself, which only an oscilloscope can show. Read "Limits" before you switch anything that matters.

## Tested devices

| Device | `chip_type` | Result |
|---|---|---|
| Shelly Plug M Gen3 (relay GPIO0, ZX GPIO3 of the BL0942, `zx_edge: ANY`) | `bl0942` | Locks on the signal (50.00-50.02 Hz; the BL0942 reads 50.01-50.03 Hz). 6 of 6 switches synchronised, 0 immediate; delays 3505 us (on) and 2198-2208 us (off), matching the 3500 / 2200 us expected at 50 Hz. Measured with the first version (October 2026); the switching code has changed since and has not been measured again. |
| other Shelly plugs / BL0942 devices | `bl0942` | untested, reports welcome |
| other power meter ICs | not supported yet | will be added after a test on real hardware |

Other devices should work if they put a clean zero-cross signal on a GPIO (`chip_type: none`), but nothing beyond the Plug M Gen3 has been verified.

## Install

```yaml
external_components:
  - source: github://oxynatOr/esphome-zero_cross_switch
    components: [zero_cross_switch]
```

For a local checkout use `type: local` with `path: components`. Examples are in `examples/`:
`zx-probe.yaml` (look at the signal first), `shelly-plug-m-gen3.yaml` (`chip_type: bl0942`), `shelly-plug-pm-gen3.yaml` (monitor only, no relay) and `generic.yaml` (`chip_type: none`).

## Usage

```yaml
switch:
  - platform: zero_cross_switch
    name: "Relay"
    relay_pin: GPIO0
    zx_pin: {number: GPIO3, mode: INPUT_PULLUP}
    zx_edge: ANY
    chip_type: bl0942      # none (default) | bl0942
    uart_id: bl0942_uart   # only with chip_type: bl0942 (required there, not allowed otherwise)
```

## How it works

The stock Shelly firmware measures the mains frequency from the zero-cross edges and drives the relay `ht - (t mod ht)` microseconds after an edge, where `ht` is the half period and `t` the mechanical relay time (6500 us on, 7800 us off). The contacts then move at the following zero crossing. This component does the same:

1. With a `chip_type`, the chip is prepared first (see below).
2. An interrupt on the zero-cross pin follows the edges (`ZxEstimator`, `zx_logic.h`).
3. A switch request waits for the next edge, arms a one-shot hardware timer (1 us resolution) with the delay, and the timer interrupt moves the relay pin directly.
4. No lock (too few clean edges, frequency outside the accepted range, stale signal, timer unavailable) or no edge within 60 ms: the relay is switched immediately. The log says so.
5. If a lock is lost (no edge for about three half periods), the chip gets a hook to repair its setup right away (`chip_type: bl0942` writes OT_FUNX again, up to 3 attempts one second apart), as the stock firmware does after two missed periods.
6. With `zx_edges_per_period: 2` the two kinds of edge interval are averaged separately. If they differ by more than `max_asymmetry_us`, the edges are not half a period apart and every second switch would miss the zero crossing; the component then does not lock and logs a hint to use one edge per period instead.

## Options

Common to all chip types:

| Option | Default | Description |
|---|---|---|
| `relay_pin` | none | Relay output. Optional: without it the component is a zero-cross monitor (see below) and the switch entity is made internal |
| `zx_pin` | required | Zero-cross input |
| `zx_edge` | required | `RISING`, `FALLING` or `ANY`: the edge(s) the component reacts to. `ANY` if the level flips at every zero crossing |
| `zx_edges_per_period` | 2 | What one edge stands for: `2` = one edge per zero crossing (a half period apart), `1` = one edge per mains period, like the stock Shelly firmware (falling edge only of a signal that toggles at every crossing). `zx_edge: ANY` requires 2 |
| `max_asymmetry_us` | 200 | With 2 edges per period: largest accepted difference between the two kinds of edge interval. `0` turns the check off |
| `chip_type` | `none` | `none` or `bl0942`, selects the chip-specific options below |
| `on_time_us` / `off_time_us` | 6500 / 7800 | Mechanical relay times. The defaults are the Shelly stock firmware numbers, not measured here; measure your own relay |
| `min_frequency` / `max_frequency` | 45 / 65 | Accepted mains frequency in Hz (stock window) |
| `edges_needed` | 8 | Clean edges in a row before the signal counts as locked |
| `isr_offset_us` | 0 | Fine correction added to the delay, -2000..2000 (needs a scope to tune). A correction that would reach the edge itself moves the switch one half period later instead |
| `restore_sync_timeout` | `0s` | Only matters when `restore_mode` closes the relay at boot (restoring ON, or OFF with `inverted: true`). `0s`: switch at boot at once. A time (max 60 s): keep the relay off until the zero-cross signal is locked and switch on at a zero crossing; without a lock after that time it switches on at once. With `chip_type: bl0942` the signal appears about 3.2 s after boot, so use more than that (for example `6s`). No state is published until then (Home Assistant shows it as unknown) |
| `frequency` | none | Optional sensor with the measured mains frequency |

### `chip_type: none`
The hardware already provides the zero-cross signal on `zx_pin`. No further options.

### `chip_type: bl0942`
GPIO3 of the Plug M Gen3 is the BL0942's multiplexed CF/ZX pin and outputs the energy pulse (CF) after a reset. About 3 s after boot the component writes register OT_FUNX = 2 over the UART (unlock first), as the stock firmware does, and repeats it every 60 s. It also repeats it up to 3 times, one second apart, if no signal appears after the first write, and right away (up to 3 attempts, one second apart) when a locked signal disappears, in case the chip was reset. The pin then flips at every zero crossing (use `zx_edge: ANY`).

| Option | Description |
|---|---|
| `uart_id` | required: the UART bus of the `bl0942` sensor |
| `address` | chip address 0-3, default 0. Must be the `address` of the `bl0942` sensor; `esphome config` refuses a mismatch |

## Monitor mode (no relay)

Leave out `relay_pin` and the component only follows the zero-cross signal: it sets up the chip (`chip_type`), locks onto the edges and publishes the mains frequency (`frequency:`); the switch entity is made internal and does nothing. Use it on devices that measure but cannot switch (Shelly Plug PM Gen3: `examples/shelly-plug-pm-gen3.yaml`, not tested there yet) or to look at a signal with the real lock logic before wiring a relay. In the log you see `Zero-cross signal locked: 50.01 Hz` once the signal is accepted.

## Limits

- The relay times are Shelly's numbers. They were not measured here, and the timing cannot be proven without a scope. A wrong timing is no better than random and can be worse than switching immediately.
- Flash operations (for example saving preferences) delay the zero-cross interrupt by milliseconds. A switch that is already armed still fires on time (the timer interrupt is placed in IRAM; not if a relay uses `hold_state: true`, then it fires after the flash operation), but a request that waits for its edge during a flash operation is mistimed.
- One relay per zero-cross pin: two `zero_cross_switch` entries on the same `zx_pin` are refused (ESP-IDF allows one interrupt handler per pin). Several relays on one signal (e.g. a power strip) are not supported yet.
- With `chip_type: bl0942`, writes share the UART with the `bl0942` sensor. A write that overlaps a poll reply can cost one sample (ESPHome drops frames with a bad checksum); it does not affect switching.
- The estimator refuses to lock on edges with the wrong spacing; the relay is then switched immediately. It cannot see where an edge lies relative to the real zero crossing. With one pulse per zero crossing (typical for optocoupler circuits) both `RISING` and `FALLING` lock, but the edge is off by a part of the pulse width, and so is the switching. For a pulse centred on the crossing, set `isr_offset_us` to about half the pulse width with `RISING`, or to minus half of it with `FALLING`, and check with a scope.
- Do not use a `pulse_counter` on the zero-cross pin at the same time.
- ESP32 with ESP-IDF only (uses the `gptimer` driver); `esphome config` refuses other frameworks.
- `restore_mode` is honored. A state that closes the relay is restored at boot immediately by default; with `restore_sync_timeout` it waits for the zero-cross lock and switches at a zero crossing (switching immediately after the timeout).
- A single spurious edge while locked is ignored (it does not drop the lock, and no switch is timed from it). A signal that disappears sets the `frequency` sensor to unknown.
- A new request replaces a switch that is already armed (the newest command wins).
- If the hardware timer does not fire within 5 ms after its time, the main loop switches the relay immediately and logs a warning. This checks the timer, not the relay: there is no feedback from the contacts.
- `hold_state: true` on `relay_pin` is supported. A relay that was held across a restart is left as it is until the state is restored.
- Not done: the stock firmware disables its synchroniser during OTA. Here a request that waits for its edge during an OTA/flash write can be mistimed; the ESPHome API for an OTA state hook differs between versions.
- The off switch is timed for the voltage zero crossing, like the on switch. For inductive loads the ideal off point is the current zero crossing; use `isr_offset_us` (one value for both directions) only after measuring.
- The relay times are fixed. Industrial point-on-wave controllers (e.g. Siemens SIPROTEC 5 PoW, GE RPH3) additionally compensate drift (temperature, coil voltage, idle time) from feedback; this component has no feedback.
- No guarantee of any kind. Mains voltage is dangerous; do not open the device while it is connected.

## Adding a chip

A chip is a small class in `components/zero_cross_switch/` (see `zx_chip.h`, `bl0942.*`; ESPHome does not copy subfolders of a component), an entry in the `chip_type` schema in `switch.py` and a branch in `to_code`. Please add one only together with a test report from real hardware.

## Checks

`tests/zx_logic_check.cpp` verifies the delay math, the offset wrap, the lock logic (including the asymmetry check and one edge per period) and the BL0942 frames at compile time (50/60 Hz, wrong signal shapes, glitches, counter wrap). `esphome config` rejects `uart_id` without `chip_type: bl0942`, `zx_edge: ANY` with `zx_edges_per_period: 1` and two switches on the same `zx_pin`. `tests/switch_check.cpp` runs the real switching code on a PC with a fake timer and fake pins (synchronised switch, missing alarm, replaced switch, fallbacks, restore). `docker/check.sh` runs these checks and builds the firmware of every `tests/configs/*.yaml` with ESP-IDF 5.5 and 6.1; the CI runs the same script. See `TESTING.md` for the tests on a device.

## License

Same as ESPHome (see `LICENSE`): the C++ files (`.h`, `.cpp`) are GPL-3.0, the Python code and everything else is MIT.
