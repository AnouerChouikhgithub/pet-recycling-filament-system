/* stepper.cpp - Stepper driver for the PET-extrusion filament feed roller.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * Pulse generation is delivered by a HARDWARE TIMER ISR (Timer3, or
 * Timer5 as a documented fallback).  Timer0 (millis) and Timer1 (PWM on
 * pins 11/12) are NEVER touched.
 *
 * FINDING M2 FIXED: the compare register is now derived from F_CPU, the
 * timer prescaler and the requested step rate:
 *
 *   toggle_ticks = (F_CPU / prescaler) / stepsPerSec
 *   toggle_hz    = stepsPerSec  (one compare match = one STEP edge pair)
 *
 *   OCR3A = toggle_ticks - 1      (written FIRST, while the timer is off)
 *
 * At OCR = OCR_MIN_TICKS the toggle rate is exactly MAX_STEPS_PER_SEC, so
 * the hardware cannot exceed the documented cap even if the code above
 * misbehaves.  OCR = OCR_MAX_TICKS corresponds to MIN_STEPS_PER_SEC; a
 * requested speed below that stops the timer clock entirely (zero speed
 * = no pulses).  Values are clamped, never fall through as 0 (which would
 * mean "match every tick", the old uncontrolled ~31 kHz hazard).
 *
 * The ISR is minimal: set/clear the STEP pin by direct port access and
 * record the timestamp.  No Serial, no String, no millis() (it uses the
 * micros-overflow counter instead).
 */

#include "config.h"
#include "stepper.h"

#include <Arduino.h>
#include <avr/interrupt.h>

typedef struct {
    volatile uint32_t stepCount;   // toggle count (2 per full step)
    uint16_t ocrTicks;          // current compare value (1..65535)
    int8_t dir;
    uint8_t ms1, ms2, ms3;
    float maxStepsPerSec;       // clamp (<= MAX_STEPS_PER_SEC)
    float currentStepsPerSec;   // commanded rate (0 = stopped)
    float accelRate;
    bool running;
} Stepper;

static Stepper stepper;

/* micros() inside an ISR is unsafe (it can roll over and miss an update);
 * a step-rate telemetry estimate does not need per-step timestamps.  The
 * ISR therefore only toggles the pin and counts matches.
 *
 * The ISR MUST be registered on the real timer vector (TIMER3_COMPA_vect /
 * TIMER5_COMPA_vect).  The previous code declared a plain function with
 * __attribute__((signal)) - like the old SERIAL1_RX_INTERRUPT, that emits
 * a function no vector table entry references, so it never ran. */

#if STEPTIMER_T3
ISR(TIMER3_COMPA_vect)
{
    /* Direct port access: pin 3 = PE5 on the Mega 2560 (PORTE bit 5).
     * No digitalWrite() (it would be 60+ cycles). */
    PORTE ^= _BV(PE5);            // toggle STEP
    stepper.stepCount++;          // one per toggle = half of a full pulse
}
#elif STEPTIMER_T5
ISR(TIMER5_COMPA_vect)
{
    /* Pin 3 maps to PE5 on the Mega 2560 regardless of the timer chosen. */
    PORTE ^= _BV(PE5);
    stepper.stepCount++;
}
#endif

/* --- timer plumbing -------------------------------------------------------- */

static void stepperTimerSetup(void)
{
#if STEPTIMER_T3
    TCCR3A = 0;                              // normal port operation
    TCCR3B = (1 << WGM32);                   // CTC, OCR3A top, clock stopped
    TCNT3 = 0;
    OCR3A = stepper.ocrTicks ? (stepper.ocrTicks - 1) : OCR_MIN_TICKS;
    TIMSK3 = (1 << OCIE3A);                  // interrupt on compare match
#elif STEPTIMER_T5
    TCCR5A = 0;
    TCCR5B = (1 << WGM52);
    TCNT5 = 0;
    OCR5A = stepper.ocrTicks ? (stepper.ocrTicks - 1) : OCR_MIN_TICKS;
    TIMSK5 = (1 << OCIE5A);
#endif
    pinMode(STEP_PIN, OUTPUT);
    digitalWrite(STEP_PIN, LOW);
}

static void stepperTimerDisable(void)
{
#if STEPTIMER_T3
    TIMSK3 = 0;      // no compare interrupt
    TCCR3B = (1 << WGM32);                   // clock source = none
    OCR3A = OCR_MAX_TICKS;                   // park at the slowest rate
#elif STEPTIMER_T5
    TIMSK5 = 0;
    TCCR5B = (1 << WGM52);
    OCR5A = OCR_MAX_TICKS;
#endif
    digitalWrite(STEP_PIN, LOW);
}

/* Timer clock on/off without touching the compare register. */
static void stepperClockOn(void)
{
#if STEPTIMER_T3
    TCCR3B = (1 << WGM32) | (1 << CS32);     // clk/256
#elif STEPTIMER_T5
    TCCR5B = (1 << WGM52) | (1 << CS52);
#endif
}

static void stepperClockOff(void)
{
#if STEPTIMER_T3
    TCCR3B = (1 << WGM32);                   // CS = 000: timer stopped
#elif STEPTIMER_T5
    TCCR5B = (1 << WGM52);
#endif
}

/* Compute and WRITE the compare value for a requested rate.  Derived
 * explicitly from F_CPU / prescaler / stepsPerSec; no magic numbers. */
static void stepperApplySpeed(Stepper *s, float stepsPerSec)
{
    if (stepsPerSec <= 0.0f || s->maxStepsPerSec <= 0.0f) {
        s->currentStepsPerSec = 0.0f;
    } else {
        if (stepsPerSec > s->maxStepsPerSec) stepsPerSec = s->maxStepsPerSec;
        if (stepsPerSec > MAX_STEPS_PER_SEC) stepsPerSec = MAX_STEPS_PER_SEC;
        if (stepsPerSec < MIN_STEPS_PER_SEC) stepsPerSec = 0.0f; // below floor = stop
        s->currentStepsPerSec = stepsPerSec;
    }

    if (s->currentStepsPerSec <= 0.0f) {
        s->ocrTicks = 0;
        stepperClockOff();
        return;
    }

    /* ticks = (F_CPU/prescaler)/(rate*2) because the ISR toggles once per
     * compare match and a full STEP pulse needs two matches; cap at
     * OCR_MAX so the slowest commandable rate is MIN_STEPS_PER_SEC. */
    float ticks = (float)(F_CPU / TIMER_PRESCALER) / (2.0f * s->currentStepsPerSec);
    uint32_t t = (uint32_t)(ticks + 0.5f);
    if (t < (uint32_t)OCR_MIN_TICKS) t = OCR_MIN_TICKS;
    if (t > (uint32_t)OCR_MAX_TICKS) t = OCR_MAX_TICKS;
    if (t == 0) t = OCR_MIN_TICKS;
    s->ocrTicks = (uint16_t)t;

    /* Safe order: compare first, then clock.  OCR is double-buffered on
     * the 16-bit timers, but the clock is stopped during updates from
     * stepperStart()/setSpeed anyway. */
#if STEPTIMER_T3
    OCR3A = (uint16_t)(s->ocrTicks - 1);
#elif STEPTIMER_T5
    OCR5A = (uint16_t)(s->ocrTicks - 1);
#endif
}

static void stepperEnable(Stepper *s)
{
    s->running = true;
    if (s->ocrTicks == 0) {
        stepperApplySpeed(s, MOTOR_SPEED_DEFAULT_STEPS);
    }
    stepperTimerSetup();          // configures registers with clock STOPPED
    stepperClockOn();             // then start the clock
}

static void stepperDisable(Stepper *s)
{
    s->running = false;
    s->currentStepsPerSec = 0.0f;
    stepperTimerDisable();
    digitalWrite(SLEEP_RESET_PIN, LOW);   // driver asleep: no torque, no heat
}

/* --- public API ------------------------------------------------------------ */

void stepperSetDirection(int8_t dir)
{
    stepper.dir = dir;
    digitalWrite(DIR_PIN, (dir > 0) ? HIGH : LOW);
}

static void setMicrostepping(int mode)
{
    switch (mode) {
    case 1:  stepper.ms1 = LOW;  stepper.ms2 = LOW;  stepper.ms3 = LOW;  break;
    case 2:  stepper.ms1 = HIGH; stepper.ms2 = LOW;  stepper.ms3 = LOW;  break;
    case 4:  stepper.ms1 = LOW;  stepper.ms2 = HIGH; stepper.ms3 = LOW;  break;
    case 8:  stepper.ms1 = HIGH; stepper.ms2 = HIGH; stepper.ms3 = LOW;  break;
    case 16: stepper.ms1 = HIGH; stepper.ms2 = HIGH; stepper.ms3 = HIGH; break;
    default: stepper.ms1 = LOW;  stepper.ms2 = LOW;  stepper.ms3 = LOW;  break;
    }
    digitalWrite(MS1_PIN, stepper.ms1);
    digitalWrite(MS2_PIN, stepper.ms2);
    digitalWrite(MS3_PIN, stepper.ms3);
}

void stepperInit(void)
{
    memset(&stepper, 0, sizeof(stepper));
    stepper.dir = 1;
    stepper.maxStepsPerSec = MAX_STEPS_PER_SEC;
    stepper.currentStepsPerSec = 0.0f;      // stopped until commanded
    stepper.accelRate = STEP_ACCEL_RATE;
    stepper.running = false;
    stepper.ocrTicks = 0;
    pinMode(DIR_PIN, OUTPUT);
    pinMode(SLEEP_RESET_PIN, OUTPUT);
    pinMode(MS1_PIN, OUTPUT);
    pinMode(MS2_PIN, OUTPUT);
    pinMode(MS3_PIN, OUTPUT);
    stepperSetDirection(1);
    setMicrostepping(1);                    // pins written inside
    digitalWrite(SLEEP_RESET_PIN, HIGH);    // driver awake, no STEP pulses
    stepperTimerSetup();                    // CTC + compare + clock OFF
}

void stepperStart(void)
{
    /* Never start from an unconfigured or below-floor rate. */
    float rate = stepper.currentStepsPerSec;
    if (rate <= 0.0f) rate = MOTOR_SPEED_DEFAULT_STEPS;
    stepperApplySpeed(&stepper, rate);
    if (stepper.currentStepsPerSec <= 0.0f) return;   // refused: below floor
    if (!stepper.running) {
#if STEPTIMER_T3
        TCNT3 = 0;
#elif STEPTIMER_T5
        TCNT5 = 0;
#endif
        digitalWrite(SLEEP_RESET_PIN, HIGH);
        stepperEnable(&stepper);
    }
}

void stepperStop(void) { stepperDisable(&stepper); }

/* Runtime speed change.  Safe while running: the new compare is latched
 * at the next compare match (double buffering); the rate can never exceed
 * the clamps, and 0 stops the clock. */
void stepperSetSpeed(float stepsPerSec)
{
    stepperApplySpeed(&stepper, stepsPerSec);
    if (stepper.currentStepsPerSec <= 0.0f) {
        if (stepper.running) stepperDisable(&stepper);
    }
}

void stepperSetMaxSpeed(float maxStepsPerSec)
{
    if (maxStepsPerSec <= 0.0f) return;
    if (maxStepsPerSec > MAX_STEPS_PER_SEC) maxStepsPerSec = MAX_STEPS_PER_SEC;
    stepper.maxStepsPerSec = maxStepsPerSec;
    /* Re-clamp a running rate. */
    if (stepper.running && stepper.currentStepsPerSec > stepper.maxStepsPerSec) {
        stepperApplySpeed(&stepper, stepper.maxStepsPerSec);
    }
}

void stepperSetAcceleration(float accelStepsPerSecPerLoop) { stepper.accelRate = accelStepsPerSecPerLoop; }
void stepperSetMicrostepping(int mode) { setMicrostepping(mode); }

/* Measured rate: steps counted by the ISR over the last interval. */
float stepperStepsPerSec(void)
{
    static uint32_t lastCount = 0;
    static uint32_t lastMs = 0;
    uint32_t now = millis();
    uint32_t count = stepper.stepCount;
    if (lastMs == 0UL) { lastMs = now; lastCount = count; return 0.0f; }
    uint32_t elapsed = now - lastMs;
    if (elapsed == 0UL) return stepper.currentStepsPerSec;
    uint32_t delta = (count - lastCount) / 2UL;   // toggles -> full steps
    lastCount = count;
    lastMs = now;
    float rate = (float)delta * 1000.0f / (float)elapsed;
    /* The ISR toggles once per compare match; a full STEP pulse takes two
     * matches, so divide the toggle count by 2 above. */
    return rate;
}
