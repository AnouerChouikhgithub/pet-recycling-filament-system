# Session Status

> **Historical record, kept as evidence.** This is not the current status of the
> machine. The current status is the table in the repository README.

Date: 2026-12-01.  Owner: Anouer.  Branch: feat/firmware-v2.

## 2026-12-08/09: controls-v2 flashed, fan A/B proven, telemetry link died once

Branch `feat/controls-v2`, commit `1615166`.  Mega COM14 (9600), ESP32 COM13
(115200), `TEST_MODE` 0 on the Mega, 12 V OFF for every Mega upload and OFF for
the whole first attempt.

- Flashed both boards.  ESP32 boot: `[BOOT] 3awedlou esp32-gateway`, Wi-Fi, MQTT,
  NTP, `frames=102(+20) badCrc=0 malformed=0`.  Mega boot:
  `Boot complete: heater OFF, motor stopped, state IDLE.`, then
  `state=0 temp=146 dC duty=0 fault=0 fan=100 fanA=100 fanB=100` for 30+ lines.
- `faultCode` proven end to end: broker payload `"status":"error","faultCode":1`,
  `machine_telemetry.fault_code = 1`, and the web Machine page printed
  `Fault: Sensor fault (code 1)`.
- Then the Mega -> ESP32 UART stopped.  `frames` froze with `badCrc=0` and
  `malformed=0`; a temporary raw-byte build read 1 byte in 26 s, while the Mega
  diagnostic still built and wrote a 50-byte T frame.  An A/B against `62b1f05`
  passed once and failed on the repeat, so the link was intermittent, not a code
  change.  Reseating the Mega-TX line fixed it.
- With the link back and the 12 V ON: tests 16, 17, 18, 19, 21 PASS on hardware,
  20 NOT RUN (`start` is not sent).  Owner saw fan A move alone, then fan B move
  alone, then both together.  Both fans turn at 100 %, which clears the
  2026-12-03 "both fans dead" finding.
- Evidence: `docs/evidence/bench-logs/bench_20261208_2350_fanAB_results.txt`,
  `bench_20261209_*`.  Full write-up: `firmware/docs/bench-test-plan.md`.
- Still unproven: the per-channel floor on a running machine (test 20), the
  heater and the stepper on real power (S12), and the MQTT TLS path.

## 2026-12-03: tethered run with 12 V ON (partial: fan path dead, API blocked)

Branch `chore/e2e-bench`.  Mega COM14 (9600), ESP32 COM13 (115200), TEST_MODE 1
on both.  Machine 12 V **ON**; heater cartridge and stepper **unplugged**
(owner-confirmed).  No firmware was edited and nothing was reflashed.

Serial evidence: `docs/evidence/bench-logs/bench_20261203_033709_mega.log` and
`bench_20261203_033709_esp32.log` (driver: `firmware/tests/bench_session.py`,
which keeps both consoles open for the whole session and is fed by a command
file; opening a port resets both boards, so the single boot at 03:37:10 is the
port open, not a firmware reset).

- Boot: `Boot complete: heater OFF, motor stopped, state IDLE.`;
  `mode=REMOTE ... TEST_MODEstate=0 temp=167 dC duty=0 dP steps=0 fault=0 fan=100`
  (truncated at `TEST_MODE`, the known 64-byte `debugPrint()` limit).
- CRC: `CRC_TEST FFFF A12B 29B1` on both boards.
- Frames: `frames=98 badCrc=0 malformed=0`, 34 -> 98 over 30 s, badCrc +0.
- Temperature: 10/10 Mega-vs-ESP32 pairs, worst abs delta **0 dC**.
- Setpoints: `SEND temp 245` -> `[ACK] t1 accepted=1 reason=0`;
  `SEND temp 300` -> `[ACK] t2 accepted=0 reason=3`.
- Fan policy, all as coded: `fan 100 -> 100`, `50 -> 50`, `30 -> 30`,
  `20 -> 20`, `5 -> 20`, `0 -> 0`, `101`/`-1` -> `accepted=0 reason=3`
  with `fan=100` unchanged; `fan 30` + `start` -> `state=1 fan=100 duty=0
  steps=0`, `stop` -> `state=0 fan=30`.
- Stability over 9 min: one `[MQTT] connected`, no disconnect, no
  `LINK FAULT`, no ESP32 reboot (`frames=1132, badCrc=0, malformed=0`),
  Mega `state=0 fault=0` on every line.

**Physical result (owner): both fans completely off at every duty, including
`fan=100`.**  The Mega applied the duty correctly, so the fault is downstream
of it (L298N 12 V feed, 5 V-enable jumper, or fan plugs); not measurable here
(no meter).  Fan steps F2/F3/F4/F5/F8 are recorded FAIL on the physical side.

**Not run in this session.**

- F13 (reset behaviour): two presses of the Mega reset produced no
  `Boot complete` and no fan state change.
- Phase D (API path), Phase E (20 min soak) and Phase F (untethered): no
  usable API credential was available, so none of the authenticated checks
  could be executed; F is API/web-only by design and was not attempted.

Open before the first powered fan/heater stage: find why the L298N outputs
nothing (feed or enable), then re-run F2 at 100 % before any temperature test.

## 2026-12-02/03: 15-test bench run (communication, fans, temperature)

Branch `feat/fan-control`.  No machine power: 12 V supply OFF, heater
cartridge, stepper and fans unpowered, TEST_MODE 1 on both boards.  Ports:
Mega COM14 (9600), ESP32 COM13 (115200).  Nothing was reflashed; nothing was
edited in the firmware for this run.

Result from real serial output: **11 PASS, 2 FAIL, 2 NOT RUN** (test 15
blocked).  Table and per-test evidence: `bench-test-plan.md`, section "15
bench tests, measured 2026-12-02/03"; logs `uart_link_20261202_233619_*`
(main suite) and `uart_link_20261203_001129_*` (link loss).

- Test 1 `CRC_TEST FFFF A12B 29B1` on both; test 2 `frames 72 -> 86`,
  `ageMs=657`; test 3 `hbRx +10, badCrc +0`.
- Tests 6, 7, 9: `245` accepted, `300` -> reason 3, fan `101` and `-1` ->
  reason 3.
- Test 8 fan applied: requested 0/5/20/50/100 -> `fan=0/20/20/50/100`, i.e.
  the 5 % request is raised to the 20 % floor exactly as `fan.cpp` says.
- Test 10 floor: `fan 30` applied 30, `start` -> `state=1 fan=100`, `stop` ->
  back to `fan=30` once IDLE; no non-IDLE line ever had `fan<100`.
- Test 12: `start 1/0, pause 0/2, resume 0/2, stop 1/0`, with `duty=0` and
  `steps=0` on every line (TEST_MODE).
- Test 13: `frames +1204, badCrc +0, malformed +0, linkFaults +0,
  reboots 0/0, hbRx +602`.
- Test 14: `LINK FAULT` 7 s after the wire came out, `link restored` 7 s
  after it went back, Mega frames resumed.

### Findings (not fixed - reported only)

1. **Test 4 FAIL, 0.7 C mismatch.**  The Mega debug `temp=` is a fresh read
   while the ESP32 `temp10` is the last 1 Hz T frame, so one ADC step of lag
   (0.7 C at 16 C) exceeds the 0.5 C criterion.  Values agree exactly
   otherwise (`Mega 160 / ESP32 160`).  Criterion vs resolution issue.
2. **Test 11 FAIL, `speed 101` accepted.**  `SEND` calls
   `sendCommandFrame()` directly and so skips the gateway pre-filter, and the
   Mega clamps `setMotorSpeed` above `MAX_STEPS_PER_SEC` instead of refusing
   it.  Result is 2500 steps/s (100 %), so no overspeed, but the documented
   NACK is missing.  Test 14 could not show the link-loss pause either,
   because the Mega was already in FAULT (open A7) during that run.
3. **Test 15 NOT RUN.**  A7 read `temp=-2731` (-273.15 C, the documented
   open/shorted-divider sentinel) before the test, so there was no working
   probe to unplug.  It read 16.0 C during the main suite, so the divider was
   disturbed afterwards and needs rewiring before the sensor-open test.

### Read-only review (stepper driver, boot line, docs)

- **A4988 microstep table matches the datasheet.**  `stepper.cpp`
  `setMicrostepping()` uses LLL=full, HLL=1/2, LHL=1/4, HHL=1/8, HHH=1/16,
  which is Allegro A4988 Table 1 exactly.  DRV8825 agrees for full/1/2/1/4/
  1/8 but HHH is 1/32 there (1/16 is LLH), so a DRV8825 in "1/16" would move
  twice as far per pulse.  Driver is A4988, so the code is correct as-is.
- **Boot line truncation.**  It is the second `debugPrint()` in `setup()`,
  `"mode=%s SIM_SENSOR=%d CTRL_LOOP_MS=%lu WDT_ENABLE=%d TEST_MODE=%d\n"`:
  67 bytes, but the Mega USB TX buffer accepts 64 at that moment, and
  `debugPrint()` writes only what `Serial.availableForWrite()` allows, so the
  last `=1\n` is dropped and the next status line joins it
  (`...TEST_MODEstate=0`).  Minimal one-line fix (shorten by 5 bytes):
  `CTRL_LOOP_MS=` -> `LOOP=`.  Robust variant: end that call after
  `CTRL_LOOP_MS=%lu\n`, set `debugLastPrintMs = 0UL`, then `debugPrint()`
  `"WDT_ENABLE=%d TEST_MODE=%d\n"`.  Not changed (owner decides).
- **Docs.**  No Markdown doc still states the old `Vref = I / 2` formula.
  The A4988 wording was updated in `README.md`, `docs/README-wiring.md` and
  the checklist here (commit `docs: stepper driver is A4988`).  Remaining
  "DRV8825" strings are in the drawing generators and generated artwork
  (`docs/build_fritzing.py`, `docs/wiring-netlist.csv`
  and the SVG/PDF/FZZ exports) - renaming those means regenerating the
  Fritzing/SVG assets, so they were left alone.

### Temperature statistics (test 5, 300 s, 1 Hz)

mean **16.09 C**, min **16.0 C**, max **16.7 C**, span **0.7 C** (one ADC
step), standard deviation **0.23 C**, largest sample-to-sample jump **0.7 C**
(no jump > 3 C).  The room is genuinely cold, so 16-17 C is correct.

### Checks

- Host unit tests: `firmware/tests/host/run-host-tests.sh` -> **173 checks,
  0 failure(s)**, PASS.  No `g++` on this PC, so it ran through the script's
  documented Docker fallback (`php:8.3-cli`); the script itself has CRLF line
  endings and cannot run inside the Linux container directly, so an LF copy
  was used (the repo file was not modified).
- Compile `--warnings more`: Mega `17910 bytes (7%)`, ESP32 `1022747 bytes
  (78%)`, 0 errors.  Only warning: the upstream `AsyncMqttClient`
  `AsyncClient::close(bool)` deprecation.

### Open items before any heater / motor / fan power test

- Rewire A7 (NTC between 5 V and A7, 4.7 kOhm A7 to GND) and repeat test 15,
  then test 4 with the looser (1 LSB) criterion.
- Decide on `setMotorSpeed > 100 %`: reject with reason 3, or clamp (today)
  and document the clamp.
- Re-run test 14 with a healthy probe to observe the link-loss PAUSE and the
  fan floor from RUNNING, not from FAULT.
- Fan speed is still only provable from `fan=` in the Mega log: the L298N has
  no 12 V, so nothing spins.  A real fan check needs the 12 V rail.

## This session: Mega <-> ESP32 UART link verified on hardware

Scope: make the 3awedlou UART link work on the real boards (Arduino Mega
2560 + ESP32 DevKit) and test it.  Nothing else on the machine was
touched: no heater, PID, safety, thermistor, watchdog or Mega pin
definition was changed, TEST_MODE stayed 1 on both sides, and the heater
and stepper power were disconnected (confirmed by the owner) before any
flash.

Ports used: Mega = COM14 (USB console 9600 8N1), ESP32 = COM13
(CH9102 USB bridge, console 115200 8N1).  The inter-board UART is 115200
on both sides.

### Result: all 9 link tests PASS, from real serial output

Logs: `docs/evidence/bench-logs/uart_link_<stamp>_{mega,esp32,results}.txt`.

| # | Test | Result | Evidence |
|---|---|---|---|
| 1 | CRC vectors | PASS | `CRC_TEST FFFF A12B 29B1` on both boards |
| 2 | Mega -> ESP32 | PASS | `frames 72 -> 86`, telemetry `ageMs=644` (< 2000) |
| 3 | ESP32 -> Mega | PASS | `hbRx +10`, `frames +10`, `badCrc +0` over 10 s |
| 4 | Valid setpoint 245 C | PASS | `[ACK] t1 accepted=1 reason=0` |
| 5 | Out of range 300 C | PASS | `[ACK] t2 accepted=0 reason=3` (NACK_INVALID_VALUE) |
| 6 | Unsupported `setFan` | PASS | `[ACK] t3 accepted=0 reason=1` (NACK_UNSUPPORTED) |
| 7 | start then stop | PASS | `t4 accepted=1 reason=0`, `t5 accepted=1 reason=0` |
| 8 | 10 min stability | PASS | esp frames +1204, badCrc +0, malformed +0, linkFaults +0, reboots esp=0 mega=0, mega badCrc +0, hbRx +602, age 454 ms |
| 9 | Link loss (GPIO16 out) | PASS | `[UART] LINK FAULT: no frames from Mega` then `[UART] link restored`; Mega frames resumed |

Test 9 detail: two disconnects were observed.  Fault at 02:19:47.171,
restored 02:19:48.163; second fault 02:19:54.177, restored 02:19:57.165.
That is the documented behaviour: 6 s without a Mega frame raises the
fault, the next valid frame restores it.

### Root causes found and fixed

1. **Mega receive CRC scope (bug A).**  `protocolPoll()` dropped the `$`
   before collecting the body, so the computed CRC never matched a sender
   that includes it.  Now `rxFrame[0] = '$'`.
2. **Mega frame type (bug B).**  The type was read from `rxFrame[4]`
   (a comma).  Now `rxFrame[6]`, with `rxLen >= 7` as the guard.
3. **Mega command offset (bug C).**  `protocolParseCommand()` was handed
   `frame` instead of `frame + 6` (the `C` field), so no command could
   ever be parsed.
4. **ESP32 pins.**  `UART_RX_PIN 16` / `UART_TX_PIN 17`, matching the
   divider that is actually built (Mega TX1 -> 1k/2k -> GPIO16;
   GPIO17 -> 330 Ohm -> Mega RX1).  All GPIO26/25 references are gone.
5. **Missing ESP32 heartbeat.**  The gateway now sends an `H` frame every
   1000 ms from `millis()`, with or without Wi-Fi; this is what makes
   Mega `hbRx` advance (test 3).
6. **Bench tooling.**  pyserial asserts DTR/RTS on open, which holds EN
   low and can leave the ESP32 in ROM download mode (`waiting for
   download`, no sketch).  The test script now releases both lines, and
   `firmware/tests/esp32_reset.py` recovers a board stuck there without
   reflashing.

### Measured facts worth keeping

- The ESP32 is **ESP32-D0WD-V3, 4 MB flash, psram=0**, i.e. a WROOM
  module: GPIO16/17 are free for UART1.  The gateway prints the chip and
  PSRAM size at boot and refuses to start UART1 if PSRAM is detected.
- The Mega thermistor input currently reads about 90-125 C and drifts
  (no working probe on the bench).  That value is inside the
  plausibility window, so setpoint commands are accepted - but it is NOT
  a measured temperature and must not be used as one.
- The Mega boot debug line is truncated at `TEST_MODE`: `debugPrint()`
  only writes what `Serial.availableForWrite()` accepts into the 64-byte
  USB buffer.  Cosmetic, not fixed.
- Wi-Fi connects with the local `secrets.h`; MQTT connects then drops
  (`reason 0`) because no broker is reachable from this PC.  Wi-Fi/MQTT
  stayed out of scope and do not affect the UART behaviour.
- Compile: both targets build with 0 errors (`--warnings more`).  One
  Mega warning was in the `telemetry.cpp` reference module (`%f` with a
  float), which has since been removed (it was never called), plus one
  upstream AsyncTCP/AsyncMqttClient deprecation warning.

### What was NOT done

- No actuator was powered, driven or tested.  TEST_MODE is still 1 on
  both boards; the Mega forces the heater drive and stepper off.
- PID is still untuned, the Mega watchdog is still disabled
  (`WDT_ENABLE 0`), MQTT TLS is still not implemented, and the
  `command_ack` event schema is still a proposal.
- Nothing was pushed; commits are local.

## Previous session (2026-10-05)

Firmware stabilization: both targets compiled for real, audit findings
M1-M6 and G1-G10 fixed, CRC-16/CCITT-FALSE vectors corrected in every
document.  No hardware was touched then, so every document said
UNTESTED.  That is now superseded for the UART link only.

Pre-change baseline remains tagged `firmware-v1-legacy` (6e05a71).
