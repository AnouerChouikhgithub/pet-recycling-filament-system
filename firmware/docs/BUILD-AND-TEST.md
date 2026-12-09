# BUILD-AND-TEST.md - firmware build, flash and bench guide

Status: the UART link between the two boards is VERIFIED on hardware
(2026-12-01, see ../docs/evidence/SESSION-STATUS.md).  Compile results are real.
Actuators, MQTT and the backend are still UNTESTED on hardware.

## Toolchain (verified installed on this PC)

- arduino-cli 1.5.1 (scoop shim) - the Arduino IDE works identically.
- Arduino AVR core 1.8.8 (`arduino:avr`) - Mega 2560 target.
- ESP32 core 4.0.0 (`esp32:esp32`, the version installed on this PC).
- Libraries (user dir `Documents\Arduino\libraries`):
  - AsyncMqttClient 0.9.0 (MQTT client, QoS 1, Last Will)
  - Async TCP 3.5.0 (transport dependency)

Install / repair commands:

```bat
arduino-cli core update-index
arduino-cli core install arduino:avr
arduino-cli core install esp32:esp32
arduino-cli lib install "AsyncMqttClient"
arduino-cli lib install "Async TCP"
```

## Secrets (ESP32 only)

```bat
copy firmware\esp32-gateway\secrets.example.h firmware\esp32-gateway\secrets.h
notepad firmware\esp32-gateway\secrets.h
```

Fill in WIFI_SSID, WIFI_PASSWORD, MQTT_BROKER_HOST, MQTT_BROKER_PORT,
MQTT_USERNAME (= machine identifier, e.g. `3awedlou-001`), MQTT_PASSWORD,
MACHINE_IDENTIFIER.  `secrets.h` is local-only and git-ignored.  Without
it the gateway builds in DEGRADED mode: UART bench tests still work,
Wi-Fi/MQTT stay off (a `#warning` says so at compile time).

## Build / upload / monitor (Windows, from the repo root)

### Upload order on the bench (mandatory)

1. ESP32 first, then the Mega.  A new gateway with an older Mega still works:
   it reports no fan speed instead of inventing 0 %.
2. **Switch the 12 V supply OFF before the Mega upload.**  The Mega resets when
   the port opens, and it must never reset with the heater cartridge live.

Substitute `<MEGA_COM_PORT>` / `<ESP32_COM_PORT>` (check Device Manager;
`arduino-cli board list` also lists them - do NOT guess).

### Arduino Mega 2560

```bat
arduino-cli compile --fqbn arduino:avr:mega firmware\mega-controller
arduino-cli upload -p <MEGA_COM_PORT> --fqbn arduino:avr:mega firmware\mega-controller
arduino-cli monitor -p <MEGA_COM_PORT> --config 9600
```

Debug serial (USB): **9600 baud**.  Expected boot log:
`Boot complete: heater OFF, motor stopped, state IDLE.` and
`mode=REMOTE ...`.

### ESP32 (DevKit V1)

```bat
arduino-cli compile --fqbn esp32:esp32:esp32 firmware\esp32-gateway
arduino-cli upload -p <ESP32_COM_PORT> --fqbn esp32:esp32:esp32 firmware\esp32-gateway
arduino-cli monitor -p <ESP32_COM_PORT> --config 115200
```

If the runner's broker address differs from `MQTT_BROKER_HOST` in `secrets.h`
(the bench PC moves), add the documented override to BOTH build and upload —
`arduino-cli upload` rejects `--build-property`, so compile to a directory and
upload that directory:

```bat
arduino-cli compile --fqbn esp32:esp32:esp32 ^
  --build-property "compiler.cpp.extra_flags=-DMQTT_BROKER_HOST_Q=192.168.1.109" ^
  --output-dir build\esp32 firmware\esp32-gateway
arduino-cli upload -p <ESP32_COM_PORT> --fqbn esp32:esp32:esp32 ^
  --input-dir build\esp32 firmware\esp32-gateway
```

A build without the override silently dials the stale address and the console
loops `[MQTT] disconnected, reason 0` while Wi-Fi and UART stay healthy.

Debug serial (USB): **115200 baud**.  Expected boot log: `[BOOT]
3awedlou esp32-gateway`, then `[WIFI] connecting...` (or the DEGRADED
notice when secrets.h is absent).

## UART wiring (Mega <-> ESP32)

```
Mega TX1 (pin 18) --[1 kOhm]--+-- ESP32 GPIO16 (RX)
                              |
                            [2 kOhm]
                              |
                             GND
ESP32 GPIO17 (TX) --[330 Ohm]-- Mega RX1 (pin 19)
ESP32 GND ---------------------- Mega GND
```

115200 8N1, no flow control.  The Mega TX is 5 V and the ESP32 RX pin is
NOT 5 V tolerant, so a 1k/2k divider brings it to ~3.3 V (measure that at
the junction while the line is idle).  The 330 Ohm series resistor on the
ESP32 TX line limits the current into the Mega RX pin; 3.3 V is a valid
HIGH for the Mega.  The TXS0108E shifter is NOT used on this bench.
Share GND ONLY - never connect the ESP32 supply to the Mega 5 V rail
while both boards are on USB.  GPIO16/17 are unusable on a WROVER module
(PSRAM); the gateway prints a STOP message instead of starting UART1.

## Watchdog enablement (Mega)

`WDT_ENABLE` defaults to 0 because (a) old Mega bootloaders can hang in a
reset loop with the WDT armed and (b) the control loop must first be
proven non-blocking on the bench.  Enable it only after bench tests 0-3
pass: set `#define WDT_ENABLE 1` in `firmware/mega-controller/config.h`,
recompile, reflash, and confirm no spurious reset for 10 minutes (the
timeout is 4 s, fed after every control cycle).

## First test sequence (details in docs/bench-test-plan.md)

1. Power only logic.  2. Flash Mega.  3. Flash ESP32.  4. Boot logs.
5. UART loopback/handshake (TEST_MODE keywords, H frames).
6. Telemetry (T frames at 1 Hz on the ESP32 monitor).
7. MQTT connection.  8. Telemetry reaches broker.  9. Backend receives it.
10. ONLY THEN commands (setTargetTemperature first).
11. ONLY AFTER command tests: actuators, on a dummy load, supervised.

## Host unit tests (PC only, no board, no Arduino core)

The real module sources (`protocol.cpp`, `thermistor.cpp`, `safety.cpp`,
`state_machine.cpp`) plus `esp32-gateway/motor_speed.h` are compiled for the
PC against the tiny shim in `firmware/tests/host/Arduino.h`.  They cover CRC,
frame builders/parsing, malformed and oversize frames, command validation,
percent<->steps/s conversion, thermistor conversion (open/short/rail and the
divider round-trip), the state machine with fault latching, the fan safety
floor applied to EACH fan channel (`setFan` / `setFanA` / `setFanB`), and the
size of the widest T and C frames against `MAX_FRAME_BYTES`.

```bat
firmware\tests\host\run-host-tests.sh
```

The script uses `g++`/`clang++` when one is on PATH.  If not, it runs the same
suite inside Docker (`HOST_TEST_IMAGE`, default `php:8.3-cli`, which ships
g++); that is how it was last run on this PC.  Exit code 0 = every check
passed.  Build output goes to a temp directory, never into the repo.

## Automated UART link test (used 2026-12-01)

```bat
pip install pyserial
py -3 firmware\tests\uart_link_test.py --mega COM14 --esp COM13
py -3 firmware\tests\uart_link_test.py --mega COM14 --esp COM13 --skip-9
py -3 firmware\tests\uart_link_test.py --mega COM14 --esp COM13 --link-loss
```

The script reads both USB consoles continuously (Mega 9600, ESP32
115200), writes timestamped logs into `firmware/tests/logs/` (git-ignored; copy the
ones you keep into `docs/evidence/bench-logs/`), drives
TESTS 1-9 and exits non-zero if any test fails.  It releases DTR/RTS
after opening the ports: asserted lines hold EN low and can leave the
ESP32 in ROM download mode.

## Troubleshooting: ESP32 stuck at "waiting for download"

After an upload, a CH9102 board can stay in the ROM bootloader
(`rst:0x1`, `boot:0x3 (DOWNLOAD_BOOT)`, then `waiting for download`) and
the sketch never runs - no `[BOOT]` line, no heartbeats, Mega `hbRx`
stays 0.  Either press EN/RESET on the board, or run:

```bat
py -3 firmware\tests\esp32_reset.py COM13
```

which pulses EN with IO0 high and prints the boot log.

## Measured results (2026-12-08, feat/controls-v2: COMPILE + HOST TESTS ONLY)

- Mega (`arduino:avr:mega`, `--warnings more`): 0 warnings, 19924 bytes (7 %)
  flash, 1188 bytes (14 %) RAM.
- ESP32 (`esp32:esp32:esp32`, `--warnings more`): 1 warning, from the
  AsyncMqttClient library (`close(bool)` is deprecated), none from the sketch;
  1023499 bytes (78 %) flash, 52140 bytes (15 %) RAM.
- Host tests: 229 checks, 0 failures (`RESULT: PASS`); widest T frame 68 bytes,
  widest C frame 92 bytes (limit 96).
- Nothing was uploaded and nothing was run on hardware in this session.

## Measured results (2026-12-01, real hardware)

- Both targets compile with 0 errors (`--warnings more`).
- CRC vectors `FFFF A12B 29B1` print identically on both boards.
- Mega -> ESP32 telemetry arrives with `ageMs` well under 2000.
- ESP32 -> Mega heartbeat: `hbRx` +10 per 10 s, `badCrc +0`.
- Commands: 245 C -> `accepted=1 reason=0`; 300 C -> `reason=3`;
  `setFan` -> `reason=1` (superseded: now accepted, see fan.cpp); `start`/`stop` -> `accepted=1 reason=0`.
- 10 minute soak: 1204 ESP32 frames, `badCrc +0`, `malformed +0`, no
  reboot on either board, no link fault.
- Link loss: pulling the GPIO16 wire raises
  `[UART] LINK FAULT: no frames from Mega` after the 6 s timeout and
  `[UART] link restored` when it is plugged back; frames resume.
