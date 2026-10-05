/* telemetry.h - Telemetry JSON contract (host reference implementation).
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * The Mega emits line-delimited ASCII frames (protocol.cpp).  The ESP32
 * converts the T frames into JSON - the gateway implementation in
 * firmware/esp32-gateway/esp32-gateway.ino is the AUTHORITATIVE one that
 * ships on the wire; this module is a reference of the same mapping and
 * is never called by the Mega runtime (the linker discards it).
 * The backend contract accepts exactly these fields:
 *
 *   temperature     - real, 0.1 C (Mega emits integer tenths of deg C)
 *   targetTemperature - real, heater setpoint
 *   heaterState     - true/false, heater duty > 0
 *   motorState      - true/false, motor/stepper running
 *   motorSpeed      - 0-10000 RPM (Mega emits steps/s)
 *   status          - one of idle/heating/extruding/paused/error
 *
 * fanState, filamentSpeed, filamentDiameter, energyConsumption and
 * recordedAt are NOT reported by the current firmware and are omitted.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void telemetryToJson(char *buf, int maxLen,
                     int32_t temperature, int32_t setpoint,
                     bool heaterOn, bool motorRunning,
                     float stepsPerSec, uint8_t activeFault,
                     uint8_t flags, uint32_t uptimeMs,
                     const char *identifier, int16_t simFlag);

#ifdef __cplusplus
}
#endif
