# Safety Analysis (UNTESTED on hardware)

**This document is a static design; there was no third-party hardware used in**
**this session.  It is UNTESTED on hardware.**

The heater is a ~245 C PET cartridge heater.  The following is a conservative,
defence-in-depth analysis.  All items marked "recommendation" are NOT
implemented unless stated otherwise.

## Hazard table

| Hazard | Cause | Detection | Reaction | Where implemented | Tested? |
|---|---|---|---|---|---|
| Over-temperature (soft) | PID overshoots setpoint | temp > setpoint + SOFT_MARGIN | heater forced 0 (hysteresis) | safety.c | UNTESTED |
| Over-temperature (hard) | continued run-up | temp >= OVERTEMP_FAULT_C | heater off, motor stopped, LATCHED | safety.c, protocol | UNTESTED |
| Sensor fault | ADC near rails, implausible temp, rate-of-change, stuck at high duty, cold-start gate | ADC_MIN_VALID/MAX_VALID, TEMP range, rate limit, COLD_START_MAX_C | fault set, heater off | thermistor.c, safety.c | UNTESTED |
| Heater no-rise | duty >= 90% for N s with rise < X C/min | accumulated counter | latch fault | safety.c | UNTESTED |
| Thermal runaway | temp rising while duty 0, or > setpoint + margin for N s | watchdog + ramp check | latch fault | safety.c | UNTESTED |
| Cold extrusion | motor running below MOTOR_MIN_TEMP_C | temperature < MOTOR_MIN_TEMP_C | motor stopped | stepper.c, state_machine.c | UNTESTED |
| Watchdog | control loop stopped | avr/wdt timeout | system reset | watchdog.c | UNTESTED |
| PTFE-lined throat | running above ~240-260 C in a PTFE-lined throat | no detection | none (see below) | not implemented | UNTESTED |
| Hotend fan failure (heat creep) | fan stops | no detection | none (see below) | not implemented | UNTESTED |

## Hotend fan safety dependency (CONFIRMED by owner)

The two DC motors on the 12 V rail are cooling fans (one is the hotend
heatsink fan).  They are driven by an L298N (fan.cpp, UNTESTED on
hardware).  They start at 100 % on boot, and `setFan` only takes effect
while the machine is IDLE and below FAN_FORCE_ABOVE_C.

**The hotend fan is a safety dependency**: if it fails, heat creep can
destroy the heater.  The firmware forces 100 % whenever the state is not
IDLE, a fault is latched, the sensor is invalid, or the temperature is at
or above FAN_FORCE_ABOVE_C.  It does NOT detect a stopped or unplugged fan
(no tach or current sensing), and a Mega reset leaves the L298N inputs
floating unless pull resistors are fitted (see the wiring notes).

## State transition table

| From | Event | Guard | To |
|---|---|---|---|
| IDLE | local autonomous boot | sensor valid, safety healthy | HEATING |
| IDLE | remote controlled | START command received | HEATING |
| IDLE | START refused | FAULT active | IDLE |
| HEATING | target reached | temp >= target | READY |
| HEATING | sensor/safety fail | safety unhealthy | COOLING |
| HEATING | over-temp | temp >= OVERTEMP_FAULT_C | COOLING (fault latched) |
| READY | local autonomous | temp >= MOTOR_MIN_TEMP_C | RUNNING |
| READY | START | safety healthy | RUNNING |
| READY | over-temp | temp >= OVERTEMP_FAULT_C | FAULT |
| RUNNING | stop | - | IDLE |
| RUNNING | pause | - | PAUSED |
| RUNNING | sensor/safety fail | - | FAULT |
| RUNNING | target reached | temp >= target | READY |
| PAUSED | resume | valid command | RUNNING |
| PAUSED | stop | - | IDLE |
| PAUSED | over-temp | - | FAULT |
| COOLING | cool to safe | temp <= 255 | IDLE |
| COOLING | safety fail | - | FAULT |
| FAULT | clear + temp < OVERTEMP_FAULT_C | owner action | IDLE |
| FAULT | ANY | - | FAULT (latched) |

## Faults

| Code | Reaction | Clear |
|---|---|---|
| FAULT_SENSOR | heater off, fault latched | resolve cause + valid sensor |
| FAULT_OVERTEMP | heater off, motor stopped, LATCHED | temp < OVERTEMP_FAULT_C + cause gone |
| FAULT_HEATER_NO_RISE | latch fault | cause resolved + temp below hold |
| FAULT_THERMAL_RUNAWAY | latch fault | temp < RUNAWAY_MARGIN + duty back on |
| FAULT_COLD_EXTRUSION | motor stopped | temp >= MOTOR_MIN_TEMP_C |
| FAULT_WATCHDOG | transient, re-arm | WDT fed |

## What the firmware does NOT protect against (recommendations)

- A Mega crash with the PWM output stuck on.
- A welded MOSFET.
- A shorted heater driver.
- A stopped hotend fan (heat creep).
- A PTFE-lined throat above ~240-260 C (throat degradation and toxic fume
  emission).

**Recommendation:** add independent hardware protection:
1. A cartridge/smoke fuse on the heater supply (rated well above the working
   temperature, but below the heater's rated power).
2. A thermal cutoff on the heater supply rated well above the working
   temperature.
3. A physical emergency stop that cuts the heater supply and commands the
   motor/fan stop.

## PTFE-lined throat (TODO)

- UNKNOWN: whether the hotend throat is PTFE-lined.  WARNING: PTFE above
  about 240-260 C degrades and emits toxic fumes.  Confirm all-metal
  construction before running near the target temperature.  Set the target
  and the hard over-temperature limit (OVERTEMP_FAULT_C = 260 default)
  from process tests; TODO(anouer).

## Known gap: a floating thermistor input reads as a plausible ~85-125 C

Observed on the bench (2026-12-01): with **nothing wired to A7** the Mega
reported a drifting 85-125 C and **accepted `start`**.  This section is the
code-path explanation and a proposed fix.  **The safety code has NOT been
changed** - it is a proposal awaiting owner approval.

### Why it happened (exact code path)

1. `thermistorRead()` averages 16 ADC samples and rejects only values within
   `ADC_RAILS_MARGIN` (8) counts of either rail: `adc < 8` or `adc > 1015`.
   A floating pin sits mid-scale (measured roughly 450-650 counts), nowhere
   near a rail, so it returns "valid".
2. `thermistorToCelsius()` applies the divider: `R = 4700 * (5/V - 1)`.
   At 550 counts (V = 2.69 V) that is ~4.0 kOhm, which through the beta
   equation (R0 = 100 k, B = 3950) is **~120 C** - a completely normal
   looking number.
3. `safetySensorFaultCheck()` finds nothing wrong: 120 C is inside
   `[TEMP_MIN_VALID, TEMP_MAX_VALID]` = [-10, 400]; the drift is far slower
   than 20 C/s; and the "stuck at high duty" check is inactive because the
   duty is 0 in TEST_MODE.  No latch.
4. `stateMachineApplyCommand("start")` gates on `safetyOk =
   safetyHealthy() && sensorValid(temperature)`. Both are true (120 C is a
   valid reading, no fault latched), so it returns `NACK_OK` and the state
   machine enters `SM_HEATING`.

In short: every check asks "is this number plausible?", and a floating
10-bit ADC happily produces a plausible number. Nothing asks "is a probe
actually connected?".

### Why it matters once TEST_MODE is 0

With the heater enabled the controller believes it is at 120 C, so the PID
requests duty on a heater with no feedback. `FAULT_HEATER_NO_RISE` only
latches after `NO_RISE_SEC` = 10 s at >= 90 % duty with < 5 C rise, i.e. up to
~10 s of full-power heating with no real measurement; and if the floating node
drifts upward the reading "rises", so the no-rise check may never fire at all
while the element is driven open-loop.

### Fix status

**Item 1 (cold-start plausibility gate) is IMPLEMENTED** in `safety.cpp`
(`safetyColdStartGate()` / `safetyColdStartOk()`), called every control
cycle from `stepControl()` in `mega-controller.ino`, ANDed into the start
gate in `handleCommand()` and into `heatEnabled` (so LOCAL_AUTONOMOUS
cannot heat on an unproven probe either).  It is additive: no existing
threshold, window or clear condition changed.
- At boot the probe must read below `COLD_START_MAX_C` (60 C) for
  `COLD_START_SAMPLES` (3) consecutive control cycles; a warm cycle
  restarts the count.  Until it passes, START/RESUME answer
  `NACK_UNHEALTHY` (9) and the heater stays off.
- **Latch policy: only an IMPOSSIBLE reading latches `FAULT_SENSOR`** -
  NaN, or outside `[TEMP_MIN_VALID, TEMP_MAX_VALID]`, which is what an
  open or railed probe produces (the same signature the existing sensor
  check latches).
- **A warm-but-plausible boot reading latches NOTHING.**  A genuinely hot
  machine after a power cycle and a floating pin at mid-scale (~120 C)
  are indistinguishable from software, so latching would either lock out a
  legitimate hot restart or be trivially wrong.  The gate simply stays
  unsatisfied: no fault, no FAULT state, no `clear` needed, and start is
  refused while the reading is warm.  It passes by itself once the probe
  reads cold.  Practical consequence: a floating or disconnected probe
  can never start the machine, but the telemetry shows `fault=0` and only
  the refused start, plus a reading of ~85-125 C on a machine that is
  physically cold - so the cold-start reading, not a fault code, is what
  tells the operator something is wrong.
- A clear of `FAULT_SENSOR` re-arms the gate, so the cold proof is
  repeated before the next start.
- A probe that stays plugged in and genuinely hot is therefore refused a
  start until it has cooled below 60 C; that is inherent to a
  software-only gate, because a warm value cannot be authenticated.  The
  hardware fix below (item 2) is what makes an open probe read 0 counts.
- UNTESTED on hardware.  Host tests cover it (`testColdStartGate`,
  `firmware/tests/host/test_main.cpp`): cold proof, consecutive-sample
  rule, warm/cooling pass-through, floating ~120 C refused without a
  latch, and rail/NaN/out-of-range latch.

**Item 2 (1 MOhm pull-down on A7) is NOT implemented** - it is a hardware
change on the board and remains a recommendation.

### Original proposal (kept for the record)

1. **Cold-start plausibility gate (software, preferred).** On the first
   control cycles after boot, and before honouring `start`, require the
   reading to be below a cold-start ceiling (e.g. 60 C). A cold machine is at
   ambient; an unplugged/floating input reads ~120 C. Failing it must latch
   `FAULT_SENSOR`, keep the heater off and answer `start` with
   `NACK_UNHEALTHY`.
2. **Bias the input so an open probe rails (hardware).** A 1 MOhm pull-down
   from A7 to GND makes a disconnected probe read 0 counts instead of a
   mid-scale value that the existing rail guard already rejects.  1 MOhm
   shifts the working range by ~0.5 %, which the beta equation absorbs.
3. **Measure the divider.** The 245 C operating point is ~950 counts, only
   ~65 counts below the open-circuit guard (1015). Confirm the series
   resistor is really 4.7 kOhm and that wiring resistance does not push a
   working probe into the rail guard (a false open-circuit at temperature).

Recommendation: implement (1) and (2). Both are additive - neither weakens
an existing check - but they touch `safety.cpp` / the control path, so they
need explicit approval before any edit.

## Note: the actuator safety paths are compiled out in TEST_MODE

With `TEST_MODE` = 1 (the current bench build) the bodies of
`controlHeater()` and `controlMotor()` in `mega-controller.ino` are replaced by
`heaterOff()` / `stepperStop()`. The safety layer still RUNS (faults latch,
`start` is refused, telemetry reports `fault`), but duty clamping, soft
over-temperature and the cold-extrusion interlock are not compiled into the
binary being tested. None of the actuator reactions above can be verified
until a `TEST_MODE` = 0 build runs on supervised hardware.

## On the ESP32

The ESP32 never switches machine outputs.  It only relays validated
requests.  Safety never depends on the link.
