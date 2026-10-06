/* thermistor.cpp - Temperature sensing for the PET extruder heater.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * V1 divider topology: thermistor to VCC, series resistor to GND,
 * R_th = Rs * (Vcc / V - 1).
 * The constants below match the legacy sketch exactly (vcc, adcMax,
 * nominalResistance, nominalTemperature, betaCoefficient).  The divider
 * series resistance lives in config.h as THERMISTOR_SERIES_OHMS (v2:
 * single home for the value that must change at the hardware swap).
 * TODO(anouer): confirm topology and all values on the real board.
 */

#include "thermistor.h"
#include "config.h"

#include <Arduino.h>
#include <math.h>

/* --- Thermistor constants (identical to the legacy sketch) ------------- */
#define THERM_VCC        5.0f        // legacy: vcc
#define THERM_ADC_MAX    1023.0f     // legacy: adcMax
#define THERM_NOMINAL_R  100000.0f   // legacy: nominalResistance @ 25 C (ohm)
#define THERM_NOMINAL_T  25.0f       // legacy: nominalTemperature (deg C)
#define THERM_BETA       3950.0f     // legacy: betaCoefficient
/* Series resistor: THERMISTOR_SERIES_OHMS from config.h (was a local
 * THERM_SERIES_R define).  TODO(anouer): 4700.0f after hardware swap. */

/* --- Oversample: THERMISTOR_OVERSAMPLE reads averaged per cycle -------- */
static int gatherAdcValues(void)
{
    int sum = 0;
    for (uint8_t i = 0; i < THERMISTOR_OVERSAMPLE; ++i) {
        sum += analogRead(THERMISTOR_PIN);
    }
    return sum;
}

/* Average raw ADC value, or -1 on a fault (ADC near both rails).
 * ADC_RAILS_MARGIN rejects readings within N counts of 0 or 1023:
 * an open thermistor (R -> inf) rails at 1023 and a shorted one at 0,
 * so both report as invalid instead of a plausible-looking temperature. */
int thermistorRead(void)
{
    int adc = gatherAdcValues() / (int)THERMISTOR_OVERSAMPLE;
    if (adc < ADC_MIN_VALID + ADC_RAILS_MARGIN ||
        adc > ADC_MAX_VALID - ADC_RAILS_MARGIN) {
        return -1; // rail / invalid
    }
    return adc;
}

/* Convert an ADC value to Celsius.  -273.15f = open/shorted divider.
 * The beta equation lives here and only here (one declaration in
 * thermistor.h); the topology and constants match the legacy sketch. */
float thermistorToCelsius(uint16_t adc)
{
    if (adc < ADC_MIN_VALID || adc > ADC_MAX_VALID) {
        return -273.15f; // invalid -> treat as open circuit
    }

    float voltage = (float)adc * THERM_VCC / THERM_ADC_MAX;
    if (voltage <= 0.0f) {
        return -273.15f; // shorted divider (legacy guard)
    }

    /* V1 divider: thermistor to VCC, series resistor to GND.  The series
     * value comes from config.h (THERMISTOR_SERIES_OHMS). */
    float resistance = THERMISTOR_SERIES_OHMS * (THERM_VCC / voltage - 1.0f);

    /* Beta equation: T = 1 / ( ln(R/R0)/B + 1/(T0 + 273.15) ) - 273.15.
     * resistance == 0 (rail) makes logf() return -inf, which resolves to
     * -273.15 C - an implausible value that the safety layer rejects. */
    float t = resistance / THERM_NOMINAL_R;
    t = logf(t);
    t /= THERM_BETA;
    t += 1.0f / (THERM_NOMINAL_T + 273.15f);
    t = 1.0f / t;
    t -= 273.15f;
    return t;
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
