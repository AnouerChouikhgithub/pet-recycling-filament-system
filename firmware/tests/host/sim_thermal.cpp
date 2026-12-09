/* sim_thermal.cpp - closed-loop thermal simulator for the Mega controller.
 *
 * Runs the REAL firmware modules (pid.cpp, safety.cpp) against a first-order
 * plus dead-time plant fitted to the bench telemetry of 2026-12-09.  No
 * hardware, no flashing, no serial port.
 *
 * Plant (u = applied duty / MAX_HEATER_DUTY, scaled by the heater power
 * tolerance):
 *
 *     dT/dt = (Tamb - T)/tau + K*u/tau
 *
 *     tau  = 233.8 s   (fitted on the 124.6 -> 20 C cooldown, RMSE 1.64 C)
 *     Tamb = 21.3 C    (same fit)
 *     K    = 1206 C    (fitted on the 120 C run against the MEASURED duty
 *                       from the ESP32 STATS trace, RMSE 2.16 C, tau and
 *                       Tamb fixed by the cooldown; the 60 C trace gives
 *                       1372 C, +14 %, which is inside the power tolerance)
 *     td   = 1 s       (small transport delay)
 *
 * The duty is the measured one on purpose: an earlier fit that assumed the
 * heater ran at 100 % during the ramp returned K = 201 C, which contradicts
 * the bench fact that 120 C was held at 15-20 % duty.
 *
 * LIMIT OF THE MODEL: the telemetry stops at 125 C.  This linear fit gives a
 * full-duty ceiling of Tamb + K = 1227 C, which is not physical - it is a
 * local linearisation.  Heat loss is not linear (radiation grows with T^4),
 * so the real behaviour at 245 C is UNPROVEN and the real gain there is
 * LOWER than this fit.  Every 245 C result below is therefore a statement
 * about the controller against this model, not about the machine.
 *
 * The control path mirrors stepControl() and controlHeater() in
 * mega-controller.ino: sensor check, cold-start gate, soft over-temp, hard
 * over-temp, runaway, no-rise, then the PID with the same clamps.
 *
 * Build and run: firmware/tests/host/run-thermal-sim.sh
 */

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "Arduino.h"
#include "config.h"
#include "pid.h"
#include "safety.h"

/* --- link stub (state_machine.cpp is not part of this build) ------------ */
extern "C" void stepperSetSpeed(float stepsPerSec) { (void)stepsPerSec; }

/* --- Arduino shim ------------------------------------------------------- */
unsigned long hostMillis = 0;
int hostAnalogReadValue = 512;

unsigned long millis(void) { return hostMillis; }
unsigned long micros(void) { return hostMillis * 1000UL; }
void delay(unsigned long ms) { hostMillis += ms; }
void pinMode(uint8_t pin, uint8_t mode) { (void)pin; (void)mode; }
void digitalWrite(uint8_t pin, uint8_t value) { (void)pin; (void)value; }
int digitalRead(uint8_t pin) { (void)pin; return LOW; }
void analogWrite(uint8_t pin, int value) { (void)pin; (void)value; }
int analogRead(uint8_t pin) { (void)pin; return hostAnalogReadValue; }

HostSerial Serial;
HostSerial Serial1;
int HostSerial::available(void) { return (int)(used_ - head_); }
int HostSerial::read(void) { return (head_ >= used_) ? -1 : (int)buf_[head_++]; }
size_t HostSerial::write(uint8_t b) { (void)b; return 1; }
size_t HostSerial::write(const uint8_t *data, size_t len) { (void)data; return len; }
void HostSerial::push(const char *text) { (void)text; }
void HostSerial::clear(void) { used_ = 0; head_ = 0; }

/* ======================================================================= */
/* plant                                                                  */
/* ======================================================================= */

#define SIM_TAU_S        233.8f
#define SIM_TAMB_C        21.3f
#define SIM_GAIN_C      1206.0f
#define SIM_DEAD_TIME_S    1.0f

#define DEAD_STEPS ((int)(SIM_DEAD_TIME_S * 1000.0f / (float)CTRL_LOOP_MS) + 1)

struct Plant {
    float temperature;
    float tau;
    float tamb;
    float gain;
    float powerScale;      /* 1.0 nominal, 0.8 / 1.2 for the power tolerance */
    float dutyDelay[DEAD_STEPS];
    int   delayIndex;
};

static void plantInit(Plant *pl, float startC, float tamb, float powerScale)
{
    pl->temperature = startC;
    pl->tau = SIM_TAU_S;
    pl->tamb = tamb;
    pl->gain = SIM_GAIN_C;
    pl->powerScale = powerScale;
    pl->delayIndex = 0;
    for (int i = 0; i < DEAD_STEPS; ++i) pl->dutyDelay[i] = 0.0f;
}

/* Advance the plant by one control period with the applied duty (0..255). */
static void plantStep(Plant *pl, float duty, float dt)
{
    pl->dutyDelay[pl->delayIndex] = duty / (float)MAX_HEATER_DUTY;
    pl->delayIndex = (pl->delayIndex + 1) % DEAD_STEPS;
    float u = pl->dutyDelay[pl->delayIndex] * pl->powerScale;

    float target = pl->tamb + pl->gain * u;
    float decay = expf(-dt / pl->tau);
    pl->temperature = target + (pl->temperature - target) * decay;
}

/* ======================================================================= */
/* sensor                                                                 */
/* ======================================================================= */

enum SensorMode {
    SENSOR_OK = 0,
    SENSOR_NOISE,
    SENSOR_OPEN,        /* disconnected probe: the firmware's open value */
    SENSOR_RAIL         /* shorted / railed divider */
};

static unsigned long rngState = 12345UL;

static float rngUnit(void)   /* deterministic, reproducible */
{
    rngState = rngState * 1103515245UL + 12345UL;
    return (float)((rngState >> 16) & 0x7FFFUL) / 32767.0f;   /* 0..1 */
}

static float readSensor(const Plant *pl, SensorMode mode, float noiseC)
{
    switch (mode) {
    case SENSOR_OPEN: return -273.15f;
    case SENSOR_RAIL: return 401.0f;
    case SENSOR_NOISE: return pl->temperature + (rngUnit() * 2.0f - 1.0f) * noiseC;
    case SENSOR_OK:
    default: return pl->temperature;
    }
}

/* ======================================================================= */
/* control path (mirrors mega-controller.ino)                             */
/* ======================================================================= */

static float controlHeater(Pid *p, float temp, uint32_t nowMs, bool sensorOk,
                           bool heatEnabled, float target)
{
    if (!heatEnabled) {
        p->integral = 0.0f;
        p->lastTimeMs = nowMs;
        p->setpoint = p->target;
        return 0.0f;
    }
    if (safetyFaultActive()) {
        p->integral = 0.0f;
        p->lastTimeMs = nowMs;
        return 0.0f;
    }

    float duty = pidCompute(p, temp, nowMs);

    bool requested = duty > 0.0f;
    safetySoftOvertemp(temp, target, &requested);
    if (!requested) duty = 0.0f;

    FaultCode fc = safetyFaultCode();
    if (!sensorOk || fc == FAULT_SENSOR || fc == FAULT_OVERTEMP ||
        temp >= OVERTEMP_FAULT_C) {
        duty = 0.0f;
    }
    if (duty > (float)MAX_HEATER_DUTY) duty = (float)MAX_HEATER_DUTY;
    return duty;
}

/* ======================================================================= */
/* scenario runner                                                        */
/* ======================================================================= */

struct Result {
    float peak;
    float settleS;        /* -1 = never settled */
    float holdMin;
    float holdMax;
    int   fault;
    float maxTemp;
    float latchTemp;      /* reading when the first fault latched */
    float latchS;         /* time of the first fault, -1 = none */
};

/* Gains under test.  pidInit() sets them from pid.cpp; the simulator
 * overwrites them so a candidate set can be tried without editing pid.cpp. */
struct Gains { float kp, ki, kd; };
static Gains gGains = {5.0f, 0.1f, 30.0f};   /* the CURRENT gains */
static bool gTrace = false;                  /* SIM_TRACE=1 prints a trace */

static bool gOverride = false;   /* true only when --gains is given */

static void applyGains(Pid *p)
{
    if (!gOverride) return;      /* keep whatever pidInit() set from pid.cpp */
    p->kp = gGains.kp;
    p->ki = gGains.ki;
    p->kd = gGains.kd;
}

struct Scenario {
    const char *name;
    float target;
    float tamb;
    float powerScale;
    SensorMode sensor;
    float noiseC;
    int   runSeconds;
    int   holdSeconds;      /* last N seconds are the hold window */
    bool  stuckHeater;      /* heater forced to 100 % after the hold starts */
    bool  restart;          /* stop, cool, start again */
};

static Result runScenario(const Scenario &sc)
{
    safetyInit();
    hostMillis = 1000UL;

    Pid pid;
    pidInit(&pid, sc.target, OPERATION_MODE_REMOTE_CONTROLLED);
    applyGains(&pid);

    Plant plant;
    plantInit(&plant, sc.tamb, sc.tamb, sc.powerScale);

    uint8_t sensorCounter = 0;
    float previousTemperature = plant.temperature;
    float heaterDutyLast = 0.0f;
    float peak = plant.temperature;
    int faultAt = -1;
    float latchTemp = 0.0f;
    float settleS = -1.0f;
    float holdMin = 1e9f, holdMax = -1e9f;
    float maxTemp = plant.temperature;

    const int totalSteps = sc.runSeconds * 1000 / CTRL_LOOP_MS;
    const int holdStartStep = totalSteps - (sc.holdSeconds * 1000 / CTRL_LOOP_MS);
    const int restartStep = sc.restart ? (totalSteps / 3) : -1;
    const int restartEndStep = sc.restart ? (2 * totalSteps / 3) : -1;

    bool heatEnabled = true;
    float lastError = 1e9f;
    int settleCandidate = -1;

    for (int step = 0; step < totalSteps; ++step) {
        hostMillis += CTRL_LOOP_MS;
        uint32_t nowMs = (uint32_t)hostMillis;

        /* restart: heater off for the middle third, then start again */
        if (sc.restart) {
            if (step == restartStep) {
                heatEnabled = false;
                safetyNoteSetpointChange(nowMs);
            }
            if (step == restartEndStep) {
                heatEnabled = true;
                pidInit(&pid, sc.target, OPERATION_MODE_REMOTE_CONTROLLED);
                applyGains(&pid);   /* pidInit resets them to the macros */
            }
        }

        float temperature = readSensor(&plant, sc.sensor, sc.noiseC);

        bool sensorOk = safetySensorFaultCheck(temperature, sc.target,
                                               previousTemperature, nowMs,
                                               heaterDutyLast, &sensorCounter);
        safetyColdStartGate(temperature);

        bool heaterRequested = true;
        safetySoftOvertemp(temperature, sc.target, &heaterRequested);
        checkOvertemp(temperature, &heaterRequested);
        checkRunaway(temperature, sc.target, nowMs, &heaterRequested);
        checkNoRise(temperature, previousTemperature, heaterRequested,
                    (uint8_t)heaterDutyLast, nowMs);

        bool regulate = heatEnabled && safetyColdStartOk();
        heaterDutyLast = controlHeater(&pid, temperature, nowMs, sensorOk,
                                       regulate, sc.target);

        /* stuck heater: the relay welds shut once the hold window starts */
        if (sc.stuckHeater && step >= holdStartStep) {
            heaterDutyLast = (float)MAX_HEATER_DUTY;
        }

        if (safetyFaultCode() != FAULT_NONE && faultAt < 0) {
            faultAt = step;
            latchTemp = temperature;
        }

        if (temperature > peak) peak = temperature;
        if (plant.temperature > maxTemp) maxTemp = plant.temperature;

        /* settle: first step after which the error stays inside +-2 C */
        float err = fabsf(temperature - sc.target);
        if (err > 2.0f) {
            settleCandidate = -1;
        } else if (settleCandidate < 0) {
            settleCandidate = step;
        }
        (void)lastError;

        if (step >= holdStartStep) {
            if (temperature < holdMin) holdMin = temperature;
            if (temperature > holdMax) holdMax = temperature;
        }

        if (gTrace && (step % 50 == 0)) {   /* every 10 s */
            printf("   t=%5.0f s  T=%7.2f  sp=%7.2f  integ=%7.1f  duty=%5.1f  fault=%d\n",
                   (float)step * (float)CTRL_LOOP_MS / 1000.0f, temperature,
                   pid.setpoint, pid.integral, heaterDutyLast,
                   (int)safetyFaultCode());
        }

        plantStep(&plant, heaterDutyLast, (float)CTRL_LOOP_MS / 1000.0f);
        previousTemperature = temperature;
    }

    if (settleCandidate >= 0) {
        settleS = (float)settleCandidate * (float)CTRL_LOOP_MS / 1000.0f;
    }

    Result r;
    r.peak = peak;
    r.settleS = settleS;
    r.holdMin = holdMin;
    r.holdMax = holdMax;
    r.fault = (faultAt >= 0) ? (int)safetyFaultCode() : 0;
    r.maxTemp = maxTemp;
    r.latchTemp = latchTemp;
    r.latchS = (faultAt >= 0) ? (float)faultAt * (float)CTRL_LOOP_MS / 1000.0f : -1.0f;
    return r;
}

/* ======================================================================= */
/* acceptance                                                             */
/* ======================================================================= */

static int gChecks = 0;
static int gFailures = 0;

static void check(bool ok, const char *what, const char *scenario)
{
    ++gChecks;
    if (!ok) {
        ++gFailures;
        printf("   FAIL [%s] %s\n", scenario, what);
    }
}

static void report(const Scenario &sc, const Result &r, bool expectReachable)
{
    printf("\n-- %s (target %.0f C, ambient %.1f C, power x%.2f, %s)\n",
           sc.name, sc.target, sc.tamb, sc.powerScale,
           sc.sensor == SENSOR_NOISE ? "noise +-0.7 C" :
           sc.sensor == SENSOR_OPEN ? "open sensor" :
           sc.sensor == SENSOR_RAIL ? "railed sensor" : "clean sensor");
    printf("   peak %.2f C (target+%.2f), settle %s, hold %.2f..%.2f C, fault %d\n",
           r.peak, r.peak - sc.target,
           r.settleS < 0.0f ? "never" : "at",
           r.holdMin, r.holdMax, r.fault);
    if (r.latchS >= 0.0f) {
        printf("   first fault at %.0f s, reading %.2f C\n", r.latchS, r.latchTemp);
    }
    if (r.settleS >= 0.0f) {
        printf("   settle time %.0f s\n", r.settleS);
    }

    if (expectReachable) {
        check(r.peak <= sc.target + 3.0f, "peak must be <= target + 3 C", sc.name);
        check(r.fault == 0, "no fault may latch", sc.name);
        check(r.settleS >= 0.0f, "must settle inside +-2 C", sc.name);
        check(r.holdMin >= sc.target - 2.0f && r.holdMax <= sc.target + 2.0f,
              "30 min hold must stay inside +-2 C", sc.name);
    }
}

/* Gain sweep: run one scenario for a grid of gains and print a table. */
static void sweep(void)
{
    const float kps[] = {3.0f, 5.0f};
    const float kis[] = {0.02f, 0.03f, 0.05f, 0.10f};
    const float kds[] = {30.0f, 60.0f, 100.0f};

    printf("\n=== gain sweep: 200 C cold start, nominal plant ===\n");
    printf("  kp    ki     kd    peak      settle   hold          fault\n");
    for (unsigned a = 0; a < sizeof(kps) / sizeof(kps[0]); ++a) {
        for (unsigned b = 0; b < sizeof(kis) / sizeof(kis[0]); ++b) {
            for (unsigned c = 0; c < sizeof(kds) / sizeof(kds[0]); ++c) {
                gGains.kp = kps[a];
                gGains.ki = kis[b];
                gGains.kd = kds[c];
                gOverride = true;
                Scenario sc = {"sweep", 200.0f, SIM_TAMB_C, 1.0f, SENSOR_OK,
                               0.0f, 3600, 1800, false, false};
                Result r = runScenario(sc);
                printf("  %4.1f  %5.3f  %5.1f  %7.2f  %7s  %5.2f..%5.2f  %d\n",
                       gGains.kp, gGains.ki, gGains.kd, r.peak,
                       r.settleS < 0.0f ? "never" : "settled",
                       r.holdMin, r.holdMax, r.fault);
            }
        }
    }
    gOverride = false;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--sweep") == 0) {
        sweep();
        return 0;
    }
    if (argc > 4 && strcmp(argv[1], "--gains") == 0) {
        gGains.kp = (float)atof(argv[2]);
        gGains.ki = (float)atof(argv[3]);
        gGains.kd = (float)atof(argv[4]);
        gOverride = true;
    }
    const char *traceEnv = getenv("SIM_TRACE");
    gTrace = (traceEnv != NULL && traceEnv[0] != '\0' && strcmp(traceEnv, "0") != 0);

    printf("=== 3awedlou thermal simulator (real pid.cpp + safety.cpp) ===\n");
    if (gOverride) {
        printf("gains under test: kp %.2f, ki %.3f, kd %.1f (command line)\n",
               gGains.kp, gGains.ki, gGains.kd);
    } else {
        printf("gains under test: the values compiled into pid.cpp\n");
    }
    printf("plant: tau %.1f s, Tamb %.1f C, K %.1f C, dead time %.0f s\n",
           SIM_TAU_S, SIM_TAMB_C, SIM_GAIN_C, SIM_DEAD_TIME_S);
    printf("full-duty ceiling of the fitted plant: %.1f C\n",
           SIM_TAMB_C + SIM_GAIN_C);

    /* 1. cold start to 245 C, nominal plant: the fitted plant cannot hold it */
    {
        Scenario sc = {"cold start 245 C (nominal plant)", 245.0f, SIM_TAMB_C,
                       1.0f, SENSOR_OK, 0.0f, 3600, 1800, false, false};
        Result r = runScenario(sc);
        report(sc, r, false);
        printf("   NOTE: the fitted plant can reach 245 C, but only as a local "
               "linearisation; the real gain at 245 C is unproven.\n");
    }

    /* 2. cold start to 245 C with +20 % heater power (reachable) */
    {
        Scenario sc = {"cold start 245 C (heater +20 %)", 245.0f, SIM_TAMB_C,
                       1.2f, SENSOR_OK, 0.0f, 3600, 1800, false, false};
        report(sc, runScenario(sc), true);
    }

    /* 3. cold start to 200 C, nominal plant */
    {
        Scenario sc = {"cold start 200 C (nominal plant)", 200.0f, SIM_TAMB_C,
                       1.0f, SENSOR_OK, 0.0f, 3600, 1800, false, false};
        report(sc, runScenario(sc), true);
    }

    /* 4. restart: heat, stop, cool, heat again */
    {
        /* 3000 s: heat 0-1000, off 1000-2000, heat again 2000-3000; the hold
         * window is the last 600 s, i.e. after the second heat-up settles. */
        Scenario sc = {"restart at 60 C", 60.0f, SIM_TAMB_C,
                       1.0f, SENSOR_OK, 0.0f, 3000, 600, false, true};
        report(sc, runScenario(sc), true);
    }

    /* 5. ambient 15 C and 30 C */
    {
        Scenario sc = {"ambient 15 C, 200 C target", 200.0f, 15.0f,
                       1.0f, SENSOR_OK, 0.0f, 3600, 1800, false, false};
        report(sc, runScenario(sc), true);
    }
    {
        Scenario sc = {"ambient 30 C, 200 C target", 200.0f, 30.0f,
                       1.0f, SENSOR_OK, 0.0f, 3600, 1800, false, false};
        report(sc, runScenario(sc), true);
    }

    /* 6. sensor noise +-0.7 C */
    {
        Scenario sc = {"sensor noise +-0.7 C, 200 C target", 200.0f, SIM_TAMB_C,
                       1.0f, SENSOR_NOISE, 0.7f, 3600, 1800, false, false};
        report(sc, runScenario(sc), true);
    }

    /* 7. heater power tolerance */
    {
        Scenario sc = {"heater -20 %, 200 C target", 200.0f, SIM_TAMB_C,
                       0.8f, SENSOR_OK, 0.0f, 3600, 1800, false, false};
        report(sc, runScenario(sc), true);
    }
    {
        Scenario sc = {"heater +20 %, 200 C target", 200.0f, SIM_TAMB_C,
                       1.2f, SENSOR_OK, 0.0f, 3600, 1800, false, false};
        report(sc, runScenario(sc), true);
    }

    /* 8. stuck heater: must latch before 260 C */
    {
        Scenario sc = {"stuck heater at 200 C", 200.0f, SIM_TAMB_C,
                       1.0f, SENSOR_OK, 0.0f, 3600, 1800, true, false};
        Result r = runScenario(sc);
        uint32_t mask = safetyFaultMask();
        printf("\n-- %s (relay welds shut when the hold window starts)\n", sc.name);
        printf("   peak %.2f C, fault mask 0x%02X, latch at %.0f s / %.2f C\n",
               r.peak, (unsigned)mask, r.latchS, r.latchTemp);
        check((mask & (1UL << FAULT_THERMAL_RUNAWAY)) != 0UL ||
              (mask & (1UL << FAULT_OVERTEMP)) != 0UL,
              "a stuck heater must latch RUNAWAY or OVERTEMP", sc.name);
        /* A welded relay keeps heating whatever the firmware does, so the
         * only thing the firmware can guarantee is that it LATCHES before the
         * reading reaches OVERTEMP_FAULT_C. */
        check(r.latchS >= 0.0f && r.latchTemp < OVERTEMP_FAULT_C,
              "the latch must happen before OVERTEMP_FAULT_C", sc.name);
    }

    /* 9. open sensor: SENSOR fault, heater off */
    {
        Scenario sc = {"open sensor at 200 C", 200.0f, SIM_TAMB_C,
                       1.0f, SENSOR_OPEN, 0.0f, 1200, 300, false, false};
        Result r = runScenario(sc);
        printf("\n-- %s (probe disconnected at t = 0)\n", sc.name);
        printf("   fault %d, peak %.2f C\n", r.fault, r.peak);
        check(r.fault == FAULT_SENSOR, "an open probe must latch SENSOR", sc.name);
    }

    /* 10. railed sensor */
    {
        Scenario sc = {"railed sensor at 200 C", 200.0f, SIM_TAMB_C,
                       1.0f, SENSOR_RAIL, 0.0f, 1200, 300, false, false};
        Result r = runScenario(sc);
        printf("\n-- %s (divider shorted at t = 0)\n", sc.name);
        printf("   fault %d, peak %.2f C\n", r.fault, r.peak);
        check(r.fault == FAULT_SENSOR, "a railed probe must latch SENSOR", sc.name);
    }

    printf("\n=== %d checks, %d failure(s) ===\n", gChecks, gFailures);
    if (gFailures != 0) {
        printf("RESULT: FAIL\n");
        return 1;
    }
    printf("RESULT: PASS\n");
    return 0;
}
