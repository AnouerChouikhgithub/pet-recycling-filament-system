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
| Sensor fault | ADC near rails, implausible temp, rate-of-change, stuck at high duty | ADC_MIN_VALID/MAX_VALID, TEMP range, rate limit | fault set, heater off | thermistor.c, safety.c | UNTESTED |
| Heater no-rise | duty >= 90% for N s with rise < X C/min | accumulated counter | latch fault | safety.c | UNTESTED |
| Thermal runaway | temp rising while duty 0, or > setpoint + margin for N s | watchdog + ramp check | latch fault | safety.c | UNTESTED |
| Cold extrusion | motor running below MOTOR_MIN_TEMP_C | temperature < MOTOR_MIN_TEMP_C | motor stopped | stepper.c, state_machine.c | UNTESTED |
| Watchdog | control loop stopped | avr/wdt timeout | system reset | watchdog.c | UNTESTED |
| PTFE-lined throat | running above ~240-260 C in a PTFE-lined throat | no detection | none (see below) | not implemented | UNTESTED |
| Hotend fan failure (heat creep) | fan stops | no detection | none (see below) | not implemented | UNTESTED |

## Hotend fan safety dependency (CONFIRMED by owner)

The two DC motors on the 12 V rail are cooling fans (one is the hotend
heatsink fan).  They are ALWAYS ON, wired straight to 12 V, and are NOT
firmware-controlled.  Any command about fans gets NACK_UNSUPPORTED.

**The hotend fan is a safety dependency**: if it fails, heat creep can
destroy the heater.  A future fan driver (L298N or MOSFET, NOT implemented
now) must run the hotend fan at full speed whenever the heater is on or in
FAULT.  This is a TODO for a future revision.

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

## On the ESP32

The ESP32 never switches machine outputs.  It only relays validated
requests.  Safety never depends on the link.
