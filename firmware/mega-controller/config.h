/* config.h - Wire configuration and constants for the PET-extrusion
 * controller (Arduino Mega 2560, ATmega2560).
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. HARD RULES:
 * Status: UNTESTED on hardware.
 *
 * 1. NOTHING can be verified on real hardware in this session.
 *    Every document and every header comment must say "UNTESTED on
 *    hardware" until the owner confirms otherwise. Never claim it was
 *    tested.
 *
 * 2. Pins are the SAME as the legacy sketch and are wired on the machine.
 *    Do not change them. The legacy sketch (git history, tag
 *    firmware-v1-legacy, file firmware/mega-controller/mega-controller.ino)
 *    is the source of truth for the pin map.
 *
 *    MEGA pins (Arduino names in comments):
 *      DIR 2, STEP 3, SLEEP/RESET 4, MS1/2/3 5/6/7, R_EN 10, L_EN 11,
 *      LPWM 12, RPWM 13, thermistor A7.
 *      UART to the ESP32 is Serial1 = TX1 pin 18 / RX1 pin 19.
 *
 * 3. ASCII only in all source, headers, scripts and docs (no degree sign,
 *    no em dashes, no curly quotes).  Write "C" or "deg C".
 */

#pragma once

#include <Arduino.h>

// ---------------------------------------------------------------------------
// Pin definitions.  Every pin lives here and in one place, with a comment
// pointing at the old sketch.  Do not add pins beyond these.
// ---------------------------------------------------------------------------
#define DIR_PIN           2   // motor direction (HIGH = reverse when enabled)  -> legacy sketch
#define STEP_PIN          3   // stepper step output             -> legacy sketch
#define SLEEP_RESET_PIN   4   // driver sleep/wake reset         -> legacy sketch
#define MS1_PIN           5   // microstepping select bit 1      -> legacy sketch
#define MS2_PIN           6   // microstepping select bit 2      -> legacy sketch
#define MS3_PIN           7   // microstepping select bit 3      -> legacy sketch

// Heater drive pins (BTS7960 H-bridge, wired exactly like the legacy sketch)
#define R_EN              10  // H-bridge right side enable      -> legacy sketch
#define L_EN              11  // H-bridge left  side enable      -> legacy sketch
#define LPWM              12  // heater PWM (left  H-bridge)     -> legacy sketch
#define RPWM              13  // heater PWM (right H-bridge)     -> legacy sketch

// Thermistor ADC
#define THERMISTOR_PIN    A7  // thermistor voltage divider     -> legacy sketch

// -------------------------------------------------------------------------
// Timer ownership (so nobody reuses a timer a PWM pin belongs to).
//
//  Timer0 = millis() (must never be touched by this sketch).
//  Timer1 = PWM on pins 11 (OC1A) and 12 (OC1B).
//  Timer2 = none used.
//  Timer3 = stepper step pulse ISR (default STEPTIMER_T3).
//  Timer4 = not used by this sketch.
//  Timer5 = stepper step pulse ISR (fallback, STEPTIMER_T5).
//
//  IMPORTANT: on the Mega 2560 pin 13 is Timer0 (OC0A), the same timer as
//  millis().  RPWM (pin 13, config.h) therefore sits on Timer0.  This
//  sketch never changes the prescaler or the mode of Timer0 or Timer1; it
//  only calls digitalWrite()/analogWrite(), which writes to the existing
//  compare outputs.  Millis() keeps working.
// -------------------------------------------------------------------------

// --- Stepper timer ISR selector -------------------------------------------
// Must be Timer3, Timer4 or Timer5 ONLY (never Timer0/Timer1).
// Timer3 (CTC) is the default.  Timer5 is the documented fallback.
#define STEPTIMER_T3     1  // use Timer3 CTC for STEP pulses (default)
#define STEPTIMER_T5     0  // use Timer5 CTC for STEP pulses (fallback)

#if STEPTIMER_T3 && STEPTIMER_T5
#error "config.h: define exactly one of STEPTIMER_T3 / STEPTIMER_T5"
#endif

// --- Timing ---------------------------------------------------------------
#define CTRL_LOOP_MS        200UL   // control loop period, 100..1000 recommended
#define WDT_TIMEOUT_S        8UL    // WDT feed interval, <= CTRL_LOOP_MS*4
#define UPTIME_ROLL_MS    10000UL   // uptime counter rollover
#define DEBUG_RATE_MS       500UL   // min ms between two debug prints (non-blocking)

// --- Protocol -------------------------------------------------------------
#define PROTOCOL_VERSION    1
#define MAX_FRAME_BYTES     96
#define MAX_SEQ             4095
#define SERIAL_DEBUG_CHUNK  64
#define RX_RING_SIZE        128

// --- ADC / sensor ---------------------------------------------------------
#define THERMISTOR_OVERSAMPLE 16   // samples averaged per temperature read
#define ADC_RAILS_MARGIN     8    // reject ADC within N counts of 0 or 1023
#define ADC_MIN_VALID          0  // average ADC valid range
#define ADC_MAX_VALID        1023
// Sensor plausibility window for the COMPUTED temperature (deg C).
// Outside this window the reading is not trusted: the sensor fault is
// latched (safety.cpp) and the heater is forced to 0.  The floor is below
// any plausible ambient, so a shorted or open divider (which converts to
// about -273 C) is always rejected.  The ceiling sits well above
// OVERTEMP_FAULT_C (260 C) so a real over-temperature is reported as
// OVERTEMP_FAULT, not as an implausible-sensor fault.
#define TEMP_MIN_VALID    -10.0f   // deg C, sensor plausibility floor
#define TEMP_MAX_VALID    400.0f   // deg C, sensor plausibility ceiling

// --- PID ------------------------------------------------------------------
#define DEFAULT_TARGET_C    245.0f   // PET extrusion target
#define SOFT_MARGIN_C        2.0f    // soft over-temp margin (deg C)
#define OVERTEMP_FAULT_C    260.0f   // latched hard over-temperature (deg C)
#define RUNAWAY_MARGIN_C     5.0f    // thermal runaway alarm threshold (deg C)
#define HEATER_NO_RISE_HOLD_C  50.0f // safe temp below which no-rise latches clear
#define HEATER_HIGH_ALARM_C  300.0f  // alarm threshold (deg C)
#define MOTOR_WINDOW_C      15.0f    // deg C: motor allowed only when temperature >= (setpoint - MOTOR_WINDOW_C); configurable, TODO(anouer)
#define MIN_RISE_C_PER_S     0.5f    // heater-no-rise detection rate (deg C per s)
#define NO_RISE_DUTY_PCT    90.0f    // heater-no-rise: duty >= this % for NO_RISE_SEC
#define NO_RISE_SEC         10UL     // heater-no-rise: duration (s)
#define RUNAWAY_SEC         10UL     // thermal runaway: duration (s)

// --- Stepper --------------------------------------------------------------
#define MAX_STEPS_PER_SEC   2500.0f  // default speed cap (steps / s)
#define STEP_ACCEL_RATE     0.0f     // steps/s^2 added per control loop

// --- Heater ---------------------------------------------------------------
#define MAX_HEATER_DUTY      255   // 0..255, a duty cap, NOT a temperature limit
#define HEATER_OFF_POWER      0

// --- Watchdog -------------------------------------------------------------
#define WDT_ENABLE           0     // 1 to enable avr/wdt.h; boards with old

// --- Simulation -----------------------------------------------------------
#define SIM_SENSOR           0     // 1: replace thermistor with a simulated curve
#define BENCH_PRINT_ADC      0     // 1: print raw ADC + computed temperature @ 2 Hz
#define TUNING_LOG           0     // 1: print compact CSV at 1 Hz

// --- LINK (Mega <-> ESP32 heartbeat) --------------------------------------
#define LINK_TIMEOUT_S       5    // heartbeat missing before motor stops

// --- CRC16/CCITT-FALSE vectors (protocol.cpp / host tests must match) -------
#define CRC16_INIT  0x0000
#define CRC16_XOR_OUT 0x0000
