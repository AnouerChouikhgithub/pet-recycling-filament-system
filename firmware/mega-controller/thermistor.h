/* thermistor.h - Temperature sensing for the PET extruder heater.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Read the thermistor and return the raw ADC value, or -1 on a fault. */
int thermistorRead(void);

/* Convert an ADC value to Celsius.  -273.15f = open/rail short. */
float thermistorToCelsius(uint16_t adc);

/* Public read: average ADC -> Celsius (or -273.15f on fault). */
float readSensor(void);

/* Alias kept for compatibility. */
static inline float readingTemperature(void) { return thermistorToCelsius((uint16_t)thermistorRead()); }

#ifdef __cplusplus
}
#endif
