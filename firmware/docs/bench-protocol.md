# Staged first-heat protocol (PROPOSAL - NOT EXECUTED)

Status: proposal only.  No part of this plan has been run.  The firmware is
still UNTESTED on hardware, and the thermal simulator behind the numbers
below is a fit to data that stops at 125 C, so it cannot prove 245 C
behaviour (see "Why the simulator cannot settle this" at the end).

The machine was not reachable for this work.  Nothing here was sent to
3awedlou-001, no COM port was opened, nothing was flashed.

## Preconditions (all of them, or do not start)

- [ ] Firmware built from the branch under test, `TEST_MODE` 0, and the
      build hash written down.
- [ ] Hardware thermal fuse in the heater supply, rated for the run, wired
      in series with the cartridge.  It is the only protection against a
      welded relay: the firmware cannot open a contact that is stuck.
- [ ] Mains switch (or the 12 V supply switch) within arm's reach of the
      operator, tested once before the heat starts.
- [ ] Second thermometer (thermocouple or IR) on the block, independent of
      the 4.7 k thermistor.
- [ ] Thermistor series resistor measured: 4.7 k.  Probe at room
      temperature reads 20-30 C on the Mega debug line.
- [ ] Fire extinguisher within reach, nothing flammable above the block,
      machine on a non-combustible surface.
- [ ] ONE operator stays at the bench for the whole run.  No unattended
      stage, at any temperature.
- [ ] Telemetry logging on (2 s STATS samples, see "What to log").

## Stages (each one is a gate for the next)

Hold every stage for 15 minutes before moving on.  A stage that does not
settle inside +-2 C, or that latches any fault, stops the run.

| Stage | Target | Expected duty to hold (model) | Expected local tau | Pass looks like |
|---|---|---|---|---|
| 1 | 60 C | 2.8 % (7 counts of 255) | 208 s | inside +-2 C after 3 min, no fault, no smell |
| 2 | 120 C | 9.5 % (24 counts) | 128 s | inside +-2 C, duty steady, second thermometer agrees within 3 C |
| 3 | 200 C | 24 % (62 counts) | 73 s | inside +-2 C, block and wiring not discoloured |
| 4 | 245 C | 37 % (94 counts) | 56 s | inside +-2 C for the full 15 min, second thermometer within 5 C |

The duty numbers above the 120 C stage are EXTRAPOLATED from a model fitted
on 20-125 C data.  Treat them as a rough expectation, not as a target: if
the real duty at 200 C is far from 24 %, that is information about the
model, not a reason to change a gain on the spot.

Between stages, lower the target and let the block settle; do not step from
60 to 245 C in one command.  Each setpoint change should be one command
with the reply (`[ACK] accepted=1 reason=0`) recorded.

## Abort criteria (stop the heat, then write down why)

Stop immediately, cut the supply at the switch, do not wait for the
firmware, if ANY of these happens:

1. Any latched fault: SENSOR (1), OVERTEMP (2), HEATER_NO_RISE (3),
   THERMAL_RUNAWAY (4).  Record the code, the reading and the time.
2. A reading above target + 5 C, or any reading above 260 C.
3. The reading jumps by more than 20 C within one second, or the reading
   freezes while the duty is high.
4. Smoke, a hot-plastic smell, discoloured wiring, or the block glowing.
5. The fuse blows.  Do not fit a larger fuse: find the cause first.
6. The duty stays at 100 % for 30 s without a temperature rise.
7. Anything unexpected that the operator cannot explain in one sentence.

After an abort: power off, let the block cool below 40 C, and keep the
telemetry file.  Do not clear a fault and continue in the same session.

## What to log

- The ESP32 STATS stream, one line every 2 s, with the wall-clock time:
  `temp10`, `setpoint`, `duty`, `state`, `fault`, `fan`.  This is the same
  shape as the 2026-12-09 CSV, so it can be fitted the same way.
- The measured duty at each hold (mean over the last 5 minutes), because
  that number is what the model's duty table has to be checked against.
- The second thermometer at the start and end of each hold.
- Room temperature at the start and end.
- The Mega debug line at every state change.
- Operator notes: time of every command, every abnormal sound or smell,
  every manual intervention.

Do not log credentials, tokens or `secrets.h`.  The repositories are
public.

## Why the simulator cannot settle this

- The telemetry stops at 124.6 C.  Every 245 C number in the model is an
  extrapolation of a T^4 loss term that was fitted only from 20 to 125 C.
- The model has no fan curve, no frame conduction, no ageing, and no
  welded-relay test that a real fuse would end.
- The plant fit cannot even separate convection from radiation: the linear
  loss coefficient came out near zero, so the model is close to pure
  radiation.  A real 245 C cooldown would separate them.
- The fitted gain gives a 100 % duty rise of about 5 C/s, which is a
  statement about duty and power, not a measurement at full power.

The simulator can show a controller ORDER against a plausible plant.  Only
the staged run above, with the fuse in place, can show what the machine
does at 245 C.
