/* fan.h - L298N fan driver with a hotend-fan safety floor.
 * Status: UNTESTED on hardware.
 *
 * Two 12 V DC fans on an L298N: channel A (ENA/IN1/IN2) and channel B
 * (ENB/IN3/IN4), both driven forward and both following ONE speed.
 * The requested speed (setFan, percent) only takes effect while the
 * machine is IDLE and cold.  In every other situation the fans run at
 * 100 %: any non-IDLE state, any latched fault, an invalid sensor, or a
 * temperature at or above FAN_FORCE_ABOVE_C.  The hotend fan is a safety
 * dependency (docs/safety-analysis.md): heat creep can destroy the heater.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

/* Pure policy (no I/O, host-testable): the percent that is APPLIED. */
float fanPolicyPercent(float requested, bool machineIdle, float tempC,
                       bool sensorOk, bool faultActive);

void  fanInit(void);                       /* pins + 100 % on boot */
bool  fanSetRequested(float percent);      /* false when outside 0..100 */
float fanRequestedPercent(void);
/* Evaluate the policy, drive the outputs, return the applied percent. */
float fanApply(bool machineIdle, float tempC, bool sensorOk, bool faultActive);
float fanAppliedPercent(void);
