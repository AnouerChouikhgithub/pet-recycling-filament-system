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
 * Operation mode (DEFAULT_OPERATION_MODE in config.h, default REMOTE):
 *   OPERATION_MODE_LOCAL_AUTONOMOUS: heats to target after boot; the motor
 *     runs only inside the temperature window (relative to the setpoint).
 *   OPERATION_MODE_REMOTE_CONTROLLED (default): stays IDLE until a valid
 *     START command arrives from the gateway.  Safe bench default: nothing
 *     heats or moves until it is explicitly commanded.
 *
 * Link-loss policy (fed by linkHeartbeat() on every valid H frame, see M5
 * fix): if the ESP32 heartbeat is missing longer than LINK_TIMEOUT_S:
 *   - REMOTE_CONTROLLED: motor stops, machine goes PAUSED (heater keeps
 *     regulating inside the safe window).
 *   - LOCAL_AUTONOMOUS: machine keeps running as configured.
 * Safety never depends on the link.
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

/* Backend command names (exact strings from the MQTT contract).
 * CMD_CLEAR ("clear") is a v2 Mega-side extension: the ONLY way to open
 * a latched fault.  NOTE: the ESP32 gateway does not forward it yet
 * (its knownCommands[] would reject it), so until the gateway is
 * updated the CLEAR command is reachable only over a direct UART link. */
#define CMD_START                 "start"
#define CMD_PAUSE                 "pause"
#define CMD_RESUME                "resume"
#define CMD_STOP                  "stop"
#define CMD_SET_TARGET_TEMP       "setTargetTemperature"
#define CMD_SET_MOTOR_SPEED       "setMotorSpeed"
#define CMD_SET_FAN               "setFan"
/* v2: the two fans can be commanded separately.  Same 0-100 % range and
 * the same fan.cpp floor as setFan; setFan links both again. */
#define CMD_SET_FAN_A             "setFanA"
#define CMD_SET_FAN_B             "setFanB"
#define CMD_SET_FAN_A             "setFanA"
#define CMD_SET_FAN_B             "setFanB"
#define CMD_CLEAR                 "clear"

/* Fan commands: one percent value (0-100 on the wire as value10 0-1000).
 * setFan drives BOTH L298N channels, setFanA drives channel A and setFanB
 * drives channel B.  All three share the same range check and the same
 * NACK_INVALID_VALUE code, and none of them can go below the per-channel
 * safety floor in fan.cpp: accepted does not mean the value is applied. */

void stateMachineSetOperationMode(uint8_t mode);
uint8_t stateMachineOperationMode(void);
void stateMachineStep(float temperature, bool heaterRequested,
                      bool motorRequested, uint32_t nowMs);
float stateMachineTargetC(void);
uint8_t stateMachineGetState(void);

/* --- link heartbeat (finding M5 fix: these are actually called now) ------- */
void linkHeartbeat(void);   // call on every valid H frame from the ESP32
bool linkLostActive(void);  // true while the ESP32 heartbeat is overdue
                            // (the policy runs in stateMachineStep)

/* --- remote command application -------------------------------------------
 * Validate + apply one command.  Returns a NACK_* reason code (0 = OK).
 * Unknown commands return NACK_UNKNOWN_COMMAND; values are
 * validated against config.h limits; FAULT state refuses energy-adding
 * commands.  "clear" explicitly asks the safety layer to open its
 * latches (safetyClearFaults) while the temperature is safe; it is the
 * only caller of that function.  NEVER silently accept an unsupported
 * command. */
uint8_t stateMachineApplyCommand(const char *type, int32_t value10,
                                 float temperature, bool safetyOk,
                                 float *outTargetC, float *outStepsPerSec);

/* Current commanded motor rate (steps/s). */
float stateMachineMotorSpeed(void);

/* Helper predicates (called from the control path). */
bool sensorValid(float temperature);
bool safetyHealthy(void);

#ifdef __cplusplus
}
#endif
