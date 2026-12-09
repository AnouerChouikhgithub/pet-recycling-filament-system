# Bench test procedure

How to run a bench session now. Build and flash commands:
`docs/BUILD-AND-TEST.md`. Frame format and commands: `docs/uart-protocol.md`.
Wiring and pin map: `../docs/README-wiring.md`.

Old results are not the plan. The recorded runs of 2026-12-01 and 2026-12-03
are kept at the end of this file under "Recorded results (history)"; they are
evidence. Never mark a test PASS without the observed output that proves it.

## 1. Before the bench

- [ ] Machine powered down. 12 V rail off.
- [ ] Heater cartridge and stepper unplugged for every test that does not need
      them. They stay unplugged until a stage explicitly needs them.
- [ ] `TEST_MODE` 1 on both sketches. With 0 the board can energise the heater
      and the stepper.
- [ ] Thermistor checked with a multimeter at room temperature (nominal 100 k at
      25 C, 4.7 k series to GND). The A7 reading is the only temperature the
      firmware trusts.
- [ ] A4988 `Vref` measured before any motor test (`Vref = 0.4 x Imax` with a
      0.05 Ohm sense resistor).
- [ ] Nobody sends `start` or a heater-on command over MQTT during the session.
- [ ] One person owns the power switch and stays at the machine for the whole
      session.

## 2. Open the session

```bash
py -3 firmware/tests/bench_session.py --mega COM14 --esp COM13 --commands <file>
py -3 firmware/tests/uart_link_test.py --mega COM14 --esp COM13 --skip-9
```

Opening a USB port resets both boards. That reset belongs to the port open, not
to the firmware, and it resets the 12 V outputs: say so in the log.

## 3. Stages

Run in order. Stop at the first failure and write down what you saw.

| Stage | What it proves | Pass criterion | Hardware |
|---|---|---|---|
| S1 passive 20 s | Both consoles are alive, boot lines are sane | `Boot complete: heater OFF, motor stopped, state IDLE.` on the Mega, `[BOOT] 3awedlou esp32-gateway` on the ESP32 | USB only |
| S2 CRC | CRC-16/CCITT-FALSE matches on both boards | `CRC_TEST FFFF A12B 29B1` on both | USB only |
| S3 ping / UART echo | The link works in both directions | `PING` and `UART_TEST` reply on each board | USB only |
| S4 telemetry frames | The Mega frames parse on the ESP32 | `TELEMETRY_TEST` shows the same fields, no `badCrc` growth | USB only |
| S5 counters, 30 s | Frames keep arriving | `frames` rises, `badCrc=0`, `malformed=0` | USB only |
| S6 soak, 5 min | No drift, no reboot | One `[MQTT] connected` at most, no `LINK FAULT`, no reboot | USB only |
| S7 setpoint accept/reject | Validation and reason codes | 245 -> `accepted=1 reason=0`; 300, -1 and 101 -> `accepted=0 reason=3` | USB only |
| S8 fan policy | Floor, off, and full duty on start | `fan 5 -> 20`, `fan 0 -> 0`, `start -> fan=100`, `stop` returns to the set duty | USB only, fans on the bench rail |
| S9 fan A and B separately | The per-channel commands reach the right output | `setFanA 30` + `setFanB 70` -> `fanA=30 fanB=70` in the frame, and **the matching fan turns** | 12 V on, owner at the machine |
| S10 link loss | The Mega stops the machine when the link dies | `LINK FAULT` after the timeout, outputs go safe, no restart on its own | USB only |
| S11 sensor open / short | The ADC rail guard latches a fault | Fault flagged, heater duty 0, `faultCode` published | USB only |
| S12 actuator run | The heater and the stepper actually work | Temperature holds the target, motor turns | **12 V on, owner present, heater connected** |
| S13 MQTT to backend | The gateway, broker and backend agree | Telemetry stored, `command_ack` matches the audit row | Network |

S9 to S13 are **not** recorded yet. S9 already has a known physical fault: on
2026-12-03 the Mega applied the duty and both fans stayed off, so check the
L298N 12 V feed, the 5 V enable jumper and the fan plugs before you repeat it.

## 4. Record the result

1. Copy the new logs into `docs/evidence/bench-logs/`, unchanged.
2. Add one row per stage to `docs/evidence/SESSION-STATUS.md`: stage, result,
   the exact output line, and the owner's physical observation.
3. Update the status table in the repository `README.md` if a claim changed.
4. Delete nothing. A failed run is evidence too.

## 5. Stop the session

Stop at once, switch the 12 V rail off and disconnect the heater if:

- a fault latches and does not clear after a power cycle,
- the measured temperature keeps rising with duty 0,
- smoke or a hot smell appears,
- the fans stay off while the machine is hot,
- `badCrc` keeps rising, or a board reboots by itself.

## Recorded results (history)

## 2026-12-03 tethered run with 12 V ON (fans powered) - PARTIAL

Mega COM14 (9600), ESP32 COM13 (115200), TEST_MODE 1 on both, machine 12 V
**ON**, heater cartridge and stepper **unplugged** (owner-confirmed in the
gate).  Session logs: `bench_20261203_033709_mega.log` /
`bench_20261203_033709_esp32.log`.  Opening the USB ports reset both boards
once at 03:37:10 (`Boot complete`, `[BOOT] 3awedlou esp32-gateway`) - that
reset belongs to the port open, not to the firmware.

| Step | Result | Evidence (real output) | Owner (physical) |
|---|---|---|---|
| B boot | PASS | `Boot complete: heater OFF, motor stopped, state IDLE.` then `mode=REMOTE ... TEST_MODEstate=0 temp=167 dC duty=0 steps=0 fault=0 fan=100` (line truncated at `TEST_MODE`, known buffer limit) | - |
| B CRC | PASS | `CRC_TEST FFFF A12B 29B1` on Mega and ESP32 | - |
| B frames 30 s | PASS | `STATS frames=98 badCrc=0 malformed=0`, 34 -> 98 (+64), badCrc +0 | - |
| B temperature pairing | PASS | 10/10 pairs, worst abs delta **0 dC** (inside one ADC step) | - |
| B setpoint 245 | PASS | `[ACK] t1 accepted=1 reason=0` | - |
| B setpoint 300 | PASS | `[ACK] t2 accepted=0 reason=3` | - |
| F2 fan 100 | FAIL | `[ACK] t3 accepted=1 reason=0`, `fan=100` | both fans completely off / not turning |
| F3 fan 50 | FAIL | `[ACK] t15 accepted=1 reason=0`, `fan=50` (after a 2 s settle; the first capture read a pre-command line) | fans off |
| F4 fan 30 | FAIL | `[ACK] t5 accepted=1 reason=0`, `fan=30` | fans off |
| F5 fan 20 | FAIL | `[ACK] t6 accepted=1 reason=0`, `fan=20` | fans off |
| F6 fan 5 | PASS (policy) | `[ACK] t7 accepted=1 reason=0`, `fan=20` (floor) | fans off |
| F7 fan 0 | PASS (policy) | `[ACK] t8 accepted=1 reason=0`, `fan=0` | fans off (no change audible/visible) |
| F8 fan 100 | FAIL | `[ACK] t9 accepted=1 reason=0`, `fan=100` | fans off |
| F9 fan 101 / -1 | PASS | `[ACK] t10 accepted=0 reason=3`, `[ACK] t11 accepted=0 reason=3`, `fan=100` unchanged | - |
| F10 floor on start | PASS | `fan 30` -> `fan=30`; `start` -> `state=1 fan=100 duty=0 steps=0`; `stop` -> `state=0 fan=30` | fans off |
| F13 reset (fan 100 held) | NOT RUN | two reset presses produced **no** `Boot complete` and no line break; only the 03:37:10 boot exists | owner pressed the Mega reset twice |
| D API path | NOT RUN | no usable API credential was available on the bench PC | - |
| E soak 20 min | NOT RUN | depends on D | - |
| F untethered | NOT RUN | depends on D/E (API/web only, no serial) | - |

During the whole 9-minute session the ESP32 logged one `[MQTT] connected`, no
disconnect/lost line, no `LINK FAULT`, no second boot; `frames=1132,
badCrc=0, malformed=0` at 03:46:30.  The Mega reported `state=0 fault=0` on
every line and never reset.

**Fan finding.**  The Mega applies the requested duty (`fan=100` at boot and
after `SEND fan 100`), yet both fans are dead at every duty.  Nothing in the
firmware path is implicated by this run: `state=0`, `fault=0`, sensor valid,
16.7 C.  The suspect is downstream of the Mega (L298N 12 V feed, the 5 V
enable jumper, or the fan plugs), and it cannot be confirmed without a
meter.  All fan steps below 100 % were therefore physically indistinguishable.

## 15 bench tests, measured 2026-12-02/03 (no machine power)

Mega COM14 (USB console 9600), ESP32 COM13 (USB console 115200), TEST_MODE 1
on both, 12 V supply OFF, heater cartridge / stepper / fans unpowered.  Run
with `firmware/tests/uart_link_test.py` (tests 1-13), then `--link-loss` for
test 14.  Logs: `uart_link_20261202_233619_*` (main suite, 20 min 45 s) and
`uart_link_20261203_001129_*` (link loss).

| # | Test | Result | Evidence (serial line) |
|---|---|---|---|
| 1 | CRC vectors | PASS | `CRC_TEST FFFF A12B 29B1` on both boards |
| 2 | Mega -> ESP32 | PASS | `frames 72 -> 86, badCrc +0`; `ageMs=657` (< 2000) |
| 3 | ESP32 -> Mega | PASS | `hbRx +10, frames +10, badCrc +0` |
| 4 | temperature consistency | FAIL | `10/10 samples, worst abs delta 7 dC` (0.7 C, limit 0.5 C) |
| 5 | temperature noise 300 s | PASS | `n=300 mean=160.9 dC (16.09 C) min=160 max=167 std=0.23 dC maxjump=7 dC` |
| 6 | valid setpoint 245 C | PASS | `[ACK] t1 accepted=1 reason=0` |
| 7 | out of range 300 C | PASS | `[ACK] t2 accepted=0 reason=3` |
| 8 | fan applied values | PASS | `fan 0 applied=0; 5 -> 20; 20 -> 20; 50 -> 50; 100 -> 100`, all `accepted=1 reason=0` |
| 9 | fan invalid values | PASS | `[ACK] t8 accepted=0 reason=3` (101); `[ACK] t9 accepted=0 reason=3` (-1) |
| 10 | fan safety floor | PASS | `fan 30 applied=30; start accepted=1; state=1 fan=100; stop accepted=1`, every non-IDLE line has `fan=100` |
| 11 | speed command | FAIL | `speed 50 accepted=1 reason=0`, `max abs steps 0`; `speed 0 accepted=0 reason=3`; `speed 101 accepted=1 reason=0` |
| 12 | start/pause/resume/stop | PASS | `start 1/0, pause 0/2, resume 0/2, stop 1/0; duty10 max=0, steps max=0, states=[0,1]` |
| 13 | stability 600 s | PASS | `esp frames +1204, badCrc +0, malformed +0, linkFaults +0, reboots esp=0 mega=0, mega badCrc +0, hbRx +602, age 487 ms` |
| 14 | link loss (GPIO16 out 10 s) | PASS | `[UART] LINK FAULT: no frames from Mega` 00:12:11.554 -> `[UART] link restored` 00:12:18.528; Mega `frames 48 -> 50` |
| 15 | sensor-open fan floor | NOT RUN | A7 read the invalid sentinel `temp=-2731` (-273.15 C, open/shorted divider) before the test, so there was no valid probe to unplug |

Two failures, both analysed from the logs and neither a safety regression:

- **Test 4 (temperature consistency).**  10/10 samples were compared and the
  worst difference was 7 dC (0.7 C) against the 0.5 C criterion.  The Mega
  debug line is a FRESH reading while the ESP32 reports the last T frame,
  which can be up to 1 s old; at 16 C one ADC step is 0.7 C and test 5 shows
  the reading dithering over exactly that span (`min=160 max=167`,
  `maxjump=7`).  So the 0.7 C is one LSB of ageing/quantisation, not a
  parsing error: the parsed values agree to the digit (`Mega 160 / ESP32
  160`).  The criterion is tighter than the sensor resolution at this
  temperature - either allow one ADC step (10 dC) or compare the ESP32 value
  with the T frame it actually holds.
- **Test 11 (speed 101).**  `SEND speed 101` was ACCEPTED (`reason=0`).  The
  SEND keywords call `sendCommandFrame()` directly, so they bypass the
  gateway-side range pre-filter that the MQTT path runs, and the Mega CLAMPS
  `setMotorSpeed` above `MAX_STEPS_PER_SEC` instead of NACKing it (2500
  steps/s = 100 %, so nothing overspeeds).  `speed 0` is correctly rejected
  (`reason=3`).  Contract deviation, not a hazard: consider rejecting
  > 100 % in `stateMachineApplyCommand` (or running the same pre-filter on
  the SEND path).  Test 11 also confirmed `steps=0` throughout (TEST_MODE).

Test 14 note: the Mega was already in `state=6 / fault=1` (open A7) for that
run, so its `fan=100` is the SENSOR-fault floor, not the link-loss floor, and
its "pause on link loss" policy could not be observed from FAULT.  Re-run
this test with a healthy probe before trusting the link-loss pause.

## Fan A/B tests (feat/controls-v2) - 16, 17, 18, 19, 21 PASS on 2026-12-09, 20 NOT RUN

See "2026-12-08 23:48-23:54 UTC (12 V ON)" at the end of this file for the
results, the applied values and the owner's observation of each fan.  The first
attempt that day could not run because the Mega -> ESP32 UART was dead.

Six new steps for the fan wiring semantics.  They need the two L298N channels
on separate fan plugs, so the operator can see which channel moves.  Run them
with the machine in TEST_MODE 0 only after the staged list above passes, or in
TEST_MODE 1 for the ack/logic part alone (12 V off, nothing turns).  The Mega
console line now ends with `fanA=<pct> fanB=<pct>` after the old `fan=`.

| # | Command (ESP32 console) | PASS looks like |
|---|---|---|
| 16 | `SEND fan 100` | `[ACK] ... accepted=1 reason=0`; Mega `fan=100 fanA=100 fanB=100` |
| 17 | `SEND fana 30` | `fan=100 fanA=30 fanB=100` (B untouched, max still 100) |
| 18 | `SEND fanb 70` | `fan=70 fanA=30 fanB=70` (max = B) |
| 19 | `SEND fan 45` | `fan=45 fanA=45 fanB=45` (both channels linked again) |
| 20 | `SEND start`, then `SEND stop` | every non-IDLE line has `fan=100 fanA=100 fanB=100`; after `stop` the values return to the requests.  The floor is per channel, so a low A request must NOT hold B down |
| 21 | `SEND fana 101`, `SEND fanb -1` | `[ACK] ... accepted=0 reason=3` both times, values unchanged |

Telemetry side: with MQTT up, every message must carry `faultCode` (0-6) and,
when the Mega reports them, `fanSpeedA` / `fanSpeedB` with
`fanSpeed` = max.  A missing channel must be absent from the JSON, not 0.
On the ESP32 console, `STATS` prints the parsed values as
`fan=<pct> fanA=<pct> fanB=<pct>`, where `-1` means "not reported" (an older
Mega); the same three numbers also appear on every Mega debug line.

## Tomorrow's bench checklist (order is mandatory)

Two boards, one multimeter, one bench supply with the heater **off and
unplugged** until step 4.  `TEST_MODE` stays **1** on both sketches for
steps 0-9.  Record the observed serial line for every box you tick; an
unticked box is NOT a pass.

### 0. Power OFF - wiring checks (multimeter only, nothing powered)

- [ ] Boards and PSU unplugged/USB removed; heater cartridge disconnected.
- [ ] Thermistor series resistor measured: **4.7 kOhm** (code value
      `THERMISTOR_SERIES_OHMS = 4700.0f`).  Write the measured value down; if
      it is not 4.7 k, stop and fix the value in `config.h` instead of
      "tuning around it".
- [ ] Thermistor unplugged: resistance across A7 to GND reads **4.7 kOhm**
      (series leg only).  Plugged in at room temperature: ~**104.7 kOhm**.
- [ ] Continuity: A7 node -> thermistor -> 5 V; A7 node -> 4.7 k -> GND.
      No short from A7 to 5 V or GND.
- [ ] Mega TX1 (pin 18) -> 1k -> ESP32 GPIO16, with 2k from that junction to
      GND.  **TXS0108E is NOT in the path.**
- [ ] ESP32 GPIO17 -> 330 Ohm -> Mega RX1 (pin 19).  No 5 V pull-up.
- [ ] Common GND ONLY between the boards (no shared 5 V, ESP32 on its own USB
      or buck).
- [ ] Heater bridge: LPWM (12) / RPWM (13) / R_EN (10) / L_EN (11) landed,
      no short to 12 V; fuse present in the heater supply.
- [ ] Stepper driver ENABLE/SLEEP and STEP/DIR/MS1-MS3 landed; driver model
      confirmed **A4988** (owner-confirmed 2026-12-02; the `stepper.cpp`
      microstep table is the A4988 one) and compared with
      `README.md` -> "Stepper driver: A4988".
- [ ] Nothing conductive on the heater block; fire extinguisher within reach.

### 1. Logic power only - boot (TEST 1 / TEST 2)

- [ ] Mega: `Boot complete: heater OFF, motor stopped, state IDLE.`, then
      `state=0 duty=0`, no reset loop.
- [ ] ESP32: `[BOOT] 3awedlou esp32-gateway`, `chip=ESP32-D0WD-V3 ...
      psram=0`.
- [ ] Idle voltage at the divider junction ~**3.3 V** with the link idle.

### 2. Link (TEST 3 / TEST 4 / TEST 5 / TEST 6)

- [ ] `CRC_TEST` -> `FFFF A12B 29B1` on both boards.
- [ ] Mega `COUNTERS`: `hbRx` grows ~+10 per 10 s, `badCrc=0`.
- [ ] ESP32 `STATS`: `temp10`/`setpoint` update, `ageMs` < 2000.
- [ ] `SEND temp 245` -> `accepted=1 reason=0`; `SEND temp 300` -> `reason=3`;
      `SEND fan 50` -> `accepted=1 reason=0` (fan command, see fan.cpp).
- [ ] Speed contract: `SEND speed 50` -> the Mega's **periodic debug line**
      (printed every control loop, `state=.. temp=.. duty=.. steps=.. fault=..`)
      shows `steps=1250` (50 % x 25).  `COUNTERS` does NOT carry the speed: it
      only prints frames/badCrc/framing/oversize/hbRx.  `SEND speed 0` is
      rejected by the Mega (`reason=3`), and over MQTT the gateway rejects
      0 % itself with a `command_rejected` event + `command_ack` reason 3.

### 3. Thermistor reality check (TEST 3b - NEW)

- [ ] With the probe at room temperature the Mega reports **~20-30 C** in the
      debug line (`temp=<tenths> dC`, so 250 = 25.0 C).  A floating A7 pin
      reports ~85-125 C: if you see that with the probe CONNECTED, stop, the
      input is open.
- [ ] **Cold-start gate, probe connected, machine cold.**  Power the Mega
      with the probe at room temperature: the first debug lines show
      `fault=0` and `SEND start` is accepted (`accepted=1`).  The gate needs
      3 consecutive readings below `COLD_START_MAX_C` (60 C), i.e. under
      ~1 s at the 200 ms loop period.
- [ ] **Cold-start gate, A7 open/floating at boot.**  With nothing wired to
      A7, power the Mega: the debug line reports `fault=0` (**no latch by
      design**) but a temperature of ~85-125 C on a cold machine, and
      `SEND start` answers `accepted=0`, reason **9 (NACK_UNHEALTHY)**.
      It keeps refusing as long as the reading looks warm; reconnecting the
      probe at ambient lets the gate pass by itself - no `clear` needed.
- [ ] **Warm boot (power cycle while hot).**  Heat to ~200 C, switch off,
      switch on with the probe still connected: `fault=0` (a warm but
      plausible reading must NOT latch `FAULT_SENSOR`), and `SEND start` is
      refused until the machine reads below 60 C, after which it is
      accepted with no clear step.  A genuinely OPEN probe still latches
      `FAULT_SENSOR` (reads at the rail), as in the unplug test below.
- [ ] Warm the probe in your hand: the reading rises smoothly, no >20 C jump
      per second (that would latch `FAULT_SENSOR`).
- [ ] **Unplug the probe (sensor open).**  Expect: `fault=1` (`FAULT_SENSOR`)
      latched, `state=6` (FAULT), heater drive stays off, and
      `SEND start` answers `accepted=0` and the Mega reason is
      **9 (NACK_UNHEALTHY)** - the machine must refuse to start.
- [ ] **Short A7 to GND** (power off, jumper, power on): same fault + same
      refusal, then remove the jumper.
- [ ] Clearing is NOT a `SEND` keyword (the Mega side understands
      `start|stop|pause|resume|temp|speed|fan` only).  After the probe is back
      and the reading is plausible, send the `clear` command **over MQTT**
      (the gateway forwards it) or as a direct UART `C` frame; expect
      `accepted=1 reason=0` and the fault mask returning to 0 (nothing clears
      by itself).

### 4. GPIO17 (ESP32 TX) pull - link loss must pause (TEST 9b - NEW)

- [ ] Machine running in REMOTE mode (`start` accepted, state RUNNING).
- [ ] Pull the **GPIO17** wire (ESP32 -> Mega heartbeat path).  Within
      **LINK_TIMEOUT_S = 5 s** (allow ~6 s for the 1 Hz heartbeat + 200 ms
      loop) the Mega must go to `state=4` (**PAUSED**) and `steps=0`.
- [ ] Plug it back: frames resume, no reset, heater regulation unchanged.
- [ ] Note: with `TEST_MODE` = 1 the stepper can never move, so this proves
      the *policy* only.  The physical "motor actually stops" check needs
      `TEST_MODE` = 0 (step 8) - do not claim it before then.
- [ ] Repeat by pulling **GPIO16** (Mega TX): the ESP32 raises
      `[UART] LINK FAULT` after 6 s, telemetry stops, `uart_link_lost` is
      published, then `[UART] link restored`.

### 5. Wi-Fi / MQTT (TEST 7 / TEST 8 / TEST 9 / TEST 10 / TEST 11)

- [ ] `secrets.h` present with identifier == MQTT username; nothing printed.
- [ ] `[WIFI] connected`, `[MQTT] connected`, `subscribed: .../commands`.
- [ ] Retained `{"online":true}` on `.../status`; kill the gateway -> LWT
      `{"online":false}`.
- [ ] Telemetry every 2 s, contract fields only, `motorSpeed` in **percent**.
- [ ] `POST /api/machines/{id}/commands` `setTargetTemperature 245` ->
      `command_ack accepted=true`, same `commandId` as the audit row.
- [ ] Command expiry: send an envelope with a past `expiresAt` -> gateway
      rejects, `command_ack reason=7`, nothing reaches the Mega.
- [ ] Router off/on -> reconnect within ~30 s, no manual reset.

### 6. Actuators LAST (TEST 12, TEST_MODE 0, supervised)

- [ ] Only after every box above: flash `TEST_MODE` 0 builds, heater on a
      dummy load / reduced supply, second thermometer fitted, fuse in place.
- [ ] Motor only first: `start`, verify min/max speed clamps with
      `setMotorSpeed` 5 % and 100 %, then the GPIO17 pull check from step 4
      against a **really moving** motor.
- [ ] Heater only: `setTargetTemperature` 100, verify rise, PID settle, soft
      kill at setpoint + 2, hard latch at 260, `FAULT_HEATER_NO_RISE` when the
      heater is disconnected.
- [ ] Never leave the bench unattended at 245 C.

---

Observed on 2026-12-01 (Mega COM14, ESP32 COM13, TEST_MODE 1, heater and
stepper power disconnected):

- TEST 1: `Boot complete: heater OFF, motor stopped, state IDLE.`, then
  `mode=REMOTE ... TEST_MODE=1`, `state=0 duty=0`, no reset loop.  The
  boot line is truncated at `TEST_MODE` (debugPrint buffer limit).
- TEST 2: `[BOOT] 3awedlou esp32-gateway`, `chip=ESP32-D0WD-V3 ...
  psram=0 bytes`, no panic.  Wi-Fi connects; MQTT connects then drops
  (no broker on this PC) - out of scope.
- TEST 3: `CRC_TEST FFFF A12B 29B1` on both; Mega `hbRx +10` per 10 s
  with `badCrc +0`; ESP32 sees Mega frames every second.
- TEST 4: T frames parsed (`STATS ... ageMs=644`), MQTT publish NOT RUN.
- TEST 5: `[ACK] t1 accepted=1 reason=0` for `SEND temp 245`.
- TEST 6: `SEND temp 300` -> `reason=3`; `SEND fan 50` -> `reason=1`;
  the MQTT-side expiry case was NOT RUN (no broker).
- TEST 7-12: NOT RUN.

## TEST 0 - Compilation

- Objective: both sketches build with 0 errors on the real toolchain.
- Command: see docs/BUILD-AND-TEST.md (no hardware needed).
- Pass: `Sketch uses ... bytes` for both targets, no `error:`.
- Fail: any compiler error - fix before touching hardware.
- Safety: none (host only).  DONE 2026-12-01: both targets compile with
  `--warnings more`, 0 errors (see docs/BUILD-AND-TEST.md).

## TEST 1 - Mega boot (USB only, NO heater/stepper power) - PASS 2026-12-01

- Connections: Mega USB only.  BTS7960 R_EN/L_EN unpowered, stepper
  supply disconnected, heater load disconnected.
- Expected serial (9600): `Boot complete: heater OFF, motor stopped,
  state IDLE.` then `mode=REMOTE ...` and periodic
  `state=0 temp=...C duty=0 ...` lines.
- Pass: state stays 0 (IDLE), duty 0, no reset loop, LPWM/RPWM measure
  0 V with a multimeter.
- Failure symptoms: boot loop -> bootloader/WDT issue (keep WDT off);
  garbage on serial -> baud mismatch (9600).
- Safety: heater must NOT heat, motor must NOT move - if either does,
  cut power and stop (wiring fault).

## TEST 2 - ESP32 boot (USB only) - PASS 2026-12-01

- Connections: ESP32 USB only (UART link optional; without secrets.h it
  boots DEGRADED which is fine for the UART stages).
- Expected serial (115200): `[BOOT] 3awedlou esp32-gateway`, DEGRADED
  notice or `[WIFI] connecting to '...'`, no panic/abort traces.
- Pass: boot completes, loop keeps running (watchdog fed - no
  `Task watchdog got triggered` lines).
- Failure symptoms: WDT panic backtrace -> something blocks loop();
  bootloader loop -> strapping-pin conflict.

## TEST 3 - UART physical link - PASS 2026-12-01

- Connections: Mega TX1 (pin 18) -> 1k/2k divider -> ESP32 GPIO16;
  ESP32 GPIO17 -> 330 Ohm -> Mega RX1 (pin 19); GND shared only.
  STILL no actuator power.
- Procedure: flash both (TEST_MODE=1 builds - set the flag, compile,
  flash, then restore 0 afterwards).  From the ESP32 monitor type
  `UART_TEST` (sends an H frame to the Mega) and `CRC_TEST` (expects
  `FFFF A12B 29B1`).  Type `PING` on the Mega monitor.
- Expected: the Mega monitor shows the H arriving
  (`cmd`-free linkHeartbeat path; no `bad CRC` lines), the ESP32 monitor
  shows T/H frames arriving (telemetry counters increase; after TEST 4
  the `[UART]` prefix stays quiet = healthy).
- Pass: H frames cross Mega->ESP32 and ESP32->Mega with no CRC errors.
- Failure symptoms: nothing arrives -> TX/RX swapped or shifter missing;
  `bad CRC` lines -> baud/garbling; framing errors -> broken GND.
- Safety: communication only; actuators stay unpowered.

## TEST 4 - Mega -> ESP32 telemetry - PARTIAL 2026-12-01

- Same link.  TEST_MODE=1, type `TELEMETRY_TEST` on the Mega (sends one
  T frame) or rely on the normal 1 Hz T frames.
- Expected (ESP32 monitor + TEST 2 stats): T frames parsed; with Wi-Fi
  configured, telemetry JSON on `.../telemetry` every 2 s with fresh
  values only.
- Pass: ESP32 publishes `{"temperature":...,"targetTemperature":...,
  "heaterState":...,"motorState":...,"motorSpeed":...,"status":"..."}`.
- Failure symptoms: no publish -> check topic/identifier == MQTT
  username and the backend rate limit (2 msg/s); stale-data silence
  after unplugging the link is CORRECT behaviour (uart_link_lost event).

## TEST 5 - ESP32 -> Mega command (canned) - PASS 2026-12-01

- TEST_MODE=1 on the ESP32: type `COMMAND_TEST` (sends a real C frame:
  setTargetTemperature 245.0).
- Expected: Mega monitor logs `cmd testcmd setTargetTemperature -> 
  reason 0`; ESP32 monitor logs `[ACK] testcmd accepted=1 reason=0`.
- Pass: reason 0 ACK received from the Mega.
- Failure symptoms: no ACK -> RX path on one side (swap check from
  TEST 3); reason != 0 -> decode with the reason table in
  docs/uart-protocol.md (2 invalid state, 3 invalid value, 9 unhealthy).

## TEST 6 - ACK correctness (negative cases) - PARTIAL 2026-12-01

- Via MQTT or canned frames: send `setFan 50` (expect
  `accepted=0 reason=1` NACK_UNSUPPORTED), `setTargetTemperature 300`
  (expect reason=3 NACK_INVALID_VALUE), an unknown type (expect
  reason=6 or a gateway-side `command_rejected` event), and a stale
  expiresAt (expect gateway `expired` rejection - nothing reaches the
  Mega).
- Pass: every case produces the documented explicit rejection; nothing
  is silently accepted or dropped without an event/ACK.
- Safety: with heater power still OFF nothing can heat even on `start`.

## TEST 7 - Wi-Fi resilience

- With credentials configured: power the router down/up mid-run.
- Expected: `[WIFI] lost` then periodic reconnect attempts (4 s cadence),
  `[WIFI] connected`; MQTT reconnects with backoff; the loop never
  blocks (watchdog stays fed).
- Pass: recovery within ~30 s, no manual reset.

## TEST 8 - MQTT connection

- Local broker: `docker compose -f compose.mqtt.yaml up -d` (backend
  repo), create the device user (identifier == username) with
  bin/mqtt-user.ps1.
- Expected (ESP32 monitor): `[MQTT] connected`, `subscribed:
  3awedlou/machines/<identifier>/commands`, retained
  `{"online":true}` visible with `mosquitto_sub -t '3awedlou/machines/+
/status' -v`.
- Pass: subscription active; killing the gateway publishes the retained
  Last Will `{"online":false}`.
- Failure symptoms: `rc=5`/auth refused -> username != identifier or
  wrong password; connection refused -> broker not loopback-reachable
  from the ESP32 (use the PC's LAN IP + firewall rule).

## TEST 9 - MQTT telemetry to broker

- `mosquitto_sub -t '3awedlou/machines/<identifier>/telemetry' -v`
  while the machine runs.
- Pass: 1 sample per 2 s, contract fields only.
- Fail: rate-limit drops if faster; field typos rejected by the backend
  TelemetryProcessor (watch the backend log).

## TEST 10 - MQTT command end-to-end

- `POST /api/machines/{id}/commands {"command":"setTargetTemperature",
  "value":245}` with the backend running (`MQTT_ENABLED=true`), or
  mosquitto_pub a v=1 envelope to `.../commands`.
- Expected: `[CMD] forwarded to Mega` on the ESP32, an A frame from the
  Mega, a `command_ack` event on `.../events` with the real accepted/
  reason values (and reason=8 NACK_TIMEOUT if the Mega is unplugged -
  which is itself a valid test).
- Pass: commandId in the ack equals the one from the API/audit row.
- Safety: heater power still OFF.

## TEST 11 - Backend integration

- Run `app:mqtt:consume`; verify telemetry rows appear and the command
  audit records the dispatch; events are logged metadata-only.
- Pass: end-to-end MQTT telemetry visible in the API/DB; ack events
  logged (the ack schema stays informational until the backend adopts
  it - documented).

## TEST 12 - Safe actuator test (SUPERVISED, last)

- Preconditions: tests 0-11 passed; heater on a DUMMY/resistive load or
  reduced supply; second thermometer fitted; fuse + thermal cutoff in
  the heater circuit; stepper unloaded or decoupled; fire-safe bench.
- Sequence: (1) stepper only - `start` after preheating is bypassed by
  running in LOCAL_AUTONOMOUS mode or after the machine reaches the
  window; verify MIN/MAX speed clamps by setMotorSpeed 5 and 2500.
  (2) heater only - setTargetTemperature 100 first, verify rise, PID
  settle, soft over-temp kill at setpoint+2, hard latch at 260.
  (3) fault injection: unplug the thermistor (heater must go OFF and
  LATCH), short it, block the air path (heater-no-rise), stop the
  heartbeat (motor stops in REMOTE mode).
- Pass: every fault latches, the correct actuator is disabled, `start`
  in FAULT returns NACK_UNHEALTHY/INVALID_STATE, cooling clears the
  soft faults per the safety table.
- Safety warning: real PET extrusion temperatures (245 C) cause burns
  and fire.  Keep the extingusher at hand, never leave the bench
  unattended, and never trust firmware-only limits over the thermal
  fuse.

## 2026-12-09 - controls-v2 flash session: ESP32 verified, Mega telemetry link dead

Aim: flash commit `1615166` (`feat/controls-v2`) to the ESP32 and the Mega,
then run bench tests 16-21.  What happened: both builds run on the boards, the
per-channel fan commands reach the Mega and change its applied output, and the
Mega -> ESP32 UART direction delivered no frames.  **Tests 16-21 are NOT RUN.**

Bench: Mega `COM14` (USB console 9600), ESP32 `COM13` (CH9102, USB console
115200), 12 V **OFF** for every Mega upload and every Mega console open,
`TEST_MODE` 0 on the Mega (owner rule: it stays 0), heater never commanded.
Host: backend on `127.0.0.1:8000`, Mosquitto on `192.168.1.109:1883`,
`app:mqtt:consume` connected.  Logs: `docs/evidence/bench-logs/bench_20261209_*`.

### Preflight (host only)

| Check | Result | Evidence (real output) |
|---|---|---|
| Working tree | clean, flashing `1615166` | `git rev-parse HEAD` = `1615166c9a1d74008493d32ecf4f1803a5f7244f` |
| Host unit tests | PASS | `=== 229 checks, 0 failure(s) ===` then `RESULT: PASS` |
| Mega compile, `--warnings more` | PASS | `Sketch uses 19904 bytes (7%) ... Global variables use 1188 bytes (14%)`, 0 warnings |
| ESP32 compile, `--warnings more` | PASS, 1 library warning | `Sketch uses 1023499 bytes (78%) ... 52140 bytes (15%)`; `warning: 'void AsyncClient::close(bool)' is deprecated` from `AsyncMqttClient.cpp:712`, none from the sketch |
| Broker address | matches this PC | LAN IP `192.168.1.109`; build used `-DMQTT_BROKER_HOST_Q=192.168.1.109` (mapped in `config.h`), so the `127.0.0.1` value in `secrets.h` was overridden |
| Ports | found, not guessed | `arduino-cli board list`: `COM14` Arduino Mega 2560, VID 0x2341 / PID 0x0042; `COM13` USB-Enhanced-SERIAL CH9102, VID 1A86 / PID 55D4; `COM3`-`COM8` are Bluetooth serial ports |

### Flashes

| Board | Build | Result |
|---|---|---|
| ESP32 | `firmware/build/esp32`, commit `1615166`, broker override | `Hash of data verified.` ... `Hard resetting via RTS pin... New upload port: COM13 (serial)` |
| Mega | `firmware/build/mega`, commit `1615166` | `New upload port: COM14 (serial)` |

### ESP32 console, 60 s after a deliberate EN reset (12 V off)

```
23:55:23.763 rst:0x1 (POWERON_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)
23:55:24.164 [BOOT] 3awedlou esp32-gateway
23:55:24.164 [BOOT] chip=ESP32-D0WD-V3 rev=301 flash=4194304 psram=0 bytes
23:55:31.549 [WIFI] connected
23:55:31.978 [MQTT] connected
23:55:31.978 [MQTT] subscribed: 3awedlou/machines/3awedlou-001/commands
23:55:42.927 [NTP] time synced (UTC)
23:56:14.172 [UART] 10s: frames=102(+20) badCrc=0(+0, unprinted=0) malformed=0(+0)
```

No reset loop, no panic, frames +20 per 10 s, `badCrc=0`.

### `faultCode` in telemetry - PASS (gateway side)

Broker payload, backend credentials, password not printed:

```
23:58:13  {"temperature":9.7,"targetTemperature":245.0,"heaterState":false,
"motorState":false,"motorSpeed":0,"fanState":true,"fanSpeed":100,
"extra":{"fanPercent":100},"status":"error","faultCode":1}
```

Database: one `machine_telemetry` row every 2 s, `fault_code = 1`.
Web Machine page, real UI, headless browser: `Fault: Sensor fault (code 1)` and
`Sensor fault . code 1. The thermistor reading was implausible...`.

The sample carried no `fanSpeedA` / `fanSpeedB`: correct at that moment, because
the Mega still ran the older single-fan build, and a missing channel must be
absent from the JSON, not 0.

### Mega boot after the flash (12 V off)

```
00:05:17 Boot complete: heater OFF, motor stopped, state IDLE.
00:05:17 mode=REMOTE SIM_SENSOR=0 CTRL_LOOP_MS=200 WDT_ENABLE=0 TEST_MODE
00:05:18 state=0 temp=146 dC duty=0 dP steps=0 fault=0 fan=100 fanA=100 fanB=100
```

30+ status lines, no reset loop, `state=0`, `duty=0`, `fault=0`,
`temp=131..153 dC` (13-15 C).  The thermistor is **not** at the `-2731`
sentinel (the sensor-fault latch seen earlier cleared on the reset).  `fanA=`
and `fanB=` in the line prove the new Mega build runs.

### Fan commands over MQTT, 12 V OFF (logic only, nothing can turn)

`setFanA 30`, envelope `{"v":1,"commandId":"bench-1796771252","type":"setFanA","value":30.0,...}`:

```
00:07:35  [events] {"type":"command_ack","commandId":"bench-1796771252","accepted":false,"reason":8}
Mega: 30 x "state=0 temp=131 dC duty=0 dP steps=0 fault=0 fan=100 fanA=30 fanB=100"
```

`setFan 100` (restore): Mega `fan=100 fanA=100 fanB=100`, ack again
`accepted=false reason=8` (reason 8 = NACK_TIMEOUT).

So the ESP32 -> Mega direction works and the per-channel request reaches the
applied output (`fan` = max(A,B) = 100 while B stayed at 100 and A moved to 30).
The ack never came back, and `reason=8` is what the gateway reports when no A
frame arrives.

### The failure: no frames from the Mega

```
00:04:14 [UART] 10s: frames=815(+0) badCrc=0(+0, unprinted=0) malformed=2(+0)
00:05:24 [UART] 10s: frames=815(+0) badCrc=0(+0, unprinted=0) malformed=2(+0)
00:15:14 [UART] 10s: frames=930(+0) ...
00:15:44 [UART] 10s: frames=930(+0) ...
```

The counter stopped at the moment the Mega was reset for its upload and did not
come back.  `badCrc` and `malformed` stayed flat, so no byte reached the ESP32
parser; the gateway therefore stopped publishing (stale data is never
republished) and the MQTT telemetry and database rows stopped with it.

#### A/B against the previous Mega build (not conclusive)

`808d813` could not be used for this: `git diff 808d813 HEAD --
firmware/mega-controller` is empty, so the Mega code is identical and the test
would prove nothing.  `62b1f05` (the build before the fan A/B change, 18974
bytes) was flashed instead.

| Run | Mega build | ESP32 frames | Evidence |
|---|---|---|---|
| 1 | `62b1f05` | **receiving again** | `frames=907(+0)` -> `00:13:19 [UART] link restored` -> `frames=918(+11)` -> `frames=930(+12)` |
| 2 | `1615166` (HEAD) | dead | four 10 s windows, all `frames=930(+0)` |
| 3 | `62b1f05` again | dead | `frames=0(+0)` at 00:25:59 and 00:26:09 |

Run 1 and run 2 looked like a firmware regression, but run 3 did not reproduce
it with the same old build and the same wires.  **The link is intermittent, and
this session cannot separate firmware from wiring.**

#### Where the bytes stop (temporary instrumented builds, not committed)

- Mega diagnostic: `DIAG tf n=50 afw=63 len=50` every 0.5 s.  The Mega builds a
  50-byte T frame, the `Serial1` TX buffer is empty (63 bytes free), and
  `Serial1.write()` is called.  The send path runs, and the frame fits the
  64-byte AVR buffer.
- ESP32 diagnostic, raw byte counter on the UART read loop: `DIAG raw=1` for
  26 s.  Almost no byte reaches the ESP32.
- Both boards boot clean after the failure: `[BOOT] 3awedlou esp32-gateway`,
  `psram=0`, no "UART1 NOT started" message; Mega `Boot complete: heater OFF,
  motor stopped, state IDLE.`, `state=0 fault=0`.

Conclusion: the Mega transmits; the bytes do not arrive at the ESP32 pin.  That
points at the physical line (contact at pin 18, the 1k/2k divider, or GPIO16),
not at the transmission code.  Not proven: the one good run was not repeatable.

### Bench tests 16-21, first attempt (link dead) - NOT RUN

| # | Command | Result | Reason |
|---|---|---|---|
| 16 | `SEND fan 100` (= `setFan 100`) | NOT RUN | The `SEND` keywords are compiled out at `TEST_MODE 0`, and the MQTT route cannot show the ack while the Mega -> ESP32 direction is dead.  The Mega did apply `fan=100 fanA=100 fanB=100`. |
| 17 | `setFanA 30` | NOT RUN (logic seen) | Mega applied `fan=100 fanA=30 fanB=100` and kept B; ack `reason=8`, so the end-to-end step is not proven. |
| 18 | `setFanB 70` | NOT RUN | Not sent: the ack path was already failing on step 17. |
| 19 | `setFan 45` (link both channels) | NOT RUN | Same reason. |
| 20 | `start` then `stop`, floor per channel | NOT RUN | `start` is forbidden in this session, and the floor needs a running machine. |
| 21 | `setFanA 101`, `setFanB -1` rejected | NOT RUN | Same ack problem. |
| - | physical check, do fan A and fan B spin | NOT RUN | 12 V stayed OFF for the whole session; the fans cannot turn. |

`fanSpeedA` / `fanSpeedB` in the telemetry could not be checked either: the
gateway never received a T frame from the new Mega build.


## 2026-12-08 23:48-23:54 UTC (12 V ON) - tests 16, 17, 18, 19, 21 PASS, 20 NOT RUN

The Mega-TX line was reseated and the link came back.  Link check first, with
the Mega reset at 00:47:44 local:

```
00:48:00.443 [UART] 10s: frames=58(+20) badCrc=0(+0, unprinted=0) malformed=0(+0)
00:48:10.446 [UART] 10s: frames=78(+20) ...
00:48:20.453 [UART] 10s: frames=98(+20) ...
```

Method: the commands went over MQTT (the `SEND` keywords do not exist at
`TEST_MODE 0`), and the applied values come from the stored telemetry rows,
because opening `COM14` resets the Mega and the 12 V was ON.  `setFan` takes a
percent; the gateway converts it to the wire value.  The owner stayed at the
machine and described each fan after every step.  `fan` is always the higher of
`fanA` and `fanB`.

| # | Command | Result | Evidence (real output) | Owner (physical) |
|---|---|---|---|---|
| 16 | `setFan 100` | **PASS** | ack `accepted=true reason=0`; rows `fan=100 fanA=100 fanB=100`, `fault=0` | both fans spin at full speed |
| 17 | `setFanA 30` | **PASS** | ack `accepted=true reason=0`; rows `fan=100 fanA=30 fanB=100` | fan A slower, fan B still full speed |
| 18 | `setFanB 70` | **PASS** | ack `accepted=true reason=0`; rows `fan=70 fanA=30 fanB=70` | fan B slower, fan A unchanged |
| 19 | `setFan 45` | **PASS** | ack `accepted=true reason=0`; rows `fan=45 fanA=45 fanB=45` | both fans equal and slower |
| 20 | `start` / `stop`, floor per channel | **NOT RUN** | `start` is forbidden in this session (live heater, untuned PID); the floor needs a non-IDLE machine | - |
| 21 | `setFanA 101`, `setFanB -1` | **PASS** (gateway level) | `{"type":"command_rejected","reason":"value_out_of_range"}` twice; rows stayed `fan=45 fanA=45 fanB=45` | - |

Notes:

- Test 16 also clears the 2026-12-03 finding that both fans were dead at every
duty.  With the 12 V on, both fans now turn at 100 %.
- Test 21 did not exercise the Mega's own `NACK_INVALID_VALUE` (reason 3): the
gateway's pre-filter rejected 101 and -1 before they reached the wire.  The
rejection is explicit and nothing changed, but the reason code is the gateway's
`value_out_of_range`, not the Mega's 3.
- Test 20 is unproven, so the per-channel floor is still only proven by the host
unit tests and by the earlier 2026-12-03 logic run, not on hardware today.

### State at the end of the session

- Mega on the commit-`1615166` build, fans restored to 100 % on both channels:
  rows `fan=100 fanA=100 fanB=100`, `fault=0`, 16.7 C, `accepted=true`.
- ESP32 on the normal build.  Every serial port closed.
- 12 V was ON for tests 16-21 and is still ON; the heater was never commanded.
- The link is sensitive to that one line: if `badCrc` or `malformed` stays at 0
  and `frames` stops growing again, check the Mega TX1 side before touching the
  firmware.
