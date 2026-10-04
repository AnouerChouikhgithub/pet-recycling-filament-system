/* heater.cpp - BTS7960 H-bridge drive for the PET cartridge heater.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * Driver topology is MATCHED to the legacy sketch:
 *   - both EN pins high (dual-enable, output stage controlled by PWM)
 *   - RPWM = 0, LPWM = duty
 *   - heaterOff() drives both EN LOW and both PWM 0
 *
 * Timer ownership (from config.h):
 *   Timer1 = PWM on pins 11 (LPWM) and 12 (RPWM).
 *   Timer0 = millis() (must never be re-configured).
 * This sketch never touches Timer0/Timer1 prescalers or modes.
 */

#include "config.h"
#include "heater.h"

#include <Arduino.h>

void setHeaterPower(int duty)
{
    int pwm = duty;
    if (pwm < 0) pwm = 0;
    if (pwm > 255) pwm = 255;

    digitalWrite(R_EN, HIGH);
    digitalWrite(L_EN, HIGH);
    analogWrite(RPWM, 0);
    analogWrite(LPWM, pwm);
}

void heaterOff(void)
{
    digitalWrite(R_EN, LOW);
    digitalWrite(L_EN, LOW);
    analogWrite(RPWM, 0);
    analogWrite(LPWM, 0);
}
