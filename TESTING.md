# Testing zero_cross_switch

A test plan for a new device or a new version. Phases 1-5 need only the device and its log. Phase 6 measures the real
contact timing and works on mains voltage.

**Safety:** Phase 6 is only for people who know how to measure on mains voltage. Do not open a device that is connected to the
mains. Use an isolation transformer or a differential probe, a fused load and a proper enclosure. If in doubt, skip phase 6;
the software timing is then verified, the contact timing is not.

## What the log tells you

Use `logger: level: DEBUG` and read the log live (`esphome logs`). Messages you will see:

| Message | Meaning |
|---|---|
| `BL0942 pin set to zero-cross output (OT_FUNX = 2)` | `chip_type: bl0942` wrote the pin function (about 3 s after boot) |
| `Switches so far: N synchronised, M immediate; last delay X us; zero-cross locked` | Printed every 5 s, only when a counter changed |
| `Switched immediately: no usable zero-cross signal` (DEBUG) | The request found no lock and switched at once |
| `No zero-cross edge within 60 ms: switched immediately` (WARN) | A synchronised request got no edge in time |
| `The hardware timer did not fire: switched immediately` (WARN) | The timer alarm of a synchronised switch never came; should not happen, please report it |
| `Zero-cross signal lost` (WARN) | A lock existed and the edges stopped |
| `Zero-cross signal locked: 50.01 Hz, edge asymmetry X us` | A lock was gained; X is the measured edge asymmetry |
| `Zero-cross edges are not half a period apart ...` (WARN) | Asymmetric signal, no lock: use one edge per period |
| `Zero-cross signal lost: writing OT_FUNX = 2 again (attempt n of 3)` | `chip_type: bl0942` repairs its setup |
| `No zero-cross signal yet: writing OT_FUNX = 2 again (attempt n of 3)` | No lock within a second after the first write; it is repeated |
| `Zero-cross signal there after n repair attempt(s)` | The repair worked |
| `Hardware timer not available` | Starts as plain switching |

The optional `frequency:` sensor shows the measured mains frequency.

## Phase 0: Preparation

1. Build and flash the device. For the Shelly Plug M Gen3 use `examples/shelly-plug-m-gen3.yaml`.
2. Add the buttons of `examples/zx-probe.yaml` ("BL0942 pin = CF") if the device has a BL0942; phase 3 needs them.
3. Use a mains-fed device with a harmless load or none. Phases 1-5 do not need a load.

## Phase 1: Baseline (`zx_edge: ANY`, `zx_edges_per_period: 2`)

| Test | Expected |
|---|---|
| Boot, wait 3 s | `BL0942 pin set to zero-cross output` (only with `chip_type: bl0942`) |
| Frequency sensor | 50.00-50.03 Hz and stable (60 Hz mains: about 60 Hz) |
| 10 x relay on / off | `N synchronised, 0 immediate`, `locked` |
| Delays in the log | On about 3505 us, off about 2198-2208 us at 50 Hz (3500 / 2200 expected) |

Pass: every switch is synchronised and the delays match. This is the result the Plug M Gen3 gave before.

## Phase 2: Fallback

| Test | Expected |
|---|---|
| `zx_edge: FALLING` with `zx_edges_per_period: 2` (wrong combination) | Never locks, `Switched immediately`, relay still works |
| `chip_type: none` on a device whose pin stays on its CF pulse (no zero-cross signal) | Never locks, immediate switching, relay still works |
| Toggle the relay 20 times in quick succession | The last command wins; the final state is the last request |
| `hold_state: true` on `relay_pin`, 10 x on / off, then a restart with the relay on | The relay really moves on every synchronised switch and stays on during the restart |
| `zx_edge: ANY` with `zx_edges_per_period: 1` | `esphome config` refuses ("must be 2") |

Pass: the relay always switches; a wrong setup ends in plain switching, never in a stuck relay.

## Phase 3: Signal loss and repair (`chip_type: bl0942`)

Provoke it with the "BL0942 pin = CF (OT_FUNX=0)" button of `examples/zx-probe.yaml`.

| Test | Expected |
|---|---|
| Press the button | `Zero-cross signal lost`, then `writing OT_FUNX = 2 again (attempt 1 of 3)` |
| About 1 s later | `locked` again, frequency sensor updates |
| Repeat 5 times, switch the relay in between | After every repair the switches are synchronised again |
| Switch the relay during the gap | Immediate switch, back to synchronised after the repair |

Pass: repaired after the first attempt (`signal there after 1 repair attempt(s)`), at most 3 attempts one second apart.

## Phase 4: One edge per mains period (stock variant)

Config: `zx_edge: FALLING`, `zx_edges_per_period: 1`.

| Test | Expected |
|---|---|
| Boot | `locked`, frequency about the same as in phase 1 |
| 20 switches | All synchronised |
| Delays vs. phase 1 | Equal within about 10 us |
| Latency from command to switch | Up to about 20 ms (one mains period) |

Read the `edge asymmetry` value of the `locked` message in phase 1: it is the measured difference between the two kinds of edge
interval (above `max_asymmetry_us`, default 200 us, the component refuses to lock and says so).

Evaluation: equal delays and a small asymmetry mean the zero-cross signal is symmetric. A visible difference to `ANY` means the two flanks are not
half a period apart; then prefer `FALLING` with `zx_edges_per_period: 1` (the stock firmware uses only the falling edge).
Note the result in the README.

## Phase 5: Stability

| Test | Expected |
|---|---|
| 24 h, switch every 5 minutes (Home Assistant automation) | All synchronised; every `immediate` has a reason in the log |
| Heavy WiFi traffic (ping flood, many API requests) | Lock stays, frequency stable |
| Switch with `restore_mode` / preference saves (flash writes) | Isolated deviations are acceptable, no systematic ones |
| OTA update while running, then switch | Lock returns (the stock firmware disables the synchronizer during OTA; this component does not) |
| 10 reboots, switch after each | ZX active about 3 s after boot; switches before that are immediate |

Pass: the share of synchronised switches is near 100 %.

## Phase 6: Contact timing (needs a scope)

All earlier phases check the software delays only. This phase checks that the contacts move at a zero crossing.

1. Set up a load (incandescent lamp, or a supply with a large input capacitor), scope channel 1 on the mains voltage (divider,
   isolated), channel 2 on the load current (shunt or current probe). Trigger on the current.
2. Reference: 30 switches with plain switching (`chip_type: none` and no zero-cross signal, or a plain `gpio` switch). The switch-on
   point is random and the inrush current varies strongly.
3. With the component: 30 switch-ons and 30 switch-offs. The current should start close to the voltage zero crossing and, for the
   switch-off, end close to the current zero crossing. Note the spread.
4. Fine tuning: vary `on_time_us`, `off_time_us` (steps of 100 us) and `isr_offset_us` and look for the minimum inrush current
   (switch-on) or arcing (switch-off).
5. Record the values with the device, the load, the relay and the date.

## Phase 7: A new device

In this order, stop at the first failure:

1. `examples/zx-probe.yaml`: does the pin count about 6000 edges/min at 50 Hz? If not, there is no zero-cross signal on it (the stock
   firmware analysis suggests older firmware has no zero-cross synchronisation at all).
2. Find the relay pin, the zero-cross pin and, if the signal needs a setup write, the chip. Pick `zx_edge`, `zx_edges_per_period` and
   `chip_type`.
3. Run phases 1-4.
4. Add the device to the "Tested devices" table in the README.

## Result template

```
Device / firmware:
Mains frequency:
chip_type / zx_edge / zx_edges_per_period:
Relay times used (on / off):
Phase 1: synchronised N of M, delays on / off:
Phase 3: repair time:
Phase 4: delays vs. ANY:
Phase 5: duration, synchronised share, notes:
Phase 6: load, spread on / off, tuned values (or "not measured"):
```
