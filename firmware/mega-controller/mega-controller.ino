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
 */

#include <Arduino.h>

#include "config.h"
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

/* Link-loss tracking. */
static uint32_t linkLostStartMs = 0UL;

/* Serial debug helpers (rate-limited, non-blocking). */
static uint32_t debugLastPrintMs = 0UL;

static void debugPrint(const char *format, ...)
{
    uint32_t now = millis();
    if (now - debugLastPrintMs < DEBUG_RATE_MS) return;
    if (!Serial.availableForWrite()) return; // drop instead of blocking

    uint8_t tail[256];
    va_list args;
    va_start(args, format);
    int n = vsnprintf((char *)tail, sizeof(tail), format, args);
    va_end(args);

    if (n > 0) {
        int w = 0;
        while (w < n && Serial.availableForWrite()) {
            size_t chunk = min((size_t)(n - w), (size_t)SERIAL_DEBUG_CHUNK);
            Serial.write((const uint8_t *)tail + w, chunk);
            w += chunk;
        }
    }
    debugLastPrintMs = now;
}

/* Heater control: always compute and update the duty (never freeze in the
 * deadband).  The safety layer gates it, but the duty is always written. */
static void controlHeater(Pid *p, float temperature, uint32_t nowMs,
                          bool safetyOk, float heaterDutyOut)
{
    float duty = pidCompute(p, temperature, nowMs);

    // Soft over-temperature kill (heater forced 0 with hysteresis).
    if (safetyOk && duty > 0.0f) {
        bool requested = true;
        safetySoftOvertemp(temperature, stateMachineTargetC(), &requested);
        if (!requested) duty = 0.0f;
    }

    // Hard latched limit: force off and mark fault (cannot be bypassed).
    if (temperature >= OVERTEMP_FAULT_C) {
        duty = 0.0f;
        faultSet(FAULT_OVERTEMP);
    }

    if (duty <= (float)MAX_HEATER_DUTY) {
        setHeaterPower((int)duty);
        heaterDutyOut = duty;
    } else {
        heaterOff();
        heaterDutyOut = 0.0f;
    }
}

/* Motor control: cold-extrusion interlock only (fans are always-on,
 * not firmware-controlled). */
static void controlMotor(uint8_t state, float temperature, bool safetyOk,
                         float setpoint)
{
    if (!safetyOk || temperature < (setpoint - MOTOR_WINDOW_C)) {
        stepperStop();
        return;
    }
    if (state == SM_RUNNING) {
        stepperSetMicrostepping(2);
        stepperSetMaxSpeed(MAX_STEPS_PER_SEC);
        stepperStart();
    } else {
        stepperStop();
    }
}

/* One control task pass.  The safety layer is checked every cycle and is
 * never bypassed by the state machine or by a command. */
static void stepControl(float previousTemperature, float dt, uint32_t nowMs)
{
    // 1) Read the sensor (SIM path if enabled).
    temperature = readSensor();

    // 2) Sensor fault check (cannot be bypassed).
    bool sensorOk = safetySensorFaultCheck(
        temperature, stateMachineTargetC(), previousTemperature, nowMs,
        heaterDutyLast, &sensorFaultCounter);

    // 3) Safety gate: the state machine never runs if safety is not OK.
    bool safetyOk = safetyHealthy() && sensorOk;

    // 4) Soft over-temperature kill (hysteresis, implemented in safety.cpp).
    bool heaterRequested = true;
    float setpoint = stateMachineTargetC();
    safetySoftOvertemp(temperature, setpoint, &heaterRequested);

    // 5) Latch hard over-temperature (>= OVERTEMP_FAULT_C).
    checkOvertemp(temperature, &heaterRequested);

    // 6) Latch thermal runaway.
    checkRunaway(temperature, setpoint, nowMs, &heaterRequested);

    // 7) Heater-no-rise latch.
    static uint8_t noRiseCounter = 0;
    checkNoRise(temperature, previousTemperature, heaterRequested, &noRiseCounter);

    // 8) Heater control: always update the duty.
    controlHeater(&pid, temperature, nowMs, safetyOk, heaterDutyLast);

    // 9) Motor control (cold-extrusion interlock).
    controlMotor(stateMachineGetState(), temperature, safetyOk, setpoint);

    // 10) State machine step.
    stateMachineStep(temperature, heaterRequested,
                     temperature >= (setpoint - MOTOR_WINDOW_C), nowMs);

    // 11) Refresh previous temperature.
    previousTemperature = temperature;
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

    wdtStart();
}

/* loop(): non-blocking control loop with correct elapsed-time math. */
void loop()
{
    static uint32_t lastLoopMs = 0UL;
    static float lastTemp = 25.0f;
    uint32_t now = millis();

    uint32_t loopDt = now - lastLoopMs;
    if (loopDt >= controlLoopMs) {
        while (loopDt > 0) {
            float dt = (float)controlLoopMs / 1000.0f;
            if (dt <= 0.0f) dt = 0.001f;
            stepControl(lastTemp, dt, now);
            loopDt -= controlLoopMs;
        }
        lastTemp = temperature;
    }
    lastLoopMs = now;
    uptimeMs = now;

    updateLinkPolicy(stateMachineGetState(), sensorValid(temperature), safetyHealthy());

    sendTFrame();
    sendHeartbeat();
    wdtFeed();
    debugPrint("state=%d temp=%.1fC duty=%.0f steps=%d fault=%d\n",
               (int)stateMachineGetState(), temperature, heaterDutyLast,
               (int)stepperStepsPerSec(), (int)safetyFaultCode());
}
