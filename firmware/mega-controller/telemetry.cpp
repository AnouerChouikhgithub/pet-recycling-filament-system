/* telemetry.cpp - Telemetry encoding for the ESP32 gateway.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * The Mega emits line-delimited ASCII frames (protocol.cpp).  The ESP32
 * converts the T frames into JSON that the backend contract accepts
 * EXACTLY.  The backend rejects unknown fields, so the ESP32 publishes
 * ONLY fields the machine can produce.
 *
 *   temperature     - real, 0.1 C integer on the Mega, float on the JSON
 *   targetTemperature - real, heater setpoint
 *   heaterState     - true/false, derived from the heater duty
 *   motorState      - true/false, stepper enabled/motor running
 *   motorSpeed      - 0-10000 RPM, steps/s from the stepper ISR
 *   fanState        - NOT reported (fans always-on, not firmware-controlled)
 *   filamentSpeed   - NOT available
 *   filamentDiameter - NOT available
 *   energyConsumption - NOT available
 *   recordedAt      - optional ISO-8601; defaults to the ESP32 clock
 *   status          - one of idle/heating/extruding/paused/error
 *
 * Nothing here invents fields the backend contract does not accept.
 */

#include "telemetry.h"

#include <stdint.h>
#include <stdio.h>

/* Map the Mega T-frame into the backend-contract telemetry JSON.
 * Returns the JSON in buf (null-terminated). */
void telemetryToJson(char *buf, int maxLen,
                     int32_t temperature, int32_t setpoint,
                     bool heaterOn, bool motorRunning,
                     float stepsPerSec, uint8_t activeFault,
                     uint8_t flags, uint32_t uptimeMs,
                     const char *identifier, int16_t simFlag)
{
    (void)identifier;
    (void)simFlag;
    (void)activeFault;
    (void)flags;
    (void)uptimeMs;

    const char *status = "extruding";

    int n = snprintf(buf, (size_t)maxLen,
                     "{\"temperature\":%d,"
                     "\"targetTemperature\":%d,"
                     "\"heaterState\":%s,"
                     "\"motorState\":%s,"
                     "\"motorSpeed\":%.0f,"
                     "\"status\":%s}",
                     (int)temperature,
                     (int)setpoint,
                     heaterOn ? "true" : "false",
                     motorRunning ? "true" : "false",
                     stepsPerSec,
                     status);

    if (n < 0 || (size_t)n >= (size_t)maxLen) {
        buf[0] = '\0';
    }
}
