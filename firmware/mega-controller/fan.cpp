/* fan.cpp - see fan.h.  Status: UNTESTED on hardware. */
#include <Arduino.h>
#include "config.h"
#include "fan.h"

static float requestedPct = 100.0f;   /* boot default: full speed */
static float appliedPct   = 100.0f;

float fanPolicyPercent(float requested, bool machineIdle, float tempC,
                       bool sensorOk, bool faultActive)
{
    /* Safety floor first: it can never be lowered by a command. */
    if (!sensorOk || faultActive || !machineIdle ||
        !(tempC < FAN_FORCE_ABOVE_C)) {          /* NaN also forces 100 */
        return 100.0f;
    }
    if (!(requested > 0.0f)) return 0.0f;        /* off (cold + idle only) */
    if (requested < FAN_MIN_RUN_PCT) return FAN_MIN_RUN_PCT;  /* no stall */
    if (requested > 100.0f) return 100.0f;
    return requested;
}

static void drive(float pct)
{
    /* Forward on both channels, re-written every call. */
    digitalWrite(FAN_A_IN1_PIN, HIGH);
    digitalWrite(FAN_A_IN2_PIN, LOW);
    digitalWrite(FAN_B_IN3_PIN, HIGH);
    digitalWrite(FAN_B_IN4_PIN, LOW);
    int pwm = (int)(pct * 255.0f / 100.0f + 0.5f);
    if (pwm < 0) pwm = 0;
    if (pwm > 255) pwm = 255;
    analogWrite(FAN_A_EN_PIN, pwm);
    analogWrite(FAN_B_EN_PIN, pwm);
}

void fanInit(void)
{
    pinMode(FAN_A_IN1_PIN, OUTPUT);
    pinMode(FAN_A_IN2_PIN, OUTPUT);
    pinMode(FAN_B_IN3_PIN, OUTPUT);
    pinMode(FAN_B_IN4_PIN, OUTPUT);
    pinMode(FAN_A_EN_PIN, OUTPUT);
    pinMode(FAN_B_EN_PIN, OUTPUT);
    requestedPct = 100.0f;
    appliedPct = 100.0f;
    drive(100.0f);
}

bool fanSetRequested(float percent)
{
    if (!(percent >= 0.0f && percent <= 100.0f)) return false;
    requestedPct = percent;
    return true;
}

float fanRequestedPercent(void) { return requestedPct; }

float fanApply(bool machineIdle, float tempC, bool sensorOk, bool faultActive)
{
    appliedPct = fanPolicyPercent(requestedPct, machineIdle, tempC, sensorOk,
                                  faultActive);
    drive(appliedPct);
    return appliedPct;
}

float fanAppliedPercent(void) { return appliedPct; }
