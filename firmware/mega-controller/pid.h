/* pid.h - PID controller API.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 */

#pragma once

#include <stdint.h>

#define OPERATION_MODE_LOCAL_AUTONOMOUS   0
#define OPERATION_MODE_REMOTE_CONTROLLED  1

/* PID state is allocated by the caller.  The struct is COMPLETE here (not
 * just forward-declared) so other modules can embed a Pid instance. */
struct Pid {
    float kp;             // proportional gain
    float ki;             // integral gain
    float kd;             // derivative gain
    float setpoint;       // current setpoint (ramped toward target)
    float target;         // target temperature (deg C)

    float error;          // setpoint - measurement
    float integral;       // accumulated error
    float lastError;      // retained for compatibility: the v2 derivative
                          // path no longer uses the error difference
    float lastTemperature; // previous measurement (v2: derivative is taken
                          // on the measurement, not on the error)

    float derivFiltered;  // low-pass filtered derivative
    float lastDerivative; // previous filtered derivative (for slew)

    uint32_t lastTimeMs;  // previous loop timestamp
    float output;         // current heater duty (0..MAX_HEATER_DUTY)
    float dutyTarget;     // slew-path target for the output

    uint8_t state;        // operation mode (OPERATION_MODE_*)
};

#ifdef __cplusplus
extern "C" {
#endif

void pidInit(Pid *p, float target, int8_t operationMode);
void pidSetTarget(Pid *p, float target);
void pidSetGains(Pid *p, float kp, float ki, float kd);
void pidResetIntegrator(Pid *p, float duty);
float pidCompute(Pid *p, float temperature, uint32_t nowMs);

#ifdef __cplusplus
}
#endif
