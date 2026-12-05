/*
 * motor_speed.h - Motor speed unit contract (PERCENT <-> steps/s).
 *
 * SHARED CONTRACT (identical in backend, dashboard, gateway and Mega):
 *   - setMotorSpeed and the telemetry field motorSpeed are PERCENT, 0-100.
 *   - 100 % = 2500 steps/s, so 1 % = 25 steps/s.
 *   - ONLY this ESP32 gateway converts.  The Mega UART protocol stays in
 *     steps/s (value10 = steps/s * 10).
 *   - 0 % is NOT a speed: it is rejected explicitly (use stop or pause).
 *     motorSpeedPercentValid() is the single validation predicate, so the
 *     gateway and the host tests cannot drift apart.
 *
 * Deliberately dependency-free (no Arduino/config.h include) so the host
 * tests in firmware/tests/host can compile it on a PC.
 */

#pragma once

#define MOTOR_SPEED_PERCENT_MAX    100
#define MOTOR_SPEED_FULL_STEPS     2500.0f
/* 2500 steps/s / 100 % = 25 steps/s per percent. */
#define MOTOR_SPEED_STEPS_PER_PCT  (MOTOR_SPEED_FULL_STEPS / (float)MOTOR_SPEED_PERCENT_MAX)

/* True for a commandable speed: strictly above 0 and at most 100 %.
 * NaN fails the first comparison, so it is rejected too. */
static inline bool motorSpeedPercentValid(float percent)
{
    return (percent > 0.0f) && (percent <= (float)MOTOR_SPEED_PERCENT_MAX);
}

/* PERCENT -> steps/s for the Mega.  Clamped to 100 %; 0 (or less) -> 0. */
static inline float motorPercentToSteps(float percent)
{
    if (!(percent > 0.0f)) return 0.0f;
    if (percent > (float)MOTOR_SPEED_PERCENT_MAX) {
        percent = (float)MOTOR_SPEED_PERCENT_MAX;
    }
    return percent * MOTOR_SPEED_STEPS_PER_PCT;
}

/* steps/s -> PERCENT for telemetry: rounded to the nearest percent and
 * clamped to 0..100.  A negative/NaN rate reports 0, never a wild value. */
static inline int motorStepsToPercent(float stepsPerSec)
{
    if (!(stepsPerSec > 0.0f)) return 0;
    float percent = stepsPerSec / MOTOR_SPEED_STEPS_PER_PCT;
    int rounded = (int)(percent + 0.5f);
    if (rounded < 0) return 0;
    if (rounded > MOTOR_SPEED_PERCENT_MAX) return MOTOR_SPEED_PERCENT_MAX;
    return rounded;
}
