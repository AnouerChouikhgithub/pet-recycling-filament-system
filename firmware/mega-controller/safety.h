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
 * Enum order IS severity: safetyFaultCode() returns the latched fault
 * with the smallest nonzero code (highest severity).  The latches
 * themselves are private to safety.cpp: faultSet() and faultClear() are
 * file-local there.  Callers latch faults only through the public check
 * functions below and query them through safetyFaultCode(),
 * safetyFaultActive() and safetyFaultMask().
 *
 * Latch policy (v2): every fault stays latched until an EXPLICIT
 * safetyClearFaults() request.  There is no automatic clear anywhere. */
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

/* Bit i of the mask = fault code i is latched (bit 0 = FAULT_NONE,
 * always 0; bit 1 = FAULT_SENSOR, ...).  FAULT_COUNT <= 32. */
#define SAFETY_FAULT_MASK_NONE  0UL

/* Safety layer API. */
void safetyInit(void);
bool safetyFaultActive(void);
uint32_t safetyFaultMask(void);          /* all latched faults as bits */
FaultCode safetyFaultCode(void);         /* highest-severity latched fault */
bool safetySafeForRun(void);
bool safetyMotorAllowed(float temperature, float setpoint);

/* Explicit fault clear, callable ONLY from the state machine on a CLEAR
 * command while the temperature is safe.  Each fault clears only if its
 * own clearing condition holds (faultClear in safety.cpp); latches whose
 * condition does not hold stay latched.  Returns the mask that is still
 * latched afterwards (0 = everything cleared). */
uint32_t safetyClearFaults(float temperature, float setpoint);

/* Soft over-temperature kill: force heater 0 above setpoint + SOFT_MARGIN, with hysteresis. */
void safetySoftOvertemp(float temperature, float setpoint, bool *heaterRequested);

/* Latch hard over-temperature (>= OVERTEMP_FAULT_C). */
void checkOvertemp(float temperature, bool *heaterRequested);

/* Latch thermal runaway: temperature above setpoint + RUNAWAY_MARGIN_C for
 * RUNAWAY_SEC seconds (millis-based), suppressed while the setpoint was
 * lowered within the last RUNAWAY_SUPPRESS_S seconds. */
void checkRunaway(float temperature, float setpoint, uint32_t nowMs, bool *heaterRequested);

/* Record a setpoint change (call whenever the setpoint is lowered) so
 * checkRunaway can suppress the RUNAWAY_SEC window after a drop. */
void safetyNoteSetpointChange(uint32_t nowMs);

/* Heater-no-rise latch: fires when the APPLIED duty (0..255) has been at
 * or above NO_RISE_DUTY_PCT*255/100 for NO_RISE_SEC seconds (millis-based
 * window) while the temperature rose less than NO_RISE_MIN_RISE_C over
 * that window.  The window resets whenever the duty drops below the
 * threshold, the heater is off, or the reading is implausible. */
void checkNoRise(float temperature, float previous, bool heaterRequested,
                 uint8_t appliedDuty, uint32_t nowMs);

/* Sensor fault check (ADC near rails, implausible temp, rate-of-change, stuck at high duty).
 * Called from the control path every cycle; cannot be bypassed.
 * sensorFaultCounter is retained for telemetry/diagnostics only; latching
 * and clearing of FAULT_SENSOR no longer depend on it (v2: latched until
 * an explicit safetyClearFaults). */
bool safetySensorFaultCheck(float temperature, float setpoint, float previousTemperature, uint32_t nowMs, float heaterDuty, uint8_t *sensorFaultCounter);

#ifdef __cplusplus
}
#endif
