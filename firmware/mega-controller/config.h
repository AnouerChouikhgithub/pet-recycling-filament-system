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
#define DEBUG_RATE_MS       500UL   // min ms between two debug prints (non-blocking)

// --- Watchdog -------------------------------------------------------------
// WDT_ENABLE defaults to 0: some Mega 2560 boards with an old bootloader
// hang in a reset loop when the WDT is on.  See docs/BUILD-AND-TEST.md
// before enabling.  WDT_TIMEOUT_S is mapped onto the symbolic WDTO_*
// constants in watchdog.cpp (never a bare number into wdt_enable()).
#define WDT_ENABLE           0     // 1 to enable avr/wdt.h
#define WDT_TIMEOUT_S        4     // 1, 2, 4 or 8 only (watchdog.cpp maps it)

// --- Protocol -------------------------------------------------------------
// One canonical protocol block.  The ESP32 gateway must mirror these values
// (firmware/esp32-gateway/config.h) and firmware/docs/uart-protocol.md.
#define PROTOCOL_VERSION    1
#define MAX_FRAME_BYTES     96     // complete frame incl. "$3W,..*CRC\r\n"
#define SERIAL_DEBUG_CHUNK  64

// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, xor-out 0.
// Vectors (verified with firmware/tests/crc16-check.ps1 against the
// published check values): "" -> 0xFFFF, "A" -> 0xB915,
// "12345678" -> 0xA12B, "123456789" -> 0x29B1 (canonical check value).
#define CRC16_INIT        0xFFFF
#define CRC16_XOR_OUT     0x0000
// NOTE: the old custom Serial1 RX ring buffer was removed with the
// SERIAL1_RX_INTERRUPT bug (protocol.cpp is poll-based now).

// --- ADC / sensor ---------------------------------------------------------
#define THERMISTOR_OVERSAMPLE 16   // samples averaged per temperature read
#define ADC_RAILS_MARGIN     8    // reject ADC within N counts of 0 or 1023
#define ADC_MIN_VALID          0  // average ADC valid range
#define ADC_MAX_VALID        1023
// Sensor plausibility window for the COMPUTED temperature (deg C).
#define TEMP_MIN_VALID    -10.0f   // deg C, sensor plausibility floor
#define TEMP_MAX_VALID    400.0f   // deg C, sensor plausibility ceiling
// Divider series resistor (ohm): thermistor to VCC, this resistor to GND.
// Single home: thermistor.cpp reads it.  4700 matches the divider that is
// actually wired (NOT the 100k of the legacy sketch).  Measure it with a
// multimeter before the bench run (firmware/docs/bench-test-plan.md).
// With this value: ~46 counts at 25 C, ~412 at 100 C, ~950 at 245 C.
#define THERMISTOR_SERIES_OHMS  4700.0f  // ohm, measure and confirm on the board

// Cold-start plausibility gate (docs/safety-analysis.md, "floating A7").
// A disconnected/floating A7 sits mid-scale and converts to a plausible
// looking ~85-125 C, so no existing check objects.  A cold machine is at
// ambient: before the machine may start, the probe must read below
// COLD_START_MAX_C for COLD_START_SAMPLES consecutive control cycles
// after boot (see safetyColdStartGate() in safety.cpp).
// Latch policy: ONLY an impossible reading (open/rail, NaN, outside the
// plausibility window) latches FAULT_SENSOR.  A warm-but-plausible boot
// reading (hot power-cycle, or a floating pin that looks like ~120 C)
// raises no fault and only refuses START: the gate passes by itself once
// the probe reads cold, so nothing has to be cleared and there is no
// latch to cool down for.
#define COLD_START_MAX_C      60.0f   // deg C: cold machine ceiling
#define COLD_START_SAMPLES       3    // consecutive good reads that prove cold

// --- PID ------------------------------------------------------------------
#define DEFAULT_TARGET_C    245.0f   // PET extrusion target
#define TARGET_MIN_C         20.0f   // lowest settable setpoint (deg C)
#define TARGET_MAX_C        260.0f   // highest settable setpoint (deg C);
#define SOFT_MARGIN_C        2.0f    // soft over-temp margin (deg C)
#define OVERTEMP_FAULT_C    260.0f   // latched hard over-temperature (deg C)
                                    // NOTE: TARGET_MAX_C must stay <= OVERTEMP_FAULT_C (checked by command validation)
#define RUNAWAY_MARGIN_C     5.0f    // thermal runaway alarm threshold (deg C)
#define HEATER_NO_RISE_HOLD_C  50.0f // safe temp below which no-rise latches clear
#define HEATER_HIGH_ALARM_C  300.0f  // alarm threshold (deg C)
#define COOL_IDLE_C          50.0f    // deg C: COOLING -> IDLE below this (v2);
                                      // TODO(anouer): confirm safe handling temp
#define MOTOR_WINDOW_C      15.0f    // deg C: motor allowed only when temperature >= (setpoint - MOTOR_WINDOW_C); configurable, TODO(anouer)
#define NO_RISE_DUTY_PCT    90.0f    // heater-no-rise: applied duty >= this % of 255
#define NO_RISE_SEC         10UL     // heater-no-rise: duration (s)
#define NO_RISE_MIN_RISE_C  5.0f     // heater-no-rise: min total rise (deg C) over the
                                     // NO_RISE_SEC window below which the fault latches;
                                     // TODO(anouer): confirm against the real thermal response
#define RUNAWAY_SEC         10UL     // thermal runaway: duration (s)
#define RUNAWAY_SUPPRESS_S  60UL     // thermal runaway: suppress after a setpoint drop (s)
#define RUNAWAY_DROP_C       2.0f    // thermal runaway: a drop this far below the
                                     // HIGHEST reading seen while the guard counts
                                     // means the block is cooling, not stuck.  It is a
                                     // drop from the peak, not a one-sample decrease:
                                     // +-0.7 C of sensor noise moves one sample by up
                                     // to 1.4 C, while a real cooldown above the
                                     // margin moves ~0.44 C/s (2 C in under 5 s).

// --- Stepper --------------------------------------------------------------
#define MAX_STEPS_PER_SEC   2500.0f  // absolute speed cap (steps / s)
#define MIN_STEPS_PER_SEC      5.0f  // smallest commanded rate (steps / s);
                                    // below this the timer clock is stopped
#define TIMER_PRESCALER     256UL    // stepper timer prescaler (CS bits /256)
// Smallest legal compare value: derived from F_CPU, prescaler and the max
// step rate.  The ISR toggles STEP on every compare match, so one full step
// pulse takes TWO compare periods: steps/s = F_CPU/(prescaler*OCR*2).
// At OCR = OCR_MIN_TICKS the rate is exactly MAX_STEPS_PER_SEC, so the
// hardware can never exceed the documented cap.  Integer math only.
#define OCR_MIN_TICKS  ((uint16_t)((F_CPU / TIMER_PRESCALER) / (2UL * (uint32_t)MAX_STEPS_PER_SEC)))   // = 12 @16 MHz
// Longest half-pulse (slowest rate): OCR_MAX_TICKS caps OCR so the slowest
// commandable rate is MIN_STEPS_PER_SEC.
#define OCR_MAX_TICKS  ((uint16_t)((F_CPU / TIMER_PRESCALER) / (2UL * (uint32_t)MIN_STEPS_PER_SEC)))  // = 6250 @16 MHz
// NOTE: keep MIN_STEPS_PER_SEC >= 1 so OCR_MAX_TICKS stays <= 65535.
// (The old #if guard cannot expand casts; documented check instead.)
#define MOTOR_SPEED_DEFAULT_STEPS 500.0f  // start/START default rate (steps/s),
                                          // conservative until setMotorSpeed

// --- Heater ---------------------------------------------------------------
#define MAX_HEATER_DUTY      255   // 0..255, a duty cap, NOT a temperature limit

// --- Fans (L298N) ---------------------------------------------------------
// Both fans follow one speed.  ENA/ENB MUST be on PWM pins (on the Mega:
// 2-13 and 44-46).  Pins 44/45 are Timer5 outputs: they are free only
// while the stepper uses Timer3 (STEPTIMER_T3, the default), see the
// guard below.  The IN pins are plain digital pins.  Fan speed is 0 only
// while idle and cold; the rest of the time fan.cpp forces 100 % (hotend
// fan safety).
#define FAN_A_EN_PIN         44    // L298N ENA  (Timer5 PWM; remove the ENA jumper)
#define FAN_A_IN1_PIN        30    // L298N IN1
#define FAN_A_IN2_PIN        28    // L298N IN2
#define FAN_B_EN_PIN         45    // L298N ENB  (Timer5 PWM; remove the ENB jumper)
#define FAN_B_IN3_PIN        26    // L298N IN3
#define FAN_B_IN4_PIN        24    // L298N IN4
#define FAN_FORCE_ABOVE_C    50.0f // deg C: at or above this, fans are 100 %
#define FAN_MIN_RUN_PCT      20.0f // lowest non-zero speed (below it fans stall)
#if STEPTIMER_T5
#error "config.h: fan PWM on pins 44/45 uses Timer5; keep STEPTIMER_T5 0 (stepper on Timer3) or move the fan EN pins"
#endif

// --- Simulation -----------------------------------------------------------
#define SIM_SENSOR           0     // 1: replace thermistor with a simulated curve

// --- Bench TEST mode ------------------------------------------------------
// TEST_MODE=1 disables the heater drive and the motor entirely and enables
// PING/UART_TEST/CRC_TEST/TELEMETRY_TEST/COMMAND_TEST keyword replies on
// Serial (USB) and Serial1.  Use it for communication-only bench tests.
#define TEST_MODE            0

// --- Operation mode -------------------------------------------------------
// Default REMOTE_CONTROLLED: at boot the machine stays IDLE (heater OFF,
// motor stopped) until a valid START command arrives from the gateway.
// This is the safe bench default; LOCAL_AUTONOMOUS (heat after boot) is
// still available by changing this define.  The safety layer is identical
// in both modes and never depends on the link.
#define DEFAULT_OPERATION_MODE  OPERATION_MODE_REMOTE_CONTROLLED

// --- LINK (Mega <-> ESP32 heartbeat) --------------------------------------
#define LINK_TIMEOUT_S       5    // heartbeat missing before motor stops (remote mode)
