# UART Protocol (ESP32 <-> Mega)

Version 1, line-delimited ASCII.  Serial1 (Mega) <-> UART2 (ESP32, GPIO16
RX / GPIO17 TX), 115200 8N1, no flow control.  No dynamic memory on the
Mega; integers only on the Mega (no float parsing).  Floats are encoded as
integers in 1/10 deg C on the telemetry frames.

## Frame (Mega -> ESP32)

```
$3W,<ver>,<type>,<seq>,<fields...>*<CRC16-hex>\n
```

- `CRC-16/CCITT-FALSE` over the bytes between `$` and `*`.
- Max frame 96 bytes.
- `seq` is a per-direction sequence number.  The Mega uses it for the T and
  H frames (see below).
- Unknown version -> NACK and ignore.

### Frame types

| Type | Direction | Frequency | Fields |
|---|---|---|---|
| `T` | Mega -> ESP32 | 1 Hz | temperature (0.1 C), setpoint, heater duty %, state, motor steps/s, active fault code, flags, uptime ms |
| `S` | Mega -> ESP32 | event | state change, events |
| `E` | Mega -> ESP32 | event | fault/event with fault code |
| `H` | both directions | 1 Hz | health (heartbeat) |
| `C` | ESP32 -> Mega | on demand | command name, argument, commandId |
| `A` | Mega -> ESP32 | on demand | commandId, accepted or reason code |

The Mega never blocks.  The receive path is a ring buffer; garbage is
ignored, bad-CRC frames are dropped and resynced on newline.

## CRC-16/CCITT-FALSE test vectors (both implementations and the host
tests must reproduce these)

```
Input:   ""        (empty)           -> 0x29B1
Input:   "12345678"              -> 0x95C7
Input:   "$3W"                   -> 0x3F8A
Input:   "$3W,T,0,250,245,100,1,0,0,0,42\n" -> 0xD20C (sample, verify)
```

The empty-input and "12345678" vectors are the required vectors.  A frame
built with the protocol builders in protocol.c / the ESP32 must match
`$3W,<ver>,T,<seq>,<temp10>,<setpoint>,<duty>,<state>,<steps>,<fault>,<flags>,<uptime>*<crc>\n`.

## Reason-code table

| Code | Meaning |
|---|---|
| `NACK_OK` | command accepted |
| `NACK_UNSUPPORTED` | command not supported (fans, filament diameter, ...) |
| `NACK_INVALID_STATE` | command rejected because state is unsafe (FAULT) |
| `NACK_INVALID_VALUE` | value out of range |
| `NACK_BAD_CRC` | bad CRC |
| `NACK_BAD_FORMAT` | unrecognized format |
| `NACK_UNKNOWN_COMMAND` | unknown command name |
| `NACK_EXPIRED` | command expired |
| `NACK_TIMEOUT` | Mega did not ACK within timeout |
| `NACK_UNHEALTHY` | safety layer not healthy |

## Version handling

Only version 1 is implemented.  Unknown version -> NACK and ignore.

## Commands (ESP32 -> Mega) are REQUESTS

The Mega validates every command against its own limits and state and may
refuse with a reason code.  Commands that add energy (START, RESUME, raising
the setpoint) are refused in FAULT and accepted only when the safety layer
is healthy.

### Command names (backend contract)

| Backend command | Mega action | NACK reason if not applicable |
|---|---|---|
| `start` | start motor + heater (POWER_ON) | NACK_UNSUPPORTED if a fan only command |
| `pause` | stop motor (heater keeps safe regulation) | NACK_INVALID_STATE |
| `resume` | resume motor | NACK_INVALID_STATE |
| `stop` | stop heater and motor | NACK_INVALID_STATE |
| `setTargetTemperature` | set PID target (max 260 C, TODO confirm) | NACK_INVALID_VALUE |
| `setMotorSpeed` | set motor steps/s | NACK_UNSUPPORTED |
| `setFan` | fan is always-on - NOT supported | NACK_UNSUPPORTED |

The ESP32 never switches outputs; it only relays validated requests.

## Link-loss policy

If the ESP32 heartbeat is missing longer than LINK_TIMEOUT_S (default 5 s):
- `OPERATION_MODE_REMOTE_CONTROLLED`: motor stops, machine PAUSED (heater
  keeps regulating inside the safe window).
- `OPERATION_MODE_LOCAL_AUTONOMOUS`: keeps running as configured.

Safety never depends on the link.
