/* stepper.h - Stepper API.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void stepperInit(void);
void stepperStart(void);
void stepperStop(void);
void stepperSetSpeed(float stepsPerSec);   // runtime rate change (0 = stop)
void stepperSetMaxSpeed(float maxStepsPerSec);
void stepperSetAcceleration(float accelStepsPerSecPerLoop);
void stepperSetMicrostepping(int mode);
void stepperSetDirection(int8_t dir);   // +1 = forward (legacy HIGH)
float stepperStepsPerSec(void);

#ifdef __cplusplus
}
#endif
