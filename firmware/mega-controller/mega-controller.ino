/* mega-controller.ino - PET-extrusion controller for the Arduino Mega 2560.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * Thin entry point.  All operation lives in the tabs:
 *   config.h       pin map / constants / units
 *   thermistor.cpp temperature sensing (ADC fault, rail check)
 *   pid.cpp        heater PID (non-blocking, fixed-rate dt)
 *   heater.cpp     BTS7960 drive (heaterOff -> EN LOW, PWM 0)
 *   stepper.cpp    stepper pulses via Timer3/5 ISR
 *   safety.cpp     independent safety layer (sensor fault, over-temp,
 *                  no-rise, runaway, cold-extrusion, watchdog, boot state)
 *   state_machine.cpp machine states (IDLE/HEATING/READY/RUNNING/PAUSED/COOLING/FAULT)
 *   protocol.cpp   UART framing (Serial1 <-> ESP32 UART2)
 *   telemetry.cpp  JSON contract encoding
 *   watchdog.cpp   hardware watchdog
 *
 * Startup rule (never start the heater or motor inside setup()): at boot
 * the heater is OFF, the motor is stopped, state is IDLE.
 *
 * Serial1 (RX1 pin 19 / TX1 pin 18) is wired to the ESP32 UART2
 * (GPIO16 RX / GPIO17 TX).  115200 8N1.
 *
 * Control-path rules:
 *   - fixed-rate loop with correct elapsed-time dt (no division by zero)
 *   - no delay() in the control path
 *   - no blocking Serial.print in the control path (debug is
 *     rate-limited and dropped instead of blocking)
 *   - the safety layer is the single source of truth and is checked
 *     every cycle from the control path
 *
 * Link-loss note: state_machine.h exposes linkLostActive(), but nothing
 * feeds it yet (there is no incoming-frame parser in this build), so the
 * remote link-loss motor stop is inert.  Safety never depends on the link.
 */

#include <Arduino.h>
#include <stdarg.h>
#include <stdio.h>

#include "config.h"
#include "thermistor.h"
#include "safety.h"
#include "state_machine.h"
#include "pid.h"
#include "heater.h"
#include "stepper.h"
#include "protocol.h"
#include "telemetry.h"
#include "watchdog.h"

/* Operation mode (default: heats to target after boot, motor only inside
 * the temperature window). */
static uint8_t operationMode = OPERATION_MODE_LOCAL_AUTONOMOUS;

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
 * deadband) and force 0 whenever the sensor is not trusted or a heater
 * fault is latched.  Returns the duty actually applied (0..MAX_HEATER_DUTY).
 * The .ino never calls faultSet directly: latching happens in safety.cpp
 * (checkOvertemp/checkRunaway/checkNoRise/safetySensorFaultCheck). */
static float controlHeater(Pid *p, float temp, uint32_t nowMs, bool sensorOk)
{
    /* pidCompute() itself returns 0.0 for an implausible temperature
     * (it never fakes a reading; see pid.cpp). */
    float duty = pidCompute(p, temp, nowMs);

    /* Soft over-temperature kill: heater 0 above setpoint + SOFT_MARGIN,
     * with hysteresis (safety.cpp). */
    bool requested = duty > 0.0f;
    safetySoftOvertemp(temp, stateMachineTargetC(), &requested);
    if (!requested) duty = 0.0f;

    /* Hard rules: a bad sensor, a latched SENSOR/OVERTEMP fault, or
     * reaching OVERTEMP_FAULT_C forces the heater off (docs/safety-analysis.md). */
    FaultCode fc = safetyFaultCode();
    if (!sensorOk || fc == FAULT_SENSOR || fc == FAULT_OVERTEMP ||
        temp >= OVERTEMP_FAULT_C) {
        duty = 0.0f;
    }

    if (duty <= (float)MAX_HEATER_DUTY) {
        setHeaterPower((int)duty);
    } else {
        heaterOff();
        duty = 0.0f;
    }
    return duty;
}

/* Motor control: cold-extrusion interlock only (fans are always-on, not
 * firmware-controlled).  Stops the motor unless the state is SM_RUNNING,
 * safety is OK and the temperature is inside the window. */
static void controlMotor(uint8_t state, float temp, bool safetyOk, float setpoint)
{
    if (!safetyOk || temp < (setpoint - MOTOR_WINDOW_C) || state != SM_RUNNING) {
        stepperStop();
        return;
    }
    stepperSetMicrostepping(2);
    stepperSetMaxSpeed(MAX_STEPS_PER_SEC);
    stepperStart();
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

    /* 3) Safety gate: the state machine never runs if safety is not OK. */
    bool safetyOk = safetyHealthy() && sensorOk;

    /* 4) Soft over-temperature kill (hysteresis, safety.cpp). */
    bool heaterRequested = true;
    float setpoint = stateMachineTargetC();
    safetySoftOvertemp(temperature, setpoint, &heaterRequested);

    /* 5) Latch hard over-temperature (>= OVERTEMP_FAULT_C). */
    checkOvertemp(temperature, &heaterRequested);

    /* 6) Latch thermal runaway. */
    checkRunaway(temperature, setpoint, nowMs, &heaterRequested);

    /* 7) Heater-no-rise latch. */
    static uint8_t noRiseCounter = 0;
    checkNoRise(temperature, previousTemperature, heaterRequested, &noRiseCounter);

    /* 8) Heater control: always update the duty. */
    heaterDutyLast = controlHeater(&pid, temperature, nowMs, sensorOk);

    /* 9) Motor control (cold-extrusion interlock). */
    controlMotor(stateMachineGetState(), temperature, safetyOk, setpoint);

    /* 10) State machine step. */
    stateMachineStep(temperature, heaterRequested,
                     temperature >= (setpoint - MOTOR_WINDOW_C), nowMs);

    /* 11) Refresh the previous temperature for the next cycle. */
    previousTemperature = temperature;
}

/* T frame at 1 Hz (docs/uart-protocol.md).  Never blocks: if the UART TX
 * buffer has no room the frame is dropped (the next one repeats in 1 s). */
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
    uint8_t flags = 0; // no SIM, no event bits in this build

    int n = protocolBuildTelemetry(frame, (int)sizeof(frame), txSeq,
                                   temp10, setpoint, dutyPct, state, steps,
                                   fault, flags, uptimeMs);
    if (n <= 0 || n > (int)sizeof(frame)) return;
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
    if (n <= 0 || n > (int)sizeof(frame)) return;
    if (Serial1.availableForWrite() < n) return; // drop, never block
    Serial1.write((const uint8_t *)frame, (size_t)n);
    txSeq++;
}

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
    stateMachineSetOperationMode(operationMode);
    pidInit(&pid, stateMachineTargetC(), operationMode);

    heaterOff();   // boot: heater OFF
    stepperStop(); // boot: motor stopped

    wdtStart(); // WDT enabled only when WDT_ENABLE=1

    debugPrint("Boot complete: heater OFF, motor stopped, state IDLE.\n");
    debugPrint("SIM_SENSOR=%d, CTRL_LOOP_MS=%lu, WDT_ENABLE=%d\n",
               SIM_SENSOR, (unsigned long)CTRL_LOOP_MS, WDT_ENABLE);
}

/* loop(): non-blocking control loop with correct elapsed-time math. */
void loop()
{
    uint32_t now = millis();
    uptimeMs = now;

    /* Fixed-rate control scheduling: one control task every controlLoopMs.
     * Unsigned subtraction is rollover-safe; previousControlMs advances to
     * the actual run time, so there is no drift and no burst of catch-up
     * steps after a stall, and the dt seen by the PID is real elapsed time. */
    if (now - previousControlMs >= controlLoopMs) {
        previousControlMs = now;

        stepControl(now);

        /* Feed the WDT only after the control task has run. */
        wdtFeed();

        debugPrint("state=%d temp=%.1fC duty=%.0f steps=%d fault=%d\n",
                   (int)stateMachineGetState(), temperature, heaterDutyLast,
                   (int)stepperStepsPerSec(), (int)safetyFaultCode());
    }

    /* Frames out to the ESP32 (1 Hz each; dropped instead of blocking). */
    sendTFrame(now);
    sendHeartbeat(now);
}
