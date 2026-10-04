# Compile Report

## Toolchain status

`arduino-cli` was checked:

- `arduino-cli` binary: present in PATH (downloaded as a static x86-64 Linux binary).
- Arduino AVR hardware package `arduino/hardware/avr/1.8.8`: present (board definitions
  `mega.name=Arduino Mega or Mega 2560`, `mega.menu.cpu.atmega2560=ATmega2560 (Mega 2560)`).
- Core/variant/libraries/bootloader and the `avr-gcc` and `avrdude` toolchain binaries
  inside `arduino/tools/avr-gcc/...` and `arduino/tools/avrdude/...`:
  **NOT INSTALLED**. Only the hardware/ and tools/ scaffolding is present.

The ESP32 platform `esp32/hardware/esp32/3.3.10` is present (boards.txt, platform.txt,
cores, tools, libs), but the `xtensa-esp-elf-gcc` and `xtensa-esp-elf-ld`/`objcopy` and
`esptool_py` binaries needed to actually compile are present as `.exe` Windows binaries
in `esp-x32/2601/bin` and `esp32-libs/3.3.10`, not as runnable Linux binaries in this
environment.

## Verdict

**NOT COMPILED: toolchain not fully available.** The board definitions exist, but the
C/C++ compiler toolchain (avr-gcc + avrdude for the Mega; xtensa-esp-elf-gcc +
ld + esptool for the ESP32) is not installed or not runnable in this session, and
no web-based compile endpoint was used.

Both sketches were therefore **not compiled** in this session. This is reported as
`NOT COMPILED` (not as passing or as a measured timing result). The owner must
compile and flash on the target side with `arduino-cli` or the Arduino IDE, and the
reported `NOT COMPILED` status must be updated there.

## What was verified

- `git checkout main` followed by `git pull` (4 commits fast-forwarded).
- `git tag firmware-v1-legacy` created locally on the current commit.
- Branch `feat/firmware-v2` created from main.
- `git mv firmware/arduino-version firmware/mega-controller` and
  `git mv firmware/mega-controller/arduino-version.ino firmware/mega-controller/mega-controller.ino`
  completed; the old single-file sketch remains under the `firmware-v1-legacy` tag.
- All required source files written (config.h, thermistor, pid, heater, stepper,
  safety, state_machine, protocol, telemetry, watchdog, main.cpp + .h for both).
- Contract read only: docs/mqtt-contract.md and docs/api-contract.md from the backend
  repo. No backend, web, mobile, or CAD files were modified.
- All TODO(anouer) markers retained where they remain true.

## Manual steps before the first power-on

1. Install the Arduino AVR core + tools (arduino:avr:mega) and the ESP32 platform
   (esp32) via `arduino-cli core install` or the Arduino IDE Boards Manager.
2. Compile and flash `firmware/mega-controller/mega-controller.ino`
   (`arduino-cli compile --fqbn arduino:avr:mega`).
3. Compile and flash `firmware/esp32-gateway/esp32-gateway.ino` to the
   `esp32dev` FQBN.
4. Wire: Mega Serial1 TX1 (pin 18) -> ESP32 UART2 RX (GPIO16); Mega Serial1 RX1
   (pin 19) <- ESP32 UART2 TX (GPIO17); 115200 8N1; share GND. Do NOT connect the
   ESP32 USB and the Mega 5 V to the same node at once.
5. Set `secrets.h` with Wi-Fi/MQTT credentials (git-ignored) before the first
   connect.

## Safety status

Heater near 245 C: UNTESTED on hardware. No real hardware was touched or powered
in this session. All docs and header comments say "UNTESTED on hardware" until the
owner confirms otherwise.
