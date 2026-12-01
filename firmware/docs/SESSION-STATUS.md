# Session Status

Date: 2026-12-01.  Owner: Anouer.  Branch: feat/firmware-v2.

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

Logs: `firmware/tests/logs/uart_link_<stamp>_{mega,esp32,results}.txt`.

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
