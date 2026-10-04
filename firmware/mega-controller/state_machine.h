/* state_machine.h - Machine state machine API.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * States: IDLE, HEATING, READY, RUNNING, PAUSED, COOLING, FAULT.
 * Status names in UART/telemetry map to the backend MachineStatus values:
 *   idle, heating, extruding, paused, error.
 *   (FAULT is surfaced as a latch plus the FIRMWARE_FAULT event, not as a
 *   backend machine status.)
 *
 * Operation mode:
 *   OPERATION_MODE_LOCAL_AUTONOMOUS (default): heat to target after boot;
 *   the motor runs only inside the temperature window (relative to the
 *   setpoint).  Match v1 close.
 *   OPERATION_MODE_REMOTE_CONTROLLED: stays IDLE until a valid START.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPERATION_MODE_LOCAL_AUTONOMOUS   0
#define OPERATION_MODE_REMOTE_CONTROLLED  1

/* Machine states.  Public so the control path can compare against them
 * (e.g. motor only while SM_RUNNING); values map to backend statuses. */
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

void stateMachineSetOperationMode(uint8_t mode);
uint8_t stateMachineOperationMode(void);
void stateMachineStep(float temperature, bool heaterRequested,
                      bool motorRequested, uint32_t nowMs);
float stateMachineTargetC(void);
uint8_t stateMachineGetState(void);
bool linkLostActive(void);

/* Helper predicates (called from the control path). */
bool sensorValid(float temperature);
bool safetyHealthy(void);

#ifdef __cplusplus
}
#endif
