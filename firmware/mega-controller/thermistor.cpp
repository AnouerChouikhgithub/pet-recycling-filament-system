/* thermistor.cpp - Temperature sensing for the PET extruder heater.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * V1 divider topology: thermistor to VCC, series resistor to GND,
 * R_th = Rs * (Vcc / V - 1).
 * TODO(anouer): confirm VALUE and topology on the real board.
 */

#include "thermistor.h"
#include "config.h"

#include <Arduino.h>

/* --- Oversample: THERMISTOR_OVERSAMPLE reads averaged per cycle -------- */
static int gatherAdcValues(void)
{
    int sum = 0;
    for (uint8_t i = 0; i < THERMISTOR_OVERSAMPLE; ++i) {
        sum += analogRead(THERMISTOR_PIN);
    }
    return sum;
}

/* Average raw ADC value, or -1 on a fault (ADC near both rails). */
int thermistorRead(void)
{
    int adc = gatherAdcValues() / (int)THERMISTOR_OVERSAMPLE;
    if (adc < ADC_MIN_VALID || adc > ADC_MAX_VALID) {
        return -1; // rail / invalid
    }
    return adc;
}

/* Convert an ADC value to Celsius.  -273.15f = open/rail short. */
float thermistorToCelsius(uint16_t adc)
{
    if (adc < ADC_MIN_VALID || adc > ADC_MAX_VALID) {
        return -273.15f; // invalid -> open circuit
    }
    float r = thermistorResistanceFromAdc(adc);
    return thermistorTemperature(r);
}

/* Public read: average ADC -> Celsius (or -273.15f on fault). */
float readSensor(void)
{
    int adc = thermistorRead();
    if (adc < 0) {
        return -273.15f; // invalid
    }
    return thermistorToCelsius((uint16_t)adc);
}
