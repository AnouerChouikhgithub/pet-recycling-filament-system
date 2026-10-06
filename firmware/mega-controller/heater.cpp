/* heater.cpp - BTS7960 H-bridge drive for the PET cartridge heater.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * Driver topology is MATCHED to the legacy sketch:
 *   - both EN pins high (dual-enable, output stage controlled by PWM)
 *   - RPWM = 0, LPWM = duty
 *   - heaterOff() drives both PWM 0 and both EN LOW
 *
 * v2 ordering rule: BOTH PWM channels are written BEFORE the EN pins.
 * The outputs are already at their commanded levels when the bridge is
 * enabled, so enabling can never let a stale/uninitialized PWM level
 * through as an uncontrolled pulse.  heaterOff() writes PWM 0 first and
 * only then drops EN, so shutdown passes through a defined zero-duty
 * state.
 *
 * v2 clamp rule: setHeaterPower() is the SINGLE enforcement point of the
 * MAX_HEATER_DUTY cap (config.h).  Values above the cap are CLAMPED to
 * the cap (the request is not dropped and not treated as "off"); values
 * below 0 clamp to 0.  Callers no longer need their own gate.
 *
 * Timer ownership (from config.h):
 *   Timer1 = PWM on pin 12 (LPWM, OC1B).
 *   Timer0 = millis() AND PWM on pin 13 (RPWM, OC0A) - never re-configure.
 * This sketch never touches Timer0/Timer1 prescalers or modes.
 */

#include "config.h"
#include "heater.h"

#include <Arduino.h>

void setHeaterPower(int duty)
{
    int pwm = duty;
    if (pwm < 0) pwm = 0;
    if (pwm > MAX_HEATER_DUTY) pwm = MAX_HEATER_DUTY;

    /* v2: PWM levels first, enable pins second. */
    analogWrite(RPWM, 0);
    analogWrite(LPWM, pwm);

    digitalWrite(R_EN, HIGH);
    digitalWrite(L_EN, HIGH);
}

void heaterOff(void)
{
    /* v2: force both PWM channels to 0 first (defined zero-duty state),
     * then disable the bridge. */
    analogWrite(RPWM, 0);
    analogWrite(LPWM, 0);

    digitalWrite(R_EN, LOW);
    digitalWrite(L_EN, LOW);
}
