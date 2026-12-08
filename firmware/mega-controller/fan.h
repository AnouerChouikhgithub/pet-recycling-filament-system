/* fan.h - L298N fan driver with a hotend-fan safety floor.
 * Status: UNTESTED on hardware.
 *
 * Two 12 V DC fans on an L298N: channel A (ENA/IN1/IN2) and channel B
 * (ENB/IN3/IN4).  Each channel follows its OWN requested speed (setFanA /
 * setFanB), and `setFan` links them again (one value for both).
 *
 * The requested speed (percent) only takes effect while the machine is IDLE
 * and cold.  In every other situation the fans run at 100 %: any non-IDLE
 * state, any latched fault, an invalid sensor, or a temperature at or above
 * FAN_FORCE_ABOVE_C.  The floor is applied to EACH channel by
 * fanPolicyPercent(), which stays the single policy for both.  The hotend fan
 * is a safety dependency (docs/safety-analysis.md): heat creep can destroy the
 * heater.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

/* Pure policy (no I/O, host-testable): the percent that is APPLIED for ONE
 * channel.  This is the floor: no command can lower it. */
float fanPolicyPercent(float requested, bool machineIdle, float tempC,
                       bool sensorOk, bool faultActive);

void  fanInit(void);                       /* pins + 100 % on both channels */
/* setFan: ONE value for both channels (they are linked again). */
bool  fanSetRequested(float percent);      /* false when outside 0..100 */
/* setFanA / setFanB: one channel only, the other keeps its own value. */
bool  fanSetRequestedA(float percent);
bool  fanSetRequestedB(float percent);

float fanRequestedPercent(void);           /* max(A, B), the linked request */
float fanRequestedPercentA(void);
float fanRequestedPercentB(void);

/* Evaluate the policy per channel, drive the outputs, return max(applied A,
 * applied B) - the value the T frame carries as fanPct. */
float fanApply(bool machineIdle, float tempC, bool sensorOk, bool faultActive);
float fanAppliedPercent(void);             /* max(A, B) */
float fanAppliedPercentA(void);
float fanAppliedPercentB(void);
