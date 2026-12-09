/* sim_thermal.cpp - closed-loop thermal simulator for the Mega controller.
 *
 * Runs the REAL firmware modules (pid.cpp, safety.cpp) against a plant whose
 * heat loss is fitted on the bench telemetry of 2026-12-09.  No hardware, no
 * flashing, no serial port.
 *
 * PLANT (u = applied duty / MAX_HEATER_DUTY, kelvin Tk = T + 273.15):
 *
 *     dT/dt = G*u - Ac*(T - Ta) - B*(Tk^4 - Tak^4)
 *
 *     Ta = 19.75 C     fitted ambient (cooldown fit, S7, 124.6 -> 20 C)
 *     Ac = 4.635e-05 1/s      linear (convection + conduction) loss
 *     B  = 3.21397e-11 1/(s K^3)   radiation loss
 *     G  = 5.66 C/s at 100 % duty  (120 C run, MEASURED duty from the
 *                                  ESP32 STATS trace)
 *     td = 6 s         transport delay (same fit)
 *
 * The old simulator used a first-order plant with ONE time constant
 * (tau 233.8 s, K 1206 C).  It cannot hold both bench facts at once: 60 C is
 * held at 2.9 % duty and the 120 C ramp needed 14-22 %.  The fitted loss
 * therefore grows like T^4, not like T: the equivalent time constant is
 * 210 s at 60 C, 128 s at 120 C and 56 s at 245 C.
 *
 * LIMITS OF THE MODEL, read before trusting any 245 C number:
 *   - the telemetry stops at 125 C.  Everything above it is EXTRAPOLATED;
 *   - the two loss terms cannot be separated from this data set: the fit
 *     drives the linear term to almost zero, so the model is close to pure
 *     radiation.  A 245 C cooldown on the real machine would separate them;
 *   - the fitted G implies a 100 % duty rise of about 5 C/s, which is a
 *     statement about duty/power, not a measurement at full power;
 *   - the model has no fan curve, no frame conduction stand-in, no ageing.
 * A result here says what the CONTROLLER does against this plant.  It does
 * not prove the machine can hold 245 C.
 *
 * The control path mirrors stepControl() / controlHeater() in
 * mega-controller.ino: sensor check, cold-start gate, soft over-temp, hard
 * over-temp, runaway, no-rise, then the PID with the same clamps.
 *
 * Build and run: firmware/tests/host/run-thermal-sim.sh
 *   (no argument)  acceptance checks, both gain sets
 *   --matrix       plant spread x gain sets, plus the fault cases
 *   --disturb      setpoint step 200 -> 245 C and a -10 C air step
 *   --gains kp ki kd   adds a third candidate gain set
 *   SIM_TRACE=1    print a 10 s trace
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

#define SIM_TAMB_C        19.75f      /* fitted ambient, deg C */
#define SIM_LOSS_AC       4.635e-05f  /* 1/s */
#define SIM_LOSS_B        3.21397e-11f/* 1/(s K^3) */
#define SIM_GAIN_CPS      5.66f       /* deg C/s at 100 % duty */
#define SIM_TD_S          6.0f        /* transport delay, s */
#define MAX_DEAD_STEPS    80          /* 16 s at the 200 ms loop */

struct PlantParams {
    float tamb;        /* ambient, deg C */
    float tauScale;    /* 1.0 = fitted; divides every rate (thermal mass) */
    float gainScale;   /* multiplies the heat input (K spread) */
    float powerScale;  /* multiplies the applied duty (heater tolerance) */
    float tdScale;     /* multiplies the dead time */
};

struct Plant {
    float temperature;
    float tamb;
    float ac, bl, gain;
    float powerScale;
    int   tdSteps;
    float dutyDelay[MAX_DEAD_STEPS];
    int   idx;
};

static float lossAt(const Plant *pl, float t)
{
    float tk = t + 273.15f;
    float ta = pl->tamb + 273.15f;
    return pl->ac * (t - pl->tamb) + pl->bl * (tk * tk * tk * tk - ta * ta * ta * ta);
}

static void plantInit(Plant *pl, float startC, const PlantParams &pp)
{
    pl->temperature = startC;
    pl->tamb = pp.tamb;
    pl->ac = SIM_LOSS_AC / pp.tauScale;
    pl->bl = SIM_LOSS_B / pp.tauScale;
    pl->gain = SIM_GAIN_CPS / pp.tauScale * pp.gainScale;
    pl->powerScale = pp.powerScale;
    pl->tdSteps = (int)(SIM_TD_S * pp.tdScale * 1000.0f / (float)CTRL_LOOP_MS + 0.5f);
    if (pl->tdSteps < 0) pl->tdSteps = 0;
    if (pl->tdSteps >= MAX_DEAD_STEPS) pl->tdSteps = MAX_DEAD_STEPS - 1;
    pl->idx = 0;
    for (int i = 0; i < MAX_DEAD_STEPS; ++i) pl->dutyDelay[i] = 0.0f;
}

/* Advance the plant by one control period with the applied duty (0..255). */
static void plantStep(Plant *pl, float duty, float dt)
{
    pl->dutyDelay[pl->idx] = duty;
    pl->idx = (pl->idx + 1) % MAX_DEAD_STEPS;
    int readIdx = (pl->idx - pl->tdSteps + 2 * MAX_DEAD_STEPS) % MAX_DEAD_STEPS;
    float u = pl->dutyDelay[readIdx] / (float)MAX_HEATER_DUTY * pl->powerScale;
    pl->temperature += dt * (pl->gain * u - lossAt(pl, pl->temperature));
}

/* Steady-state temperature at 100 % duty: the plant's own ceiling. */
static float plantCeiling(const Plant *pl)
{
    float lo = pl->tamb, hi = 800.0f;
    float need = pl->gain * pl->powerScale;
    if (lossAt(pl, hi) < need) return hi;
    for (int i = 0; i < 60; ++i) {
        float mid = 0.5f * (lo + hi);
        if (lossAt(pl, mid) < need) lo = mid; else hi = mid;
    }
    return lo;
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
/* gain sets                                                              */
/* ======================================================================= */

struct GainSet {
    const char *name;
    float kp, ki, kd;
};

static GainSet gSets[3] = {
    { "current  Kp 5  Ki 0.1   Kd 30", 5.0f, 0.10f, 30.0f },
    { "proposed Kp 5  Ki 0.02  Kd 30", 5.0f, 0.02f, 30.0f },
    { "candidate", 5.0f, 0.02f, 30.0f }
};
static int gSetCount = 2;

static bool gTrace = false;

/* ======================================================================= */
/* scenario runner                                                        */
/* ======================================================================= */

struct Scenario {
    const char *name;
    float target;
    float tamb;
    float tauScale;
    float gainScale;
    float powerScale;
    float tdScale;
    SensorMode sensor;
    float noiseC;
    int   runSeconds;
    int   holdSeconds;     /* last N seconds are the hold window */
    bool  stuckHeater;     /* relay welds shut when the hold window starts */
    bool  restart;         /* stop, cool, start again */
    int   stepAtS;         /* setpoint step time, 0 = none */
    float stepTarget;
    int   airStepAtS;      /* ambient step time, 0 = none */
    float airStepC;
};

struct Result {
    float peak;            /* highest reading, deg C */
    float settleS;         /* last time outside +-2 C, -1 = never settled */
    float holdMin, holdMax;
    int   holdSamples;
    int   fault;
    uint32_t faultMask;
    float latchTemp, latchS;
    float ceiling;         /* 100 % duty steady state of this plant */
    bool  reachable;       /* ceiling >= target - 1 C */
    float stepPeak;        /* peak after the setpoint step */
    float recoveryS;       /* last time outside +-2 C after the step */
    float firstInS;        /* first time inside +-2 C after the step */
    float ruLatchS;        /* first RUNAWAY / OVERTEMP latch, -1 = none */
    float ruLatchTemp;     /* reading at that latch */
};

static Result runScenario(const Scenario &sc, const GainSet &gs)
{
    if (gTrace) printf("\n# trace: %s / %s\n", sc.name, gs.name);
    safetyInit();
    hostMillis = 1000UL;
    rngState = 12345UL;             /* same noise sequence for every run */

    float target = sc.target;

    Pid pid;
    pidInit(&pid, target, OPERATION_MODE_REMOTE_CONTROLLED);
    pid.kp = gs.kp;
    pid.ki = gs.ki;
    pid.kd = gs.kd;

    PlantParams pp;
    pp.tamb = sc.tamb;
    pp.tauScale = sc.tauScale;
    pp.gainScale = sc.gainScale;
    pp.powerScale = sc.powerScale;
    pp.tdScale = sc.tdScale;

    Plant plant;
    plantInit(&plant, sc.tamb, pp);
    float ceiling = plantCeiling(&plant);

    uint8_t sensorCounter = 0;
    float previousTemperature = plant.temperature;
    float heaterDutyLast = 0.0f;
    float peak = plant.temperature;
    float stepPeak = plant.temperature;
    int faultStep = -1;
    float latchTemp = 0.0f;
    float holdMin = 1e9f, holdMax = -1e9f;
    int holdSamples = 0;
    float lastOutS = 0.0f;
    float recoveryS = -1.0f;
    float firstInS = -1.0f;
    float disturbT0 = -1.0f;
    float ruLatchS = -1.0f;
    float ruLatchTemp = 0.0f;

    const int totalSteps = sc.runSeconds * 1000 / (int)CTRL_LOOP_MS;
    const int holdStartStep = totalSteps - (sc.holdSeconds * 1000 / (int)CTRL_LOOP_MS);
    const int restartStep = sc.restart ? totalSteps / 3 : -1;
    const int restartEndStep = sc.restart ? (2 * totalSteps) / 3 : -1;
    const int stepStep = sc.stepAtS > 0 ? sc.stepAtS * 1000 / (int)CTRL_LOOP_MS : -1;
    const int airStep = sc.airStepAtS > 0 ? sc.airStepAtS * 1000 / (int)CTRL_LOOP_MS : -1;

    bool heatEnabled = true;

    for (int step = 0; step < totalSteps; ++step) {
        hostMillis += CTRL_LOOP_MS;
        uint32_t nowMs = (uint32_t)hostMillis;
        float tNow = (float)step * (float)CTRL_LOOP_MS / 1000.0f;

        /* restart: heater off for the middle third, then start again */
        if (sc.restart) {
            if (step == restartStep) {
                heatEnabled = false;
                safetyNoteSetpointChange(nowMs);
            }
            if (step == restartEndStep) {
                heatEnabled = true;
                pidInit(&pid, sc.target, OPERATION_MODE_REMOTE_CONTROLLED);
                pid.kp = gs.kp;
                pid.ki = gs.ki;
                pid.kd = gs.kd;
            }
        }

        /* setpoint step while holding (200 -> 245 C) */
        if (step == stepStep) {
            target = sc.stepTarget;
            pidSetTarget(&pid, target);
            if (sc.stepTarget < sc.target) safetyNoteSetpointChange(nowMs);
            disturbT0 = tNow;
            recoveryS = 0.0f;
        }

        /* air step while holding: ambient drops by airStepC */
        if (step == airStep) {
            plant.tamb += sc.airStepC;
            disturbT0 = tNow;
            recoveryS = 0.0f;
        }

        float temperature = readSensor(&plant, sc.sensor, sc.noiseC);

        bool sensorOk = safetySensorFaultCheck(temperature, target,
                                               previousTemperature, nowMs,
                                               heaterDutyLast, &sensorCounter);
        safetyColdStartGate(temperature);

        bool heaterRequested = true;
        safetySoftOvertemp(temperature, target, &heaterRequested);
        checkOvertemp(temperature, &heaterRequested);
        checkRunaway(temperature, target, nowMs, &heaterRequested);
        checkNoRise(temperature, previousTemperature, heaterRequested,
                    (uint8_t)heaterDutyLast, nowMs);

        bool regulate = heatEnabled && safetyColdStartOk();
        heaterDutyLast = controlHeater(&pid, temperature, nowMs, sensorOk,
                                       regulate, target);

        /* stuck heater: the contactor welds shut once the hold window starts.
         * The PID keeps commanding its own duty; the HEATER sees 100 %
         * whatever the firmware asks.  Writing 255 into heaterDutyLast would
         * instead look like a firmware command and trip the stuck-sensor
         * rule after 2 s, which hides the runaway. */
        float appliedDuty = heaterDutyLast;
        if (sc.stuckHeater && step >= holdStartStep) {
            appliedDuty = (float)MAX_HEATER_DUTY;
        }

        if (safetyFaultCode() != FAULT_NONE && faultStep < 0) {
            faultStep = step;
            latchTemp = temperature;
        }
        FaultCode nowFault = safetyFaultCode();
        if ((nowFault == FAULT_THERMAL_RUNAWAY || nowFault == FAULT_OVERTEMP) &&
            ruLatchS < 0.0f) {
            ruLatchS = tNow;
            ruLatchTemp = temperature;
        }

        if (temperature > peak) peak = temperature;
        if (step >= stepStep && stepStep >= 0 && temperature > stepPeak) {
            stepPeak = temperature;
        }

        float err = fabsf(temperature - target);
        if (err > 2.0f) lastOutS = tNow;

        /* recovery after a disturbance: first time inside +-2 C, and the
         * last time outside it (a limit cycle never settles). */
        if (disturbT0 >= 0.0f) {
            if (err > 2.0f) {
                recoveryS = tNow - disturbT0;
            } else if (firstInS < 0.0f) {
                firstInS = tNow - disturbT0;
            }
        }

        if (step >= holdStartStep) {
            if (temperature < holdMin) holdMin = temperature;
            if (temperature > holdMax) holdMax = temperature;
            ++holdSamples;
        }

        if (gTrace && (step % 50 == 0)) {   /* every 10 s */
            printf("   t=%5.0f s  T=%7.2f  sp=%7.2f  integ=%7.1f  duty=%5.1f  fault=%d\n",
                   tNow, temperature, pid.setpoint, pid.integral, heaterDutyLast,
                   (int)safetyFaultCode());
        }

        plantStep(&plant, appliedDuty, (float)CTRL_LOOP_MS / 1000.0f);
        previousTemperature = temperature;
    }

    Result r;
    r.peak = peak;
    r.settleS = (lastOutS >= (float)(sc.runSeconds - sc.holdSeconds) - 0.01f)
                ? -1.0f : lastOutS;
    r.holdMin = holdMin;
    r.holdMax = holdMax;
    r.holdSamples = holdSamples;
    r.fault = (faultStep >= 0) ? (int)safetyFaultCode() : 0;
    r.faultMask = safetyFaultMask();
    r.latchTemp = latchTemp;
    r.latchS = (faultStep >= 0) ? (float)faultStep * (float)CTRL_LOOP_MS / 1000.0f
                                : -1.0f;
    r.ceiling = ceiling;
    r.reachable = ceiling >= sc.target - 1.0f;
    r.stepPeak = stepPeak;
    r.recoveryS = recoveryS;
    r.firstInS = firstInS;
    r.ruLatchS = ruLatchS;
    r.ruLatchTemp = ruLatchTemp;
    return r;
}

/* ======================================================================= */
/* checks and reporting                                                   */
/* ======================================================================= */

static void printBanner(void);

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

static void reportLine(const Scenario &sc, const GainSet &gs, const Result &r)
{
    printf("%-38s | %-30s peak %+6.2f  settle %6s  hold %6.2f..%6.2f  fault %d\n",
           sc.name, gs.name, r.peak - sc.target,
           r.settleS < 0.0f ? "never" : "ok",
           r.holdMin, r.holdMax, r.fault);
    if (!r.reachable) {
        printf("   (plant ceiling %.1f C at 100 %% duty: target not reachable)\n",
               r.ceiling);
    }
    if (r.latchS >= 0.0f) {
        printf("   first fault at %.1f s, reading %.2f C, mask 0x%02X\n",
               r.latchS, r.latchTemp, (unsigned)r.faultMask);
    }
    if (r.ruLatchS >= 0.0f && r.ruLatchS != r.latchS) {
        printf("   first RUNAWAY/OVERTEMP latch at %.1f s, reading %.2f C\n",
               r.ruLatchS, r.ruLatchTemp);
    }
}

/* ======================================================================= */
/* 1. acceptance checks                                                   */
/* ======================================================================= */

static void acceptanceOne(const GainSet &gs)
{
    Scenario sc;

    printf("\n--- gain set: %s\n", gs.name);

    /* cold start 245 C, nominal plant */
    sc = {"cold start 245 C, nominal plant", 245.0f, 21.0f,
          1.0f, 1.0f, 1.0f, 1.0f, SENSOR_OK, 0.0f, 2400, 900, false, false, 0, 0.0f, 0, 0.0f};
    {
        Result r = runScenario(sc, gs);
        reportLine(sc, gs, r);
        check(r.peak <= 248.0f, "peak must be <= target + 3 C", sc.name);
        check(r.fault == 0, "no fault may latch", sc.name);
        check(r.settleS >= 0.0f, "must settle inside +-2 C", sc.name);
        check(r.holdMin >= 243.0f && r.holdMax <= 247.0f,
              "15 min hold must stay inside +-2 C", sc.name);
    }

    /* cold start 200 C */
    sc = {"cold start 200 C, nominal plant", 200.0f, 21.0f,
          1.0f, 1.0f, 1.0f, 1.0f, SENSOR_OK, 0.0f, 2400, 900, false, false, 0, 0.0f, 0, 0.0f};
    {
        Result r = runScenario(sc, gs);
        reportLine(sc, gs, r);
        check(r.peak <= 203.0f, "peak must be <= target + 3 C", sc.name);
        check(r.fault == 0, "no fault may latch", sc.name);
        check(r.settleS >= 0.0f, "must settle inside +-2 C", sc.name);
        check(r.holdMin >= 198.0f && r.holdMax <= 202.0f,
              "15 min hold must stay inside +-2 C", sc.name);
    }

    /* cold start 60 C */
    sc = {"cold start 60 C, nominal plant", 60.0f, 21.0f,
          1.0f, 1.0f, 1.0f, 1.0f, SENSOR_OK, 0.0f, 1800, 900, false, false, 0, 0.0f, 0, 0.0f};
    {
        Result r = runScenario(sc, gs);
        reportLine(sc, gs, r);
        check(r.peak <= 63.0f, "peak must be <= target + 3 C", sc.name);
        check(r.fault == 0, "no fault may latch", sc.name);
        check(r.settleS >= 0.0f, "must settle inside +-2 C", sc.name);
        check(r.holdMin >= 58.0f && r.holdMax <= 62.0f,
              "15 min hold must stay inside +-2 C", sc.name);
    }

    /* restart at 60 C: heat, stop, cool, heat again */
    sc = {"restart at 60 C", 60.0f, 21.0f,
          1.0f, 1.0f, 1.0f, 1.0f, SENSOR_OK, 0.0f, 3000, 600, false, true, 0, 0.0f, 0, 0.0f};
    {
        Result r = runScenario(sc, gs);
        reportLine(sc, gs, r);
        check(r.fault == 0, "no fault may latch", sc.name);
        check(r.holdMin >= 58.0f && r.holdMax <= 62.0f,
              "hold after the restart must stay inside +-2 C", sc.name);
    }

    /* ambient extremes at 200 C */
    for (int i = 0; i < 2; ++i) {
        float amb = (i == 0) ? 15.0f : 30.0f;
        sc.name = (i == 0) ? "ambient 15 C, 200 C target" : "ambient 30 C, 200 C target";
        sc.target = 200.0f; sc.tamb = amb;
        sc.tauScale = 1.0f; sc.gainScale = 1.0f; sc.powerScale = 1.0f; sc.tdScale = 1.0f;
        sc.sensor = SENSOR_OK; sc.noiseC = 0.0f;
        sc.runSeconds = 2400; sc.holdSeconds = 900;
        sc.stuckHeater = false; sc.restart = false;
        sc.stepAtS = 0; sc.stepTarget = 0.0f; sc.airStepAtS = 0; sc.airStepC = 0.0f;
        Result r = runScenario(sc, gs);
        reportLine(sc, gs, r);
        check(r.peak <= 203.0f, "peak must be <= target + 3 C", sc.name);
        check(r.fault == 0, "no fault may latch", sc.name);
        check(r.holdMin >= 198.0f && r.holdMax <= 202.0f,
              "15 min hold must stay inside +-2 C", sc.name);
    }

    /* sensor noise +-0.7 C */
    sc.name = "sensor noise +-0.7 C, 200 C target";
    sc.sensor = SENSOR_NOISE; sc.noiseC = 0.7f;
    sc.tamb = 21.0f;
    {
        Result r = runScenario(sc, gs);
        reportLine(sc, gs, r);
        check(r.peak <= 203.0f, "peak must be <= target + 3 C", sc.name);
        check(r.fault == 0, "no fault may latch", sc.name);
        check(r.holdMin >= 198.0f && r.holdMax <= 202.0f,
              "15 min hold must stay inside +-2 C", sc.name);
    }

    /* heater power tolerance */
    for (int i = 0; i < 2; ++i) {
        sc.name = (i == 0) ? "heater -20 %, 200 C target" : "heater +20 %, 200 C target";
        sc.sensor = SENSOR_OK; sc.noiseC = 0.0f;
        sc.powerScale = (i == 0) ? 0.8f : 1.2f;
        Result r = runScenario(sc, gs);
        reportLine(sc, gs, r);
        check(r.peak <= 203.0f, "peak must be <= target + 3 C", sc.name);
        check(r.fault == 0, "no fault may latch", sc.name);
        check(r.holdMin >= 198.0f && r.holdMax <= 202.0f,
              "15 min hold must stay inside +-2 C", sc.name);
    }

    /* stuck heater: must latch, and the latch must come before 260 C */
    const float stuckTargets[2] = {200.0f, 245.0f};
    for (int i = 0; i < 2; ++i) {
        char name[64];
        snprintf(name, sizeof(name), "stuck heater at %.0f C", stuckTargets[i]);
        sc.name = name;
        sc.target = stuckTargets[i];
        sc.tamb = 21.0f;
        sc.tauScale = 1.0f; sc.gainScale = 1.0f; sc.powerScale = 1.0f; sc.tdScale = 1.0f;
        sc.sensor = SENSOR_OK; sc.noiseC = 0.0f;
        sc.runSeconds = 2400; sc.holdSeconds = 1800;
        sc.stuckHeater = true; sc.restart = false;
        Result r = runScenario(sc, gs);
        reportLine(sc, gs, r);
        check((r.faultMask & (1UL << FAULT_THERMAL_RUNAWAY)) != 0UL ||
              (r.faultMask & (1UL << FAULT_OVERTEMP)) != 0UL,
              "a stuck heater must latch RUNAWAY or OVERTEMP", sc.name);
        check(r.ruLatchS >= 0.0f && r.ruLatchTemp < OVERTEMP_FAULT_C,
              "the RUNAWAY/OVERTEMP latch must happen before OVERTEMP_FAULT_C",
              sc.name);
    }

    /* sensor faults */
    {
        sc.name = "open sensor at 200 C";
        sc.target = 200.0f; sc.sensor = SENSOR_OPEN; sc.noiseC = 0.0f;
        sc.runSeconds = 1200; sc.holdSeconds = 300;
        sc.stuckHeater = false;
        Result r = runScenario(sc, gs);
        reportLine(sc, gs, r);
        check(r.fault == FAULT_SENSOR, "an open probe must latch SENSOR", sc.name);
    }
    {
        sc.name = "railed sensor at 200 C";
        sc.sensor = SENSOR_RAIL;
        Result r = runScenario(sc, gs);
        reportLine(sc, gs, r);
        check(r.fault == FAULT_SENSOR, "a railed probe must latch SENSOR", sc.name);
    }
}

static int runAcceptance(void)
{
    printBanner();
    for (int i = 0; i < gSetCount; ++i) acceptanceOne(gSets[i]);

    printf("\n=== %d checks, %d failure(s) ===\n", gChecks, gFailures);
    if (gFailures != 0) {
        printf("RESULT: FAIL\n");
        return 1;
    }
    printf("RESULT: PASS\n");
    return 0;
}

/* ======================================================================= */
/* 2. plant spread matrix                                                 */
/* ======================================================================= */

struct GateCount {
    int runs;
    int peakFail;
    int faultFail;
    int settleFail;
    int holdFail;
    int unreachable;
};

static int runMatrix(void)
{
    printBanner();

    const float spread[3] = {0.70f, 1.00f, 1.30f};
    const char *spreadName[3] = {"-30", "nom", "+30"};
    const float ambient[3] = {15.0f, 21.0f, 30.0f};
    const float power[2] = {0.80f, 1.20f};

    printf("\n=== plant spread: tau x K x td x ambient x heater, target 245 C ===\n");
    printf("    tau and K and td each at -30/0/+30 %%, ambient 15/21/30 C,\n");
    printf("    sensor noise +-0.7 C, heater -20/+20 %%.  Both gain sets.\n");
    printf("    NOTE: the K spread and the heater tolerance both scale the heat\n");
    printf("    input (Pmax), so a K-30 + heater-20 row is the same knob twice.\n");

    GateCount gate[3];
    memset(gate, 0, sizeof(gate));

    for (int a = 0; a < 3; ++a) {
        for (int b = 0; b < 3; ++b) {
            for (int c = 0; c < 3; ++c) {
                for (int d = 0; d < 3; ++d) {
                    for (int e = 0; e < 2; ++e) {
                        char name[80];
                        snprintf(name, sizeof(name),
                                 "tau%s K%s td%s amb%2.0f h%+2.0f%%",
                                 spreadName[a], spreadName[b], spreadName[c],
                                 ambient[d], (power[e] - 1.0f) * 100.0f);
                        Scenario sc;
                        sc.name = name;
                        sc.target = 245.0f;
                        sc.tamb = ambient[d];
                        sc.tauScale = spread[a];
                        sc.gainScale = spread[b];
                        sc.tdScale = spread[c];
                        sc.powerScale = power[e];
                        sc.sensor = SENSOR_NOISE;
                        sc.noiseC = 0.7f;
                        sc.runSeconds = 2400;
                        sc.holdSeconds = 1800;
                        sc.stuckHeater = false;
                        sc.restart = false;
                        sc.stepAtS = 0;
                        sc.stepTarget = 0.0f;
                        sc.airStepAtS = 0;
                        sc.airStepC = 0.0f;

                        for (int g = 0; g < gSetCount; ++g) {
                            Result r = runScenario(sc, gSets[g]);
                            reportLine(sc, gSets[g], r);
                            GateCount &q = gate[g];
                            ++q.runs;
                            if (r.peak > sc.target + 3.0f) ++q.peakFail;
                            if (r.fault != 0) ++q.faultFail;
                            if (!r.reachable) {
                                ++q.unreachable;
                            } else {
                                if (r.settleS < 0.0f) ++q.settleFail;
                                if (r.holdMin < sc.target - 2.0f ||
                                    r.holdMax > sc.target + 2.0f) ++q.holdFail;
                            }
                        }
                    }
                }
            }
        }
    }

    /* fault cases: stuck heater, open probe, railed probe */
    printf("\n=== fault cases (healthy plant except the injected fault) ===\n");
    struct FaultCase { const char *name; float target; SensorMode sensor;
                       float tauScale; float gainScale; float powerScale; bool stuck; };
    const FaultCase fc[5] = {
        {"stuck heater at 200 C, nominal plant", 200.0f, SENSOR_OK, 1.0f, 1.0f, 1.0f, true},
        {"stuck heater at 245 C, nominal plant", 245.0f, SENSOR_OK, 1.0f, 1.0f, 1.0f, true},
        {"stuck heater at 245 C, fastest plant", 245.0f, SENSOR_OK, 0.7f, 1.3f, 1.2f, true},
        {"open sensor at 200 C", 200.0f, SENSOR_OPEN, 1.0f, 1.0f, 1.0f, false},
        {"railed sensor at 200 C", 200.0f, SENSOR_RAIL, 1.0f, 1.0f, 1.0f, false}
    };

    int faultFail[3] = {0, 0, 0};
    for (int i = 0; i < 5; ++i) {
        Scenario sc;
        sc.name = fc[i].name;
        sc.target = fc[i].target;
        sc.tamb = 21.0f;
        sc.tauScale = fc[i].tauScale;
        sc.gainScale = fc[i].gainScale;
        sc.powerScale = fc[i].powerScale;
        sc.tdScale = 1.0f;
        sc.sensor = fc[i].sensor;
        sc.noiseC = 0.7f;
        sc.runSeconds = 2400;
        sc.holdSeconds = 1800;
        sc.stuckHeater = fc[i].stuck;
        sc.restart = false;
        sc.stepAtS = 0;
        sc.stepTarget = 0.0f;
        sc.airStepAtS = 0;
        sc.airStepC = 0.0f;

        for (int g = 0; g < gSetCount; ++g) {
            Result r = runScenario(sc, gSets[g]);
            reportLine(sc, gSets[g], r);
            bool ok;
            if (fc[i].stuck) {
                ok = ((r.faultMask & (1UL << FAULT_THERMAL_RUNAWAY)) != 0UL ||
                      (r.faultMask & (1UL << FAULT_OVERTEMP)) != 0UL) &&
                     r.ruLatchTemp < OVERTEMP_FAULT_C;
            } else {
                ok = (r.fault == FAULT_SENSOR);
            }
            if (!ok) ++faultFail[g];
        }
    }

    printf("\n=== gate summary: target 245 C, %d spread scenarios ===\n", gate[0].runs);
    printf("%-32s %6s %10s %8s %8s %8s %12s\n", "gain set", "runs",
           "peak>T+3", "fault", "settle", "hold", "unreachable");
    for (int g = 0; g < gSetCount; ++g) {
        printf("%-32s %6d %10d %8d %8d %8d %12d\n", gSets[g].name, gate[g].runs,
               gate[g].peakFail, gate[g].faultFail, gate[g].settleFail,
               gate[g].holdFail, gate[g].unreachable);
    }
    printf("\n%-32s %10s\n", "gain set", "fault cases");
    for (int g = 0; g < gSetCount; ++g) {
        printf("%-32s %10d of 5 failed\n", gSets[g].name, faultFail[g]);
    }

    int fails = 0;
    for (int g = 0; g < gSetCount; ++g) {
        fails += gate[g].peakFail + gate[g].faultFail + faultFail[g];
    }
    printf("\nGATE (peak, healthy-plant faults, injected faults): %s\n",
           fails == 0 ? "all PASS" : "FAILURES PRESENT");
    printf("Settle and hold failures are reported but are NOT part of the gate.\n");
    return fails == 0 ? 0 : 1;
}

/* ======================================================================= */
/* 3. disturbances                                                        */
/* ======================================================================= */

static int runDisturb(void)
{
    printBanner();

    printf("\n=== disturbance 1: setpoint step 200 -> 245 C while holding ===\n");
    printf("    hold 200 C for 1200 s, step the target, run to 3000 s.\n");
    for (int p = 0; p < 2; ++p) {
        float tauScale = (p == 0) ? 1.0f : 1.3f;
        for (int g = 0; g < gSetCount; ++g) {
            Scenario sc;
            sc.name = (p == 0) ? "step 200->245, nominal plant" : "step 200->245, slow plant (tau +30%)";
            sc.target = 200.0f;
            sc.tamb = 21.0f;
            sc.tauScale = tauScale;
            sc.gainScale = 1.0f;
            sc.powerScale = 1.0f;
            sc.tdScale = 1.0f;
            sc.sensor = SENSOR_NOISE;
            sc.noiseC = 0.7f;
            sc.runSeconds = 3000;
            sc.holdSeconds = 600;
            sc.stuckHeater = false;
            sc.restart = false;
            sc.stepAtS = 1200;
            sc.stepTarget = 245.0f;
            sc.airStepAtS = 0;
            sc.airStepC = 0.0f;
            Result r = runScenario(sc, gSets[g]);
            printf("%-38s | %-30s step peak %+6.2f  first in %7.1f s  last out %7.1f s  hold %6.2f..%6.2f  fault %d\n",
                   sc.name, gSets[g].name, r.stepPeak - 245.0f, r.firstInS,
                   r.recoveryS, r.holdMin, r.holdMax, r.fault);
        }
    }

    printf("\n=== disturbance 2: -10 C air step while holding 200 C ===\n");
    for (int p = 0; p < 2; ++p) {
        float tauScale = (p == 0) ? 1.0f : 1.3f;
        for (int g = 0; g < gSetCount; ++g) {
            Scenario sc;
            sc.name = (p == 0) ? "air -10 C at 200 C, nominal plant"
                               : "air -10 C at 200 C, slow plant (tau +30%)";
            sc.target = 200.0f;
            sc.tamb = 21.0f;
            sc.tauScale = tauScale;
            sc.gainScale = 1.0f;
            sc.powerScale = 1.0f;
            sc.tdScale = 1.0f;
            sc.sensor = SENSOR_NOISE;
            sc.noiseC = 0.7f;
            sc.runSeconds = 3000;
            sc.holdSeconds = 600;
            sc.stuckHeater = false;
            sc.restart = false;
            sc.stepAtS = 0;
            sc.stepTarget = 0.0f;
            sc.airStepAtS = 1200;
            sc.airStepC = -10.0f;
            Result r = runScenario(sc, gSets[g]);
            printf("%-38s | %-30s first in %7.1f s  last out %7.1f s  hold %6.2f..%6.2f  fault %d\n",
                   sc.name, gSets[g].name, r.firstInS, r.recoveryS,
                   r.holdMin, r.holdMax, r.fault);
        }
    }
    return 0;
}

/* ======================================================================= */
/* banner and main                                                        */
/* ======================================================================= */

static void printBanner(void)
{
    printf("=== 3awedlou thermal simulator (real pid.cpp + safety.cpp) ===\n");
    printf("plant: Ta %.2f C, Ac %.3e 1/s, B %.3e 1/(s K^3), G %.2f C/s, td %.1f s\n",
           SIM_TAMB_C, SIM_LOSS_AC, SIM_LOSS_B, SIM_GAIN_CPS, SIM_TD_S);
    printf("loss is convection + T^4 radiation; the linear model it replaces was\n");
    printf("tau 233.8 s / K 1206 C / ceiling 1227 C (not physical).\n");
    printf("DATA STOPS AT 125 C: every 245 C result is extrapolation.\n");
    for (int i = 0; i < gSetCount; ++i) {
        printf("gain set %d: %-30s Kp %.2f  Ki %.3f  Kd %.1f\n", i + 1,
               gSets[i].name, gSets[i].kp, gSets[i].ki, gSets[i].kd);
    }
}

int main(int argc, char **argv)
{
    for (int i = 1; i + 3 < argc; ++i) {
        if (strcmp(argv[i], "--gains") == 0) {
            gSets[2].name = "candidate (command line)";
            gSets[2].kp = (float)atof(argv[i + 1]);
            gSets[2].ki = (float)atof(argv[i + 2]);
            gSets[2].kd = (float)atof(argv[i + 3]);
            gSetCount = 3;
        }
    }
    const char *traceEnv = getenv("SIM_TRACE");
    gTrace = (traceEnv != NULL && traceEnv[0] != '\0' && strcmp(traceEnv, "0") != 0);

    if (argc > 1 && strcmp(argv[1], "--matrix") == 0) return runMatrix();
    if (argc > 1 && strcmp(argv[1], "--disturb") == 0) return runDisturb();
    return runAcceptance();
}
