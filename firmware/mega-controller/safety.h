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

/* Cold-start plausibility gate (docs/safety-analysis.md, floating A7).
 * Call once per control cycle with the current reading, before the
 * safety gate is computed.  The first COLD_START_SAMPLES cycles after
 * boot (or after a clear of FAULT_SENSOR) must each read below
 * COLD_START_MAX_C.
 *   - an IMPOSSIBLE reading (NaN, or outside [TEMP_MIN_VALID,
 *     TEMP_MAX_VALID], which is what an open/railed probe gives)
 *     latches FAULT_SENSOR;
 *   - a warm-but-plausible reading latches NOTHING (a hot power-cycle and
 *     a floating pin both look like that), it only leaves the gate
 *     unsatisfied, so START is refused until the probe reads cold.
 * Additive: it never relaxes an existing check. */
void safetyColdStartGate(float temperature);

/* True once the gate is satisfied (the probe has read cold, without a
 * warm gap, since boot or since the last clear of FAULT_SENSOR).  The
 * command path and heater enable AND this into their gates, so START and
 * RESUME are refused - and the heater stays off - until it holds. */
bool safetyColdStartOk(void);

/* Sensor fault check (ADC near rails, implausible temp, rate-of-change, stuck at high duty).
 * Called from the control path every cycle; cannot be bypassed.
 * sensorFaultCounter is retained for telemetry/diagnostics only; latching
 * and clearing of FAULT_SENSOR no longer depend on it (v2: latched until
 * an explicit safetyClearFaults). */
bool safetySensorFaultCheck(float temperature, float setpoint, float previousTemperature, uint32_t nowMs, float heaterDuty, uint8_t *sensorFaultCounter);

#ifdef __cplusplus
}
#endif
