# PET Plastic Recycling to 3D Printer Filament System

An Arduino-based machine that turns PET plastic waste into usable 3D printer
filament: a PID-controlled cartridge heater (PET extrusion near 245 C) and a
stepper-driven feed roller, with an ESP32 gateway that will expose the machine
to the 3awedlou backend over MQTT.

Part of the 3awedlou system. Repository map, data flow and the honest state
of every part: [https://github.com/AnouerChouikhgithub/pet-recycling-filament-system/blob/main/docs/PROJECT-OVERVIEW.md](https://github.com/AnouerChouikhgithub/pet-recycling-filament-system/blob/main/docs/PROJECT-OVERVIEW.md) (also in
`docs/PROJECT-OVERVIEW.md`).

## Status

`Verified` = seen in real output that is stored in this repository.
`Bench-only` = the firmware behaved correctly, the physical result did not.
`Untested` = no hardware run. Never read this table as more than it is.

| Area | State | Evidence / limit |
|---|---|---|
| UART link Mega <-> ESP32 | **Verified on hardware** (2026-12-01) | `docs/evidence/SESSION-STATUS.md`; `docs/evidence/bench-logs/uart_link_*`: 1132 frames, `badCrc=0 malformed=0`, 10/10 temperature pairs with worst delta **0 dC** |
| Frame format, CRC, command validation | **Verified on hardware** | same session: `CRC_TEST FFFF A12B 29B1`, `[ACK] accepted=1 reason=0` for 245, `accepted=0 reason=3` for 300/101/-1 |
| Fan policy (floor at 20 %, 100 % on start/fault) | **Bench-only** | `fan 5 -> 20`, `fan 0 -> 0`, `start -> fan=100` in `docs/evidence/bench-logs/`; the fans now turn at 100 % with the 12 V on (2026-12-08), which clears the 2026-12-03 "both fans dead" finding.  The per-channel floor on a running machine is still unproven (test 20 NOT RUN) |
| Per-channel fans (`setFanA`/`setFanB`, separate A/B duty) | **Bench PASS, 2026-12-08** | tests 16-19, 21 PASS on hardware with the 12 V on: `fanA=30 fanB=100`, then `fanA=30 fanB=70`, then `fanA=45 fanB=45`, each with `accepted=true reason=0`; the owner saw A move alone, then B move alone, then both together.  Test 20 NOT RUN (`start` is not sent).  Logs: `docs/evidence/bench-logs/bench_20261208_2350_fanAB_results.txt` |
| Heater, PID, safety latches, stepper | **Untested on hardware** | `TEST_MODE` is **1** on both sketches, so the bench build cannot energise the heater or the stepper; host tests and compile only |
| ESP32 MQTT + backend path | **Untested end to end** | no firmware-to-backend run has been recorded; `#if MQTT_TLS` still stops the build, so plaintext loopback only |
| Host unit tests (no hardware) | **Verified** | `firmware/tests/host`, 229 checks, 0 failures (`run-host-tests.sh`) |

## Evidence

Every claim in the status table above has a file behind it:

- `docs/evidence/SESSION-STATUS.md` - the 2026-12-01 and 2026-12-03 hardware
  sessions: boot lines, CRC vectors, temperature comparison, fan-policy
  results, and the physical fan fault the owner reported.
- `docs/evidence/bench-logs/` - the serial logs those results were read from,
  plus `REPORT.md`. These files are copied unchanged after a run.

A new bench run still writes its own logs into `firmware/tests/logs/`, which is
git-ignored. Copy the logs you want to keep into `docs/evidence/bench-logs/`.

## Repository tree

```text
PET-Recycling-Filament-System/
├── firmware/
│   ├── mega-controller/            # Arduino Mega 2560 controller (heater, stepper, safety)
│   │   ├── mega-controller.ino     # entry point: setup/loop, control task, command path
│   │   ├── config.h                # pin map, timing, limits, TEST_MODE
│   │   ├── thermistor.cpp/.h       # ADC read, rail guard, beta equation
│   │   ├── pid.cpp/.h              # heater PID (time-based dt, anti-windup, slew)
│   │   ├── heater.cpp/.h           # BTS7960 drive (PWM before EN, duty cap)
│   │   ├── stepper.cpp/.h          # step pulses from Timer3 (Timer5 fallback) ISR
│   │   ├── safety.cpp/.h           # sensor/over-temp/no-rise/runaway latches
│   │   ├── state_machine.cpp/.h    # IDLE..FAULT, command validation, link-loss policy
│   │   ├── protocol.cpp/.h         # UART framing, CRC-16/CCITT-FALSE, RX state machine
│   │   └── watchdog.cpp/.h         # avr/wdt wrapper (WDT_ENABLE 0 by default)
│   ├── esp32-gateway/              # ESP32 WROOM gateway (UART <-> MQTT)
│   │   ├── esp32-gateway.ino        # Wi-Fi/MQTT state machine, command bridge
│   │   ├── config.h                # pins, topics, periods, protocol mirror
│   │   ├── motor_speed.h           # percent <-> steps/s contract (host-tested)
│   │   ├── secrets.example.h       # credential template (copy to secrets.h)
│   │   └── secrets.h               # LOCAL ONLY, git-ignored
│   ├── tests/
│   │   ├── crc16-check.ps1         # independent CRC reference vectors
│   │   ├── uart_link_test.py       # 9-test hardware link run (pyserial)
│   │   ├── esp32_reset.py          # recover a board stuck in ROM download mode
│   │   └── host/                   # PC unit tests (no hardware)
│   └── docs/
│       ├── BUILD-AND-TEST.md       # toolchain, build/flash, bench procedure
│       ├── bench-test-plan.md      # staged pass/fail tests (and tomorrow's checklist)
│       ├── uart-protocol.md        # frame format, commands, reason codes, MQTT mapping
│       ├── safety-analysis.md      # hazards, fault reactions, known gaps
│       └── tuning-guide.md         # PID tuning procedure (gains still untuned)
├── cad/
│   ├── PET-Recycling-Filament-System-Base - V3.2/   # base assembly (.SLDPRT + .STEP)
│   └── 3D Printing/                 # 12 printable parts (.step)
├── docs/
│   ├── README-wiring.md             # netlist, wiring notes, drawing method
│   ├── Schematic Diagram v2 bb.pdf  # v2 wiring picture (Fritzing breadboard view)
│   ├── Schematic Diagram v2.fzz     # editable Fritzing source of that picture
│   └── evidence/                    # bench evidence (see Evidence below)
│       ├── SESSION-STATUS.md        # 2026-12-01/03 hardware session record
│       └── bench-logs/              # raw serial logs the results came from
└── LICENSE                          # MIT
```

## Electronics

> **Wiring:** the current wiring is documented in `docs/README-wiring.md`
> (netlist + the Fritzing breadboard picture `docs/Schematic Diagram v2 bb.pdf`).
> The March 2026 wiring export and its Fritzing source are **superseded**: they
> show no ESP32, no L298N, no UART level shifting, and both fans wired straight
> to 12 V. They moved out of this repository to the owner's archive folder.

| Component | Role | Notes |
|---|---|---|
| Arduino Mega 2560 | deterministic machine control | Serial1 = 115200 to the gateway, USB console = 9600 |
| ESP32 WROOM DevKit (D0WD-V3) | UART to MQTT/backend gateway | 4 MB flash, no PSRAM (GPIO16/17 usable) |
| 100 kOhm NTC thermistor, B=3950, nominal 25 C @ 100 k | temperature feedback on A7 | 4.7 kOhm series resistor to GND (measured value, see below) |
| BTS7960 H-bridge | heater drive (LPWM/RPWM + R_EN/L_EN) | 12 V heater rail |
| Stepper driver + stepper motor (400 steps/rev) | filament feed roller | microstepping 1/2/4/8/16 via MS1-MS3 |
| 12 V (heater/motor), 5 V (logic) | power rails | mains side isolated from logic |

### Stepper driver: A4988 (confirmed by the owner, 2026-12-02)

The module on the board is an **A4988**. The code drives `STEP`, `DIR`,
`MS1/MS2/MS3` and `SLEEP_RESET_PIN`, and never talks UART/SPI to the driver,
so an A4988 is a straight fit.

The microstep mapping in `stepper.cpp` (`setMicrostepping`) is Allegro A4988
datasheet Table 1:

| Mode | MS1 | MS2 | MS3 |
|---|---|---|---|
| full | L | L | L |
| 1/2 | H | L | L |
| 1/4 | L | H | L |
| 1/8 | H | H | L |
| 1/16 | H | H | H |

A DRV8825 shares that table for full, 1/2, 1/4 and 1/8 step, but `MS1 MS2 MS3`
= H H H is **1/32** step there (1/16 is L L H). The firmware is written for
the A4988, so a DRV8825 would move twice as far per pulse in sixteenth step.

Current limit: the A4988 sets coil current as
**current = Vref / (8 x Rsense)**, i.e. `Vref = 8 x Rsense x Imax`. Rsense is
0.05 Ohm on the usual Pololu/stepstick carriers (0.1 Ohm on the older green
modules), so with 0.05 Ohm `Vref = 0.4 x Imax` (Vref 0.4 V = 1 A per phase).
Measure Vref with a multimeter before the motor test.

### Thermistor divider (implemented values)

Thermistor from VCC to the ADC node, **4700 Ohm** series resistor from the ADC
node to GND. The firmware converts with that exact value
(`THERMISTOR_SERIES_OHMS` in `config.h`, the single home for it):

| Temperature | NTC resistance | ADC counts (10-bit, 5 V) |
|---|---|---|
| 25 C | 100 kOhm | ~46 |
| 100 C | ~6.3 kOhm | ~412 |
| 245 C | ~360 Ohm | ~950 |

The ADC rail guard rejects readings within 8 counts of 0 or 1023, so an open
probe (1023) and a shorted probe (0) are both invalid - **measure the resistor
and confirm the value with a multimeter before the run** (see the checklist in
`firmware/docs/bench-test-plan.md`).

## Pin map (from `firmware/mega-controller/config.h`)

| Pin | Constant | Direction | Purpose |
|---|---|---|---|
| 2 | `DIR_PIN` | OUT | stepper direction (HIGH = reverse) |
| 3 | `STEP_PIN` | OUT | stepper step pulse (Timer3 ISR, direct port write PE5) |
| 4 | `SLEEP_RESET_PIN` | OUT | driver sleep/wake (LOW = asleep, no torque) |
| 5 | `MS1_PIN` | OUT | microstepping bit 1 |
| 6 | `MS2_PIN` | OUT | microstepping bit 2 |
| 7 | `MS3_PIN` | OUT | microstepping bit 3 |
| 10 | `R_EN` | OUT | heater bridge right enable |
| 11 | `L_EN` | OUT | heater bridge left enable |
| 12 | `LPWM` | OUT | heater PWM (Timer1, OC1B) |
| 13 | `RPWM` | OUT | heater PWM, held 0 (Timer0/OC0A, shared with millis()) |
| A7 | `THERMISTOR_PIN` | IN | thermistor divider |
| 18 / 19 | `Serial1` TX1 / RX1 | - | 115200 8N1 link to the ESP32 |

ESP32 side: `UART_RX_PIN` = GPIO16, `UART_TX_PIN` = GPIO17, 115200 8N1.

## Boards link (verified 2026-12-01)

```mermaid
flowchart LR
  Mega[Mega Serial1 TX1 pin 18] -->|1k series + 2k to GND| GPIO16[ESP32 GPIO16 RX]
  GPIO17[ESP32 GPIO17 TX] -->|330 Ohm series| MegaRX[Mega Serial1 RX1 pin 19]
  GPIO17 --> WIFI[Wi-Fi / MQTT]
```

Level shifting is a **1k/2k resistor divider** (Mega 5 V TX to ~3.3 V) and a
**330 Ohm series resistor** on the ESP32 TX line. The **TXS0108E shifter is no
longer used** and must not be re-inserted: it fought the divider and corrupted
the link. Share **GND only** - never tie the ESP32 supply to the Mega 5 V rail
while both boards are on USB.

All nine bench tests (CRC vectors, both directions, heartbeats, telemetry,
ACKs, 10-minute soak, link loss) passed with heater and stepper power
disconnected; evidence in `docs/evidence/bench-logs/` and
`docs/evidence/SESSION-STATUS.md`.

## Firmware behaviour

### Control loop (Mega)

`loop()` is non-blocking and fixed-rate (`CTRL_LOOP_MS` = 200 ms):

1. `readSensor()` - 16x oversampled ADC, rail guard, beta equation.
2. `safetySensorFaultCheck()` - plausibility, rate-of-change, stuck-at-high-duty.
3. `checkOvertemp()` / `checkRunaway()` / `checkNoRise()` - latching safety faults.
4. `controlHeater()` - duty 0 whenever any fault is latched; PID output clamped
   to `MAX_HEATER_DUTY`; `heaterOff()` de-energises R_EN/L_EN.
5. `controlMotor()` - only in RUNNING/READY, safety OK and inside the
   temperature window (`setpoint - 15 C`); otherwise `stepperStop()`.
6. `stateMachineStep()` - state transitions, link-loss policy.
7. 1 Hz `T` (telemetry) and `H` (heartbeat) frames, dropped rather than blocking.

Nothing starts in `setup()`: heater OFF, motor stopped, state IDLE, and the
default `DEFAULT_OPERATION_MODE` is REMOTE_CONTROLLED (waits for a `start`).

### Safety (implemented, still not hardware-verified)

| Fault | Detection | Reaction | Clears |
|---|---|---|---|
| `FAULT_SENSOR` | ADC at a rail, temp outside -10..400 C, >20 C/s, or stuck at high duty | heater 0 + bridge disabled, motor stopped, latched | explicit `clear` while the reading is plausible |
| `FAULT_OVERTEMP` | temp >= 260 C | heater off, latched | explicit `clear` below 260 C |
| `FAULT_HEATER_NO_RISE` | >=90 % duty for 10 s with <5 C rise | heater off, latched | explicit `clear` below 50 C |
| `FAULT_THERMAL_RUNAWAY` | > setpoint + 5 C for 10 s | heater off, latched | explicit `clear` below 255 C |
| `FAULT_COLD_EXTRUSION` | motor requested below the window | motor stopped | temp back in window |
| `FAULT_WATCHDOG` | avr watchdog (disabled by default) | reset | re-arm |

Soft over-temperature kill: heater forced to 0 above setpoint + 2 C with 2 C
hysteresis (`controlHeater` + `safetySoftOvertemp`).

**Important:** with `TEST_MODE` = 1 the heater and motor bodies in
`controlHeater()`/`controlMotor()` are compiled out (both force `heaterOff()` /
`stepperStop()`), so the actuator safety paths are **not compiled into the
current bench build**. Danger while on the bench:

- **A floating A7 pin reads a plausible ~85-125 C.** Nothing in the current
  checks rejects it, so `start` is accepted. Full analysis and the proposed fix
  are in `firmware/docs/safety-analysis.md` (safety code is unchanged).
- `WDT_ENABLE` is 0; PID gains are the legacy starting point and are untuned.

### Motor speed contract (all four projects)

- `setMotorSpeed` and the telemetry field `motorSpeed` are **PERCENT, 0-100**.
- **100 % = 2500 steps/s**, so 1 % = 25 steps/s.
- **Only the ESP32 gateway converts** (`firmware/esp32-gateway/motor_speed.h`).
  The Mega UART protocol stays in steps/s (`value10` = steps/s x 10).
- **0 % is rejected explicitly** (use `stop` or `pause`): the gateway publishes a
  `command_rejected` event and a `command_ack` failure with `reason` 3
  (`NACK_INVALID_VALUE`). Nothing is silently ignored.
- Missing telemetry is "Not reported", never 0.

### UART protocol (summary)

`$3W,<ver>,<type>,<seq>[,<fields>]*<CRC16>\r\n` at 115200 8N1, CRC-16/CCITT-FALSE
(poly 0x1021, init 0xFFFF) over every byte from `$` up to (not including) `*`.
Types: `T` telemetry, `H` heartbeat, `A` command ACK, `C` command. Full field
tables, reason codes and examples: `firmware/docs/uart-protocol.md`.

### MQTT mapping (gateway, untested against a broker)

```text
3awedlou/machines/{id}/telemetry   -> {"temperature":..,"targetTemperature":..,
                                       "heaterState":..,"motorState":..,
                                       "motorSpeed":<percent>,"status":".."}
3awedlou/machines/{id}/status      <- {"online":true|false}  (retained, LWT)
3awedlou/machines/{id}/events      -> command_ack, command_rejected,
                                       uart_link_lost, uart_link_restored
3awedlou/machines/{id}/commands    <- v1 envelope (commandId, type, value,
                                       issuedAt, expiresAt)
```

A command is acknowledged **only** by the Mega's real `A` frame; the gateway
publishes that as `command_ack`. Publishing to the broker is not execution.
Telemetry is published only while the last `T` frame is fresh (< 6 s).

## Build and test

```bash
# compile (no board needed)
arduino-cli compile --fqbn arduino:avr:mega --warnings more firmware/mega-controller
arduino-cli compile --fqbn esp32:esp32:esp32 --warnings more firmware/esp32-gateway

# host unit tests (PC, no hardware; uses g++ or a cached docker image)
firmware/tests/host/run-host-tests.sh

# CRC reference vectors
powershell -ExecutionPolicy Bypass -File firmware/tests/crc16-check.ps1
```

Flashing, wiring, the secrets file and the 9-test hardware run:
`firmware/docs/BUILD-AND-TEST.md`. Staged pass/fail procedure and tomorrow's
bench checklist: `firmware/docs/bench-test-plan.md`. **Do not flash from a
document** - read that file first.

## Safety and handling

- **245 C heater:** burns, fire risk. Keep the machine unplugged until wiring is
  verified; never rewire while powered.
- **Hardware protection is a recommendation, not implemented:** add a thermal
  fuse / thermal cutoff on the heater supply, independent of software.
- Fans run through an L298N (ENA=44, IN1=30, IN2=28, ENB=45, IN3=26, IN4=24;
  ENA/ENB must be PWM pins and the L298N jumpers removed).  They default to
  100 %.  `setFan` is honoured only while the machine is IDLE and cold; in
  any other state, on a fault, with a bad sensor or at 50 C and above, the
  fans are forced to 100 % (the hotend fan is a safety dependency).
  UNTESTED on hardware.
- The ESP32 never switches machine outputs; it only relays validated requests.
  Safety never depends on the link.
- PTFE-lined throats degrade above ~240-260 C: confirm the throat material
  before running at the target temperature.

## Related docs

- `firmware/docs/BUILD-AND-TEST.md`, `bench-test-plan.md`, `uart-protocol.md`,
  `safety-analysis.md`, `tuning-guide.md`
- `docs/README-wiring.md`
- `docs/evidence/SESSION-STATUS.md` and `docs/evidence/bench-logs/`
- Backend: https://github.com/AnouerChouikhgithub/PET-Recycling-Filament-System-Backend

## License

MIT - see `LICENSE`.
