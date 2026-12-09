/* pid.cpp - Proportional + Integral + Derivative controller for the heater.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * PID design notes (v2):
 *   - derivative is taken on the MEASUREMENT (not on the error), so a
 *     setpoint change cannot kick the output through the D term;
 *   - the derivative one-pole low-pass uses alpha = dt/(PID_DERIV_TC+dt):
 *     the old form 1/(TC+dt) was not a proper filter gain (with TC=0.5,
 *     dt=0.2 the old alpha was ~1.43, i.e. amplification instead of
 *     smoothing);
 *   - conditional-integration anti-windup via pidComputeIntegral(): the
 *     integrator only accumulates while the actuator is NOT saturated in
 *     the direction that would worsen the error, and it is TIME-BASED:
 *     integral += Ki*error*dt, so Ki is in 1/s and the loop period no
 *     longer scales the integral action (v2.1);
 *   - PID_INT_CLAMP <= MAX_HEATER_DUTY: even a fully wound integrator
 *     can never demand more than the heater cap;
 *   - the output is clamped to [0, MAX_HEATER_DUTY].  MAX_HEATER_DUTY is
 *     a PWM duty cap, NOT a temperature limit.
 *   - the output is slew-rate limited: only INCREASES are rate-limited.
 *     Decreases fall through immediately, so any safety cut (soft
 *     over-temp, forced 0) reaches the pins on the same cycle instead of
 *     ramping down over several loops;
 *   - Bumpless transfer: on entering HEATING or READY the integrator is
 *     reset to the current output, so the heater duty does not jump.
 *   - The setpoint ramps from the current value to the target, avoiding
 *     a step in the heater duty.
 *   - deadband HOLD (v2.1): inside the +-PID_DEADBAND window the
 *     integrator and the slew target are frozen and the applied duty is
 *     the held dutyTarget (the old code snapped the duty to 0 and back,
 *     chattering around the setpoint).  An implausible temperature still
 *     forces output 0 immediately, before anything else runs.
 *
 * Gains are the LEGACY sketch's starting point only: Kp 5.0, Ki 0.1,
 * Kd 30.0.  They are NOT tuned.  They must be re-tuned by the owner on
 * the real machine.
 *
 * NOTE (v2.1): the integral is now time-based (Ki in 1/s).  At the
 * 200 ms control loop the old per-cycle accumulation (Ki = 0.1 per loop)
 * equalled Ki = 0.5 per second, so the SAME integral action now needs
 * Ki ~ 0.5.  Ki stays 0.1 (weaker integral, more sluggish steady-state
 * correction) until the owner re-tunes on the machine.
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
// v2: integral clamp is bounded by the heater duty cap.  Even a fully
// wound integrator can then never command more than MAX_HEATER_DUTY.
#define PID_INT_CLAMP  ((float)MAX_HEATER_DUTY)
#define PID_DUTY_MIN   0.0f
#define PID_DUTY_MAX   ((float)MAX_HEATER_DUTY)

// --- derivative low-pass time constant (seconds) -------------------------
#define PID_DERIV_TC   0.5f

// --- output slew-rate (duty counts per second) ----------------------------
// Slew units: duty counts per second, multiplied by dt below.  v2
// applies this rate to INCREASES only; decreases pass through at once.
#define PID_SLEW_RATE  8.0f

// --- setpoint ramp (deg C per loop) --------------------------------------
#define PID_SETPOINT_RAMP  1.0f

// --- setpoint lead over the measurement (deg C) ---------------------------
// v2.2: the setpoint may never sit more than this above the reading while
// heating.  Kp saturates at a 51 C error, so a bigger error only buys
// overshoot: the heater then runs at full power far past the target and the
// runaway guard (target + 5 C for 10 s) latches.  Measured on the bench:
// +28.8 C and +8.2 C overshoot at a 60 C target before this clamp.
#define PID_LEAD_MAX_C  10.0f

// --- deadband (degs C) ---------------------------------------------------
#define PID_DEADBAND   0.35f

/* -----------------------------------------------------------------------
 *  Note: the Pid struct definition lives in pid.h so callers can embed it.
 * ----------------------------------------------------------------------- */

void pidInit(Pid *p, float target, int8_t operationMode)
{
    p->kp = PID_KP;
    p->ki = PID_KI;
    p->kd = PID_KD;
    p->setpoint = target;
    p->target = target;
    p->error = 0.0f;
    p->integral = 0.0f;
    p->lastTemperature = 0.0f;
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

/* Conditional anti-windup, TIME-BASED integral (v2.1): the integrator
 * advances only when the actuator is NOT saturated against the error,
 * and accumulates Ki*error*dt so the gain is in 1/s and independent of
 * the control-loop period.  This is the ONE place where it advances. */
static inline void pidComputeIntegral(Pid *p, float dt)
{
    /* v2.3: conditional integration must skip only when the actuator is
     * saturated in the direction the error would push it further.  The old
     * second test was inverted (`error > 0` at the bottom), so a long
     * cooldown wound the integral down to its clamp: measured on the bench,
     * a 120 -> 60 C lowering left the reading at 43 C with the heater still
     * OFF, because the stored integral had to unwind before any duty came
     * back. */
    if (p->dutyTarget >= PID_DUTY_MAX && p->error > 0.0f) return;  // top, wants more: skip
    if (p->dutyTarget <= PID_DUTY_MIN && p->error < 0.0f) return;  // bottom, wants less: skip
    /* v2.5: use the INSTANCE gain, not the compile-time macro.  The struct
     * field p->ki was set by pidInit() and then ignored here, so Ki could not
     * be tuned without editing this file (the thermal simulator showed
     * identical runs for Ki 0.02 and Ki 0.1). */
    p->integral += p->ki * p->error * dt;
    p->integral = clampf(p->integral, -PID_INT_CLAMP, PID_INT_CLAMP);
}

/* Derivative on MEASUREMENT with a one-pole low-pass, alpha = dt/(TC+dt).
 * dT/dt is NEGATIVE while heating, so it is negated for the (heating-
 * positive) output.  Measurement derivative also means a setpoint change
 * can no longer kick the output through the D term. */
static inline float pidComputeDerivative(Pid *p, float temperature, float dt)
{
    if (dt <= 0.0f) {
        p->lastTemperature = temperature;
        return 0.0f;
    }
    float dMeas = (temperature - p->lastTemperature) / dt;
    float alpha = dt / (PID_DERIV_TC + dt);
    p->derivFiltered += alpha * (dMeas - p->derivFiltered);
    p->lastDerivative = p->derivFiltered;
    p->lastTemperature = temperature;
    return p->derivFiltered;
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

float pidCompute(Pid *p, float temperature, uint32_t nowMs)
{
    bool firstCall = (p->lastTimeMs == 0UL);
    float dt = 0.0f;
    if (!firstCall) {
        dt = (float)(nowMs - p->lastTimeMs) / 1000.0f;
    }
    p->lastTimeMs = nowMs;

    pidRampSetpoint(p, p->target);

    /* v2.2: never demand more than PID_LEAD_MAX_C above the measurement. */
    if (p->setpoint > temperature + PID_LEAD_MAX_C) {
        p->setpoint = temperature + PID_LEAD_MAX_C;
    }

    if (dt <= 0.0f) dt = 0.001f; // guard against zero/negative dt

    // SAFETY: never fake the temperature.  An implausible reading -
    // outside [TEMP_MIN_VALID, TEMP_MAX_VALID], and NaN too, because the
    // negated conjunction catches it - forces duty 0 immediately: no
    // error is computed and the integrator does NOT advance, so the
    // heater cannot hold a nonzero duty on a dead sensor.  The control
    // path latches SENSOR_FAULT on the same cycle (safetySensorFaultCheck
    // in safety.cpp); pid.cpp only guarantees the output goes to 0.
    if (!(temperature >= TEMP_MIN_VALID && temperature <= TEMP_MAX_VALID)) {
        p->output = 0.0f;
        p->dutyTarget = 0.0f;
        p->lastTemperature = temperature;
        return 0.0f;
    }

    // v2: seed the measurement derivative on the first call so the boot
    // transient cannot spike the D term.
    if (firstCall) {
        p->lastTemperature = temperature;
    }

    p->error = p->setpoint - temperature;

    /* v2.1 deadband HOLD: inside +-PID_DEADBAND the integrator and the
     * slew target are FROZEN and the applied duty is the held dutyTarget.
     * The old code zeroed only the local output, so the duty snapped to
     * 0 and then back (chatter around the setpoint). */
    bool inDeadband = (fabsf(p->error) < PID_DEADBAND);
    if (!inDeadband) {
        // v2: the ONLY integrator path, with conditional anti-windup.
        pidComputeIntegral(p, dt);
    }

    float derivative = pidComputeDerivative(p, temperature, dt);

    // Kd acts on the measurement slope: while heating, dT/dt < 0, so the
    // term is NEGATED to oppose a fast rise (derivative-on-measurement).
    float output = p->kp * p->error + p->integral - p->kd * derivative;

    // v2 slew-rate limit: INCREASES ONLY.  A decrease must reach the
    // pins immediately, so a safety cut is never slowed by the slew path.
    float maxRise = PID_SLEW_RATE * dt;
    if (output > p->dutyTarget + maxRise) {
        output = p->dutyTarget + maxRise;
    }
    output = clampf(output, PID_DUTY_MIN, PID_DUTY_MAX);

    // v2.1: HOLD inside the deadband (applied duty = held dutyTarget);
    // outside it the slew target tracks the computed output as before.
    if (inDeadband) {
        output = p->dutyTarget;
    } else {
        p->dutyTarget = output;
    }

    p->output = p->dutyTarget;
    return p->output;
}

void pidSetTarget(Pid *p, float target) { p->target = target; }
