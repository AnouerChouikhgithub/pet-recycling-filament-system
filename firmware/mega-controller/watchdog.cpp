/* watchdog.cpp - Hardware watchdog for the Mega 2560.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * The WDT is fed ONLY from the main loop after the control task has run,
 * so the watchdog is a real "did the control loop run" indicator.
 *
 * WDT_ENABLE is 0 by default.  Some Mega 2560 boards with an old
 * bootloader hang in a reset loop with the watchdog on.  The first test
 * MUST be done with NOTHING connected to the heater.
 */

#include "config.h"
#include "watchdog.h"

#include <Arduino.h>
#include <avr/wdt.h>

void wdtStart(void)
{
#if WDT_ENABLE
    wdt_disable();
    wdt_reset();
    wdt_enable(WDT_TIMEOUT_S);
#else
    (void)0;
#endif
}

void wdtFeed(void)
{
#if WDT_ENABLE
    wdt_reset();
#else
    (void)0;
#endif
}
