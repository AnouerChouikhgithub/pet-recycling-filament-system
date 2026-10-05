# Compile Report - firmware/mega-controller and firmware/esp32-gateway

Session date: 2026-10-05.  THIS SESSION COMPILED BOTH TARGETS for real.

## Toolchain (this session, verified)

- Host: the owner's Windows PC (MINGW64/bash, arduino-cli on PATH).
- arduino-cli 1.5.1; `arduino:avr` 1.8.8; `esp32:esp32` 3.3.11
  (Arduino-ESP32 3.x / ESP-IDF 5.x).  AsyncMqttClient 0.9.0 and
  Async TCP 3.5.0 installed via `arduino-cli lib install`.

## Compile commands and results (real output)

```bat
arduino-cli compile --fqbn arduino:avr:mega firmware\mega-controller
arduino-cli compile --fqbn esp32:esp32:esp32 firmware\esp32-gateway
```

| Target | Errors | Warnings | Notes |
|---|---|---|---|
| mega-controller | **0** | **0** (`--warnings more`) | 17068 bytes flash (6%), 1100 B RAM (13%) |
| esp32-gateway | **0** | 1 own + 1 library | 447106 bytes (34%), 33080 B RAM (10%) |
| mega-controller (TEST_MODE=1) | 0 | 0 | 15752 bytes, 1313 B RAM |
| esp32-gateway (TEST_MODE=1) | 0 | 0 own | 448142 bytes, 33120 B RAM |

Warning classification (ESP32):

1. `#warning "secrets.h missing: building in DEGRADED mode"` - INTENTIONAL
   (expected while secrets.h does not exist on this machine; disappears
   once the owner creates it).
2. `AsyncClient::close(bool) is deprecated` inside AsyncMqttClient.cpp -
   upstream library (0.9.0 vs Async TCP 3.5.0), NOT this project's code,
   no functional impact.

## Blockers fixed this session (verdict per finding)

Previous findings (docs/COMPILE-REPORT.md v1) - all verified and closed:

| ID | Was | Fix |
|---|---|---|
| M1 | `ISR(SERIAL1_RX_INTERRUPT)` compiled but never ran (no such vector; `ISR()` only decorates a named function - verified against avr-libc interrupt.h and the AVR core) | Removed the custom ISR.  Standard core Serial1 RX + poll-based byte-wise frame state machine in protocol.cpp (`protocolPoll`), called from loop().  Counters: frames/badCrc/framing/oversize. |
| M2 | Stepper OCR never written; `stepperSetSpeed` never called; Timer3 CTC @ OCR=0 => ~31 kHz hazard | OCR derived from `F_CPU/(prescaler*rate*2)` (ISR toggles STEP once per match => 2 matches per pulse); clamped to [OCR_MIN_TICKS, OCR_MAX_TICKS] => max 2500 st/s; compare written BEFORE the clock starts; speed 0 / below MIN_STEPS_PER_SEC stops the clock; `stepperSetSpeed` is public, called by the command path and the motor controller. |
| M3 | PID derivative-from-error quirk | LEFT AS DOCUMENTED (control quality, not a safety issue; gains are UNTUNED anyway). |
| M4 | `wdt_enable(8)` (magic number) | Symbolic `WDTO_*` selected by `#if WDT_TIMEOUT_S` (1/2/4/8 only, else `#error`); WDT still defaults OFF. |
| M5 | `linkLostActive()` never fed | `linkHeartbeat()` on every valid H frame; remote mode pauses the machine on link loss. |
| M6 | Misleading dead assignment in pidCompute deadband | LEFT (no behaviour change; documented). |
| G1 | `esp_task_wdt_init(10,true)` (IDF4 signature) | IDF5 `esp_task_wdt_config_t{10000ms, idle_mask 0, panic}`; init-or-reconfigure (works whether or not the core already initialised the TWDT). |
| G2 | `min(backoff*2, 8)` undeclared on 3.x | `std::min<int>` (`<algorithm>`). |
| G3 | AsyncMqttClient not installed | Installed 0.9.0 + Async TCP 3.5.0; versions documented in BUILD-AND-TEST.md. |
| G4 | wrong onMessage signature | Real 0.9.0 signature `(char*, char*, properties, len, index, total)` + slice reassembly. |
| G5 | wrong onPublish signature | Real signature `(uint16_t packetId)` (outgoing confirmations only). |
| G6 | `setClientId(String + String)` | Static `clientIdBuf` (efuse-derived), pointer outlives the call. |
| G7 | secrets double include; example values overrode real ones | config.h includes secrets.h when present (`__has_include`), else secrets.example.h; exactly one include; DEGRADED mode when absent. |
| G8 | UART_RING_SIZE defined twice (128 vs 256) | Single definition in config.h (the sketch's copy is gone). |
| G9 | `STRINGIFY` not a stringifier | Macro deleted entirely (not needed). |
| G10 | non-functional RX/MQTT/telemetry/commands; blocking Wi-Fi wait | Full rewrite: UART1/MegaLink poll + CRC check + T/H/A parser; subscribe on CONNACK; telemetry publisher (2 s, fresh-data only); command validation (schema/type/range/expiry) -> C frame -> A-frame correlation -> command_ack event; timestamped non-blocking reconnects (no `while(!connected)`, no delay in loop). |

Additional bugs found and fixed beyond the previous audit:

- `CRC16_INIT` was 0x0000 (CRC-16/XMODEM, not CCITT-FALSE) on BOTH sides
  and the documented test vectors were wrong (`"" -> 0x29B1` etc.).
  Now init 0xFFFF with verified vectors (see docs/uart-protocol.md);
  reference implementation: firmware/tests/crc16-check.ps1.
- Stepper ISR used `__attribute__((signal))` on a plain function name -
  same class of bug as M1 (no vector entry, never fired).  Now
  `ISR(TIMER3_COMPA_vect)` / `ISR(TIMER5_COMPA_vect)`.
- ESP32 T-frame parser read 8 comma-terminated fields but the frame has
  7 after seq (uptime is last with no trailing comma) - fixed.
- Arduino `String` eliminated from the gateway (all static buffers).
- Mega boot default mode is now REMOTE_CONTROLLED: the machine stays
  IDLE (heater OFF, motor stopped) until a valid START - safe bench
  default.  (LOCAL_AUTONOMOUS remains available via DEFAULT_OPERATION_MODE.)
- Heater is OFF in IDLE/COOLING (boot rule + stop semantics); integrator
  is zeroed and lastTime refreshed so re-heating starts without a dt
  spike.
- Thermistor rail guard now uses ADC_RAILS_MARGIN (open/short sensor
  reads as invalid instead of a plausible-looking temperature).

## NOT EXECUTED / NOT VERIFIED

- No hardware was connected, flashed, or powered in this session.
- Upload (`arduino-cli upload`) NOT EXECUTED (no board attached).
- Host-side unit tests NOT RUN beyond the PowerShell CRC vectors
  (no host C++ compiler on this machine).
- Bench behaviour (watchdog reset loops, UART link timing, MQTT broker
  flow) is UNVERIFIED until the owner runs docs/bench-test-plan.md.
