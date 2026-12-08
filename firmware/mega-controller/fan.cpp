/* fan.cpp - see fan.h.  Status: UNTESTED on hardware. */
#include <Arduino.h>
#include "config.h"
#include "fan.h"

/* Boot default: full speed on BOTH channels (hotend-fan safety dependency). */
static float requestedA = 100.0f;
static float requestedB = 100.0f;
static float appliedA   = 100.0f;
static float appliedB   = 100.0f;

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

/* One L298N channel: drive it forward at pct.  IN pins are re-written every
 * call so a channel can never be left in an undefined direction. */
static void driveChannel(uint8_t enPin, uint8_t in1Pin, uint8_t in2Pin, float pct)
{
    digitalWrite(in1Pin, HIGH);
    digitalWrite(in2Pin, LOW);
    int pwm = (int)(pct * 255.0f / 100.0f + 0.5f);
    if (pwm < 0) pwm = 0;
    if (pwm > 255) pwm = 255;
    analogWrite(enPin, pwm);
}

void fanInit(void)
{
    pinMode(FAN_A_IN1_PIN, OUTPUT);
    pinMode(FAN_A_IN2_PIN, OUTPUT);
    pinMode(FAN_B_IN3_PIN, OUTPUT);
    pinMode(FAN_B_IN4_PIN, OUTPUT);
    pinMode(FAN_A_EN_PIN, OUTPUT);
    pinMode(FAN_B_EN_PIN, OUTPUT);
    requestedA = 100.0f;
    requestedB = 100.0f;
    appliedA = 100.0f;
    appliedB = 100.0f;
    driveChannel(FAN_A_EN_PIN, FAN_A_IN1_PIN, FAN_A_IN2_PIN, 100.0f);
    driveChannel(FAN_B_EN_PIN, FAN_B_IN3_PIN, FAN_B_IN4_PIN, 100.0f);
}

/* setFan: link both channels to ONE value. */
bool fanSetRequested(float percent)
{
    if (!(percent >= 0.0f && percent <= 100.0f)) return false;
    requestedA = percent;
    requestedB = percent;
    return true;
}

bool fanSetRequestedA(float percent)
{
    if (!(percent >= 0.0f && percent <= 100.0f)) return false;
    requestedA = percent;
    return true;
}

bool fanSetRequestedB(float percent)
{
    if (!(percent >= 0.0f && percent <= 100.0f)) return false;
    requestedB = percent;
    return true;
}

float fanRequestedPercent(void)
{
    return (requestedA > requestedB) ? requestedA : requestedB;
}

float fanRequestedPercentA(void) { return requestedA; }
float fanRequestedPercentB(void) { return requestedB; }

float fanApply(bool machineIdle, float tempC, bool sensorOk, bool faultActive)
{
    /* The SAME policy, applied to each channel with its own request: the floor
     * can only ever raise a channel, never lower one. */
    appliedA = fanPolicyPercent(requestedA, machineIdle, tempC, sensorOk,
                                faultActive);
    appliedB = fanPolicyPercent(requestedB, machineIdle, tempC, sensorOk,
                                faultActive);
    driveChannel(FAN_A_EN_PIN, FAN_A_IN1_PIN, FAN_A_IN2_PIN, appliedA);
    driveChannel(FAN_B_EN_PIN, FAN_B_IN3_PIN, FAN_B_IN4_PIN, appliedB);
    return fanAppliedPercent();
}

float fanAppliedPercent(void)
{
    return (appliedA > appliedB) ? appliedA : appliedB;
}

float fanAppliedPercentA(void) { return appliedA; }
float fanAppliedPercentB(void) { return appliedB; }
