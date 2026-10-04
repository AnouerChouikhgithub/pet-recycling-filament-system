/* pid.h - PID controller API.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define OPERATION_MODE_LOCAL_AUTONOMOUS   0
#define OPERATION_MODE_REMOTE_CONTROLLED  1

/* PID state is allocated by the caller. */
typedef struct Pid Pid;

void pidInit(Pid *p, float target, int8_t operationMode);
void pidSetTarget(Pid *p, float target);
void pidSetGains(Pid *p, float kp, float ki, float kd);
void pidResetIntegrator(Pid *p, float duty);
float pidCompute(Pid *p, float temperature, uint32_t nowMs);

#ifdef __cplusplus
}
#endif
