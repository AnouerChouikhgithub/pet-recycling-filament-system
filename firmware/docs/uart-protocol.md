# UART Protocol (ESP32 <-> Mega) - v1, implemented

Status: link VERIFIED on hardware 2026-12-01 (Mega 2560 + ESP32 DevKit,
TEST_MODE 1, heater and stepper power disconnected).  Frames, CRC,
heartbeats, ACKs and link-loss behaviour were observed; see
firmware/docs/SESSION-STATUS.md for the evidence table.

Line-delimited ASCII.  Mega Serial1 (TX1 pin 18 / RX1 pin 19) <-> ESP32
UART1 (GPIO16 RX / GPIO17 TX), 115200 8N1, no flow control.
Physical layer: Mega TX1 -> 1k/2k divider -> GPIO16; GPIO17 -> 330 Ohm
-> Mega RX1; GND shared only.

No dynamic memory on the Mega; integers only on the Mega (no float
parsing).  Floats travel as integers scaled by 10 (0.1 fixed-point).

## Units on this link vs the shared contract

- The link stays in **engine units**: `setMotorSpeed` carries **steps/s**
  (`value10` = steps/s x 10) and the `T` frame reports **steps/s**.
- The shared backend/dashboard contract is **PERCENT** (0-100, 100 % = 2500
  steps/s).  **Only the ESP32 gateway converts** (`motor_speed.h`:
  percent -> steps/s on a `C` frame, steps/s -> percent, rounded and clamped
  0-100, for telemetry).
- A speed of **0 % is rejected**, never silently ignored: the gateway emits
  `command_rejected` (`reason` = `speed_zero_use_stop_or_pause`) plus a
  `command_ack` failure with reason 3, and the Mega independently refuses
  0 steps/s with `NACK_INVALID_VALUE`.  Use `stop` or `pause`.

## Frame

```
$3W,<ver>,<type>,<seq>[,<field>...]*<CRC16-hex>\r\n
```

- ASCII only.  Exactly one frame per line, CRLF (the parsers also accept
  a bare LF).
- `ver` is 1.  Frames with any other version are dropped (and logged on
  the ESP32).
- `seq` is a per-direction counter (Mega counts frames it sends; the
  ESP32 counts C frames).  Sequence gaps are diagnostic only - there is
  no retransmission, nothing is rejected because of a gap.
- Maximum frame size on the wire: 96 bytes including `$`, `*CRC` and
  CRLF (MAX_FRAME_BYTES on both sides).
- Widest frames measured on this build (host test `test_main.cpp` prints
  both numbers and fails if either grows past the limit): **T = 68 bytes**
  (negative temp10, 10-digit uptime, three 3-digit fan percents) and
  **C = 92 bytes** (36-character UUID commandId + `setTargetTemperature` +
  a 10-digit expiresAt).  Both stay under 96.
- **CRC-16/CCITT-FALSE**: poly 0x1021, init 0xFFFF, no reflection,
  xor-out 0, computed over ALL bytes from `$` (inclusive) up to but NOT
  including `*`.  The CRC hex is 4 uppercase digits.

### Verified CRC test vectors (firmware/tests/crc16-check.ps1)

| Input (CRC scope) | CRC-16/CCITT-FALSE |
|---|---|
| `""` (empty) | `0xFFFF` |
| `"A"` | `0xB915` |
| `"12345678"` | `0xA12B` |
| `"123456789"` (canonical check value) | `0x29B1` |
| `"$3W,1,T,0,2450,245,20,3,500,0,0,1000"` (T body, v1.0 without fanPct) | `0x2C6E` |
| `"$3W,1,T,0,2450,245,20,3,500,0,0,1000,100"` (T body with fanPct, older Mega) | `0x4139` |
| `"$3W,1,T,0,2450,245,20,3,500,0,0,1000,100,100,60"` (T body with fanPct + fanAPct + fanBPct, current) | `0x1E92` |
| `"$3W,1,T,7,2510,245,55,3,1250,0,0,4294967295,40,40,20"` (T body, 10-digit uptime) | `0x34B3` |
| `"$3W,1,C,255,12345678-1234-1234-1234-123456789012,setTargetTemperature,2450,4294967295"` (C body, 36-char UUID id, 3-digit seq) | `0xE54A` |
| `"$3W,1,C,1,testcmd,setTargetTemperature,2450,4294967295"` (C body) | `0x9ED6` |
| `"$3W,1,H,0"` (H body) | `0x7FE7` |

NOTE: the previous revision of this document claimed `"" -> 0x29B1` and
`"12345678" -> 0x95C7`; those values were wrong and are superseded by
the table above (verified against the published check values with an
independent PowerShell reference implementation).

### Frame types

| Type | Direction | Rate | Fields (after seq) |
|---|---|---|---|
| `T` | Mega -> ESP32 | 1 Hz | temp10, setpoint C, dutyPct, state, steps/s, fault, flags, uptimeMs, fanPct, fanAPct, fanBPct |
| `H` | both ways | 1 Hz | none |
| `C` | ESP32 -> Mega | on demand | commandId, type, value10, expiresAt |
| `A` | Mega -> ESP32 | per C | commandId, accepted(0/1), reasonCode |

- `temp10` = temperature * 10 (0.1 C units).  `dutyPct` = heater PWM 0..100.
- `state` = Mega machine state: 0 IDLE, 1 HEATING, 2 READY, 3 RUNNING,
  4 PAUSED, 5 COOLING, 6 FAULT.
- `fault` = Mega FaultCode: 0 NONE, 1 SENSOR, 2 OVERTEMP, 3 HEATER_NO_RISE,
  4 THERMAL_RUNAWAY, 5 COLD_EXTRUSION, 6 WATCHDOG.
- `flags` = reserved (0 today).
- `fanPct`, `fanAPct`, `fanBPct` = the fan percentage the Mega is ACTUALLY
  driving on the L298N channels (0..100, after the per-channel safety floor in
  `fan.cpp`), appended after `uptimeMs`.  `fanPct` is `max(A, B)`; then come
  channel A and channel B in that order.  All three are additive and the
  version stays 1: an older Mega omits them and the gateway then reports no fan
  speed (never 0 %), and an older gateway stops parsing after `uptimeMs` and
  ignores them.  The gateway publishes `fanSpeed` = `max(A, B)`, `fanSpeedA`
  and `fanSpeedB` (first-class percents) and `fanState` = `fanSpeed > 0`; for
  one release it also mirrors `fanSpeed` into `extra.fanPercent` so a
  pre-upgrade web build keeps showing a value.  `setFan` writes both channels,
  `setFanA` / `setFanB` write one channel each.
- `value10` = command value * 10 (integer wire format; 0 when the command
  takes no value).  For `setMotorSpeed` this is **steps/s** x 10 (the gateway
  has already converted the percent it received).  `expiresAt` = epoch seconds; the Mega NACKs
  NACK_EXPIRED when it is 0 (the ESP32 fills it; the Mega has no clock).

### Example frames

```
$3W,1,T,0,2450,245,20,3,500,0,0,1000,100,100,60*1E92\r\n   telemetry: 245.0 C, sp 245, duty 20%, RUNNING, 500 st/s, fan A 100 %, fan B 60 %
$3W,1,H,0*7FE7\r\n                                 heartbeat
$3W,1,C,1,testcmd,setTargetTemperature,2450,4294967295*9ED6\r\n
$3W,1,A,0,testcmd,1,0*...\r\n                      ACK accepted, reason 0 (NACK_OK)
```

## Receive-path rules (both sides)

- No dynamic memory, no blocking calls, no Serial logging inside the
  frame path (logging happens in the caller, rate-limited).
- Framing starts at `$`; a line longer than MAX_FRAME_BYTES is dropped
  and the receiver resynchronises on the next CRLF.
- Bad CRC: frame dropped, `badCrc` counter incremented, resync on CRLF.
- Unknown frame type: dropped, `malformed` counter incremented.
- The Mega polls Serial1 from loop() (the standard Arduino core RX ISR
  feeds the core's FIFO; no custom ISR is installed).  The ESP32 polls
  MegaLink from loop() (the ESP-IDF UART driver FIFO; no custom ISR).

## Commands (C frame -> stateMachineApplyCommand)

Commands are REQUESTS.  The Mega validates against its own limits and
state and answers every C frame with an A frame.  Unsupported commands
are refused explicitly - never silently accepted.

| Type | Value (range at gateway == Mega) | Mega action | Rejections |
|---|---|---|---|
| `start` | none | REMOTE: IDLE/PAUSED -> HEATING (heater on; motor engages in window) | NACK_UNHEALTHY if safety not healthy; NACK_INVALID_STATE in FAULT |
| `pause` | none | motor stops, heater keeps regulating (SM_PAUSED) | NACK_INVALID_STATE if not RUNNING |
| `resume` | none | PAUSED -> RUNNING | NACK_INVALID_STATE otherwise |
| `stop` | none | heater + motor off (SM_COOLING) | NACK_INVALID_STATE if already IDLE/COOLING |
| `setTargetTemperature` | deg C, [20, 260] | PID target (slew-ramped) | NACK_INVALID_VALUE out of range |
| `setMotorSpeed` | PERCENT (0, 100] at the gateway -> steps/s (0, 2500] on this link | stepper rate (live update, clamped) | NACK_INVALID_VALUE out of range; 0 % rejected by the gateway before forwarding (reason 3) |
| `setFan` | % [0,100] | requested fan speed for BOTH L298N channels; applied only while IDLE and cold, otherwise forced to 100 % (hotend fan safety floor, see fan.cpp) | NACK_INVALID_VALUE out of range; accepted does not mean applied |
| `setFanA` | % [0,100] | requested speed for channel A only (ENA); the same floor is applied to channel A on its own | NACK_INVALID_VALUE out of range; the other channel is unchanged; accepted does not mean applied |
| `setFanB` | % [0,100] | requested speed for channel B only (ENB); the same floor is applied to channel B on its own | NACK_INVALID_VALUE out of range; the other channel is unchanged; accepted does not mean applied |

- Unknown type -> NACK_UNKNOWN_COMMAND.  Malformed fields -> NACK_BAD_FORMAT.
- expiresAt == 0 -> NACK_EXPIRED (the ESP32 enforces real expiry with its
  NTP clock before forwarding).
- Energy-adding commands (start, resume) additionally require a healthy
  safety layer; setTargetTemperature/setMotorSpeed are refused in FAULT.

### Reason codes (A frame)

| Code | Name |
|---|---|
| 0 | NACK_OK |
| 1 | NACK_UNSUPPORTED |
| 2 | NACK_INVALID_STATE |
| 3 | NACK_INVALID_VALUE |
| 4 | NACK_BAD_CRC |
| 5 | NACK_BAD_FORMAT |
| 6 | NACK_UNKNOWN_COMMAND |
| 7 | NACK_EXPIRED |
| 8 | NACK_TIMEOUT |
| 9 | NACK_UNHEALTHY |

The ESP32 ACK wait is 2 s (ACK_WAIT_MS); on timeout it publishes a
command_ack event with reason 8 (NACK_TIMEOUT) - the device is NOT
considered acknowledged without a real A frame.

## MQTT mapping (ESP32 gateway)

Topics (must match the backend MqttTopicBuilder and mosquitto ACL):

```
{prefix}/machines/{identifier}/telemetry   device -> backend, QoS 1, retain off
{prefix}/machines/{identifier}/status      device -> backend, QoS 1, retain on (LWT)
{prefix}/machines/{identifier}/events      device -> backend, QoS 1, retain off
{prefix}/machines/{identifier}/commands    backend -> device, QoS 1, retain off
```

- `{prefix}` = `3awedlou`, `{identifier}` = MACHINE_IDENTIFIER (secrets.h),
  which must equal the MQTT username (broker ACL `%u` patterns).
- The gateway subscribes to `.../commands` only after CONNACK and again on
  every reconnect.
- Telemetry JSON (backend contract fields only; any subset is valid):

```json
{"temperature":245.2,"targetTemperature":245.0,"heaterState":true,
 "motorState":true,"motorSpeed":500,"fanState":true,"fanSpeed":100,
 "fanSpeedA":100,"fanSpeedB":60,"status":"extruding","faultCode":0}
```

  - temperature: temp10/10.  targetTemperature: Mega setpoint.
  - heaterState: dutyPct > 0.  motorState: steps/s > 0.
  - motorSpeed: **PERCENT 0-100** (shared contract).  The gateway rounds
    steps/s / 25 and clamps to 0-100; missing telemetry is "Not reported",
    never 0.
  - status mapping: IDLE->idle, HEATING->heating, READY->heating,
    RUNNING->extruding, PAUSED->paused, COOLING->idle, FAULT->error
    (also "error" whenever fault != 0).
  - fanSpeed = max(fanSpeedA, fanSpeedB); fanSpeedA / fanSpeedB are the
    APPLIED percent of each L298N channel (feat/controls-v2).  A channel the
    Mega did not report is left OUT of the JSON ("not reported"), never sent
    as 0.
  - faultCode = the Mega FaultCode, 0-6, published in EVERY telemetry
    message (0 = NONE).  status is "error" whenever faultCode != 0.
  - filamentSpeed, filamentDiameter, energyConsumption are NOT reported (no
    hardware) and never invented.  recordedAt is omitted so the backend
    stamps ingestion time.
- Publish cadence: every 2 s (backend budget is 2 msg/s per machine), and
  only when the last T frame is fresh (< UART_LINK_TIMEOUT_MS old).
- Status: `{"online":true}` retained on connect; Last Will
  `{"online":false}` retained.
- Events: `{"type":"command_ack","commandId":"...","accepted":true|false,
  "reason":<code>}` (schema is a PROPOSAL - the backend logs events, it
  does not act on them yet), plus `uart_link_lost` / `uart_link_restored`
  and `command_rejected` with a reason string.

## Link-loss policy

- Heartbeat H frames run at 1 Hz in BOTH directions.  Any valid frame
  refreshes the peer-alive timestamp.
- Mega side: if the ESP32 heartbeat is missing longer than LINK_TIMEOUT_S
  (5 s) while in REMOTE_CONTROLLED mode, the motor is stopped and the
  machine goes to PAUSED (the heater keeps regulating inside the safe
  window).  In LOCAL_AUTONOMOUS mode the machine keeps running.  Safety
  never depends on the link.
- ESP32 side: no valid frame from the Mega for 6 s -> `uart_link_lost`
  event, telemetry stops (stale data is never republished), until a new
  frame arrives -> `uart_link_restored`.

## Watchdog

- Mega: avr/wdt.h, symbolic WDTO_* constant (4 s), fed only after a
  control step; DISABLED by default (WDT_ENABLE 0) - see
  docs/BUILD-AND-TEST.md before enabling.
- ESP32: esp_task_wdt (IDF5 config struct), 10 s timeout, panic on
  trigger, loopTask subscribed, fed every loop().
