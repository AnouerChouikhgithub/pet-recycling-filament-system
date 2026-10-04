/* safety.h - Safety layer API.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fault codes (see docs/uart-protocol.md and docs/safety-analysis.md).
 * The latches themselves are private to safety.cpp: faultSet() and
 * faultClear() are file-local there.  Callers latch faults only through
 * the public functions below (checkOvertemp, checkRunaway, checkNoRise,
 * safetySensorFaultCheck) and query them through safetyFaultCode(). */
typedef enum {
    FAULT_NONE = 0,
    FAULT_SENSOR = 1,
    FAULT_OVERTEMP,
    FAULT_HEATER_NO_RISE,
    FAULT_THERMAL_RUNAWAY,
    FAULT_COLD_EXTRUSION,
    FAULT_WATCHDOG,
    FAULT_COUNT
} FaultCode;

/* Safety layer API. */
void safetyInit(void);
bool safetyFaultActive(void);
FaultCode safetyFaultCode(void);
bool safetySafeForRun(void);
bool safetyMotorAllowed(float temperature, float setpoint);

/* Soft over-temperature kill: force heater 0 above setpoint + SOFT_MARGIN, with hysteresis. */
void safetySoftOvertemp(float temperature, float setpoint, bool *heaterRequested);

/* Latch hard over-temperature (>= OVERTEMP_FAULT_C). */
void checkOvertemp(float temperature, bool *heaterRequested);

/* Latch thermal runaway. */
void checkRunaway(float temperature, float setpoint, uint32_t nowMs, bool *heaterRequested);

/* Heater-no-rise latch (duty >= NO_RISE_DUTY_PCT for NO_RISE_SEC with rise < MIN_RISE_C_PER_S). */
void checkNoRise(float temperature, float previous, bool heaterRequested, uint8_t *counter);

/* Sensor fault check (ADC near rails, implausible temp, rate-of-change, stuck at high duty).
 * Called from the control path every cycle; cannot be bypassed. */
bool safetySensorFaultCheck(float temperature, float setpoint, float previousTemperature, uint32_t nowMs, float heaterDuty, uint8_t *sensorFaultCounter);

#ifdef __cplusplus
}
#endif
