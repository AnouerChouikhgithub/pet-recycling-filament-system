/* state_machine.cpp - Machine state machine.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * States: IDLE, HEATING, READY, RUNNING, PAUSED, COOLING, FAULT.
 * Status names in UART/telemetry map to the backend MachineStatus values:
 *   idle, heating, extruding, paused, error.
 *
 * Operation mode (compile-time constant):
 *   OPERATION_MODE_LOCAL_AUTONOMOUS (default): heat to target after boot
 *   and the motor runs only inside the temperature window (relative to the
 *   setpoint).  Match v1 close.
 *   OPERATION_MODE_REMOTE_CONTROLLED: stays IDLE until a valid START.
 *
 * Link-loss policy: if the ESP32 heartbeat is missing longer than
 * LINK_TIMEOUT_S, default 5 s:
 *   - REMOTE_CONTROLLED: motor stops, machine goes PAUSED (heater keeps
 *                         regulating inside the safe window).
 *   - LOCAL_AUTONOMOUS: machine keeps running as configured.
 * Safety never depends on the link.
 */

#include "config.h"
#include "state_machine.h"

#include <Arduino.h>

typedef enum {
    SM_IDLE = 0,
    SM_HEATING,
    SM_READY,
    SM_RUNNING,
    SM_PAUSED,
    SM_COOLING,
    SM_FAULT,
    SM_COUNT
} MachineState;

static volatile uint32_t heartbeatLostMs = 0UL;
static volatile uint8_t linkLostCount = 0;

void linkLostStart(void)
{
    heartbeatLostMs = millis();
    linkLostCount = 0;
}

void linkLostUpdate(void)
{
    if (heartbeatLostMs != 0UL) {
        uint32_t elapsed = millis() - heartbeatLostMs;
        if (elapsed > LINK_TIMEOUT_S * 1000UL) {
            linkLostCount++;
            if (linkLostCount >= 3) {
                heartbeatLostMs = 0UL;
            }
        } else {
            linkLostCount = 0;
        }
    }
}

static MachineState state = SM_IDLE;
static uint8_t operationMode = OPERATION_MODE_LOCAL_AUTONOMOUS;

void stateMachineSetOperationMode(uint8_t mode)
{
    operationMode = (mode == OPERATION_MODE_REMOTE_CONTROLLED)
        ? OPERATION_MODE_REMOTE_CONTROLLED
        : OPERATION_MODE_LOCAL_AUTONOMOUS;
}
uint8_t stateMachineOperationMode(void)
{
    return operationMode;
}

static inline bool canTransitionFrom(MachineState from, MachineState to)
{
    if (from == to) return true;
    switch (from) {
    case SM_IDLE:
        return to == SM_HEATING;
    case SM_HEATING:
        return to == SM_READY || to == SM_FAULT || to == SM_COOLING;
    case SM_READY:
        return to == SM_RUNNING || to == SM_FAULT || to == SM_IDLE;
    case SM_RUNNING:
        return to == SM_PAUSED || to == SM_COOLING || to == SM_FAULT;
    case SM_PAUSED:
        return to == SM_HEATING || to == SM_READY || to == SM_RUNNING || to == SM_FAULT;
    case SM_COOLING:
        return to == SM_IDLE || to == SM_FAULT;
    case SM_FAULT:
        return to == SM_IDLE;
    default:
        return false;
    }
}

static inline bool sensorValid(float temperature)
{
    return temperature >= TEMP_MIN_VALID && temperature <= TEMP_MAX_VALID;
}

static inline bool safetyHealthy(void)
{
    return !safetyFaultActive();
}

/* Relative motor window: temperature >= (setpoint - MOTOR_WINDOW_C). */
static inline bool temperatureWithinWindow(float temperature)
{
    return temperature >= (stateMachineTargetC() - MOTOR_WINDOW_C);
}

void stateMachineStep(float temperature, bool heaterRequested,
                      bool motorRequested, uint32_t nowMs)
{
    MachineState next = state;

    switch (state) {
    case SM_IDLE:
        if (operationMode == OPERATION_MODE_LOCAL_AUTONOMOUS) {
            if (sensorValid(temperature) && safetyHealthy()) next = SM_HEATING;
        } else {
            next = SM_IDLE;
        }
        break;

    case SM_HEATING:
        if (sensorValid(temperature) && safetyHealthy()) {
            if (temperature >= stateMachineTargetC()) next = SM_READY;
        } else {
            next = SM_COOLING;
        }
        break;

    case SM_READY:
        if (operationMode == OPERATION_MODE_LOCAL_AUTONOMOUS &&
            temperatureWithinWindow(temperature)) {
            next = SM_RUNNING;
        }
        break;

    case SM_RUNNING:
        if (!motorRequested && !heaterRequested) {
            next = SM_IDLE;
        } else if (!sensorValid(temperature) || !safetyHealthy()) {
            next = SM_FAULT;
        } else if (temperature <= 0.0f || temperature >= HEATER_HIGH_ALARM_C) {
            next = SM_COOLING;
        } else if (temperature >= stateMachineTargetC()) {
            next = temperatureWithinWindow(temperature) ? SM_RUNNING : SM_READY;
        }
        break;

    case SM_PAUSED:
        if (operationMode == OPERATION_MODE_LOCAL_AUTONOMOUS) {
            next = SM_COOLING;
        } else {
            next = SM_PAUSED;
        }
        break;

    case SM_COOLING:
        if (temperature <= 0.0f) {
            next = SM_IDLE;
        } else if (!sensorValid(temperature) || !safetyHealthy()) {
            next = SM_FAULT;
        }
        break;

    case SM_FAULT:
        if (safetyHealthy() && temperature < OVERTEMP_FAULT_C) {
            next = SM_IDLE;
        }
        break;

    default:
        next = SM_IDLE;
        break;
    }
    state = next;
}

float stateMachineTargetC(void)
{
    return DEFAULT_TARGET_C;
}

uint8_t stateMachineGetState(void)
{
    return (uint8_t)state;
}

void linkLostOn(void)
{
    heartbeatLostMs = millis();
    linkLostCount = 0;
}

void linkLostOff(void)
{
    heartbeatLostMs = 0UL;
}

bool linkLostActive(void)
{
    if (heartbeatLostMs == 0UL) return false;
    return (millis() - heartbeatLostMs) >= (LINK_TIMEOUT_S * 1000UL);
}
