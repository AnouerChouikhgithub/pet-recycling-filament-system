# Bench Test Plan (UNTESTED on hardware)

Staged pass/fail criteria; never skip a stage.  Build/flash commands and
wiring: docs/BUILD-AND-TEST.md.  Protocol reference: docs/uart-protocol.md.

Tests 0-6 now carry a dated result measured on real hardware
(2026-12-01).  Tests 7-12 are still planned, not executed.  Never mark a
test PASS without its observed output; the evidence for 1-6 is in
firmware/docs/SESSION-STATUS.md and firmware/tests/logs/.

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
- Safety: none (host only).  DONE 2026-10-05 (see docs/COMPILE-REPORT.md).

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
