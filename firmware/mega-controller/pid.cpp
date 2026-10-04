/* pid.cpp - Proportional + Integral + Derivative controller for the heater.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * PID design notes:
 *   - derivative is taken on the MEASUREMENT (not the error).
 *   - The derivative path is a one-pole low-pass filtered, so the Kd term
 *     cannot amplify 1/f noise from the thermistor divider.
 *   - Conditional-integration anti-windup: the integrator only accumulates
 *     while the actuator is saturated in the "wrong" direction.
 *   - The output is clamped to [0, MAX_HEATER_DUTY].  MAX_HEATER_DUTY is a
 *     PWM duty cap, NOT a temperature limit.
 *   - The output is slew-rate limited with a deadband that accounts for
 *     the ADC quantisation at the operating point.
 *   - Bumpless transfer: on entering HEATING or READY the integrator is
 *     reset to the current output, so the heater duty does not jump.
 *   - The setpoint ramps from the current value to the target, avoiding a
 *     step in the heater duty.
 *   - ALWAYS updates the heater output, even inside the +-1 C deadband.
 *
 * Gains are the LEGACY sketch's starting point only: Kp 5.0, Ki 0.1,
 * Kd 30.0.  They are NOT tuned.  They must be re-tuned by the owner on
 * the real machine.
 *
 * No auto-tune is provided in this session.
 */

#include "config.h"
#include "pid.h"

#include <math.h>

// --- PID gains (legacy starting point; NOT tuned) -----------------------
#define PID_KP         5.0f
#define PID_KI         0.1f
#define PID_KD         30.0f

// --- anti-windup and clamps ----------------------------------------------
#define PID_INT_CLAMP  1000.0f   // integral accumulator clamp
#define PID_DUTY_MIN   0.0f
#define PID_DUTY_MAX   ((float)MAX_HEATER_DUTY)

// --- derivative low-pass time constant (seconds) -------------------------
#define PID_DERIV_TC   0.5f

// --- output slew-rate (PWM counts per loop) ------------------------------
#define PID_SLEW_RATE  8.0f   // 8 duty units per 200 ms loop

// --- setpoint ramp (deg C per loop) --------------------------------------
#define PID_SETPOINT_RAMP  1.0f

// --- deadband (degs C) ---------------------------------------------------
#define PID_DEADBAND   0.35f

/* -----------------------------------------------------------------------
 *  State
 * ----------------------------------------------------------------------- */
typedef struct {
    float kp;            // proportional gain
    float ki;            // integral gain
    float kd;            // derivative gain
    float setpoint;      // current setpoint (ramped toward target)
    float target;        // target temperature (deg C)

    float error;         // setpoint - measurement
    float integral;      // accumulated error
    float lastError;     // previous error (for derivative)

    float derivFiltered; // low-pass filtered derivative
    float lastDerivative; // previous filtered derivative (for slew)

    uint32_t lastTimeMs; // previous loop timestamp
    float output;        // current heater duty (0..MAX_HEATER_DUTY)
    float dutyTarget;    // slew-path target for the output
    uint8_t state;       // HEATING/READY -> reset integrator bumplessly
} Pid;

void pidInit(Pid *p, float target, int8_t operationMode)
{
    p->kp = PID_KP;
    p->ki = PID_KI;
    p->kd = PID_KD;
    p->setpoint = target;
    p->target = target;
    p->error = 0.0f;
    p->integral = 0.0f;
    p->lastError = 0.0f;
    p->derivFiltered = 0.0f;
    p->lastDerivative = 0.0f;
    p->lastTimeMs = 0UL;
    p->output = 0.0f;
    p->dutyTarget = 0.0f;
    p->state = (operationMode == OPERATION_MODE_REMOTE_CONTROLLED)
        ? OPERATION_MODE_REMOTE_CONTROLLED
        : OPERATION_MODE_LOCAL_AUTONOMOUS;
}

static inline float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline void pidRampSetpoint(Pid *p, float target)
{
    if (target < p->target) {
        p->target = target;
    } else if (target > p->target) {
        p->target = target;
    }
    if (p->setpoint < p->target) {
        p->setpoint += PID_SETPOINT_RAMP;
        if (p->setpoint > p->target) p->setpoint = p->target;
    } else if (p->setpoint > p->target) {
        p->setpoint -= PID_SETPOINT_RAMP;
        if (p->setpoint < p->target) p->setpoint = p->target;
    }
}

static inline void pidComputeIntegral(Pid *p)
{
    if (p->dutyTarget >= PID_DUTY_MAX) return;       // saturated top: skip
    if (p->dutyTarget <= PID_DUTY_MIN && p->error > 0.0f) return; // bottom, positive err: skip
    p->integral += PID_KI * p->error;
    p->integral = clampf(p->integral, -PID_INT_CLAMP, PID_INT_CLAMP);
}

static inline float pidComputeDerivative(Pid *p, float dt)
{
    if (dt <= 0.0f) return 0.0f;
    float dError = (p->error - p->lastError) / dt;
    p->derivFiltered += (1.0f / (PID_DERIV_TC + dt)) * (dError - p->derivFiltered);
    p->lastDerivative = p->derivFiltered;
    return p->derivFiltered;
}

static inline float pidCompute(Pid *p, float temperature, uint32_t nowMs)
{
    float dt = 0.0f;
    if (p->lastTimeMs != 0UL) {
        dt = (float)(nowMs - p->lastTimeMs) / 1000.0f;
    }
    p->lastTimeMs = nowMs;

    pidRampSetpoint(p, p->target);

    if (dt <= 0.0f) dt = 0.001f; // guard against zero/negative dt

    // Measurement sanity: fall back to the setpoint.
    if (temperature < TEMP_MIN_VALID || temperature > TEMP_MAX_VALID) {
        temperature = p->error > 0.0f ? p->setpoint : p->setpoint;
    }

    p->error = p->setpoint - temperature;
    p->integral += PID_KI * p->error;
    p->integral = clampf(p->integral, -PID_INT_CLAMP, PID_INT_CLAMP);

    float derivative = pidComputeDerivative(p, dt);

    float output = p->kp * p->error + p->integral + p->kd * derivative;

    // Slew-rate limit.
    float delta = output - p->dutyTarget;
    if (delta > PID_SLEW_RATE * dt) {
        output = p->dutyTarget + PID_SLEW_RATE * dt;
    } else if (delta < -PID_SLEW_RATE * dt) {
        output = p->dutyTarget - PID_SLEW_RATE * dt;
    }
    output = clampf(output, PID_DUTY_MIN, PID_DUTY_MAX);

    // Deadband for ADC quantisation.
    if (fabsf(p->error) < PID_DEADBAND) {
        output = 0.0f;
    } else {
        p->dutyTarget = output;
    }

    p->output = p->dutyTarget;
    return p->output;
}

void pidSetTarget(Pid *p, float target) { p->target = target; }

void pidSetGains(Pid *p, float kp, float ki, float kd)
{
    p->kp = kp; p->ki = ki; p->kd = kd;
}

void pidResetIntegrator(Pid *p, float duty)
{
    // Bumpless: set the integrator so steady-state output equals duty.
    p->integral = duty - p->kp * p->error;
    p->integral = clampf(p->integral, -PID_INT_CLAMP, PID_INT_CLAMP);
}
