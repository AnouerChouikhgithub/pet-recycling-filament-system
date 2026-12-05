/* heater.h - Heater API.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void setHeaterPower(int duty);
void heaterOff(void);

#ifdef __cplusplus
}
#endif
