/* mega-controller.ino - PET-extrusion controller for the Arduino Mega 2560.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C.  The UART link (framing,
 * CRC, commands, ACKs) is verified on hardware 2026-12-01 with TEST_MODE 1
 * and heater/stepper power disconnected.  The heater, PID, safety and
 * actuator paths are still NOT hardware-verified.
 *
 * Thin entry point.  All operation lives in the tabs:
 *   config.h       pin map / constants / units
 *   thermistor.cpp temperature sensing (ADC fault, rail check)
 *   pid.cpp        heater PID (non-blocking, fixed-rate dt)
 *   heater.cpp     BTS7960 drive (PWM before EN; MAX_HEATER_DUTY clamp)
 *   stepper.cpp    stepper pulses via Timer3/5 ISR (OCR derived from F_CPU)
 *   safety.cpp     independent safety layer (sensor fault, over-temp,
 *                  no-rise, runaway, cold-extrusion, watchdog, boot state)
 *   state_machine.cpp machine states + remote command application
 *   protocol.cpp   UART framing + frame RX state machine + CRC
 *   watchdog.cpp   hardware watchdog (symbolic WDTO_*)
 *
 * Startup rule (never start the heater or motor inside setup()): at boot
 * the heater is OFF, the motor is stopped, state is IDLE.  The default
 * operation mode is REMOTE_CONTROLLED: the machine stays IDLE until a
 * valid START command arrives over the link.
 *
 * Serial1 (RX1 pin 19 / TX1 pin 18) is wired to the ESP32 UART1
 * (GPIO16 RX / GPIO17 TX).  115200 8N1.  Mega TX1 -> 1k/2k divider ->
 * ESP32 GPIO16; ESP32 GPIO17 -> 330 ohm -> Mega RX1; GND shared only.
 * The CRC scope includes the '$' (rxFrame[0]) - see protocol.cpp.
 * Receive path: the standard
 * Arduino Serial1 RX ISR + FIFO, polled from loop() by protocolPoll()
 * (the old custom ISR(SERIAL1_RX_INTERRUPT) declared a function no vector
 * referenced, so no frame ever arrived - finding M1, fixed).
 *
 * Command path: ESP32 C frame -> protocolPoll -> CRC check ->
 * protocolParseCommand -> stateMachineApplyCommand (validation + NACK) ->
 * protocolBuildAck -> Serial1 (A frame).  Unsupported commands return
 * NACK_UNSUPPORTED; unknown names NACK_UNKNOWN_COMMAND; out-of-range
 * values NACK_INVALID_VALUE.  Nothing is silently accepted.
 *
 * Fan commands (v3): setFan drives BOTH L298N channels, setFanA drives
 * channel A only, setFanB drives channel B only.  All three take a percent
 * 0..100 (value10 0..1000) and all three are subject to the per-channel
 * safety floor in fan.cpp.  The T frame reports the applied fanPct (max of
 * the two) plus fanAPct and fanBPct.
 *
 * Control-path rules:
 *   - fixed-rate loop with correct elapsed-time dt (no division by zero)
 *   - no delay() in the control path
 *   - no blocking Serial.print in the control path (debug is
 *     rate-limited and dropped instead of blocking)
 *   - the safety layer is the single source of truth and is checked
 *     every cycle from the control path
 *
 * v2 changes in this file:
 *   - controlHeater() forces duty 0 AND heaterOff() whenever ANY safety
 *     fault is latched (safetyFaultActive), and CLAMPS (not switches
 *     off) above MAX_HEATER_DUTY; the cap itself is enforced inside
 *     setHeaterPower() now (heater.cpp);
 *   - checkNoRise() receives the APPLIED duty and a millis() timestamp
 *     (time-window based, config.h NO_RISE_MIN_RISE_C);
 *   - debugPrint() formats temperatures and duties as integer tenths:
 *     AVR printf has no float support (%f would print garbage).
 */

#include <Arduino.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "thermistor.h"
#include "safety.h"
#include "state_machine.h"
#include "pid.h"
#include "heater.h"
#include "stepper.h"
#include "fan.h"
#include "protocol.h"
#include "watchdog.h"

/* Operation mode from config.h (default: REMOTE_CONTROLLED, safe bench). */
static uint8_t operationMode = DEFAULT_OPERATION_MODE;

/* Control task state (file scope so every helper shares one coherent set). */
static Pid pid;
static float temperature = 25.0f;
static float previousTemperature = 25.0f;
static float heaterDutyLast = 0.0f;
static uint8_t sensorFaultCounter = 0;
static uint32_t controlLoopMs = CTRL_LOOP_MS;
static uint32_t previousControlMs = 0UL;
static uint32_t uptimeMs = 0UL;

/* T and H frames are 1 Hz each (docs/uart-protocol.md); one shared
 * per-direction sequence number, counted only for frames actually sent. */
static uint8_t txSeq = 0;

/* Receive-side heartbeat counter: incremented for every valid H frame
 * received from the ESP32 (see pollUart).  Exposed to bench COUNTERS
 * output.  NOT printed per-frame (rate-limited observability only). */
static uint16_t hbRx = 0;
static uint32_t tFrameLastMs = 0UL;
static uint32_t heartbeatLastMs = 0UL;

/* Serial debug helpers (rate-limited, non-blocking). */
static uint32_t debugLastPrintMs = 0UL;

static void debugPrint(const char *format, ...)
{
    uint32_t now = millis();
    if (debugLastPrintMs != 0UL && now - debugLastPrintMs < DEBUG_RATE_MS) {
        return;
    }
    if (!Serial.availableForWrite()) return; // drop instead of blocking

    uint8_t tail[256];
    va_list args;
    va_start(args, format);
    int n = vsnprintf((char *)tail, sizeof(tail), format, args);
    va_end(args);

    if (n > (int)sizeof(tail) - 1) n = (int)sizeof(tail) - 1; // truncated
    if (n > 0) {
        int w = 0;
        while (w < n && Serial.availableForWrite()) {
            size_t chunk = min((size_t)(n - w), (size_t)SERIAL_DEBUG_CHUNK);
            Serial.write((const uint8_t *)tail + w, chunk);
            w += (int)chunk;
        }
    }
    debugLastPrintMs = now;
}

/* Heater control: always compute and write a duty (never frozen in the
 * deadband).  v2 rules, in order:
 *   1. heatEnabled == false -> heater OFF (integrator zeroed, timestamp
 *      refreshed: no dt spike, no wound-up burst on re-enable);
 *   2. ANY latched safety fault (safetyFaultActive) OR an untrusted
 *      sensor -> duty 0 AND heaterOff() (EN LOW, not just PWM 0);
 *   3. soft over-temp kill and the hard over-temp conditions as before;
 *   4. above MAX_HEATER_DUTY the duty is CLAMPED to the cap (the request
 *      is not dropped and not treated as "off"); the cap is enforced
 *      inside setHeaterPower() (heater.cpp) as the single authority.
 * Returns the duty actually applied (0..MAX_HEATER_DUTY).
 * The .ino never calls faultSet directly: latching happens in safety.cpp. */
static float controlHeater(Pid *p, float temp, uint32_t nowMs, bool sensorOk,
                           bool heatEnabled)
{
#if TEST_MODE
    /* TEST_MODE: the heater drive is HARD-disabled.  The EN pins are
     * driven LOW every control cycle, so no command (real or canned)
     * can energize the heater while in this mode. */
    (void)p; (void)temp; (void)nowMs; (void)sensorOk; (void)heatEnabled;
    heaterOff();
    return 0.0f;
#else
    /* Boot rule + STOP semantics: the heater only regulates in HEATING,
     * READY, RUNNING and PAUSED (link-loss pause keeps regulation); in
     * IDLE and COOLING it is OFF. */
    if (!heatEnabled) {
        p->integral = 0.0f;
        p->lastTimeMs = nowMs;
        /* v2.2: while the heater is off the controller setpoint follows the
         * saved target, so a run never starts from a stale value (the 245 C
         * boot default) and walks down at full power for ~38 s. */
        p->setpoint = p->target;
        heaterOff();
        return 0.0f;
    }

    /* v2: any latched fault (SENSOR, OVERTEMP, NO_RISE, RUNAWAY, ...)
     * forces duty 0 AND de-energizes the bridge.  Widened from the old
     * two-code check; safetyFaultActive() cannot be bypassed here. */
    if (safetyFaultActive()) {
        p->integral = 0.0f;
        p->lastTimeMs = nowMs;
        heaterOff();
        return 0.0f;
    }

    /* pidCompute() returns 0.0 for an implausible temperature (it never
     * fakes a reading; see pid.cpp). */
    float duty = pidCompute(p, temp, nowMs);

    /* Soft over-temperature kill: heater 0 above setpoint + SOFT_MARGIN,
     * with hysteresis (safety.cpp). */
    bool requested = duty > 0.0f;
    safetySoftOvertemp(temp, stateMachineTargetC(), &requested);
    if (!requested) duty = 0.0f;

    /* Hard rules: a bad sensor, a latched SENSOR/OVERTEMP fault, or
     * reaching OVERTEMP_FAULT_C forces the heater off. */
    FaultCode fc = safetyFaultCode();
    if (!sensorOk || fc == FAULT_SENSOR || fc == FAULT_OVERTEMP ||
        temp >= OVERTEMP_FAULT_C) {
        duty = 0.0f;
    }

    /* v2: CLAMP above the cap (do not switch off); setHeaterPower()
     * re-clamps anyway as the single authority. */
    if (duty > (float)MAX_HEATER_DUTY) {
        duty = (float)MAX_HEATER_DUTY;
    }
    setHeaterPower((int)duty);
    return duty;
#endif /* TEST_MODE */
}

/* Motor control: cold-extrusion interlock only (fans: see fan.cpp).  Stops the motor unless the state is SM_RUNNING
 * or SM_READY (motor engages at the window edge in both), safety is OK
 * and the temperature is inside the window.  TEST_MODE: never runs. */
static void controlMotor(uint8_t state, float temp, bool safetyOk, float setpoint)
{
#if TEST_MODE
    (void)state; (void)temp; (void)safetyOk; (void)setpoint;
    stepperStop();
    return;
#else
    bool inWindow = temp >= (setpoint - MOTOR_WINDOW_C);
    if (!safetyOk || !inWindow ||
        (state != SM_RUNNING && state != SM_READY)) {
        stepperStop();
        return;
    }
    stepperSetMicrostepping(2);
    stepperSetSpeed(stateMachineMotorSpeed());
    stepperStart();
#endif
}

/* One control task pass.  The safety layer is checked every cycle and is
 * never bypassed by the state machine or by a command. */
static void stepControl(uint32_t nowMs)
{
    /* 1) Read the sensor. */
    temperature = readSensor();

    /* 2) Sensor fault check (cannot be bypassed). */
    bool sensorOk = safetySensorFaultCheck(temperature, stateMachineTargetC(),
                                           previousTemperature, nowMs,
                                           heaterDutyLast, &sensorFaultCounter);

    /* 2b) Cold-start plausibility gate (boot + before any start).  A
     * floating/disconnected probe reads ~85-125 C, which is plausible to
     * every check above, so a cold machine must read below
     * COLD_START_MAX_C for the first cycles after boot.  An impossible
     * (open/railed) reading latches FAULT_SENSOR here; a warm-but-
     * plausible one only leaves the gate unsatisfied (refused start, no
     * fault).  Additive: it replaces no check.  It runs before safetyOk
     * below, so a latch it raises is in force in this same cycle. */
    safetyColdStartGate(temperature);

    /* 3) Safety gate: the state machine never runs if safety is not OK. */
    bool safetyOk = safetyHealthy() && sensorOk;

    /* 4) Soft over-temperature kill (hysteresis, safety.cpp). */
    bool heaterRequested = true;
    float setpoint = stateMachineTargetC();
    safetySoftOvertemp(temperature, setpoint, &heaterRequested);

    /* 5) Latch hard over-temperature (>= OVERTEMP_FAULT_C). */
    checkOvertemp(temperature, &heaterRequested);

    /* 6) Latch thermal runaway (millis window, setpoint-drop suppression). */
    checkRunaway(temperature, setpoint, nowMs, &heaterRequested);

    /* 7) Heater-no-rise latch (v2: APPLIED duty + millis window). */
    checkNoRise(temperature, previousTemperature, heaterRequested,
                (uint8_t)heaterDutyLast, nowMs);

    /* 8) Heater control: always update the duty.  The heater regulates
     * only in HEATING/READY/RUNNING/PAUSED; IDLE and COOLING keep it OFF
     * (boot rule: nothing heats or moves by itself in REMOTE mode). */
    uint8_t smState = stateMachineGetState();
    bool heatEnabled = (smState == SM_HEATING || smState == SM_READY ||
                        smState == SM_RUNNING || smState == SM_PAUSED) &&
                       safetyColdStartOk();   /* cold proof, LOCAL mode too */
    heaterDutyLast = controlHeater(&pid, temperature, nowMs, sensorOk,
                                   heatEnabled);

    /* 9) Motor control (cold-extrusion interlock). */
    controlMotor(smState, temperature, safetyOk, setpoint);

    /* 9b) Fans: requested speed only while idle and cold; otherwise 100 %. */
    (void)fanApply(smState == SM_IDLE, temperature, sensorOk,
                   !safetyHealthy());

    /* 10) State machine step (also applies the remote link-loss policy). */
    stateMachineStep(temperature, heaterRequested,
                     temperature >= (setpoint - MOTOR_WINDOW_C), nowMs);

    /* 11) Refresh the previous temperature for the next cycle. */
    previousTemperature = temperature;
}

/* T frame at 1 Hz.  Never blocks: if the UART TX buffer has no room the
 * frame is dropped (the next one repeats in 1 s). */
static void sendTFrame(uint32_t nowMs)
{
    if (nowMs - tFrameLastMs < 1000UL) return;
    tFrameLastMs = nowMs;

    char frame[MAX_FRAME_BYTES];
    int32_t temp10 = (int32_t)(temperature * 10.0f);   // 0.1 C
    int32_t setpoint = (int32_t)stateMachineTargetC(); // deg C
    int32_t dutyPct = (int32_t)((heaterDutyLast * 100.0f) / (float)MAX_HEATER_DUTY);
    int32_t state = (int32_t)stateMachineGetState();
    float steps = stepperStepsPerSec();
    uint8_t fault = (uint8_t)safetyFaultCode();
    uint8_t flags = 0;

    /* The applied fan percent is what the L298N is actually driving, after
     * the safety floor in fan.cpp — the real value, not the request. */
    int32_t fanPct = (int32_t)(fanAppliedPercent() + 0.5f);
    int32_t fanAPct = (int32_t)(fanAppliedPercentA() + 0.5f);
    int32_t fanBPct = (int32_t)(fanAppliedPercentB() + 0.5f);

    int n = protocolBuildTelemetry(frame, (int)sizeof(frame), txSeq,
                                   temp10, setpoint, dutyPct, state, steps,
                                   fault, flags, uptimeMs, fanPct, fanAPct,
                                   fanBPct);
    if (n <= 0 || n >= (int)sizeof(frame)) return;
    if (Serial1.availableForWrite() < n) return; // drop, never block
    Serial1.write((const uint8_t *)frame, (size_t)n);
    txSeq++;
}

/* H frame at 1 Hz; same never-block rule as the T frame. */
static void sendHeartbeat(uint32_t nowMs)
{
    if (nowMs - heartbeatLastMs < 1000UL) return;
    heartbeatLastMs = nowMs;

    char frame[MAX_FRAME_BYTES];
    int n = protocolBuildHeartbeat(frame, (int)sizeof(frame), txSeq);
    if (n <= 0 || n >= (int)sizeof(frame)) return;
    if (Serial1.availableForWrite() < n) return; // drop, never block
    Serial1.write((const uint8_t *)frame, (size_t)n);
    txSeq++;
}

/* --- command path ----------------------------------------------------------- */

/* Apply one parsed command and send the ACK frame.  Never blocks. */
static void handleCommand(const char *commandId, const char *type,
                          int32_t value10)
{
    float newTarget = 0.0f, newSpeed = 0.0f;
    /* The cold-start gate is part of the start gate: START/RESUME are
     * refused (NACK_UNHEALTHY) until the probe has read cold since boot
     * or since the last clear of FAULT_SENSOR. */
    bool safetyOk = safetyHealthy() && sensorValid(temperature) &&
                    safetyColdStartOk();

    uint8_t reason = stateMachineApplyCommand(type, value10, temperature,
                                              safetyOk, &newTarget,
                                              &newSpeed);
    if (reason == NACK_OK) {
        if (newTarget > 0.0f) {
            pidSetTarget(&pid, newTarget);   // slewed ramp inside pid.cpp
        }
        if (newSpeed > 0.0f) {
            stepperSetSpeed(newSpeed);       // clamped in stepper.cpp
        }
        /* setFan drives both channels; setFanA / setFanB drive one each.
         * All three values (0..1000) were validated above. */
        if (strcmp(type, CMD_SET_FAN) == 0) {
            (void)fanSetRequested((float)value10 / 10.0f);
        } else if (strcmp(type, CMD_SET_FAN_A) == 0) {
            (void)fanSetRequestedA((float)value10 / 10.0f);
        } else if (strcmp(type, CMD_SET_FAN_B) == 0) {
            (void)fanSetRequestedB((float)value10 / 10.0f);
        }
    } else if (strcmp(type, CMD_SET_TARGET_TEMP) == 0) {
        /* rejected setpoint: keep the old one (no state change) */
    }

    char ack[MAX_FRAME_BYTES];
    int n = protocolBuildAck(ack, (int)sizeof(ack), txSeq, commandId,
                             (uint8_t)(reason == NACK_OK ? 1 : 0), reason);
    if (n > 0 && n < (int)sizeof(ack) && Serial1.availableForWrite() >= n) {
        Serial1.write((const uint8_t *)ack, (size_t)n);
        txSeq++;
    }
    debugPrint("cmd %s %s -> reason %u\n", commandId, type, (unsigned)reason);
}

/* Poll Serial1 for one frame and dispatch it. */
static void pollUart(void)
{
    static char frame[MAX_FRAME_BYTES];
    char type = 0;
    int r = protocolPoll(frame, (int)sizeof(frame), &type);
    if (r <= 0) return;

    if (type == 'C') {
        char commandId[PROTOCOL_COMMAND_ID_MAX + 1];
        char cmdType[32];
        int32_t value10 = 0;
        uint32_t expiresAt = 0;
        /* frame is "$3W,1,C,..." (the CRC scope includes the '$'): the
         * parser wants the C field, which starts at offset 6 (bug C). */
        if (protocolParseCommand(frame + 6, commandId,
                                 (int)sizeof(commandId), cmdType,
                                 (int)sizeof(cmdType), &value10,
                                 &expiresAt) == 0) {
            /* Envelope expiry: Mega-time expiry requires a shared clock,
             * so the Mega only rejects a lifetime of 0 (never valid); the
             * ESP32 enforces issuedAt/expiresAt with its NTP clock. */
            if (expiresAt == 0UL) {
                char ack[MAX_FRAME_BYTES];
                int n = protocolBuildAck(ack, (int)sizeof(ack), txSeq,
                                         commandId, 0, NACK_EXPIRED);
                if (n > 0 && n < (int)sizeof(ack) &&
                    Serial1.availableForWrite() >= n) {
                    Serial1.write((const uint8_t *)ack, (size_t)n);
                    txSeq++;
                }
            } else {
                handleCommand(commandId, cmdType, value10);
            }
        } else {
            /* Malformed fields: ACK with a generic id so the gateway can
             * correlate the failure. */
            char ack[MAX_FRAME_BYTES];
            int n = protocolBuildAck(ack, (int)sizeof(ack), txSeq, "?", 0,
                                     NACK_BAD_FORMAT);
            if (n > 0 && n < (int)sizeof(ack) &&
                Serial1.availableForWrite() >= n) {
                Serial1.write((const uint8_t *)ack, (size_t)n);
                txSeq++;
            }
        }
    } else if (type == 'H') {
        linkHeartbeat();          // feeds linkLostActive() (finding M5 fix)
        hbRx++;                   // valid heartbeat received from ESP32
    }
    /* T/A from the ESP32 are not expected; ignore silently. */
}

#if TEST_MODE
/* --- bench TEST mode -------------------------------------------------------
 * Communication-only: heater driver disabled, motor disabled.  Keyword
 * requests on either UART get fixed replies.  Nothing here can energize
 * the heater or run the stepper. */
static void testModeTick(void)
{
    heaterOff();
    stepperStop();

    /* USB console keywords. */
    static char line[32];
    static uint8_t idx = 0;
    while (Serial.available() > 0) {
        char c = (char)Serial.read();
        if (c == '\n' || c == '\r') {
            line[idx] = '\0'; idx = 0;
            if (strcmp(line, "PING") == 0) Serial.println("PONG");
            else if (strcmp(line, "UART_TEST") == 0) Serial.println("UART_TEST_OK");
            else if (strcmp(line, "CRC_TEST") == 0) {
                /* protocolCrc16 is exported for exactly this check.
                 * Vectors verified against firmware/tests/crc16-check.ps1:
                 * "" -> FFFF, "12345678" -> A12B, "123456789" -> 29B1. */
                uint16_t a = protocolCrc16((const uint8_t *)"", 0);
                uint16_t b = protocolCrc16((const uint8_t *)"12345678", 8);
                uint16_t c = protocolCrc16((const uint8_t *)"123456789", 9);
                Serial.print("CRC_TEST ");
                Serial.print(a, HEX); Serial.print(' ');
                Serial.print(b, HEX); Serial.print(' ');
                Serial.println(c, HEX);   // expect FFFF A12B 29B1
            }
            else if (strcmp(line, "TELEMETRY_TEST") == 0) {
                char f[MAX_FRAME_BYTES];
                int n = protocolBuildTelemetry(f, (int)sizeof(f), txSeq,
                                               2450, 245, 50, 3, 500.0f, 0, 0,
                                               uptimeMs,
                                               (int32_t)(fanAppliedPercent() + 0.5f),
                                               (int32_t)(fanAppliedPercentA() + 0.5f),
                                               (int32_t)(fanAppliedPercentB() + 0.5f));
                if (n > 0) { Serial1.write((const uint8_t *)f, n); txSeq++;
                             Serial.println("TELEMETRY_TEST_SENT"); }
            }
            else if (strcmp(line, "COMMAND_TEST") == 0) {
                /* Print a correctly CRC'd C frame (reference for the
                 * gateway) AND run the canned command through the real
                 * apply+ACK path.  The canned setpoint is 245.0 C, inside
                 * [TARGET_MIN_C, TARGET_MAX_C]. */
                char f[MAX_FRAME_BYTES];
                int n = snprintf(f, sizeof(f), "$3W,%d,C,1,testcmd,%s,2450,4294967295",
                                 PROTOCOL_VERSION, CMD_SET_TARGET_TEMP);
                if (n > 0 && n < (int)sizeof(f) - 8) {
                    uint16_t crc = protocolCrc16((const uint8_t *)f, (size_t)n);
                    Serial.print(f); Serial.print("*"); Serial.println(crc, HEX);
                }
                handleCommand("testcmd", CMD_SET_TARGET_TEMP, 2450);
                Serial.println("COMMAND_TEST_SENT");
            }
            else if (strcmp(line, "COUNTERS") == 0) {
                /* UART observability snapshot: protocol counters from
                 * protocolCounters() plus the receive-side heartbeat
                 * count (hbRx).  Integers only (AVR printf has no float).
                 * NOT rate-limited: the host asked for it explicitly. */
                uint16_t frames = 0, badCrc = 0, framing = 0, oversize = 0;
                protocolCounters(&frames, &badCrc, &framing, &oversize);
                Serial.print("COUNTERS frames=");
                Serial.print(frames);
                Serial.print(" badCrc=");
                Serial.print(badCrc);
                Serial.print(" framing=");
                Serial.print(framing);
                Serial.print(" oversize=");
                Serial.print(oversize);
                Serial.print(" hbRx=");
                Serial.println(hbRx);
            }
            else if (idx == 0) { /* empty line: ignore */ }
            else { Serial.println("TEST: unknown keyword"); }
        } else if (idx < sizeof(line) - 1) {
            line[idx++] = c;
        }
    }
    /* Frames from the ESP32 still go through the normal parser+ACK path
     * (pollUart), so the UART link can be exercised end to end. */
}
#endif /* TEST_MODE */

/* setup(): heater OFF, motor stopped, state IDLE.  Nothing starts in
 * setup() (boot state). */
void setup()
{
    Serial.begin(9600);
    Serial1.begin(115200);

    pinMode(DIR_PIN, OUTPUT);
    pinMode(STEP_PIN, OUTPUT);
    pinMode(SLEEP_RESET_PIN, OUTPUT);
    pinMode(MS1_PIN, OUTPUT);
    pinMode(MS2_PIN, OUTPUT);
    pinMode(MS3_PIN, OUTPUT);
    pinMode(R_EN, OUTPUT);
    pinMode(L_EN, OUTPUT);
    pinMode(LPWM, OUTPUT);
    pinMode(RPWM, OUTPUT);
    pinMode(THERMISTOR_PIN, INPUT);

    safetyInit();
    stepperInit();
    fanInit();     // boot: fans at 100 % (hotend fan is a safety dependency)
    stateMachineSetOperationMode(operationMode);
    pidInit(&pid, stateMachineTargetC(), operationMode);

    heaterOff();   // boot: heater OFF
    stepperStop(); // boot: motor stopped

    wdtStart(); // WDT enabled only when WDT_ENABLE=1

    debugPrint("Boot complete: heater OFF, motor stopped, state IDLE.\n");
    debugPrint("mode=%s SIM_SENSOR=%d CTRL_LOOP_MS=%lu WDT_ENABLE=%d TEST_MODE=%d\n",
               (operationMode == OPERATION_MODE_REMOTE_CONTROLLED) ? "REMOTE"
                                                                   : "LOCAL",
               SIM_SENSOR, (unsigned long)CTRL_LOOP_MS, WDT_ENABLE, TEST_MODE);
}

/* loop(): non-blocking control loop with correct elapsed-time math. */
void loop()
{
    uint32_t now = millis();
    uptimeMs = now;

#if TEST_MODE
    testModeTick();
#endif

    /* Incoming frames + ACKs out (non-blocking). */
    pollUart();

    /* Fixed-rate control scheduling: one control task every controlLoopMs. */
    if (now - previousControlMs >= controlLoopMs) {
        previousControlMs = now;

        stepControl(now);

        /* Feed the WDT only after the control task has run. */
        wdtFeed();

        /* v2: temperatures and duties print as INTEGER TENTHS.  AVR
         * printf has no float support, so %f would print garbage. */
        int32_t temp10 = (int32_t)(temperature * 10.0f);
        int32_t duty10 = (int32_t)(heaterDutyLast * 10.0f);
        /* fan= stays first (it is the max) so the bench scripts keep
         * parsing it; fanA= and fanB= are appended after it. */
        debugPrint("state=%d temp=%d dC duty=%d dP steps=%d fault=%d fan=%d "
                   "fanA=%d fanB=%d\n",
                   (int)stateMachineGetState(), (int)temp10, (int)duty10,
                   (int)stepperStepsPerSec(), (int)safetyFaultCode(),
                   (int)fanAppliedPercent(), (int)fanAppliedPercentA(),
                   (int)fanAppliedPercentB());
    }

    /* Frames out to the ESP32 (1 Hz each; dropped instead of blocking). */
    sendTFrame(now);
    sendHeartbeat(now);
}
