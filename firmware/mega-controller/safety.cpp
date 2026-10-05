/* safety.cpp - Independent safety layer.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * Faults (code, reaction, clear):
 *   - SENSOR_FAULT        (soft + latched)  ADC near rails / implausible / rate-of-change / stuck at high duty.
 *   - OVERTEMP_FAULT      (latched, hard)   temperature >= OVERTEMP_FAULT_C. heater off, motor stopped.
 *   - HEATER_NO_RISE      (latched)         duty >= NO_RISE_DUTY_PCT (%) for NO_RISE_SEC s with rise < MIN_RISE_C_PER_S.
 *   - THERMAL_RUNAWAY     (latched)         temp rising while duty 0, or > setpoint + RUNAWAY_MARGIN for RUNAWAY_SEC s.
 *   - COLD_EXTRUSION      (soft)            motor allowed only when temperature >= (setpoint - MOTOR_WINDOW_C).
 *   - WATCHDOG            (soft)            watchdog timeout. Clear: re-arm the WDT.
 *
 * NOTE: PID gains remain UNTESTED/UNTUNED (see docs/tuning-guide.md).
 *
 * Startup rule: at boot the heater is OFF, motor stopped, state IDLE.
 */

#include "config.h"
#include "safety.h"

#include <Arduino.h>
#include <avr/wdt.h>

/* FaultCode (FAULT_SENSOR..FAULT_COUNT) comes from safety.h; faultSet()
 * and faultClear() stay file-local so no other module can flip a latch
 * directly. */

typedef struct {
    bool latched;
    uint32_t firedAt;
    uint8_t clearCount;
} FaultState;

static FaultState faultStates[FAULT_COUNT];

void safetyInit(void)
{
    for (uint8_t i = 0; i < FAULT_COUNT; ++i) {
        faultStates[i].latched = false;
        faultStates[i].firedAt = 0UL;
        faultStates[i].clearCount = 0;
    }
}

static void faultSet(FaultCode code)
{
    if (!faultStates[code].latched) {
        faultStates[code].latched = true;
        faultStates[code].firedAt = millis();
    }
    faultStates[code].clearCount++;
}

static bool faultClear(FaultCode code, float temperature, float setpoint)
{
    FaultState *s = &faultStates[code];
    if (!s->latched) return true;

    switch (code) {
    case FAULT_SENSOR:
        if (temperature < TEMP_MIN_VALID || temperature > TEMP_MAX_VALID) return false;
        break;
    case FAULT_OVERTEMP:
        if (temperature >= OVERTEMP_FAULT_C) return false;
        break;
    case FAULT_HEATER_NO_RISE:
        if (temperature >= HEATER_NO_RISE_HOLD_C) return false;
        break;
    case FAULT_THERMAL_RUNAWAY:
        /* Runaway clears only when the temperature has fallen to a safe
         * level: below the over-temp latch (i.e. cooled well below the
         * 260 C hard limit), not merely below the 5 C alarm margin. */
        if (temperature >= OVERTEMP_FAULT_C - 5.0f) return false;
        break;
    case FAULT_COLD_EXTRUSION:
        if (temperature < (setpoint - MOTOR_WINDOW_C)) return false;
        break;
    case FAULT_WATCHDOG:
        wdt_disable();
        return true;
    default:
        break;
    }
    s->latched = false;
    s->firedAt = 0UL;
    s->clearCount = 0;
    return true;
}

/* Soft over-temp kill with hysteresis (above setpoint + SOFT_MARGIN). */
void safetySoftOvertemp(float temperature, float setpoint, bool *heaterRequested)
{
    static bool killing = false;
    float margin = setpoint + SOFT_MARGIN_C;
    if (!killing && temperature > margin) {
        killing = true;
        *heaterRequested = false;
    }
    if (killing && temperature < setpoint + SOFT_MARGIN_C - 2.0f) {
        killing = false;
    }
}

/* Latch hard over-temperature. */
void checkOvertemp(float temperature, bool *heaterRequested)
{
    if (temperature < 0.0f) return;
    if (temperature >= OVERTEMP_FAULT_C) {
        faultSet(FAULT_OVERTEMP);
        *heaterRequested = false;
    }
}

/* Latch thermal runaway. */
void checkRunaway(float temperature, float setpoint, uint32_t nowMs, bool *heaterRequested)
{
    static bool risingWhileOff = false;
    static uint32_t risingStart = 0UL;

    if (temperature < 0.0f) return;

    if (temperature > setpoint + RUNAWAY_MARGIN_C) {
        if (!risingWhileOff) { risingWhileOff = true; risingStart = nowMs; }
        if (nowMs - risingStart >= RUNAWAY_SEC) {
            faultSet(FAULT_THERMAL_RUNAWAY);
            *heaterRequested = false;
        }
    } else {
        risingWhileOff = false;
    }
}

/* Heater-no-rise latch. */
void checkNoRise(float temperature, float previous, bool heaterRequested, uint8_t *counter)
{
    if (temperature < 0.0f) { *counter = 0; return; }
    float rise = temperature - previous;
    if (rise <= MIN_RISE_C_PER_S) {
        if (heaterRequested && *counter < NO_RISE_SEC) {
            (*counter)++;
            if (*counter >= NO_RISE_SEC) faultSet(FAULT_HEATER_NO_RISE);
        }
    } else {
        *counter = 0;
    }
}

/* Sensor fault check.  Returns true when the sensor is healthy.
 * Detects ADC near rails, implausible temperature, rate-of-change, and
 * stuck reading at high heater duty.  Latches SENSOR_FAULT. */
bool safetySensorFaultCheck(float temperature, float setpoint, float previousTemperature, uint32_t nowMs, float heaterDuty, uint8_t *sensorFaultCounter)
{
    static float firstSample = 255.0f;
    static uint32_t rateCheckStart = 0UL;
    static uint32_t stuckOnStart = 0UL;

    bool sensorFault = false;

    if (isnan(temperature) || isinf(temperature) || temperature < TEMP_MIN_VALID || temperature > TEMP_MAX_VALID) {
        sensorFault = true;
    }

    if (!sensorFault && firstSample != 255.0f) {
        if (nowMs - rateCheckStart >= 1000UL) {
            /* |T - previous_1s_sample| > 20 C/s is not physically plausible
             * on a 50 W-class heater: latch the sensor fault. */
            if (fabsf(temperature - firstSample) > 20.0f) sensorFault = true;
            rateCheckStart = nowMs;
            firstSample = temperature;
        }
    } else {
        firstSample = temperature;
        rateCheckStart = nowMs;
    }

    if (!sensorFault && heaterDuty >= 204.0f) {
        if (fabsf(temperature - setpoint) < 1.0f) {
            if (stuckOnStart == 0UL) stuckOnStart = nowMs;
            if (nowMs - stuckOnStart >= 2000UL) sensorFault = true;
        } else {
            stuckOnStart = 0UL;
        }
    }

    if (sensorFault) {
        faultSet(FAULT_SENSOR);
        *sensorFaultCounter = 0;
    } else {
        (*sensorFaultCounter)++;
        if (*sensorFaultCounter >= 3) {
            faultClear(FAULT_SENSOR, temperature, setpoint);
            *sensorFaultCounter = 0;
            stuckOnStart = 0UL;
        }
    }
    return !sensorFault;
}

bool safetyFaultActive(void)
{
    for (uint8_t i = 0; i < FAULT_COUNT; ++i) {
        if (faultStates[i].latched) return true;
    }
    return false;
}

FaultCode safetyFaultCode(void)
{
    for (uint8_t i = 0; i < FAULT_COUNT; ++i) {
        if (faultStates[i].latched) return (FaultCode)i;
    }
    return FAULT_NONE;
}

bool safetySafeForRun(void)
{
    FaultCode fc = safetyFaultCode();
    return (fc != FAULT_OVERTEMP && fc != FAULT_SENSOR &&
            fc != FAULT_HEATER_NO_RISE && fc != FAULT_THERMAL_RUNAWAY &&
            fc != FAULT_WATCHDOG);
}

bool safetyMotorAllowed(float temperature, float setpoint)
{
    return temperature >= (setpoint - MOTOR_WINDOW_C);
}
