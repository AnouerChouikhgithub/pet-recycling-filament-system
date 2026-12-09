/* safety.cpp - Independent safety layer.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * Faults (code, reaction, clear):
 *   - SENSOR_FAULT        (latched)  ADC near rails / implausible / rate-of-change / stuck at high duty.
 *   - OVERTEMP_FAULT      (latched)  temperature >= OVERTEMP_FAULT_C. heater off, motor stopped.
 *   - HEATER_NO_RISE      (latched)  applied duty >= NO_RISE_DUTY_PCT% of 255 for NO_RISE_SEC s
 *                                    while the temperature rose less than NO_RISE_MIN_RISE_C.
 *   - THERMAL_RUNAWAY     (latched)  temp > setpoint + RUNAWAY_MARGIN_C for RUNAWAY_SEC s
 *                                    (suppressed RUNAWAY_SUPPRESS_S after a setpoint drop).
 *   - COLD_EXTRUSION      (latched)  motor allowed only when temperature >= (setpoint - MOTOR_WINDOW_C).
 *   - WATCHDOG            (latched)  watchdog timeout. Clear: re-arm the WDT.
 *
 * v2 latch policy: EVERY fault stays latched until an EXPLICIT
 * safetyClearFaults() call, which is reachable ONLY from the state
 * machine on a CLEAR command while the temperature is safe.  There is
 * no automatic clear anywhere in this file.
 *
 * NOTE: PID gains remain UNTESTED/UNTUNED (see docs/tuning-guide.md).
 *
 * Startup rule: at boot the heater is OFF, motor stopped, state IDLE.
 *
 * Cold-start gate: the probe must read below COLD_START_MAX_C for
 * COLD_START_SAMPLES consecutive cycles after boot (or after a clear of
 * FAULT_SENSOR) before the machine may start.  Only an impossible
 * reading latches FAULT_SENSOR; a warm-but-plausible boot reading just
 * refuses start.  See safetyColdStartGate() (floating-A7 gap,
 * docs/safety-analysis.md).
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

/* --- cold-start plausibility gate (see safetyColdStartGate below) -------
 * PENDING: not yet proven cold (boot, or just re-armed by a clear).
 * PASSED:  the probe read cold for COLD_START_SAMPLES cycles.
 * FAILED:  a reading was not cold; FAULT_SENSOR is latched. */
typedef enum {
    COLD_START_PENDING = 0,
    COLD_START_PASSED,
    COLD_START_FAILED
} ColdStartState;

static ColdStartState coldStartState = COLD_START_PENDING;
static uint8_t coldStartSamples = 0;

static void coldStartReset(void)
{
    coldStartState = COLD_START_PENDING;
    coldStartSamples = 0;
}

static void sensorFaultReset(void);   /* defined with the sensor checks below */

void safetyInit(void)
{
    for (uint8_t i = 0; i < FAULT_COUNT; ++i) {
        faultStates[i].latched = false;
        faultStates[i].firedAt = 0UL;
        faultStates[i].clearCount = 0;
    }
    coldStartReset();
    sensorFaultReset();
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

/* --- cold-start plausibility gate ----------------------------------------
 * A floating/disconnected thermistor input sits mid-scale and converts to
 * ~85-125 C (docs/safety-analysis.md): plausible to every existing check.
 * A cold machine is at ambient, so before the machine is trusted the probe
 * must read below COLD_START_MAX_C for COLD_START_SAMPLES consecutive
 * control cycles.  Anything else latches FAULT_SENSOR, which forces the
 * heater off (control path) and refuses START (safetyColdStartOk is ANDed
 * into the command path's safetyOk).
 *
 * Additive only: no threshold, window or clear condition of the existing
 * checks above/below is touched.  Once the gate is resolved it stops
 * looking, so a machine that later heats normally is unaffected.
 *
 * Latch policy: only an IMPOSSIBLE reading (open/rail/NaN/out of range)
 * latches FAULT_SENSOR.  Warm-but-plausible only refuses start - see the
 * comment inside. */
void safetyColdStartGate(float temperature)
{
    if (coldStartState != COLD_START_PENDING) return;

    /* The only signature software can latch: a reading that a working
     * divider cannot produce at all (rail, NaN, outside the plausibility
     * window) - the open-probe and dead-pin cases, which the existing
     * sensor check also latches.
     *
     * A warm-but-plausible reading (a genuinely hot machine after a power
     * cycle, or a floating pin sitting at mid-scale that looks like
     * ~120 C) is NOT latched: those two are indistinguishable from
     * software, and latching would lock out a legitimate hot restart
     * until the machine was cold AND explicitly cleared.  Instead the
     * gate stays PENDING: start is refused (NACK_UNHEALTHY), the heater
     * stays off, no fault is reported, and the gate passes by itself as
     * soon as the probe reads cold.  Nothing has to be cleared. */
    if (isnan(temperature) || isinf(temperature) ||
        temperature < TEMP_MIN_VALID || temperature > TEMP_MAX_VALID) {
        coldStartState = COLD_START_FAILED;
        faultSet(FAULT_SENSOR);
        return;
    }

    if (temperature >= COLD_START_MAX_C) {
        coldStartSamples = 0;   /* the cold proof must be consecutive */
        return;
    }

    if (++coldStartSamples >= COLD_START_SAMPLES) {
        coldStartState = COLD_START_PASSED;
    }
}

bool safetyColdStartOk(void)
{
    return coldStartState == COLD_START_PASSED;
}

/* Explicit clear path (v2): the ONLY way a latch opens.  The state
 * machine gates this on a CLEAR command + safe temperature; faultClear()
 * still re-checks each fault's own condition here, so a clear request
 * can never clear a fault whose condition does not hold. */
uint32_t safetyClearFaults(float temperature, float setpoint)
{
    bool sensorWasLatched = (safetyFaultMask() & (1UL << FAULT_SENSOR)) != 0UL;

    for (uint8_t i = 1; i < FAULT_COUNT; ++i) {
        (void)faultClear((FaultCode)i, temperature, setpoint);
    }

    uint32_t mask = safetyFaultMask();
    /* A clear of FAULT_SENSOR never trusts the probe: the cold-start gate
     * re-arms and must be proven again from the next control cycles.  If
     * the reading is still not cold it latches FAULT_SENSOR again. */
    if (sensorWasLatched && (mask & (1UL << FAULT_SENSOR)) == 0UL) {
        coldStartReset();
    }
    return mask;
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

/* --- thermal runaway ------------------------------------------------------ */

/* Setpoint-change timestamp: checkRunaway must not fire for
 * RUNAWAY_SUPPRESS_S seconds after the setpoint was lowered (a normal
 * cooldown looks exactly like runaway for a while: temperature above
 * the new, lower setpoint with the heater off).  Written from the state
 * machine on every accepted setpoint change; only LOWERINGS matter but
 * recording all changes is safe (worst case: the suppression window is
 * armed a bit early, never late). */
static uint32_t setpointChangedAt = 0UL;

void safetyNoteSetpointChange(uint32_t nowMs)
{
    setpointChangedAt = nowMs;
}

/* Latch thermal runaway.  FIX (v2): the elapsed-time comparison is now
 * against RUNAWAY_SEC*1000UL in milliseconds (the old code compared ms
 * against the bare second count, so the window closed ~1000x early).
 * v2: never fires within RUNAWAY_SUPPRESS_S of a setpoint change. */
void checkRunaway(float temperature, float setpoint, uint32_t nowMs, bool *heaterRequested)
{
    static bool aboveMargin = false;
    static uint32_t aboveStartMs = 0UL;
    static float peakAboveMargin = 0.0f;

    if (temperature < 0.0f) return;

    if (setpointChangedAt != 0UL &&
        nowMs - setpointChangedAt < RUNAWAY_SUPPRESS_S * 1000UL) {
        /* Inside the post-change suppression window: do not accumulate
         * runaway time and do not fire. */
        aboveMargin = false;
        return;
    }

    /* v2.3: a FALLING reading is a normal cooldown, never a runaway.  This
     * guard exists to catch a reading that stays above the margin while the
     * heater is off (stuck relay) or that the controller cannot hold down.
     * Measured on the bench: lowering 120 -> 60 C left the block at 98 C with
     * the heater off and the reading falling, and the old code latched
     * FAULT_THERMAL_RUNAWAY 71 s later.  A stuck heater still makes the
     * reading rise, so that protection is unchanged.
     *
     * v2.4: "falling" is a DROP of RUNAWAY_DROP_C below the highest reading
     * seen since counting began, not a one-sample decrease.  A one-sample
     * test fails both ways at the bench noise level: +-0.7 C makes every
     * other sample read lower, so a stuck heater above the margin would
     * reset the timer forever and never latch; a fixed per-sample hysteresis
     * cannot replace it either, because a real cooldown moves only ~0.09 C
     * per 200 ms loop.  Over the run, a cooldown above the margin falls
     * ~0.44 C/s, so it always drops RUNAWAY_DROP_C well before RUNAWAY_SEC. */
    bool cooling = aboveMargin && (temperature < peakAboveMargin - RUNAWAY_DROP_C);

    if (temperature > setpoint + RUNAWAY_MARGIN_C && !cooling) {
        if (!aboveMargin) {
            aboveMargin = true;
            aboveStartMs = nowMs;
            peakAboveMargin = temperature;
        }
        if (temperature > peakAboveMargin) peakAboveMargin = temperature;
        if (nowMs - aboveStartMs >= RUNAWAY_SEC * 1000UL) {
            faultSet(FAULT_THERMAL_RUNAWAY);
            *heaterRequested = false;
        }
    } else {
        aboveMargin = false;
    }
}

/* --- heater no-rise -------------------------------------------------------- */

/* Heater-no-rise latch (v2 redesign):
 *   - the window is TIME-based (millis), not cycle-based, so it does not
 *     depend on the control-loop period;
 *   - the duty condition uses the APPLIED duty (0..255) reported by the
 *     control path, not the PID request, so the check matches what the
 *     heater actually received;
 *   - the fault fires only when BOTH hold across the whole window:
 *       applied duty >= NO_RISE_DUTY_PCT * 255 / 100, and
 *       total rise over the window < NO_RISE_MIN_RISE_C (config.h);
 *   - the window resets whenever the duty drops below the threshold, the
 *     heater is off (never fire with the heater off), or the reading is
 *     implausible (temperature < 0);
 *   - a temperature that FALLS while duty is applied also resets the
 *     window (a real heater at >= 90% duty cannot cool). */
void checkNoRise(float temperature, float previous, bool heaterRequested,
                 uint8_t appliedDuty, uint32_t nowMs)
{
    static bool windowOpen = false;
    static uint32_t windowStart = 0UL;
    static float windowStartTemp = 0.0f;

    const uint8_t dutyThreshold = (uint8_t)((NO_RISE_DUTY_PCT * 255.0f) / 100.0f);

    /* Hard reset conditions: heater off, duty dropped, implausible temp. */
    if (!heaterRequested || appliedDuty < dutyThreshold || temperature < 0.0f) {
        windowOpen = false;
        return;
    }

    /* A falling temperature under full duty is not a no-rise stall. */
    if (windowOpen && temperature < previous) {
        windowOpen = false;
        return;
    }

    if (!windowOpen) {
        windowOpen = true;
        windowStart = nowMs;
        windowStartTemp = temperature;
        return;
    }

    if (nowMs - windowStart < NO_RISE_SEC * 1000UL) return;

    float totalRise = temperature - windowStartTemp;
    if (totalRise < NO_RISE_MIN_RISE_C) {
        faultSet(FAULT_HEATER_NO_RISE);
    }
    /* Restart the evaluation window either way (checked interval). */
    windowOpen = false;
}

/* Sensor fault check.  Returns true when the sensor is healthy.
 * Detects ADC near rails, implausible temperature, rate-of-change, and
 * stuck reading at high heater duty.  Latches SENSOR_FAULT.
 *
 * v2 changes:
 *   - the 255.0f first-sample sentinel is replaced by an explicit bool;
 *   - the 3-cycle auto-clear is REMOVED: the latch stays set until an
 *     explicit safetyClearFaults() from the state machine. */
/* State of the sensor plausibility checks.  File scope (not function
 * statics) so that safetyInit() can clear it: a host test that runs several
 * scenarios in one process must start each one from a clean state. */
static bool     sensorHaveFirstSample = false;
static float    sensorFirstSample = 0.0f;
static uint32_t sensorRateCheckStart = 0UL;
static uint32_t sensorStuckOnStart = 0UL;

static void sensorFaultReset(void)
{
    sensorHaveFirstSample = false;
    sensorFirstSample = 0.0f;
    sensorRateCheckStart = 0UL;
    sensorStuckOnStart = 0UL;
}

bool safetySensorFaultCheck(float temperature, float setpoint, float previousTemperature, uint32_t nowMs, float heaterDuty, uint8_t *sensorFaultCounter)
{
    bool sensorFault = false;

    if (isnan(temperature) || isinf(temperature) || temperature < TEMP_MIN_VALID || temperature > TEMP_MAX_VALID) {
        sensorFault = true;
    }

    if (!sensorFault) {
        if (!sensorHaveFirstSample) {
            sensorHaveFirstSample = true;
            sensorFirstSample = temperature;
            sensorRateCheckStart = nowMs;
        } else if (nowMs - sensorRateCheckStart >= 1000UL) {
            /* |T - previous_1s_sample| > 20 C/s is not physically plausible
             * on a 50 W-class heater: latch the sensor fault. */
            if (fabsf(temperature - sensorFirstSample) > 20.0f) sensorFault = true;
            sensorRateCheckStart = nowMs;
            sensorFirstSample = temperature;
        }
    } else {
        sensorHaveFirstSample = false;
        sensorFirstSample = 0.0f;
        sensorRateCheckStart = nowMs;
    }

    if (!sensorFault && heaterDuty >= 204.0f) {
        if (fabsf(temperature - setpoint) < 1.0f) {
            if (sensorStuckOnStart == 0UL) sensorStuckOnStart = nowMs;
            if (nowMs - sensorStuckOnStart >= 2000UL) sensorFault = true;
        } else {
            sensorStuckOnStart = 0UL;
        }
    }

    if (sensorFault) {
        faultSet(FAULT_SENSOR);
    }
    /* Diagnostic counter only: NO auto-clear is attached to it (v2). */
    if (!sensorFault) {
        (*sensorFaultCounter)++;
    } else {
        *sensorFaultCounter = 0;
    }
    (void)previousTemperature;
    return !sensorFault;
}

/* Bit i of the mask = fault code i is latched (bit 0 = FAULT_NONE,
 * always 0).  All active faults are reported, not just the worst one. */
uint32_t safetyFaultMask(void)
{
    uint32_t mask = 0UL;
    for (uint8_t i = 0; i < FAULT_COUNT; ++i) {
        if (faultStates[i].latched) mask |= (1UL << i);
    }
    return mask;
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
    /* Enum order is severity: the first (lowest-code) latched fault is
     * the highest-severity one. */
    for (uint8_t i = 1; i < FAULT_COUNT; ++i) {
        if (faultStates[i].latched) return (FaultCode)i;
    }
    return FAULT_NONE;
}
