# Compile Report - firmware/mega-controller and firmware/esp32-gateway

**NOT COMPILED BY THIS AGENT; owner recompiles with arduino-cli on Windows.**

This report is a STATIC REVIEW: every identifier used by every translation
unit was checked against an included header, every header was checked for
self-containment (`#pragma once` + its own includes), and every declaration
was compared with its definition (return type, parameters, linkage). It is
not a substitute for a build.

## Toolchain status (this agent's environment)

- `compile-out.txt` in the repository root is REAL avr-gcc 7.3 output from
  the owner's Windows PC:
  `arduino-cli compile --fqbn arduino:avr:mega firmware\mega-controller`
  (Arduino AVR core 1.8.8). It is the authoritative error list for this
  session: 201 errors.
- The Arduino15 toolchain on this machine
  (`C:\Users\Anouer PC\AppData\Local\Arduino15`) contains only Windows
  PE32 .exe binaries (avr-gcc, avrdude, ESP32 tools) and no runnable
  compiler for this environment; `/tmp/arduino-cli` is an ELF that cannot
  execute here (Exec format error). The agent therefore CANNOT compile.
- After the fixes below: static review only (per file, below).

## Root causes from compile-out.txt - verdicts

All seven claimed root causes were verified TRUE against the code (none
was false):

| # | Claim | Verdict | Evidence in compile-out.txt / code |
|---|---|---|---|
| 1 | pid.h forward-declares `typedef struct Pid Pid;` vs pid.cpp `} Pid;` | TRUE | `pid.cpp:77: conflicting declaration 'typedef struct Pid Pid'` + ~160 incomplete-type errors |
| 2 | TEMP_MIN_VALID / TEMP_MAX_VALID used but undefined in config.h | TRUE | `state_machine.cpp:103`, `safety.cpp:66/163` "TEMP_MIN_VALID was not declared"; pid.cpp used them too |
| 3 | Headers missing `<stdint.h>`; telemetry.cpp missing `<stdio.h>` | TRUE (partly already fixed on disk) | `telemetry.h:28 'int32_t' has not been declared`, `thermistor.h:17 'uint16_t' was not declared`, `telemetry.cpp:48 'snprintf' was not declared` |
| 4 | safety.h `int safetyFaultCode()` vs safety.cpp `static inline FaultCode ...`; state_machine.cpp uses safetyFaultActive without safety.h; .ino uses faultSet/FAULT_OVERTEMP | TRUE | `safety.cpp:210 ambiguating new declaration`, `state_machine.cpp:108 safetyFaultActive was not declared`, `.ino:96 FAULT_OVERTEMP was not declared` |
| 5 | thermistor.cpp calls nonexistent functions; thermistorToCelsius unusable as function | TRUE | `thermistor.cpp:42/43` undeclared functions; `thermistor.cpp:53 'thermistorToCelsius' cannot be used as a function` (cascade of the broken header decl) |
| 6 | mega-controller.ino incoherent (missing state, helpers, enums) | TRUE | .ino errors at 96,117,131,136,157,192,208,215,218,220,222,223,226 |
| 7 | pid.cpp fake temperature (identical ternary branches) holds the heater | TRUE (safety bug) | pid.cpp:152-153 in compile-out and in the source before the fix |

## Fixes - one commit per root cause

```text
b26b7d9 fix(firmware): define TEMP_MIN_VALID/TEMP_MAX_VALID in config.h (root cause 2)
0f538f6 fix(firmware): define struct Pid completely in pid.h (root cause 1)
3c0ea53 fix(firmware): add stdint.h/stdio.h to AVR headers (root cause 3)
0399e6a fix(firmware): implement beta equation in thermistorToCelsius (root cause 5)
a2dec1f fix(firmware): reconcile safety.h/safety.cpp and state_machine linkage (root cause 4)
36e2463 fix(firmware): rewrite mega-controller.ino as a coherent entry point (root cause 6)
056d0b7 fix(firmware): invalid sensor forces PID duty to 0 instead of faking it (root cause 7)
```

## Static review: firmware/mega-controller

### Headers - self-containment

| Header | `#pragma once` | Own includes for types used | "UNTESTED on hardware" note | Verdict |
|---|---|---|---|---|
| config.h | yes | `<Arduino.h>` | yes | OK |
| heater.h | yes | none needed (int/void only) | yes | OK |
| pid.h | yes | `<stdint.h>` (added, root cause 1/3) | yes | OK |
| protocol.h | yes | `<stdint.h>` (added, root cause 3) | yes | OK |
| safety.h | yes | `<stdint.h>` (added, root cause 4) | yes | OK |
| state_machine.h | yes | `<stdint.h>` (already present) | yes | OK |
| stepper.h | yes | `<stdint.h>` (added, root cause 3) | yes | OK |
| telemetry.h | yes | `<stdint.h>` (added, root cause 3) | yes | OK |
| thermistor.h | yes | `<stdint.h>` (added, root cause 3) | yes | OK |
| watchdog.h | yes | none needed | yes | OK |

Identical-value macro redefinitions are legal C++ (GCC is silent when the
definitions are effectively the same); verified identical across headers:
`PROTOCOL_VERSION 1` and `MAX_FRAME_BYTES 96` (config.h + protocol.h),
`RX_RING_SIZE 128` (config.h + protocol.cpp),
`OPERATION_MODE_LOCAL_AUTONOMOUS 0` / `OPERATION_MODE_REMOTE_CONTROLLED 1`
(pid.h + state_machine.h).

### heater.cpp
- Includes: `config.h`, `heater.h`, `<Arduino.h>`.
- Defined here (declared in heater.h, exact match): `setHeaterPower(int)`,
  `heaterOff(void)` - both non-static, header has C-linkage guards.
- External symbols: `R_EN/L_EN/LPWM/RPWM` -> config.h;
  `digitalWrite/analogWrite/HIGH/LOW` -> Arduino.h.
- Verdict: OK.

### pid.cpp
- Includes: `config.h`, `pid.h`, `<math.h>`.
- Defined here (declared in pid.h, exact match, non-static):
  `pidInit(Pid*,float,int8_t)`, `pidSetTarget(Pid*,float)`,
  `pidSetGains(Pid*,float,float,float)`, `pidResetIntegrator(Pid*,float)`,
  `pidCompute(Pid*,float,uint32_t)` (no longer `static inline`).
- `struct Pid` complete in pid.h; pid.cpp holds no struct/typedef (root cause 1).
- External symbols: `MAX_HEATER_DUTY`, `TEMP_MIN_VALID`, `TEMP_MAX_VALID`
  -> config.h; `OPERATION_MODE_*` -> pid.h; `fabsf` -> math.h.
- File-local statics: `clampf`, `pidRampSetpoint`, `pidComputeIntegral`
  (defined but unused - `static inline`, no diagnostic),
  `pidComputeDerivative`.
- Verdict: OK.

### protocol.cpp
- Includes: `config.h`, `protocol.h`, `<Arduino.h>`.
- Defined here (declared in protocol.h, exact match):
  `protocolBuildTelemetry(...)`, `protocolBuildHeartbeat(...)`.
  `protocolReadLine(char*,int)` is defined with external linkage but is not
  declared in protocol.h (nothing calls it; legal, no diagnostic).
- External symbols: `Serial1` -> Arduino.h; `ISR` -> avr/interrupt.h via
  Arduino.h; `snprintf/strlen/size_t` -> stdio.h reached through
  Arduino.h -> HardwareSerial.h -> Print.h (Print.h includes <stdio.h>,
  verified in core 1.8.8); `memmove/memcpy` -> string.h via Arduino.h;
  `CRC16_INIT/CRC16_XOR_OUT/RX_RING_SIZE` -> config.h;
  `PROTOCOL_VERSION/MAX_FRAME_BYTES` -> protocol.h.
- Verdict: compiles clean in compile-out.txt (no protocol.cpp errors).
  UNRESOLVED finding M1 below (not a compile error).

### safety.cpp
- Includes: `config.h`, `safety.h`, `<Arduino.h>`, `<avr/wdt.h>`.
- Defined here, declared in safety.h with EXACTLY matching signatures and
  non-static linkage (root cause 4): `safetyInit`, `safetyFaultActive`,
  `safetyFaultCode` (returns `FaultCode`), `safetySafeForRun`,
  `safetyMotorAllowed`, `safetySoftOvertemp`, `checkOvertemp`,
  `checkRunaway`, `checkNoRise`, `safetySensorFaultCheck`.
- `FaultCode` enum (FAULT_NONE=0, FAULT_SENSOR=1 ... FAULT_COUNT=7) lives in
  safety.h; `faultSet`/`faultClear` are file-local `static` with the FaultCode
  parameter and are intentionally NOT in the header (no other module can flip
  a latch).
- External symbols: `millis` -> Arduino.h; `isnan/isinf/fabsf` -> math.h via
  Arduino.h; `wdt_disable` -> avr/wdt.h; TEMP_*/OVERTEMP_FAULT_C/
  HEATER_NO_RISE_HOLD_C/RUNAWAY_*/MOTOR_WINDOW_C/SOFT_MARGIN_C/
  NO_RISE_*/MIN_RISE_C_PER_S -> config.h.
- Verdict: OK.

### state_machine.cpp
- Includes: `config.h`, `state_machine.h`, `safety.h` (added, root cause 4),
  `<Arduino.h>`.
- Defined here, declared in state_machine.h with exact match, non-static:
  `stateMachineSetOperationMode(uint8_t)`, `stateMachineOperationMode(void)`,
  `stateMachineStep(float,bool,bool,uint32_t)`, `stateMachineTargetC(void)`,
  `stateMachineGetState(void)` (returns `uint8_t`, matches header),
  `linkLostActive(void)`, `sensorValid(float)`, `safetyHealthy(void)`
  (no longer `static inline` - the .ino calls both).
- `MachineState` enum (SM_IDLE..SM_COUNT) now lives in state_machine.h;
  the local copy was removed (root cause 4/6).
- `linkLostStart/linkLostUpdate/linkLostOn/linkLostOff` are defined with
  external linkage but are not declared in any header (nothing calls them;
  legal, no diagnostic) - see finding M5.
- `canTransitionFrom` is `static inline` and unused (no diagnostic).
- External symbols: `safetyFaultActive` -> safety.h (include added);
  `millis` -> Arduino.h; LINK_TIMEOUT_S/DEFAULT_TARGET_C/OVERTEMP_FAULT_C/
  HEATER_HIGH_ALARM_C/MOTOR_WINDOW_C -> config.h.
- Verdict: OK.

### telemetry.cpp
- Includes: `telemetry.h`, `<stdint.h>`, `<stdio.h>` (root cause 3; the
  compiled version had `<cstring>`-style includes and no stdio, which broke
  `snprintf` at telemetry.cpp:48).
- Defined here (declared in telemetry.h, exact match): `telemetryToJson`.
- External symbols: `snprintf/size_t` -> stdio.h; `int32_t/uint8_t/...` ->
  telemetry.h/stdint.h. No Arduino dependency (pure C).
- Note: no caller in this firmware (the ESP32 converts frames to JSON);
  the function compiles in and is removed by the linker's section GC.
- Verdict: OK.

### thermistor.cpp
- Includes: `thermistor.h`, `config.h`, `<Arduino.h>`, `<math.h>` (for logf).
- Defined here (declared in thermistor.h, exact match): `thermistorRead(void)`,
  `thermistorToCelsius(uint16_t)`, `readSensor(void)`.
- The beta equation is implemented in `thermistorToCelsius` only (root
  cause 5); the calls to nonexistent `thermistorResistanceFromAdc()` /
  `thermistorTemperature()` are gone. Constants match the v1 sketch
  (vcc 5.0, adcMax 1023, Rs 100k, R0 100k @ 25 C, B 3950) and the v1
  divider topology (thermistor to VCC, series resistor to GND).
- External symbols: `analogRead` -> Arduino.h; `logf` -> math.h;
  THERMISTOR_PIN/THERMISTOR_OVERSAMPLE/ADC_MIN_VALID/ADC_MAX_VALID ->
  config.h. `gatherAdcValues` is file-local static.
- Verdict: OK.

### stepper.cpp
- Includes: `config.h`, `stepper.h`, `<Arduino.h>`.
- Defined here (declared in stepper.h, exact match): `stepperInit`,
  `stepperStart`, `stepperStop`, `stepperSetMaxSpeed`,
  `stepperSetAcceleration`, `stepperSetMicrostepping(int)`,
  `stepperSetDirection(int8_t)`, `stepperStepsPerSec`.
- `setMicrostepping(int)` (no prefix) is an external helper not declared in
  the header (legal); `stepperSetSpeed` is `static` and never called
  (unused-static warning is hidden by default) - see finding M2.
- External symbols: `TCCR3A/TCCR3B/TIMSK3/WGM32/CS32/OCIE3A` (or Timer5
  equivalents) -> avr/io.h via Arduino.h; `millis/digitalWrite/pinMode` ->
  Arduino.h; STEP/DIR/SLEEP/MS pins, STEPTIMER_T3/T5, MAX_STEPS_PER_SEC,
  STEP_ACCEL_RATE -> config.h.
- Verdict: compiles clean in compile-out.txt. UNRESOLVED finding M2 below
  (hardware hazard, not a compile error).

### watchdog.cpp
- Includes: `config.h`, `watchdog.h`, `<Arduino.h>`, `<avr/wdt.h>`.
- Defined here (declared in watchdog.h, exact match): `wdtStart`,
  `wdtFeed`.
- All wdt calls are inside `#if WDT_ENABLE`; WDT_ENABLE=0 excludes them
  from compilation. See finding M4 if the owner enables it.
- Verdict: OK.

### mega-controller.ino (root cause 6, rewritten)
- Includes: `<Arduino.h>`, `<stdarg.h>`, `<stdio.h>`, config.h, thermistor.h,
  safety.h, state_machine.h, pid.h, heater.h, stepper.h, protocol.h,
  telemetry.h, watchdog.h.
- File-scope state (all defined): `operationMode`, `pid` (Pid, complete type
  from pid.h), `temperature`, `previousTemperature`, `heaterDutyLast`,
  `sensorFaultCounter`, `controlLoopMs`, `previousControlMs`, `uptimeMs`,
  `txSeq`, `tFrameLastMs`, `heartbeatLastMs`, `debugLastPrintMs`.
- Static helpers, all defined before first use: `debugPrint`,
  `controlHeater`, `controlMotor`, `stepControl`, `sendTFrame`,
  `sendHeartbeat`; plus `setup()` and `loop()` (one each).
- External symbols by declaring header:
  - thermistor.h: `readSensor`
  - safety.h: `safetyInit`, `safetySensorFaultCheck`, `safetySoftOvertemp`,
    `checkOvertemp`, `checkRunaway`, `checkNoRise`, `safetyFaultCode`,
    `FaultCode`, `FAULT_SENSOR`, `FAULT_OVERTEMP`
  - state_machine.h: `stateMachineSetOperationMode`, `stateMachineTargetC`,
    `stateMachineGetState`, `stateMachineStep`, `safetyHealthy`, `SM_RUNNING`,
    `OPERATION_MODE_LOCAL_AUTONOMOUS`
  - pid.h: `Pid`, `pidInit`, `pidCompute`
  - heater.h: `setHeaterPower`, `heaterOff`
  - stepper.h: `stepperInit`, `stepperStop`, `stepperStart`,
    `stepperSetMicrostepping`, `stepperSetMaxSpeed`, `stepperStepsPerSec`
  - protocol.h: `protocolBuildTelemetry`, `protocolBuildHeartbeat`,
    `MAX_FRAME_BYTES`
  - watchdog.h: `wdtStart`, `wdtFeed`
  - config.h: pin macros (DIR/STEP/SLEEP_RESET/MS1-3/R_EN/L_EN/LPWM/RPWM/
    THERMISTOR_PIN), `CTRL_LOOP_MS`, `DEBUG_RATE_MS`, `SERIAL_DEBUG_CHUNK`,
    `SIM_SENSOR`, `WDT_ENABLE`, `MAX_HEATER_DUTY`, `MOTOR_WINDOW_C`,
    `OVERTEMP_FAULT_C`
  - Arduino.h: `millis`, `Serial`, `Serial1`, `pinMode`, `min`;
    stdarg.h: `va_list/va_start/va_end`; stdio.h: `vsnprintf`, `size_t`.
  - telemetry.h: `telemetryToJson` is declared by an included header but
    not called (harmless).
- Verified ABSENT (were the root-cause 6 errors): `faultSet`,
  `FAULT_OVERTEMP` used as a call, `updateLinkPolicy`, `SM_*` from other
  modules, `currentMachineState`, `delay()`.
- Heaters: the .ino never calls `faultSet` (safety.cpp owns all latches);
  `controlHeater` returns the applied duty, so `heaterDutyLast` now tracks
  the real output (the old by-value parameter kept it at 0 forever).
- Verdict: OK (not compiled by this agent).

### UNRESOLVED findings, mega-controller (compile-clean but wrong)

- **M1 (RX path dead):** protocol.cpp uses `ISR(SERIAL1_RX_INTERRUPT)`.
  That vector name does not exist in AVR core 1.8.8 (verified by searching
  the installed core), so the handler is never invoked: the custom RX ring
  stays empty and `protocolReadLine()` always returns 0. It COMPILES (the
  ISR macro just declares a function with that name) but no command ever
  arrives. Fixing it is functional work (out of scope this session).
- **M2 (stepper rate uncontrolled - hardware hazard):** stepper.cpp never
  writes `OCR3A/OCR5A`; `stepperSetSpeed()` is defined but never called and
  does not touch the compare register anyway. If `stepperStart()` runs with
  OCR3A = 0 (reset value), Timer3 CTC matches every tick (prescaler 256) and
  the ISR toggles STEP at about 31 kHz - far above `MAX_STEPS_PER_SEC`
  2500. NOT a compile error and NOT changed here; **the owner must set the
  OCR compare value before the first powered stepper test.**
- **M3 (PID derivative):** `p->lastError` is only written in `pidInit`, so
  the derivative term behaves as `error/dt` (filtered), not delta-error/dt.
  Control-quality issue only - it cannot hold the heater after a fault
  (fault paths force duty 0 before this term matters). Left unchanged.
- **M4 (WDT timeout value):** with `WDT_ENABLE 1`, `wdt_enable(WDT_TIMEOUT_S)`
  passes 8 where avr-libc expects a `WDTO_*` constant; 8 == WDTO_4S (4 s,
  not the documented 8 s). Compiles; only relevant if the owner enables it.
- **M5 (link-loss not wired):** `linkLostOn/linkLostUpdate` are never called
  (there is no incoming-frame parser), so `linkLostActive()` always returns
  false. Documented in the .ino header comment; safety never depends on it.
- **M6 (deadband cosmetics):** in `pidCompute`, inside the deadband the
  local `output = 0.0f` is immediately overwritten by
  `p->output = p->dutyTarget` (hold-previous behaviour). Matches the
  documented intent ("do not change the output inside the deadband") but the
  dead assignment is misleading; left unchanged (no behaviour change in a
  compile-fix session).

## Static review: firmware/esp32-gateway

**NOT COMPILED BY THIS AGENT; owner recompiles with arduino-cli on
Windows.** The installed ESP32 platform here is 3.3.11 (Arduino core 3.x /
ESP-IDF 5.x); headers below were checked against the files on disk.

### Includes and where each identifier comes from

`esp32-gateway.ino` includes: `<Arduino.h>`, `<WiFi.h>`,
`<AsyncMqttClient.h>`, `<esp_task_wdt.h>`, `<time.h>`, `<string.h>`,
`"config.h"`, `"secrets.example.h"`.

| Identifiers | Declared by | Status |
|---|---|---|
| `Serial/Serial2/SERIAL_8N1/micros/IRAM_ATTR/String/delay` | Arduino.h (ESP32 core 3.3.11) | OK |
| `min(...)` | expected from Arduino.h | **BROKEN - see G2** |
| `WiFi/WL_CONNECTED` | WiFi.h (bundled core library `WiFi`) | OK |
| `AsyncMqttClient`, `AsyncMqttClientDisconnectReason` | AsyncMqttClient.h | **NOT INSTALLED - see G3**; callback shapes wrong - see G4/G5 |
| `esp_task_wdt_init/add/reset` | esp_task_wdt.h (bundled, `esp_system/include` is on the include path) | `add`/`reset` OK; `init` call wrong - see G1 |
| `time/localtime_r/mktime/setenv/tzset` | time.h (+ stdlib via Arduino.h) | OK |
| `strtok_r/strchr/strcmp/strlcpy/atof/atol/memset/memcpy/strlen` | string.h / stdlib.h via Arduino.h | OK |
| `snprintf` | stdio.h via Arduino.h | OK |
| `WIFI_SSID/WIFI_PASSWORD/MQTT_BROKER_HOST/MQTT_BROKER_PORT/MACHINE_IDENTIFIER` | secrets.h, pulled in by config.h | see G7 |
| `UART_*`, `CMD_ID_LEN`, `MAX_PAYLOAD_LEN`, `MQTT_PREFIX`, `MQTT_QOS`, `WILL_PAYLOAD`, `STRINGIFY` | config.h | see G8/G9 |
| AVR-only code (`avr/*`, PROGMEM-only APIs, `EEPROM.h` AVR) | none present | PASS - no AVR-only code |

### Compile-blocking findings (verified against the installed platform)

- **G1 - `esp_task_wdt_init(10, true)` (line 360) does not match IDF5.**
  Installed header declares
  `esp_err_t esp_task_wdt_init(const esp_task_wdt_config_t *config);`
  with `struct { uint32_t timeout_ms; uint32_t idle_core_mask; bool trigger_panic; }`
  (verified in `esp32-libs/3.3.11/include/esp_system/include/esp_task_wdt.h`).
  Compile error on core 3.x. Correct shape:
  `esp_task_wdt_config_t cfg = {10000, 0, true}; esp_task_wdt_init(&cfg);`
- **G2 - `min(backoff * 2, 8)` (line 207) is not declared on core 3.x.**
  The ESP32 core 3.3.11 provides `_min(...)` only (verified: no
  `#define min(` anywhere in `cores/esp32`); `min` was removed in the 3.x
  series. Compile error. Use `_min(...)` or `std::min<int>(...)`.
- **G3 - `<AsyncMqttClient.h>` is not installed and is NOT bundled.**
  Verified: absent from `packages/esp32/hardware/esp32/3.3.11/libraries/`
  and from `Arduino15/libraries/`. The header comment ("the AsyncMqtt
  client is the Espressif core's") is wrong for this platform. Install:
  ```bat
  arduino-cli lib install "Async TCP"
  arduino-cli lib install "AsyncMqttClient"
  ```
  ("Async TCP" by Me-No-Dev is the ESP32 transport dependency;
  "AsyncMqttClient" by Mathieu Carbou is the MQTT client.)
- **G4 - `onMessage(onMqttMessage)` callback shape is wrong.**
  AsyncMqttClient expects `void(char *topic, char *payload,
  AsyncMqttClientMessageProperties properties, size_t len, size_t index,
  size_t total)`; the sketch defines `void(const AsyncMqttMessage *)` -
  `AsyncMqttMessage` does not exist in that library. Compile error at the
  registration in setup().
- **G5 - `onPublish(onMqttPublish)` callback shape is wrong.**
  AsyncMqttClient's publish callback is `void(uint16_t packetId)` only;
  the sketch passes `void(uint32_t, const char *, const void *, size_t)`.
  Compile error at the registration. Note also that `onPublish` reports
  OUTGOING publish confirmations; incoming payloads never arrive there.
- **G6 - `setClientId(MQTT_PREFIX "-gateway-" + String(micros()))`
  (line 381):** the expression yields `String`, but `setClientId` takes
  `const char *`; Arduino `String` has no implicit conversion - compile
  error. Also note `setClientId` keeps the pointer: the buffer must outlive
  the call (keep a file-scope `String`, pass `.c_str()`).

### Non-blocking / correctness findings (compile, but broken)

- **G7 - secrets double include:** config.h already does
  `#include "secrets.h"` (git-ignored); the .ino additionally includes
  `secrets.example.h` (line 54). If `secrets.h` is missing the build fails
  outright at config.h; if it exists with real values, GCC only WARNS on
  redefinition (GCC manual: "issues a warning and changes the macro to use
  the new definition") and the example's EMPTY values silently override the
  real credentials -> `WiFi.begin("","")` blocks in setup() until the 10 s
  watchdog reboots. Line 54 must be removed.
- **G8 - `UART_RING_SIZE` defined twice with different values**
  (config.h 128, .ino line 59 256): redefinition warning; the .ino value
  wins consistently for `uartRing[256]` and the uint8_t index mask. Unify
  by deleting one definition.
- **G9 - `STRINGIFY(x) x` is not a stringifier.**
  `MQTT_DEFAULT_MACHINE "3awedlou-" STRINGIFY(DEFAULT_MACHINE_ID)` expands
  to `"3awedlou-" 1` (invalid token pasting into a string concat). Latent
  only because the macro is unused today. Proper form:
  `#define S1(x) #x` / `#define STRINGIFY(x) S1(x)`.
- **G10 - the command/telemetry path is not functional** (observations,
  out of scope): `uartRxIrq()` is never registered, so the RX ring stays
  empty and `handleCommandAck()` never runs; `onMqttConnect` never
  subscribes to `.../commands`; `onMqttMessage` is a no-op; `sendTelemetry`
  is an explicit placeholder; the strtok parser only splits on whitespace,
  so compact JSON without spaces would not tokenize; `setup()` blocks in
  `while (WiFi.status() != WL_CONNECTED) delay(100);` despite the
  "non-blocking" header claim.

### Gateway verdict

NOT COMPILED BY THIS AGENT; owner recompiles with arduino-cli on Windows.
Expect at least findings G1-G6 to fail the build on the installed ESP32
core 3.3.11 until they are fixed (they were left untouched: this session
was scoped to firmware/mega-controller compile errors plus one safety bug).

## Verdict

- firmware/mega-controller: all 7 root causes from compile-out.txt fixed and
  committed (one commit per root cause); static review passes as written
  above; findings M1-M6 remain open by scope. **NOT COMPILED BY THIS AGENT;
  owner recompiles with arduino-cli on Windows.**
- firmware/esp32-gateway: static review passes for plain identifier/include
  hygiene but finds six compile blockers (G1-G6) plus G7-G10 on the
  installed ESP32 core 3.3.11. **NOT COMPILED BY THIS AGENT; owner
  recompiles with arduino-cli on Windows.**

Commands for the owner (Windows):

```bat
arduino-cli compile --fqbn arduino:avr:mega firmware\mega-controller
arduino-cli lib install "Async TCP"
arduino-cli lib install "AsyncMqttClient"
arduino-cli compile --fqbn esp32:esp32:esp32 firmware\esp32-gateway
```

## Manual steps before the first power-on

1. Compile both sketches on Windows (commands above); this report must be
   updated from `NOT COMPILED` to the real result there.
2. Fix findings G1-G7 in firmware/esp32-gateway before expecting a gateway
   build; create `firmware/esp32-gateway/secrets.h` from
   `secrets.example.h` (git-ignored).
3. Before the first POWERED stepper test, set the stepper timer compare
   value (finding M2) - the current code never writes OCR3A.
4. Wire: Mega Serial1 TX1 (pin 18) -> ESP32 UART2 RX (GPIO16); Mega Serial1
   RX1 (pin 19) <- ESP32 UART2 TX (GPIO17); 115200 8N1; shared GND. Do NOT
   connect the ESP32 USB and the Mega 5 V to the same node at once.
5. Run bench tests 0-7 (docs/bench-test-plan.md) before any power-on of the
   heater.

## Safety status

Heater near 245 C: UNTESTED on hardware. No hardware was touched or powered
in this session. All headers and docs say "UNTESTED on hardware" until the
owner confirms otherwise. Host tests: NOT RUN (no host compiler in this
environment). CRC16 vectors and the frame builders were NOT executed.
