/* watchdog.h - Watchdog API.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Start the watchdog (no-op unless WDT_ENABLE=1). */
void wdtStart(void);

/* Feed the watchdog (no-op unless WDT_ENABLE=1). */
void wdtFeed(void);

#ifdef __cplusplus
}
#endif
