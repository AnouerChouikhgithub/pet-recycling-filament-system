/* state_machine.cpp - Machine state machine.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * States: IDLE, HEATING, READY, RUNNING, PAUSED, COOLING, FAULT.
 * Status names in UART/telemetry map to the backend MachineStatus values:
 *   idle, heating, extruding, paused, error.
 *
 * Operation mode (DEFAULT_OPERATION_MODE in config.h):
 *   OPERATION_MODE_REMOTE_CONTROLLED (default): stays IDLE until a valid
 *     START; link loss pauses the machine (motor stopped).
 *   OPERATION_MODE_LOCAL_AUTONOMOUS: heats to target after boot; motor
 *     only inside the temperature window.  Link loss changes nothing.
 *
 * Link-loss policy is FED now (finding M5 fix): linkHeartbeat() is called
 * on every valid H frame and stateMachineStep() applies the policy.  Safety
 * never depends on the link.
 *
 * v2: "clear" (CMD_CLEAR) is the ONLY path that opens a latched safety
 * fault: it calls safetyClearFaults() and only while the temperature is
 * plausible and below the hard over-temp level.  v2: a LOWERED setpoint
 * arms the runaway suppression window via safetyNoteSetpointChange().
 */

#include "config.h"
#include "state_machine.h"
#include "safety.h"
#include "stepper.h"
#include "protocol.h"   /* NACK_* reason codes */

#include <Arduino.h>
#include <string.h>
#include <math.h>

static MachineState state = SM_IDLE;
static uint8_t operationMode = OPERATION_MODE_LOCAL_AUTONOMOUS;
static float targetC = DEFAULT_TARGET_C;
static float commandedSpeed = MOTOR_SPEED_DEFAULT_STEPS;

/* --- link loss (heartbeat from the ESP32) --------------------------------- */
static volatile uint32_t lastHeartbeatMs = 0;
static volatile bool linkEverSeen = false;

void linkHeartbeat(void)
{
    lastHeartbeatMs = millis();
    linkEverSeen = true;
}

bool linkLostActive(void)
{
    if (!linkEverSeen) return false;          // never linked: no fault spam
    uint32_t last = lastHeartbeatMs;
    return (millis() - last) > (LINK_TIMEOUT_S * 1000UL);
}

void stateMachineSetOperationMode(uint8_t mode)
{
    operationMode = (mode == OPERATION_MODE_REMOTE_CONTROLLED)
        ? OPERATION_MODE_REMOTE_CONTROLLED
        : OPERATION_MODE_LOCAL_AUTONOMOUS;
}
uint8_t stateMachineOperationMode(void) { return operationMode; }

static inline bool temperatureWithinWindow(float temperature)
{
    return temperature >= (targetC - MOTOR_WINDOW_C);
}

bool sensorValid(float temperature)
{
    return temperature >= TEMP_MIN_VALID && temperature <= TEMP_MAX_VALID;
}

bool safetyHealthy(void)
{
    return !safetyFaultActive();
}

/* Gate for the CLEAR command: the reading must be plausible (a dead
 * sensor must not be able to unlock FAULT_SENSOR) and below the hard
 * over-temp level.  safetyClearFaults() re-checks each fault's own
 * condition on top of this. */
static inline bool temperatureSafeForClear(float temperature)
{
    return (temperature >= TEMP_MIN_VALID && temperature <= TEMP_MAX_VALID &&
            temperature < OVERTEMP_FAULT_C);
}

/* --- command application --------------------------------------------------- */

uint8_t stateMachineApplyCommand(const char *type, int32_t value10,
                                 float temperature, bool safetyOk,
                                 float *outTargetC, float *outStepsPerSec)
{
    bool remote = (operationMode == OPERATION_MODE_REMOTE_CONTROLLED);

    /* Fan: value10 is percent * 10.  This only VALIDATES; fan.cpp owns the
     * output and applies the hotend-fan safety floor (accepted does not
     * mean the requested speed is applied: see fanPolicyPercent). */
    if (strcmp(type, CMD_SET_FAN) == 0 ||
        strcmp(type, CMD_SET_FAN_A) == 0 ||
        strcmp(type, CMD_SET_FAN_B) == 0) {
        /* One range for all three fan commands: 0..100 % (value10 = pct*10).
         * fan.cpp still owns the output and the hotend-fan floor. */
        if (value10 < 0 || value10 > 1000) return NACK_INVALID_VALUE;
        return NACK_OK;
    }

    /* Per-channel fan commands: identical range, identical NACK code.  The
     * fan.cpp floor is applied to each channel, so a value inside 0..100 can
     * still be raised by the floor at apply time. */
    if (strcmp(type, CMD_SET_FAN_A) == 0 || strcmp(type, CMD_SET_FAN_B) == 0) {
        if (value10 < 0 || value10 > 1000) return NACK_INVALID_VALUE;
        return NACK_OK;
    }

    if (strcmp(type, CMD_CLEAR) == 0) {
        /* v2: the ONLY explicit fault-clear path.  Refuse while the
         * reading is implausible or still at/above the hard over-temp
         * level.  safetyClearFaults() re-checks each fault's own clearing
         * condition on top of this, so a latch whose condition does not
         * hold simply stays set. */
        if (!temperatureSafeForClear(temperature)) return NACK_UNHEALTHY;
        (void)safetyClearFaults(temperature, stateMachineTargetC());
        return NACK_OK;
    }
    if (strcmp(type, CMD_START) == 0) {
        if (!safetyOk) return NACK_UNHEALTHY;
        if (state == SM_FAULT) return NACK_INVALID_STATE;
        if (remote) {
            /* START = heat to target; motor is engaged later by the
             * READY->RUNNING transition (inside the temperature window). */
            state = SM_HEATING;
        }
        return NACK_OK;
    }
    if (strcmp(type, CMD_PAUSE) == 0) {
        if (state == SM_RUNNING) {
            state = SM_PAUSED;          // motor stops, heater keeps regulating
            return NACK_OK;
        }
        return NACK_INVALID_STATE;
    }
    if (strcmp(type, CMD_RESUME) == 0) {
        if (state == SM_PAUSED) {
            if (!safetyOk) return NACK_UNHEALTHY;
            state = SM_RUNNING;
            return NACK_OK;
        }
        return NACK_INVALID_STATE;
    }
    if (strcmp(type, CMD_STOP) == 0) {
        if (state == SM_IDLE || state == SM_COOLING) return NACK_INVALID_STATE;
        state = SM_COOLING;             // heater + motor off via control path
        return NACK_OK;
    }
    if (strcmp(type, CMD_SET_TARGET_TEMP) == 0) {
        /* value10 is the temperature in 0.1 deg C (integer wire format). */
        float t = (float)value10 / 10.0f;
        if (!(t >= TARGET_MIN_C && t <= TARGET_MAX_C)) return NACK_INVALID_VALUE;
        if (t > OVERTEMP_FAULT_C - 1.0f) return NACK_INVALID_VALUE;
        if (t < targetC) {
            /* v2: a LOWERED setpoint arms the runaway-suppression window
             * (checkRunaway must not fire on a normal cooldown). */
            safetyNoteSetpointChange(millis());
        }
        targetC = t;
        if (outTargetC) *outTargetC = t;
        return NACK_OK;
    }
    if (strcmp(type, CMD_SET_MOTOR_SPEED) == 0) {
        /* value10 carries steps/s * 10 (integer wire format). */
        float s = (float)value10 / 10.0f;
        if (s <= 0.0f) return NACK_INVALID_VALUE;
        if (s < MIN_STEPS_PER_SEC) s = MIN_STEPS_PER_SEC;
        if (s > MAX_STEPS_PER_SEC) s = MAX_STEPS_PER_SEC;
        commandedSpeed = s;
        stepperSetSpeed(s);
        if (outStepsPerSec) *outStepsPerSec = s;
        return NACK_OK;
    }
    return NACK_UNKNOWN_COMMAND;
}

/* --- state machine --------------------------------------------------------- */

void stateMachineStep(float temperature, bool heaterRequested,
                      bool motorRequested, uint32_t nowMs)
{
    (void)motorRequested;
    (void)nowMs;

    bool remote = (operationMode == OPERATION_MODE_REMOTE_CONTROLLED);
    bool sensorOk = sensorValid(temperature);
    bool healthy = safetyHealthy();
    bool linkLost = remote && linkLostActive();

    if (!healthy && state != SM_FAULT) {
        state = SM_FAULT;                    // any latched fault enters FAULT
    }

    switch (state) {
    case SM_IDLE:
        if (remote) break;                   // wait for START
        if (sensorOk && healthy) state = SM_HEATING;
        break;

    case SM_HEATING:
        if (linkLost) { state = SM_PAUSED; break; }
        if (!sensorOk || !healthy) { state = SM_FAULT; break; }
        if (temperature >= targetC) state = SM_READY;
        break;

    case SM_READY:
        if (linkLost) { state = SM_PAUSED; break; }
        if (!sensorOk || !healthy) { state = SM_FAULT; break; }
        if (remote || temperatureWithinWindow(temperature)) state = SM_RUNNING;
        break;

    case SM_RUNNING:
        if (linkLost) { state = SM_PAUSED; break; }
        if (!sensorOk || !healthy) { state = SM_FAULT; break; }
        if (temperature >= HEATER_HIGH_ALARM_C) { state = SM_COOLING; break; }
        if (!heaterRequested && !temperatureWithinWindow(temperature)) {
            state = SM_READY;
        }
        break;

    case SM_PAUSED:
        if (!sensorOk || !healthy) { state = SM_FAULT; break; }
        /* Remote stays paused until RESUME/START; local recovers to HEATING. */
        if (!remote && sensorOk && healthy) state = SM_HEATING;
        break;

    case SM_COOLING:
        if (!sensorOk || !healthy) { state = SM_FAULT; break; }
        if (temperature <= COOL_IDLE_C) state = SM_IDLE;
        break;

    case SM_FAULT:
        if (healthy && temperature < OVERTEMP_FAULT_C) state = SM_COOLING;
        break;

    default:
        state = SM_IDLE;
        break;
    }
}

float stateMachineTargetC(void) { return targetC; }
uint8_t stateMachineGetState(void) { return (uint8_t)state; }
float stateMachineMotorSpeed(void) { return commandedSpeed; }
