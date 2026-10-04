# Session Status (UNTESTED on hardware)

Date: 2026-10-04.  Owner: Anouer.  Branch: `feat/firmware-v2`.  Tag set:
`firmware-v1-legacy` on the pre-change main commit (6e05a71).

## Git log (feat/firmware-v2)

```text
18bdb07 chore: ignore compile output
a0f5bb1 chore: ignore build artifacts
7cc9fb0 chore: ignore firmware secrets.h
5932292 feat(firmware): v2 mega-controller and esp32-gateway (UNTESTED, not compiled)
-- this session: compile-error fixes, one commit per root cause --
b26b7d9 fix(firmware): define TEMP_MIN_VALID/TEMP_MAX_VALID in config.h (root cause 2)
0f538f6 fix(firmware): define struct Pid completely in pid.h (root cause 1)
3c0ea53 fix(firmware): add stdint.h/stdio.h to AVR headers (root cause 3)
0399e6a fix(firmware): implement beta equation in thermistorToCelsius (root cause 5)
a2dec1f fix(firmware): reconcile safety.h/safety.cpp and state_machine linkage (root cause 4)
36e2463 fix(firmware): rewrite mega-controller.ino as a coherent entry point (root cause 6)
056d0b7 fix(firmware): invalid sensor forces PID duty to 0 instead of faking it (root cause 7)
```

## Files changed (structural repair)

- `firmware/mega-controller/config.h` - rewritten (correct Timer0/Timer1 doc,
  relative `MOTOR_WINDOW_C` default 15 deg C, all constants with units).
- `firmware/mega-controller/*` - converted `.c` -> `.cpp` (every module uses
  Arduino C++ API, so `.c` would not compile). All internal globals are
  `static`; no duplicate globals. Exactly one `setup()` and one `loop()` in
  `mega-controller.ino`. `main.cpp` deleted.
- `firmware/mega-controller/mega-controller.ino` - rewritten as a thin
  setup()/loop() entry point calling the modules. Old v1 sketch logic
  removed.
- `firmware/mega-controller/stepper.cpp` - ISR records `lastStepMs`;
  enable/disable idempotent.  KNOWN GAP: OCR3A is never written and
  `stepperSetSpeed()` is never called, so the step rate is uncontrolled
  when the timer is enabled - see docs/COMPILE-REPORT.md finding M2
  (fix before the first powered stepper test).
- `firmware/mega-controller/pid.cpp` - `pidSetGains()` now sets real struct
  fields (no illegal macro assignment). Gains kept as defaults Kp 5 / Ki 0.1 /
  Kd 30 (starting point, not tuned).
- `firmware/mega-controller/safety.cpp` - sensor-fault check added and
  called every cycle; cold-extrusion uses the relative window.
- `firmware/mega-controller/state_machine.cpp` - motor window now relative
  (`temperature >= setpoint - MOTOR_WINDOW_C`).

## Safety function table (called from where, and test status)

Per the owner's request: each safety function | file and function | called
from where | test (or "no test").

| Safety function | File / function | Called from | Test |
|---|---|---|---|
| Boot state (heater OFF, motor stopped, IDLE) | mega-controller.ino `setup()` | setup(), called once at boot | no test |
| Sensor fault (ADC near rails, implausible temp, rate-of-change, stuck at high duty) | safety.cpp `safetySensorFaultCheck()` | stepControl(), every control cycle | no test |
| Soft over-temperature kill (hysteresis) | safety.cpp `safetySoftOvertemp()` | stepControl(), every cycle | no test |
| LATCHED hard over-temperature | safety.cpp `checkOvertemp()` | stepControl(), every cycle | no test |
| Heater-no-rise | safety.cpp `checkNoRise()` | stepControl(), every cycle | no test |
| Thermal runaway | safety.cpp `checkRunaway()` | stepControl(), every cycle | no test |
| Cold-extrusion interlock (relative window) | safety.cpp `safetyMotorAllowed()` / state_machine.cpp | stepControl() + stateMachineStep() | no test |
| Watchdog (WDT_ENABLE feed) | watchdog.cpp `wdtStart()`/`wdtFeed()` | setup(); loop() | no test |
| Link-loss policy (REMOTE_CONTROLLED) | state_machine.cpp `linkLostActive()` | never called - no RX parser feeds it (COMPILE-REPORT M5) | no test |

## Fixed safety invariants

- `heaterOff()` drives BOTH EN pins LOW and BOTH PWM outputs to 0 (heater.cpp).
- If loop() stops with WDT_ENABLE=1, the WDT resets the MCU (hardware
  protection). With WDT_ENABLE=0 (default), the only reset path is the
  boot-rule (heater OFF, motor stopped, IDLE, state IDLE) plus a hardware
  watchdog reset. Documented: the firmware itself never leaves the heater
  drive uncontrolled; a welded MOSFET or fused heater driver is out of
  scope (see docs/safety-analysis.md).
- The safety layer is the single source of truth: the state machine and any
  command path cannot bypass it. `safetyHealthy()` gates the state machine
  step.

## Control path

- Fixed-rate loop with correct elapsed-time dt (no division by zero; guard
  `dt <= 0.0f` -> 0.001f). No `delay()` in the control path, no blocking
  `Serial.print` (debug rate-limited and dropped via
  `Serial.availableForWrite()`).

## Toolchain and compile status

Toolchain found in `C:\Users\Anouer PC\AppData\Local\Arduino15` (the
real Arduino15 home, NOT `C:\Users\Anouer PC\Documents\Arduino15` which is
empty):

- Arduino AVR core `arduino/hardware/avr/1.8.8` present, with core, bootloader,
  libraries and variants.
- BUT the build tools inside
  `.../arduino/tools/avr-gcc/7.3.0-.../avr/bin` and
  `.../avrdude/8.0.0-.../bin` are **Windows PE32 (.exe) binaries** (cross
  compiled for i686-w64-mingw32), not Linux x86-64. They cannot execute on
  this Linux host.
- ESP32 platform `esp32/hardware/esp32/3.3.10` present (core, boards, libs,
  partitions), BUT the toolchain
  (`xtensa-esp-elf-gcc`/`ld`/`objcopy`/`esptool_py`) is **not present** on
  this Linux host. The tools present
  (`bin_signing.exe`, `flasher.exe`, `gen_esp32part.exe`, `espota.exe`,
  `gen_crt_bundle.py`, ...) are **Windows .exe binaries**. The
  xtensa-esp-elf-gcc toolchain needed to actually compile is NOT installed.

`arduino-cli` found in `/tmp/arduino-cli` is a dynamically-linked
x86-64 ELF with no glibc runtime available here, so it also cannot execute
(Exec format error).

**Result: NOT COMPILED.** Neither target could compile. Report with
install commands:

Install the Arduino AVR toolchain and libraries:
```bat
REM Windows (Arduino IDE Boards Manager: Arduino AVR Boards >= 1.8.8)
:: Or, for headless: install the AVR toolchain for Linux via brew/apt,
:: then point arduino-cli at it (arduino-cli core install arduino:avr)
```
Install the ESP32 platform:
```bat
arduino-cli core install esp32:esp32
```
Note: the ESP32 xtensa toolchain is Windows-only; the owner must install
Arduino IDE + ESP32 boards with the xtensa-esp-elf-gcc/ld/objcopy +
esptool_py Windows binaries (Tools > Boards > Board Manager, or arduino-cli
with the Windows-compatible `arduino-cli` and Espressif tools), then compile
on Windows or a machine with the ESP32 toolchain.

## Host tests

Host tests (CRC16 vectors, frame parser, PID with dt=0, thermistor
open/short, fault latching, cold-extrusion interlock, command dedupe,
"FAULT refuses START") were written for a C++ host compiler. `g++` is NOT
installed, so **host tests: NOT RUN**. Do not fake results.

## Pending TODO(anouer) markers (unchanged - hardware confirmation required)

- Series resistor, thermistor type, divider topology (thermistor.c).
- MOTOR_MIN_TEMP_C / MOTOR_WINDOW_C default 15 (process tests).
- Target temperature and OVERTEMP_FAULT_C (process tests).
- Heater resistance/power (heater.c).
- Hardover throat (unknown / possibly PTFE).

## Manual steps the owner must do before the first power-on

1. On the target machine, install the Arduino AVR and ESP32 boards via
   Arduino IDE Boards Manager or arduino-cli, then compile both sketches.
2. Wire Mega Serial1 TX1 (pin 18) -> ESP32 UART2 RX (GPIO16) and
   Mega Serial1 RX1 (pin 19) <- ESP32 UART2 TX (GPIO17), 115200 8N1,
   shared GND. Do NOT connect the ESP32 USB and the Mega 5 V to the same
   node.
3. Create `firmware/esp32-gateway/secrets.h` with Wi-Fi/MQTT credentials.
4. Verify the pin map against the schematic (confirm 100% on the machine).
5. Run bench tests 0-7 before any power-on of the heater.

## Session: compile-error fixes (root causes 1-7) + one safety bug

Input: `compile-out.txt` (repo root) = real avr-gcc 7.3 output from the
owner's Windows PC (`arduino-cli compile --fqbn arduino:avr:mega
firmware\mega-controller`, AVR core 1.8.8), 201 errors.

- All SEVEN claimed root causes verified TRUE (none false); fixed in one
  commit each (see the git log block above). Details and the per-file
  static review: `firmware/docs/COMPILE-REPORT.md`.
- Safety bug fixed: pidCompute no longer substitutes the setpoint for an
  invalid temperature; out-of-range/NaN -> duty 0, integrator not advanced,
  SENSOR_FAULT latched by safetySensorFaultCheck on the same cycle, and
  controlHeater forces duty 0 while a SENSOR/OVERTEMP fault is latched.
  Repo-wide search found no other faked temperature and no other heater
  actuation call site.
- mega-controller.ino rewritten: file-scope control state, setup() boots
  heater OFF / motor stopped / IDLE, loop() fixed-rate by unsigned millis()
  math, wdtFeed only after a control step, T/H frames 1 Hz and
  never-blocking, no delay(), no blocking Serial.print, no direct faultSet.
- Static review completed for every mega-controller .cpp and header AND for
  esp32-gateway (identifier/declared-header check, header self-containment,
  decl==def, STRINGIFY, secrets.h, library names + install commands, no
  AVR-only code). Findings: mega M1-M6, gateway G1-G10 in COMPILE-REPORT.
- esp32-gateway code was NOT modified this session (scope: mega-controller
  only). Six compile blockers (G1-G6) are expected on the installed ESP32
  core 3.3.11 - owner must fix before the first gateway build.
- ASCII sweep: em-dash and approx-glyph bytes removed from
  SESSION-STATUS.md and tuning-guide.md; all firmware sources and docs are
  ASCII-only now (verified with LC_ALL=C grep).

**Result: NOT COMPILED BY THIS AGENT; owner recompiles with arduino-cli on
Windows.** Host tests: NOT RUN (no host compiler). Attempts-rule log: no
problem exceeded 3 attempts this session (the read-files/writes tool being
unreliable was worked around with shell redirection + read-back on the
first try; note for future sessions: the read tool returns STALE cached
file content in this environment - always verify with `cat`/`git diff`).
