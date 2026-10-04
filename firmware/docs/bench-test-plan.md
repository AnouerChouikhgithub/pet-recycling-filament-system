# Bench Test Plan (UNTESTED on hardware)

Pass/fail criteria are staged and never skipped.  All tests are UNTESTED on
hardware; run only after the owner confirms the machine is ready.

## 0) Mega on USB, heater driver and stepper supply disconnected

- Hardware: Mega on USB; BTS7960 driver + stepper supply disconnected;
  heater NOT connected to anything power-wise.
- Compile: `arduino-cli compile --fqbn arduino:avr:mega firmware/mega-controller`.
- Run: `BENCH_PRINT_ADC` on.  Check:
  - Raw ADC at room temperature and the divider ratio (vs. 10-bit ADC).
  - Temperature computed from the beta formula (with Rs=4700 default).
  - No block in the control path.
- PASS: ADC and temperature print every 2 s, no watchdog reset, no crash.

## 1) UART loopback and CRC vectors (Mega <-> ESP32), SIM_SENSOR on

- Loopback Serial1 <-> UART2 (RX/TX tied together).
- Compile with `SIM_SENSOR` on.  Verify:
  - T frame at 1 Hz, H frame at 1 Hz, CRC16/CCITT-FALSE matches the test
    vectors in uart-protocol.md.
  - Bad CRC rejected, resync on newline, ignore garbage.
  - Oversize frame dropped.
- PASS: frames parse, CRC matches, resync works.

## 2) ESP32 gateway to the local Mosquitto broker (compose.mqtt.yaml)

- Start the local broker: `docker compose -f compose.mqtt.yaml up -d`.
- `FORWARD_SIM_FRAMES` allowed ONLY for this labeled test.
- Publish a command and observe the backend consumer receive it.
- PASS: topic `{prefix}/machines/{identifier}/commands`, payload v=1 with
  `commandId` == `machine_command_audit.id`, QoS 1, retain false.

## 3) Heater on a dummy load or reduced supply, supervised

- Heater on a resistive dummy load or reduced supply voltage.  Supervised.
- Verify the PID reaches setpoint without overshoot, and the soft over-temp
  kill and hard latched limit fire.
- PASS: soft kill at setpoint+2, hard cut at OVERTEMP_FAULT_C.

## 4) Real heater with fuse + thermal cutoff, second thermometer

- Real heater, fuse and thermal cutoff fitted, second independent
  thermometer compared with the thermistor.
- PASS: thermistor within 5 C of the independent thermometer at steady
  state (verify this number from the owner).

## 5) Motor interlock

- Cold start: motor must NOT run below MOTOR_MIN_TEMP_C.
- PASS: motor stopped below the window, running inside.

## 6) Fault injection

- Unplug the thermistor, short it, block the heater, stop the heartbeat,
  stop the hotend fan.
- Verify each fault latches and the correct reaction (heater off, motor
  stopped, FAULT in telemetry, NACK for start in FAULT).
- PASS: all faults visible in the T frame and the safety layer is the
  single source of truth.

## 7) Soak test

- Run continuously for the test duration (owner-defined) at a nominal
  setpoint.  Monitor thermistor drift, ADC rail check, watchdog, memory.
- PASS: no faults, no watchdog reset, no crash.

## Manual MQTT commands (JSON piped via stdin into mosquitto_pub)

The backend consumer only validates and logs events.  The ack schema below
is a PROPOSAL that needs a backend change before deviceAcknowledged can
become true.

```bash
# Publish a command to the local broker (loopback only)
cat <<'EOF' | docker exec -i 3awedlou-mosquitto mosquitto_pub -h 127.0.0.1 -p 1883 \
  -u <identifier> -P "$MQTT_DEVICE_PASSWORD" \
  -t '3awedlou/machines/<identifier>/commands' -s
{"v":1,"commandId":"01991b2e-0000-0000-0000-000000000001","type":"start","value":null,"issuedAt":"2026-10-03T01:00:00Z","expiresAt":"2026-10-03T01:00:30Z"}
EOF

# Feed telemetry as the device would
cat <<'EOF' | docker exec -i 3awedlou-mosquitto mosquitto_pub -h 127.0.0.1 -p 1883 \
  -u <identifier> -P "$MQTT_DEVICE_PASSWORD" \
  -t '3awedlou/machines/<identifier>/telemetry' -s
{"temperature":192,"targetTemperature":245,"heaterState":true,"motorState":true,"motorSpeed":42,"status":"extruding"}
EOF
```

- ACL: write `{prefix}/machines/%u/telemetry,status,events`; read
  `{prefix}/machines/%u/commands`.  Republish on another machine's topic:
  expected "not authorised".
- Last Will: publish {"online":false} on the status topic, or rely on the
  retained will after a disconnect.
