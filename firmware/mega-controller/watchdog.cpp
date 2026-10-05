/* watchdog.cpp - Hardware watchdog for the Mega 2560.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * FINDING M4 FIXED: wdt_enable() now receives a symbolic WDTO_* constant
 * (never a bare number; the old code passed WDT_TIMEOUT_S=8 where
 * avr-libc expects an enum, 8 == WDTO_4S by coincidence).
 *
 * The WDT is fed ONLY from the main loop after the control task has run,
 * so the watchdog is a real "did the control loop run" indicator.
 *
 * WDT_ENABLE is 0 by default (see docs/BUILD-AND-TEST.md):
 *   - some Mega 2560 boards with the old bootloader hang in a reset loop
 *     with the WDT on (the bootloader does not disable it early enough);
 *   - the control loop must be proven non-blocking on the bench before
 *     the WDT can be trusted;
 *   - enabling it is a deliberate owner step AFTER bench tests 1-3 pass.
 */

#include "config.h"
#include "watchdog.h"

#include <Arduino.h>
#include <avr/wdt.h>

/* Map the configured seconds onto the symbolic avr-libc constants.
 * Only 1, 2, 4 and 8 are supported; anything else is a compile error.
 * Compiled out together with its only caller when WDT_ENABLE=0. */
#if WDT_ENABLE
static void wdtEnableConfigured(void)
{
#if WDT_TIMEOUT_S == 1
    wdt_enable(WDTO_1S);
#elif WDT_TIMEOUT_S == 2
    wdt_enable(WDTO_2S);
#elif WDT_TIMEOUT_S == 4
    wdt_enable(WDTO_4S);
#elif WDT_TIMEOUT_S == 8
    wdt_enable(WDTO_8S);
#else
#error "config.h: WDT_TIMEOUT_S must be 1, 2, 4 or 8 (symbolic WDTO_* only)"
#endif
}
#endif /* WDT_ENABLE */

void wdtStart(void)
{
#if WDT_ENABLE
    wdt_disable();      // clear any stale WDT from a WDT reset
    wdt_reset();
    wdtEnableConfigured();
    MCUSR &= ~_BV(WDRF); // clear the WDT reset flag so the bootloader
                         // does not inherit an armed WDT
#else
    wdt_disable();       // belt and braces: never inherit an armed WDT
#endif
}

void wdtFeed(void)
{
#if WDT_ENABLE
    wdt_reset();
#endif
}
