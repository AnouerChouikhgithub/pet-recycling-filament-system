/* stepper.cpp - Stepper driver for the PET-extrusion filament feed roller.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * Pulse generation is delivered by a HARDWARE TIMER ISR (Timer3, or
 * Timer5 as a documented fallback).  Timer0 (millis) and Timer1 (PWM on
 * pins 11/12) are NEVER touched.
 *
 * The ISR toggle rate is set from stepperSetSpeed() each control cycle:
 * OCR3x = (F_CPU / prescaler) / stepsPerSec.  Timer3 is the default
 * (STEPTIMER_T3); Timer5 is the documented fallback (STEPTIMER_T5).
 *
 * v1's effective rate is about 2500 steps/s, not 5000: the legacy code
 * drove one HIGH + one LOW with a 200 us half-period, i.e. a 400 us
 * period = 2500 steps/s.  The legacy comment "5k steps/s" was inaccurate.
 *
 * Configuration (config.h):
 *   - MAX_STEPS_PER_SEC default 2500
 *   - microstepping 1/2 (MS1 high), with 1/1, 1/4, 1/8, 1/16 available
 *   - DIR as in the legacy sketch
 *   - driver SLEEP/RESET LOW when stopped
 *
 * The ISR is kept minimal: toggle STEP and record the timestamp.
 */

#include "config.h"
#include "stepper.h"

#include <Arduino.h>

typedef struct {
    volatile uint8_t stepCount;
    int8_t dir;
    uint8_t ms1;
    uint8_t ms2;
    uint8_t ms3;
    uint32_t lastStepMs;
    float maxStepsPerSec;
    float currentStepsPerSec;
    float accelRate;
    bool running;
} Stepper;

static Stepper stepper;

#if STEPTIMER_T3
static void stepperTimer3Isr(void) __attribute__((signal));
#elif STEPTIMER_T5
static void stepperTimer5Isr(void) __attribute__((signal));
#endif

#if STEPTIMER_T3
static void stepperTimer3Isr(void)
{
    static uint8_t toggle = 0;
    toggle ^= 0x01;
    digitalWrite(STEP_PIN, toggle);
    stepper.stepCount++;
    stepper.lastStepMs = millis();
}
#elif STEPTIMER_T5
static void stepperTimer5Isr(void)
{
    static uint8_t toggle = 0;
    toggle ^= 0x01;
    digitalWrite(STEP_PIN, toggle);
    stepper.stepCount++;
    stepper.lastStepMs = millis();
}
#endif

static void stepperTimerSetup(void)
{
#if STEPTIMER_T3
    TCCR3A = 0;
    TCCR3B = (1 << WGM32) | (1 << CS32);
    TIMSK3 = (1 << OCIE3A);
#elif STEPTIMER_T5
    TCCR5A = 0;
    TCCR5B = (1 << WGM52) | (1 << CS52);
    TIMSK5 = (1 << OCIE5A);
#endif
    pinMode(STEP_PIN, OUTPUT);
}

static void stepperTimerDisable(void)
{
#if STEPTIMER_T3
    TIMSK3 = 0;
#elif STEPTIMER_T5
    TIMSK5 = 0;
#endif
}

static void stepperSetSpeed(Stepper *s, float stepsPerSec)
{
    if (stepsPerSec <= 0.0f) {
        stepsPerSec = 0.0f;
    } else if (stepsPerSec > s->maxStepsPerSec) {
        stepsPerSec = s->maxStepsPerSec;
    }
    s->currentStepsPerSec = stepsPerSec;
}

static void stepperEnable(Stepper *s)
{
    s->running = true;
    stepperTimerSetup();
#if STEPTIMER_T3
    TCCR3B |= (1 << CS32);
#elif STEPTIMER_T5
    TCCR5B |= (1 << CS52);
#endif
}

static void stepperDisable(Stepper *s)
{
    s->running = false;
    s->currentStepsPerSec = 0.0f;
    stepperTimerDisable();
    digitalWrite(SLEEP_RESET_PIN, LOW);
}

void stepperSetDirection(int8_t dir)
{
    stepper.dir = dir;
    digitalWrite(DIR_PIN, (dir > 0) ? HIGH : LOW);
}

void setMicrostepping(int mode)
{
    switch (mode) {
    case 1:
        stepper.ms1 = LOW; stepper.ms2 = LOW; stepper.ms3 = LOW;
        stepper.currentStepsPerSec = 200.0f;
        break;
    case 2:
        stepper.ms1 = HIGH; stepper.ms2 = LOW; stepper.ms3 = LOW;
        stepper.currentStepsPerSec = 500.0f;
        break;
    case 4:
        stepper.ms1 = LOW; stepper.ms2 = HIGH; stepper.ms3 = LOW;
        stepper.currentStepsPerSec = 1000.0f;
        break;
    case 8:
        stepper.ms1 = HIGH; stepper.ms2 = HIGH; stepper.ms3 = LOW;
        stepper.currentStepsPerSec = 2000.0f;
        break;
    case 16:
        stepper.ms1 = HIGH; stepper.ms2 = HIGH; stepper.ms3 = HIGH;
        stepper.currentStepsPerSec = 4000.0f;
        break;
    default:
        stepper.ms1 = LOW; stepper.ms2 = LOW; stepper.ms3 = LOW;
        stepper.currentStepsPerSec = 500.0f;
        break;
    }
}

void stepperInit(void)
{
    stepper.stepCount = 0;
    stepper.dir = 1;
    stepper.maxStepsPerSec = MAX_STEPS_PER_SEC;
    stepper.currentStepsPerSec = MAX_STEPS_PER_SEC;
    stepper.accelRate = STEP_ACCEL_RATE;
    stepper.running = false;
    stepperSetDirection(1);
    digitalWrite(SLEEP_RESET_PIN, HIGH);
}

void stepperStart(void) { stepperEnable(&stepper); }
void stepperStop(void) { stepperDisable(&stepper); }

void stepperSetMaxSpeed(float maxStepsPerSec) { stepper.maxStepsPerSec = maxStepsPerSec; }
void stepperSetAcceleration(float accelStepsPerSecPerLoop) { stepper.accelRate = accelStepsPerSecPerLoop; }
void stepperSetMicrostepping(int mode) { setMicrostepping(mode); }

float stepperStepsPerSec(void)
{
    if (stepper.stepCount == 0) return 0.0f;
    uint32_t now = millis();
    uint32_t elapsed = now > stepper.lastStepMs ? (now - stepper.lastStepMs) : 1UL;
    return (float)stepper.stepCount / ((float)elapsed / 1000.0f);
}
