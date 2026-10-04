/* safety.h - Safety layer API.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Safety layer API. */
void safetyInit(void);
void faultSet(int fault);
bool faultClear(int fault, float temperature, float setpoint);
bool safetyFaultActive(void);
int safetyFaultCode(void);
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
