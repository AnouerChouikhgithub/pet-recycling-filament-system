# BUILD-AND-TEST.md - firmware build, flash and bench guide

Status: UNTESTED on hardware.  Compile results are real (this host has
arduino-cli); every hardware statement below is a plan, not a result.

## Toolchain (verified installed on this PC)

- arduino-cli 1.5.1 (scoop shim) - the Arduino IDE works identically.
- Arduino AVR core 1.8.8 (`arduino:avr`) - Mega 2560 target.
- ESP32 core 3.3.11 (`esp32:esp32`, Arduino-ESP32 3.x / ESP-IDF 5.x).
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

Debug serial (USB): **115200 baud**.  Expected boot log: `[BOOT]
3awedlou esp32-gateway`, then `[WIFI] connecting...` (or the DEGRADED
notice when secrets.h is absent).

## UART wiring (Mega <-> ESP32)

```
Mega TX1 (pin 18) -> level shifting -> ESP32 RX1 (GPIO26)
Mega RX1 (pin 19) <- level shifting <- ESP32 TX1 (GPIO25)
GND <-> GND
```

115200 8N1, no flow control.  The Mega TX is 5 V and the ESP32 RX pin is
NOT 5 V tolerant: a level shifter (or a divider, e.g. 1k/2k) is REQUIRED
on the Mega TX1 -> ESP32 RX1 line.  The project docs do NOT confirm a
shifter is fitted - verify on the schematic before the first powered
test.  Do NOT connect the ESP32 USB 5 V and the Mega 5 V rail to the same
node; share GND only.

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
