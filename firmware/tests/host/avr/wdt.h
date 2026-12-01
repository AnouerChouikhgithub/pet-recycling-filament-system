/*
 * avr/wdt.h - host (PC) shim.  The watchdog itself is AVR hardware; the
 * tested modules only need wdt_disable() to link.  Nothing here resets
 * anything, so a host test can never mask a latch.
 */

#pragma once

#define WDTO_1S 6
#define WDTO_2S 7
#define WDTO_4S 8
#define WDTO_8S 9

static inline void wdt_disable(void) {}
static inline void wdt_reset(void) {}
static inline void wdt_enable(int timeout) { (void)timeout; }
