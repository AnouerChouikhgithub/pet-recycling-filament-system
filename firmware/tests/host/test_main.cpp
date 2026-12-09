/*
 * test_main.cpp - HOST (PC) unit tests for the 3awedlou firmware.
 *
 * No hardware, no Arduino, no flashing: the real module sources
 * (protocol.cpp, thermistor.cpp, safety.cpp, state_machine.cpp) are
 * compiled for the PC against the shim in this folder.
 *
 * Covered: CRC, frame parsing, malformed/oversize frames, command
 * validation, percent<->steps/s conversion, thermistor conversion
 * (open/short/rail/plausible), the state machine and fault latching.
 *
 * Run: firmware/tests/host/run-host-tests.sh   (see BUILD-AND-TEST.md)
 * Exit code 0 = every check passed.
 */

#include <cstdio>
#include <cstring>
#include <cmath>

#include "Arduino.h"
#include "config.h"          /* mega-controller/config.h */
#include "protocol.h"
#include "thermistor.h"
#include "safety.h"
#include "state_machine.h"
#include "fan.h"
#include "motor_speed.h"     /* esp32-gateway/motor_speed.h */
#include "pid.h"             /* mega-controller/pid.h */

/* --- link stub: state_machine.cpp calls stepperSetSpeed() ------------- */
extern "C" void stepperSetSpeed(float stepsPerSec) { (void)stepsPerSec; }

/* ======================================================================= */
/* Arduino shim implementation                                            */
/* ======================================================================= */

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

int HostSerial::read(void)
{
    if (head_ >= used_) return -1;
    return (int)buf_[head_++];
}

size_t HostSerial::write(uint8_t b) { (void)b; return 1; }

size_t HostSerial::write(const uint8_t *data, size_t len)
{
    (void)data;
    return len;   /* host: nothing leaves the process */
}

void HostSerial::push(const char *text)
{
    size_t n = strlen(text);
    for (size_t i = 0; i < n && used_ < sizeof(buf_); ++i) {
        buf_[used_++] = (unsigned char)text[i];
    }
}

void HostSerial::clear(void) { used_ = 0; head_ = 0; }

/* ======================================================================= */
/* tiny assertion framework                                               */
/* ======================================================================= */

static int gChecks = 0;
static int gFailures = 0;
static const char *gSection = "";

static void section(const char *name)
{
    gSection = name;
    printf("\n-- %s\n", name);
}

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++gChecks;                                                           \
        if (!(cond)) {                                                       \
            ++gFailures;                                                     \
            printf("   FAIL [%s] %s:%d: %s\n", gSection, __FILE__, __LINE__,  \
                   #cond);                                                   \
        }                                                                    \
    } while (0)

#define CHECK_INT(actual, expected)                                          \
    do {                                                                     \
        ++gChecks;                                                           \
        long a_ = (long)(actual), e_ = (long)(expected);                      \
        if (a_ != e_) {                                                      \
            ++gFailures;                                                     \
            printf("   FAIL [%s] %s:%d: %s == %ld, expected %ld\n",           \
                   gSection, __FILE__, __LINE__, #actual, a_, e_);            \
        }                                                                    \
    } while (0)

#define CHECK_NEAR(actual, expected, tol)                                    \
    do {                                                                     \
        ++gChecks;                                                           \
        double a_ = (double)(actual), e_ = (double)(expected);                \
        if (fabs(a_ - e_) > (double)(tol)) {                                  \
            ++gFailures;                                                     \
            printf("   FAIL [%s] %s:%d: %s == %.4f, expected %.4f (+-%.4f)\n",\
                   gSection, __FILE__, __LINE__, #actual, a_, e_,             \
                   (double)(tol));                                          \
        }                                                                    \
    } while (0)

/* ======================================================================= */
/* helpers                                                                */
/* ======================================================================= */

/* Build "<body>*<CRC>\r\n" (the CRC covers the body, '$' included). */
static void makeFrame(char *out, size_t outMax, const char *body,
                      bool corruptCrc)
{
    uint16_t crc = protocolCrc16((const uint8_t *)body, strlen(body));
    if (corruptCrc) crc ^= 0x1234u;
    snprintf(out, outMax, "%s*%04X\r\n", body, crc);
}

/* Independent inverse of the beta equation: ADC for a given temperature.
 * Derives the value the firmware SHOULD produce, so the test does not
 * reuse the firmware's own forward formula argument order by accident. */
static int adcForTemp(float tempC)
{
    const double R0 = 100000.0;    /* NTC 100 k at 25 C */
    const double B = 3950.0;
    const double T0 = 298.15;
    const double Rs = THERMISTOR_SERIES_OHMS;
    double r = R0 * exp(B * (1.0 / ((double)tempC + 273.15) - 1.0 / T0));
    /* divider: thermistor to VCC, Rs to GND -> adc = 1023 * Rs/(Rs+R) */
    return (int)(1023.0 * Rs / (Rs + r) + 0.5);
}

/* ======================================================================= */
/* 1. CRC-16/CCITT-FALSE                                                  */
/* ======================================================================= */

static void testCrc(void)
{
    section("CRC-16/CCITT-FALSE vectors (same table as crc16-check.ps1)");
    CHECK_INT(protocolCrc16((const uint8_t *)"", 0), 0xFFFF);
    CHECK_INT(protocolCrc16((const uint8_t *)"A", 1), 0xB915);
    CHECK_INT(protocolCrc16((const uint8_t *)"12345678", 8), 0xA12B);
    CHECK_INT(protocolCrc16((const uint8_t *)"123456789", 9), 0x29B1);
    static const char *const kBody[] = {
        "$3W",
        "$3W,1,T,0,2450,245,20,3,500,0,0,1000",
        "$3W,1,C,1,testcmd,setTargetTemperature,2450,4294967295",
        "$3W,1,H,0",
    };
    static const uint16_t kExpected[] = {0xEC4E, 0x2C6E, 0x9ED6, 0x7FE7};
    for (unsigned i = 0; i < sizeof(kBody) / sizeof(kBody[0]); ++i) {
        uint16_t got = protocolCrc16((const uint8_t *)kBody[i], strlen(kBody[i]));
        if (got != kExpected[i]) {
            printf("   FAIL crc(%s) = 0x%04X, expected 0x%04X\n", kBody[i],
                   (unsigned)got, (unsigned)kExpected[i]);
            ++gFailures;
        }
        ++gChecks;
    }
}

/* ======================================================================= */
/* 2. frame builders                                                      */
/* ======================================================================= */

static void testBuilders(void)
{
    section("frame builders (Mega -> ESP32)");
    char buf[MAX_FRAME_BYTES];

    /* T now carries three applied percents as its last fields: fanPct (the
     * max), fanAPct and fanBPct.  The CRC below is also the documented vector
     * in docs/uart-protocol.md (computed by firmware/tests/crc16-check.ps1). */
    const char *expect =
        "$3W,1,T,0,2450,245,20,3,500,0,0,1000,100,100,60*1E92\r\n";
    int n = protocolBuildTelemetry(buf, sizeof(buf), 0, 2450, 245, 20, 3,
                                   500.0f, 0, 0, 1000UL, 100, 100, 60);
    CHECK(n > 0);
    CHECK(strcmp(buf, expect) == 0);
    CHECK(strcmp(buf + n - 2, "\r\n") == 0);
    CHECK(n < MAX_FRAME_BYTES);

    expect = "$3W,1,H,7*";
    n = protocolBuildHeartbeat(buf, sizeof(buf), 7);
    CHECK(n > 0);
    CHECK(strncmp(buf, expect, strlen(expect)) == 0);

    expect = "$3W,1,A,42,cmd-1,1,0*";
    n = protocolBuildAck(buf, sizeof(buf), 42, "cmd-1", 1, 0);
    CHECK(n > 0);
    CHECK(strncmp(buf, expect, strlen(expect)) == 0);

    /* too small a buffer must fail, never truncate a frame */
    char tiny[16];
    CHECK_INT(protocolBuildHeartbeat(tiny, sizeof(tiny), 0), -1);

    /* the WIDEST T frame the Mega can build (negative temp10, 10-digit
     * uptime, 3-digit percents) must still fit MAX_FRAME_BYTES */
    const char *wideT =
        "$3W,1,T,255,-2731,260,100,6,2500,6,255,4294967295,100,100,100";
    n = protocolBuildTelemetry(buf, sizeof(buf), 255, -2731, 260, 100, 6,
                               2500.0f, 6, 255, 4294967295UL, 100, 100, 100);
    CHECK(n > 0);
    CHECK(n < MAX_FRAME_BYTES);
    CHECK(strncmp(buf, wideT, strlen(wideT)) == 0);
    CHECK_INT(n - (int)strlen(wideT), 7);          /* "*XXXX\r\n" */
    printf("   note: widest T frame = %d bytes (limit %d)\n", n,
           MAX_FRAME_BYTES);
}

/* ======================================================================= */
/* 3. frame parsing                                                       */
/* ======================================================================= */

static void testParsing(void)
{
    section("frame parsing (ESP32 -> Mega)");
    char frame[MAX_FRAME_BYTES];
    char type = 0;

    Serial1.clear();
    makeFrame(frame, sizeof(frame), "$3W,1,C,1,cmd-1,setTargetTemperature,2450,4294967295", false);
    Serial1.push(frame);

    int r = protocolPoll(frame, MAX_FRAME_BYTES, &type);
    CHECK_INT(r, 1);
    CHECK_INT(type, 'C');
    CHECK(strcmp(frame, "$3W,1,C,1,cmd-1,setTargetTemperature,2450,4294967295") == 0);

    char id[PROTOCOL_COMMAND_ID_MAX + 1];
    char cmdType[32];
    int32_t value10 = 0;
    uint32_t expiresAt = 0;
    CHECK_INT(protocolParseCommand(frame + 6, id, sizeof(id), cmdType,
                                   sizeof(cmdType), &value10, &expiresAt),
              0);
    CHECK(strcmp(id, "cmd-1") == 0);
    CHECK(strcmp(cmdType, "setTargetTemperature") == 0);
    CHECK_INT(value10, 2450);
    CHECK_INT((long)expiresAt, 4294967295L);

    /* Longest C frame: a 36-character UUID commandId plus the longest
     * command name.  It must fit MAX_FRAME_BYTES, or the Mega would drop the
     * real backend command.  CRC E54A from firmware/tests/crc16-check.ps1. */
    char longC[MAX_FRAME_BYTES];
    const char *leading =
        "$3W,1,C,255,12345678-1234-1234-1234-123456789012,"
        "setTargetTemperature,2450,4294967295";
    int clen = snprintf(longC, sizeof(longC), "%s*E54A\r\n", leading);
    CHECK(clen > 0);
    CHECK(clen < MAX_FRAME_BYTES);
    printf("   note: widest C frame = %d bytes (limit %d)\n", clen,
           MAX_FRAME_BYTES);
    Serial1.clear();
    Serial1.push(longC);
    type = 0;
    CHECK_INT(protocolPoll(frame, MAX_FRAME_BYTES, &type), 1);
    CHECK_INT(type, 'C');
    CHECK_INT(protocolParseCommand(frame + 6, id, sizeof(id), cmdType,
                                   sizeof(cmdType), &value10, &expiresAt), 0);
    CHECK_INT((int)strlen(id), 36);
    CHECK(strcmp(cmdType, "setTargetTemperature") == 0);
    CHECK_INT(value10, 2450);

    /* heartbeat parses too */
    Serial1.clear();
    makeFrame(frame, sizeof(frame), "$3W,1,H,3", false);
    Serial1.push(frame);
    type = 0;
    CHECK_INT(protocolPoll(frame, MAX_FRAME_BYTES, &type), 1);
    CHECK_INT(type, 'H');
}

/* ======================================================================= */
/* 4. malformed / oversize frames                                         */
/* ======================================================================= */

static void testMalformed(void)
{
    section("malformed and oversize frames are dropped, never accepted");
    uint16_t frames0 = 0, bad0 = 0, framing0 = 0, over0 = 0;
    uint16_t frames1 = 0, bad1 = 0, framing1 = 0, over1 = 0;
    protocolCounters(&frames0, &bad0, &framing0, &over0);

    char frame[MAX_FRAME_BYTES];
    char type = 0;

    /* (a) bad CRC -> -1, badCrc counter +1, nothing delivered */
    Serial1.clear();
    makeFrame(frame, sizeof(frame), "$3W,1,C,1,cmd-1,start,0,1", true);
    Serial1.push(frame);
    CHECK_INT(protocolPoll(frame, MAX_FRAME_BYTES, &type), -1);
    protocolCounters(&frames1, &bad1, &framing1, &over1);
    CHECK_INT(bad1 - bad0, 1);
    CHECK_INT(frames1 - frames0, 0);

    /* (b) no '*' terminator -> framing error, no frame */
    Serial1.clear();
    Serial1.push("$3W,1,C,1,cmd-1,start,0,1\r\n");
    CHECK_INT(protocolPoll(frame, MAX_FRAME_BYTES, &type), 0);
    protocolCounters(&frames1, &bad1, &framing1, &over1);
    CHECK_INT(framing1 - framing0, 1);
    CHECK_INT(bad1 - bad0, 1);

    /* (c) noise between frames is ignored, then a good frame is accepted */
    Serial1.clear();
    Serial1.push("garbage\n");
    makeFrame(frame, sizeof(frame), "$3W,1,H,1", false);
    Serial1.push(frame);
    type = 0;
    CHECK_INT(protocolPoll(frame, MAX_FRAME_BYTES, &type), 1);
    CHECK_INT(type, 'H');

    /* (d) oversize line: counted as oversize, no frame, no overflow */
    over0 = 0;
    protocolCounters(&frames1, &bad1, &framing1, &over0);
    Serial1.clear();
    char big[256];
    size_t pos = 0;
    big[pos++] = '$';
    for (int i = 0; i < 200; ++i) big[pos++] = 'A';
    big[pos++] = '*'; big[pos++] = '0'; big[pos++] = '0';
    big[pos++] = '0'; big[pos++] = '0'; big[pos++] = '\r';
    big[pos++] = '\n';
    big[pos] = '\0';
    Serial1.push(big);
    type = 0;
    CHECK_INT(protocolPoll(frame, MAX_FRAME_BYTES, &type), 0);
    protocolCounters(&frames1, &bad1, &framing1, &over1);
    CHECK(over1 > over0);

    /* (e) missing command fields are rejected by the parser */
    char dummyId[8], dummyType[8];
    int32_t dummyValue = 0;
    uint32_t dummyExpiry = 0;
    CHECK_INT(protocolParseCommand("C,1,cmd", dummyId, sizeof(dummyId),
                                   dummyType, sizeof(dummyType), &dummyValue,
                                   &dummyExpiry),
              -1);
}

/* ======================================================================= */
/* 5. percent <-> steps/s (shared contract)                               */
/* ======================================================================= */

static void testSpeedUnits(void)
{
    section("motor speed contract: percent <-> steps/s");
    CHECK_NEAR(MOTOR_SPEED_STEPS_PER_PCT, 25.0f, 1e-6f);
    CHECK_NEAR(motorPercentToSteps(100.0f), 2500.0f, 1e-3f);
    CHECK_NEAR(motorPercentToSteps(50.0f), 1250.0f, 1e-3f);
    CHECK_NEAR(motorPercentToSteps(1.0f), 25.0f, 1e-3f);
    CHECK_NEAR(motorPercentToSteps(0.0f), 0.0f, 1e-6f);
    CHECK_NEAR(motorPercentToSteps(-5.0f), 0.0f, 1e-6f);
    CHECK_NEAR(motorPercentToSteps(250.0f), 2500.0f, 1e-3f);  /* clamped */

    CHECK_INT(motorStepsToPercent(2500.0f), 100);
    CHECK_INT(motorStepsToPercent(1250.0f), 50);
    CHECK_INT(motorStepsToPercent(25.0f), 1);
    CHECK_INT(motorStepsToPercent(0.0f), 0);
    CHECK_INT(motorStepsToPercent(-10.0f), 0);
    CHECK_INT(motorStepsToPercent(12.0f), 0);    /* 0.48 -> 0 */
    CHECK_INT(motorStepsToPercent(13.0f), 1);    /* 0.52 -> 1 */
    CHECK_INT(motorStepsToPercent(4999.0f), 100); /* clamped */

    CHECK(motorSpeedPercentValid(100.0f));
    CHECK(motorSpeedPercentValid(0.5f));
    CHECK(!motorSpeedPercentValid(0.0f));   /* 0 % is an explicit rejection */
    CHECK(!motorSpeedPercentValid(-1.0f));
    CHECK(!motorSpeedPercentValid(100.5f));
    CHECK(!motorSpeedPercentValid(NAN));
}

/* ======================================================================= */
/* 6. thermistor                                                          */
/* ======================================================================= */

static void testThermistor(void)
{
    section("thermistor conversion (open / short / rail / plausible)");

    /* ADC at either rail or beyond is not a temperature */
    CHECK_NEAR(thermistorToCelsius(0), -273.15f, 0.01f);
    CHECK_NEAR(thermistorToCelsius(1023), -273.15f, 0.01f);
    CHECK_NEAR(thermistorToCelsius(1024), -273.15f, 0.01f);

    /* readSensor(): rail guard rejects an open and a shorted probe */
    hostAnalogReadValue = 1023;                 /* open (R -> inf) */
    CHECK_NEAR(readSensor(), -273.15f, 0.01f);
    hostAnalogReadValue = 0;                    /* shorted */
    CHECK_NEAR(readSensor(), -273.15f, 0.01f);
    hostAnalogReadValue = 1020;                 /* near top rail */
    CHECK_NEAR(readSensor(), -273.15f, 0.01f);

    /* divider round-trip at three real operating points: the ADC is
     * derived from the independent inverse beta equation above, then the
     * firmware must recover the temperature within 2 C. */
    const float points[] = {25.0f, 100.0f, 245.0f};
    for (float t : points) {
        hostAnalogReadValue = adcForTemp(t);
        CHECK_NEAR(readSensor(), t, 2.0f);
    }

    /* The 245 C operating point must stay clear of the top rail guard
     * (ADC 1023 - ADC_RAILS_MARGIN), or a working probe would read as an
     * open circuit. */
    printf("   note: adc@25C=%d adc@100C=%d adc@245C=%d rail_guard=%d\n",
           adcForTemp(25.0f), adcForTemp(100.0f), adcForTemp(245.0f),
           ADC_MAX_VALID - ADC_RAILS_MARGIN);
    CHECK(adcForTemp(245.0f) < ADC_MAX_VALID - ADC_RAILS_MARGIN);
}

/* ======================================================================= */
/* 7. command validation (Mega side)                                      */
/* ======================================================================= */

static void testCommands(void)
{
    section("command validation");
    safetyInit();
    float target = 0.0f, steps = 0.0f;

    /* unsupported + unknown + out of range are refused explicitly */
    CHECK_INT(stateMachineApplyCommand(CMD_SET_FAN, 500, 25.0f, true, &target, &steps),
              NACK_OK);              /* 50 % */
    CHECK_INT(stateMachineApplyCommand(CMD_SET_FAN, 1000, 25.0f, true, &target, &steps),
              NACK_OK);              /* 100 % */
    CHECK_INT(stateMachineApplyCommand(CMD_SET_FAN, 1001, 25.0f, true, &target, &steps),
              NACK_INVALID_VALUE);
    CHECK_INT(stateMachineApplyCommand(CMD_SET_FAN, -1, 25.0f, true, &target, &steps),
              NACK_INVALID_VALUE);
    /* setFanA / setFanB: same range, same NACK code as setFan */
    CHECK_INT(stateMachineApplyCommand(CMD_SET_FAN_A, 300, 25.0f, true, &target, &steps),
              NACK_OK);              /* 30 % */
    CHECK_INT(stateMachineApplyCommand(CMD_SET_FAN_B, 1000, 25.0f, true, &target, &steps),
              NACK_OK);              /* 100 % */
    CHECK_INT(stateMachineApplyCommand(CMD_SET_FAN_A, 1001, 25.0f, true, &target, &steps),
              NACK_INVALID_VALUE);
    CHECK_INT(stateMachineApplyCommand(CMD_SET_FAN_B, -1, 25.0f, true, &target, &steps),
              NACK_INVALID_VALUE);
    CHECK_INT(stateMachineApplyCommand("setFanC", 500, 25.0f, true, &target, &steps),
              NACK_UNKNOWN_COMMAND);
    CHECK_INT(stateMachineApplyCommand("setFilamentDiameter", 175, 25.0f, true,
                                       &target, &steps),
              NACK_UNKNOWN_COMMAND);
    CHECK_INT(stateMachineApplyCommand(CMD_SET_TARGET_TEMP, 3000, 25.0f, true,
                                       &target, &steps),
              NACK_INVALID_VALUE);   /* 300 C */
    CHECK_INT(stateMachineApplyCommand(CMD_SET_TARGET_TEMP, 100, 25.0f, true,
                                       &target, &steps),
              NACK_INVALID_VALUE);   /* 10 C */
    CHECK_INT(stateMachineApplyCommand(CMD_SET_TARGET_TEMP, 2600, 25.0f, true,
                                       &target, &steps),
              NACK_INVALID_VALUE);   /* 260 C is at the hard limit */
    CHECK_INT(stateMachineApplyCommand(CMD_SET_TARGET_TEMP, 2450, 25.0f, true,
                                       &target, &steps),
              NACK_OK);
    CHECK_NEAR(target, 245.0f, 0.001f);
    CHECK_NEAR(stateMachineTargetC(), 245.0f, 0.001f);

    /* the Mega link stays in steps/s: 0 steps/s is refused, >cap clamps */
    CHECK_INT(stateMachineApplyCommand(CMD_SET_MOTOR_SPEED, 0, 25.0f, true,
                                       &target, &steps),
              NACK_INVALID_VALUE);
    CHECK_INT(stateMachineApplyCommand(CMD_SET_MOTOR_SPEED, 100000, 25.0f, true,
                                       &target, &steps),
              NACK_OK);
    CHECK_NEAR(steps, 2500.0f, 0.001f);
    CHECK_NEAR(stateMachineMotorSpeed(), 2500.0f, 0.001f);

    /* clear: refused with an implausible reading, accepted when safe */
    CHECK_INT(stateMachineApplyCommand(CMD_CLEAR, 0, -273.15f, true, &target, &steps),
              NACK_UNHEALTHY);
    CHECK_INT(stateMachineApplyCommand(CMD_CLEAR, 0, 25.0f, true, &target, &steps),
              NACK_OK);
}

/* ======================================================================= */
/* 8. state machine                                                       */
/* ======================================================================= */

static void testStateMachine(void)
{
    section("state machine (REMOTE_CONTROLLED)");
    safetyInit();
    stateMachineSetOperationMode(OPERATION_MODE_REMOTE_CONTROLLED);
    hostMillis = 1000;

    float target = 0.0f, steps = 0.0f;

    /* boot: IDLE, nothing heats by itself */
    stateMachineStep(25.0f, false, false, hostMillis);
    CHECK_INT(stateMachineGetState(), SM_IDLE);

    /* start -> HEATING, then target reached -> READY -> RUNNING */
    CHECK_INT(stateMachineApplyCommand(CMD_START, 0, 25.0f, true, &target, &steps),
              NACK_OK);
    CHECK_INT(stateMachineGetState(), SM_HEATING);
    stateMachineStep(245.0f, true, true, hostMillis);
    CHECK_INT(stateMachineGetState(), SM_READY);
    stateMachineStep(245.0f, true, true, hostMillis);
    CHECK_INT(stateMachineGetState(), SM_RUNNING);

    /* pause / resume */
    CHECK_INT(stateMachineApplyCommand(CMD_PAUSE, 0, 245.0f, true, &target, &steps),
              NACK_OK);
    CHECK_INT(stateMachineGetState(), SM_PAUSED);
    CHECK_INT(stateMachineApplyCommand(CMD_PAUSE, 0, 245.0f, true, &target, &steps),
              NACK_INVALID_STATE);
    CHECK_INT(stateMachineApplyCommand(CMD_RESUME, 0, 245.0f, true, &target, &steps),
              NACK_OK);
    CHECK_INT(stateMachineGetState(), SM_RUNNING);

    /* link loss (heartbeat stops) -> PAUSED, no safety latch involved */
    linkHeartbeat();
    hostMillis += (LINK_TIMEOUT_S * 1000UL) + 100UL;
    stateMachineStep(245.0f, true, true, hostMillis);
    CHECK_INT(stateMachineGetState(), SM_PAUSED);
    CHECK(!safetyFaultActive());

    /* stop -> COOLING -> IDLE below COOL_IDLE_C */
    CHECK_INT(stateMachineApplyCommand(CMD_STOP, 0, 245.0f, true, &target, &steps),
              NACK_OK);
    CHECK_INT(stateMachineGetState(), SM_COOLING);
    stateMachineStep(25.0f, false, false, hostMillis);
    CHECK_INT(stateMachineGetState(), SM_IDLE);
    CHECK_INT(stateMachineApplyCommand(CMD_STOP, 0, 25.0f, true, &target, &steps),
              NACK_INVALID_STATE);
}

/* ======================================================================= */
/* 9. fault latching                                                      */
/* ======================================================================= */

static void testFaults(void)
{
    section("fault latching and clearing");
    safetyInit();
    hostMillis = 5000;

    /* (a) over-temperature latches, forces 0, and cannot be cleared hot */
    bool heaterRequested = true;
    checkOvertemp(OVERTEMP_FAULT_C, &heaterRequested);
    CHECK(!heaterRequested);
    CHECK(safetyFaultActive());
    CHECK_INT(safetyFaultCode(), FAULT_OVERTEMP);
    CHECK(safetyClearFaults(OVERTEMP_FAULT_C, 245.0f) != 0UL);  /* still hot */
    CHECK_INT(safetyClearFaults(200.0f, 245.0f), 0);            /* cooled */

    /* (b) sensor fault: open probe reading (-273.15) latches and survives
     *     a clear attempt while the reading is still impossible */
    safetyInit();
    uint8_t counter = 0;
    CHECK(!safetySensorFaultCheck(-273.15f, 245.0f, 25.0f, hostMillis, 0.0f,
                                  &counter));
    CHECK_INT(safetyFaultCode(), FAULT_SENSOR);
    CHECK(safetyClearFaults(-273.15f, 245.0f) != 0UL);
    CHECK_INT(safetyClearFaults(25.0f, 245.0f), 0);

    /* (c) sensor fault: implausible high reading */
    safetyInit();
    CHECK(!safetySensorFaultCheck(401.0f, 245.0f, 25.0f, hostMillis, 0.0f,
                                  &counter));
    CHECK_INT(safetyFaultCode(), FAULT_SENSOR);

    /* (d) sensor fault: 20 C/s rate-of-change guard */
    safetyInit();
    counter = 0;
    hostMillis += 1000;   /* hostMillis is strictly increasing across tests */
    CHECK(safetySensorFaultCheck(25.0f, 245.0f, 25.0f, hostMillis, 0.0f, &counter));
    hostMillis += 1000;
    CHECK(!safetySensorFaultCheck(60.0f, 245.0f, 25.0f, hostMillis, 0.0f, &counter));
    CHECK_INT(safetyFaultCode(), FAULT_SENSOR);

    /* (e) heater no-rise: full duty for NO_RISE_SEC with no rise latches */
    safetyInit();
    hostMillis += 1000;
    const uint32_t noRiseBase = hostMillis;
    float t = 30.0f;
    for (uint32_t k = 0; k <= NO_RISE_SEC * 1000UL; k += CTRL_LOOP_MS) {
        hostMillis = noRiseBase + k;
        checkNoRise(t, t, true, 255, hostMillis);  /* flat: rise 0 < min rise */
    }
    CHECK_INT(safetyFaultCode(), FAULT_HEATER_NO_RISE);

    /* (f) thermal runaway: above setpoint + margin for RUNAWAY_SEC */
    safetyInit();
    hostMillis += 1000;
    const uint32_t runawayBase = hostMillis;
    for (uint32_t k = 0; k <= RUNAWAY_SEC * 1000UL + CTRL_LOOP_MS;
         k += CTRL_LOOP_MS) {
        hostMillis = runawayBase + k;
        bool req = true;
        checkRunaway(245.0f + RUNAWAY_MARGIN_C + 1.0f, 245.0f, hostMillis, &req);
    }
    CHECK_INT(safetyFaultCode(), FAULT_THERMAL_RUNAWAY);

    /* (g) a latched fault is visible as a mask, and hardware outputs are
     *     gated by safetyFaultActive() (the control path checks this) */
    CHECK(safetyFaultMask() != 0UL);
    CHECK(!safetyHealthy());
}

/* ======================================================================= */
/* 10. cold-start plausibility gate (warm refusal, open latch)             */
/* ======================================================================= */

static void testColdStartGate(void)
{
    section("cold-start gate: cold proof, warm refusal, open latch");

    /* boot: unproven and fault-free -> start refused until the proof lands */
    safetyInit();
    CHECK(!safetyColdStartOk());
    CHECK(safetyHealthy());             /* no fault at boot, just unproven */
    safetyColdStartGate(25.0f);
    CHECK(!safetyColdStartOk());
    safetyColdStartGate(26.0f);
    CHECK(!safetyColdStartOk());
    safetyColdStartGate(27.0f);
    CHECK(safetyColdStartOk());
    CHECK(!safetyFaultActive());

    /* the cold proof must be CONSECUTIVE: a warm reading restarts it */
    safetyInit();
    safetyColdStartGate(25.0f);
    safetyColdStartGate(25.0f);
    safetyColdStartGate(80.0f);
    safetyColdStartGate(25.0f);
    safetyColdStartGate(25.0f);
    CHECK(!safetyColdStartOk());
    safetyColdStartGate(25.0f);
    CHECK(safetyColdStartOk());

    /* hot power-cycle: warm but plausible -> start refused, NOT latched
     * (no FAULT state, no clear needed); the gate passes once it cools */
    safetyInit();
    safetyColdStartGate(70.0f);
    CHECK(!safetyColdStartOk());
    CHECK(!safetyFaultActive());
    CHECK_INT(safetyFaultCode(), FAULT_NONE);
    safetyColdStartGate(200.0f);
    CHECK_INT(safetyFaultCode(), FAULT_NONE);
    safetyColdStartGate(59.0f);
    safetyColdStartGate(58.0f);
    CHECK(!safetyColdStartOk());
    safetyColdStartGate(57.0f);
    CHECK(safetyColdStartOk());
    CHECK(!safetyFaultActive());

    /* floating A7 (550 counts -> ~120 C): refused, and NOT latched - a
     * floating pin cannot be told apart from a genuinely hot probe, so the
     * refusal (never a latch) is the protection here */
    safetyInit();
    hostAnalogReadValue = 550;
    float t = readSensor();
    CHECK(t > 85.0f && t < 130.0f);
    for (int i = 0; i < 40; ++i) safetyColdStartGate(t);
    CHECK(!safetyColdStartOk());
    CHECK(!safetyFaultActive());

    /* the OPEN/dead signatures are the ones that latch FAULT_SENSOR */
    safetyInit();
    safetyColdStartGate(-273.15f);
    CHECK_INT(safetyFaultCode(), FAULT_SENSOR);
    CHECK(!safetyColdStartOk());
    CHECK(!safetyHealthy());

    safetyInit();
    hostAnalogReadValue = 1023;                 /* open probe at the rail */
    safetyColdStartGate(readSensor());
    CHECK_INT(safetyFaultCode(), FAULT_SENSOR);

    safetyInit();
    hostAnalogReadValue = 0;                    /* shorted / dead */
    safetyColdStartGate(readSensor());
    CHECK_INT(safetyFaultCode(), FAULT_SENSOR);

    safetyInit();
    safetyColdStartGate(401.0f);                /* impossible, above range */
    CHECK_INT(safetyFaultCode(), FAULT_SENSOR);

    safetyInit();
    safetyColdStartGate(NAN);
    CHECK_INT(safetyFaultCode(), FAULT_SENSOR);

    /* a clear of the sensor latch re-arms the gate, and the warm reading
     * that follows is refused again WITHOUT latching */
    safetyInit();
    safetyColdStartGate(-273.15f);
    CHECK_INT(safetyFaultCode(), FAULT_SENSOR);
    CHECK_INT(safetyClearFaults(70.0f, 245.0f), 0);
    CHECK(!safetyColdStartOk());
    safetyColdStartGate(70.0f);
    CHECK_INT(safetyFaultCode(), FAULT_NONE);
    CHECK(!safetyColdStartOk());

    /* and a genuinely cold probe passes it again */
    hostAnalogReadValue = adcForTemp(25.0f);
    t = readSensor();
    CHECK_NEAR(t, 25.0f, 2.0f);
    for (int i = 0; i < COLD_START_SAMPLES; ++i) safetyColdStartGate(t);
    CHECK(safetyColdStartOk());
    CHECK(!safetyFaultActive());
}

/* ======================================================================= */
/* 11. known limitation: a floating ADC pin looks like a hot sensor       */
/*     to the per-cycle checks (the gate above is what catches it)        */
/* ======================================================================= */

static void testFloatingInput(void)
{
    section("known gap: floating A7 produces a plausible temperature");
    safetyInit();
    /* A floating pin sits mid-scale (roughly 450..650 counts here).  With
     * the 4700 ohm divider that converts to ~100..135 C, i.e. INSIDE the
     * plausibility window, so no sensor fault is raised.  This check
     * documents today's behaviour (see the safety review in
     * firmware/docs/safety-analysis.md); it is a regression witness, not
     * an endorsement. */
    hostMillis += 1000;          /* never rewind: the guards are millis-based */
    hostAnalogReadValue = 550;
    float t = readSensor();
    CHECK(t > 80.0f && t < 200.0f);
    uint8_t counter = 0;
    /* Seed the 1 s rate-check window at this reading, then clear latches:
     * from here the reading is STEADY, which is the case this gap is about
     * (the rate guard compares samples one window apart). */
    (void)safetySensorFaultCheck(t, 245.0f, t, hostMillis, 0.0f, &counter);
    safetyInit();
    hostMillis += 1000;
    bool ok = safetySensorFaultCheck(t, 245.0f, t, hostMillis, 0.0f, &counter);
    CHECK(ok);                        /* NOT detected: the gap */
    CHECK(!safetyFaultActive());
    printf("   note: floating A7 (%d counts) reads %.1f C; the per-cycle\n"
           "         checks accept it, only safetyColdStartGate() refuses it\n",
           hostAnalogReadValue, (double)t);
}

/* ======================================================================= */
/* 8. fan policy: the hotend fan can never be switched off when it matters */
/* ======================================================================= */

static void testFan(void)
{
    section("fan policy (L298N, hotend-fan safety floor)");
    const float nan = __builtin_nanf("");
    /* idle, cold, healthy: the request is honoured */
    CHECK_NEAR(fanPolicyPercent(0.0f,  true, 25.0f, true, false), 0.0f, 0.001f);
    CHECK_NEAR(fanPolicyPercent(60.0f, true, 25.0f, true, false), 60.0f, 0.001f);
    CHECK_NEAR(fanPolicyPercent(5.0f,  true, 25.0f, true, false), FAN_MIN_RUN_PCT, 0.001f);
    CHECK_NEAR(fanPolicyPercent(100.0f, true, 25.0f, true, false), 100.0f, 0.001f);
    /* every unsafe condition forces 100 %, whatever was requested */
    CHECK_NEAR(fanPolicyPercent(0.0f, false, 25.0f, true, false), 100.0f, 0.001f);  /* running */
    CHECK_NEAR(fanPolicyPercent(0.0f, true, 25.0f, true, true), 100.0f, 0.001f);    /* fault */
    CHECK_NEAR(fanPolicyPercent(0.0f, true, 25.0f, false, false), 100.0f, 0.001f);  /* bad sensor */
    CHECK_NEAR(fanPolicyPercent(0.0f, true, FAN_FORCE_ABOVE_C, true, false), 100.0f, 0.001f);
    CHECK_NEAR(fanPolicyPercent(0.0f, true, 120.3f, true, false), 100.0f, 0.001f);  /* floating A7 */
    CHECK_NEAR(fanPolicyPercent(0.0f, true, nan, true, false), 100.0f, 0.001f);
    /* module state: boot is 100 %, range is validated */
    fanInit();
    CHECK_NEAR(fanAppliedPercent(), 100.0f, 0.001f);
    CHECK(!fanSetRequested(101.0f));
    CHECK(!fanSetRequested(-0.5f));
    CHECK(fanSetRequested(40.0f));
    CHECK_NEAR(fanApply(true, 25.0f, true, false), 40.0f, 0.001f);
    CHECK_NEAR(fanApply(false, 25.0f, true, false), 100.0f, 0.001f);
    CHECK_NEAR(fanApply(true, 25.0f, true, false), 40.0f, 0.001f);   /* back to idle */

    /* per-channel commands: each channel follows its OWN request */
    fanInit();
    CHECK_NEAR(fanRequestedPercentA(), 100.0f, 0.001f);   /* boot: both 100 */
    CHECK_NEAR(fanRequestedPercentB(), 100.0f, 0.001f);
    CHECK(fanSetRequestedA(30.0f));
    CHECK_NEAR(fanRequestedPercentA(), 30.0f, 0.001f);
    CHECK_NEAR(fanRequestedPercentB(), 100.0f, 0.001f);    /* untouched */
    CHECK_NEAR(fanRequestedPercent(), 100.0f, 0.001f);     /* max(A, B) */
    CHECK(fanSetRequestedB(70.0f));
    CHECK_NEAR(fanApply(true, 25.0f, true, false), 70.0f, 0.001f);
    CHECK_NEAR(fanAppliedPercentA(), 30.0f, 0.001f);
    CHECK_NEAR(fanAppliedPercentB(), 70.0f, 0.001f);

    /* the floor is applied to EACH channel, not to the pair */
    CHECK_NEAR(fanApply(false, 25.0f, true, false), 100.0f, 0.001f);  /* running */
    CHECK_NEAR(fanAppliedPercentA(), 100.0f, 0.001f);
    CHECK_NEAR(fanAppliedPercentB(), 100.0f, 0.001f);
    CHECK_NEAR(fanApply(true, 25.0f, true, false), 70.0f, 0.001f);
    CHECK_NEAR(fanAppliedPercentA(), 30.0f, 0.001f);       /* its own value */
    CHECK_NEAR(fanAppliedPercentB(), 70.0f, 0.001f);

    /* a per-channel request below the floor is raised on that channel only */
    CHECK(fanSetRequestedA(5.0f));
    CHECK_NEAR(fanApply(true, 25.0f, true, false), 70.0f, 0.001f);
    CHECK_NEAR(fanAppliedPercentA(), FAN_MIN_RUN_PCT, 0.001f);
    CHECK_NEAR(fanAppliedPercentB(), 70.0f, 0.001f);

    /* a hot, faulty or non-idle machine raises BOTH channels */
    CHECK(fanSetRequestedB(80.0f));
    CHECK_NEAR(fanApply(true, FAN_FORCE_ABOVE_C, true, false), 100.0f, 0.001f);
    CHECK_NEAR(fanAppliedPercentA(), 100.0f, 0.001f);
    CHECK_NEAR(fanAppliedPercentB(), 100.0f, 0.001f);
    CHECK_NEAR(fanApply(true, 25.0f, true, true), 100.0f, 0.001f);   /* fault */
    CHECK_NEAR(fanAppliedPercentA(), 100.0f, 0.001f);
    CHECK_NEAR(fanApply(true, 25.0f, false, false), 100.0f, 0.001f); /* sensor */
    CHECK_NEAR(fanAppliedPercentB(), 100.0f, 0.001f);
    CHECK_NEAR(fanApply(true, 25.0f, true, false), 80.0f, 0.001f);   /* recover */
    CHECK_NEAR(fanAppliedPercentA(), FAN_MIN_RUN_PCT, 0.001f);
    CHECK_NEAR(fanAppliedPercentB(), 80.0f, 0.001f);

    /* setFan links both channels again */
    CHECK(fanSetRequested(45.0f));
    CHECK_NEAR(fanRequestedPercentA(), 45.0f, 0.001f);
    CHECK_NEAR(fanRequestedPercentB(), 45.0f, 0.001f);
    CHECK_NEAR(fanApply(true, 25.0f, true, false), 45.0f, 0.001f);

    /* a rejected value never changes either channel */
    CHECK(!fanSetRequestedA(101.0f));
    CHECK(!fanSetRequestedB(-0.5f));
    CHECK_NEAR(fanRequestedPercentA(), 45.0f, 0.001f);
    CHECK_NEAR(fanRequestedPercentB(), 45.0f, 0.001f);
}

/* ======================================================================= */
/* 13. thermal runaway guard: stuck heater, noisy plateau, cooldown        */
/* ======================================================================= */

/* Clear the guard's memory: any reading well below the margin drops the run
 * and the peak, which is what the controller does at a safe temperature. */
static void runawayReset(float setpoint, uint32_t nowMs)
{
    bool req = true;
    checkRunaway(20.0f, setpoint, nowMs, &req);
}

static void testRunawayGuard(void)
{
    section("runaway guard: stuck heater, noisy plateau, normal cooldown");

    const float setpoint = 245.0f;
    const uint32_t toleranceMs = 5UL * CTRL_LOOP_MS;

    /* (a) stuck heater: the reading RISES above setpoint + margin */
    {
        safetyInit();
        hostMillis += 1000;
        const uint32_t base = hostMillis;
        runawayReset(setpoint, base);
        uint32_t firedAt = 0UL;
        bool req = true;
        for (uint32_t k = 0; k <= (RUNAWAY_SEC + 3UL) * 1000UL; k += CTRL_LOOP_MS) {
            hostMillis = base + k;
            const float t = setpoint + RUNAWAY_MARGIN_C + 2.0f
                          + 3.0f * ((float)k / 1000.0f);
            checkRunaway(t, setpoint, hostMillis, &req);
            if (firedAt == 0UL && safetyFaultCode() == FAULT_THERMAL_RUNAWAY) firedAt = k;
        }
        CHECK_INT(safetyFaultCode(), FAULT_THERMAL_RUNAWAY);
        CHECK(firedAt != 0UL);
        CHECK(firedAt <= RUNAWAY_SEC * 1000UL + toleranceMs);
        CHECK(!req);
    }

    /* (b) plateau above the margin with +-0.7 C noise still latches, within
     *     RUNAWAY_SEC plus a small tolerance.  This is the case a one-sample
     *     "falling" test got wrong: every downward step reset the timer. */
    {
        safetyInit();
        hostMillis += 1000;
        const uint32_t base = hostMillis;
        runawayReset(setpoint, base);
        uint32_t firedAt = 0UL;
        bool req = true;
        const float plateau = setpoint + RUNAWAY_MARGIN_C + 1.0f;
        for (uint32_t k = 0; k <= (RUNAWAY_SEC + 5UL) * 1000UL; k += CTRL_LOOP_MS) {
            hostMillis = base + k;
            const float noise = ((k / CTRL_LOOP_MS) % 2UL == 0UL) ? -0.7f : 0.7f;
            checkRunaway(plateau + noise, setpoint, hostMillis, &req);
            if (firedAt == 0UL && safetyFaultCode() == FAULT_THERMAL_RUNAWAY) firedAt = k;
        }
        CHECK_INT(safetyFaultCode(), FAULT_THERMAL_RUNAWAY);
        CHECK(firedAt != 0UL);
        CHECK(firedAt <= RUNAWAY_SEC * 1000UL + toleranceMs);
    }

    /* (c) normal 120 -> 60 C cooldown: heater off, reading falling at the
     *     measured bench rate.  No fault without the suppression window. */
    {
        safetyInit();
        hostMillis += 1000;
        const uint32_t base = hostMillis;
        runawayReset(60.0f, base);
        bool req = true;
        for (uint32_t k = 0; k <= 300000UL; k += CTRL_LOOP_MS) {
            hostMillis = base + k;
            float t = 124.6f - 0.44f * ((float)k / 1000.0f);
            if (t < 40.0f) t = 40.0f;
            checkRunaway(t, 60.0f, hostMillis, &req);
        }
        CHECK_INT(safetyFaultCode(), FAULT_NONE);
        CHECK(req);
    }

    /* (d) the same cooldown right after a setpoint change (suppression armed) */
    {
        safetyInit();
        hostMillis += 1000;
        const uint32_t base = hostMillis;
        runawayReset(60.0f, base);
        safetyNoteSetpointChange(base);
        bool req = true;
        for (uint32_t k = 0; k <= 120000UL; k += CTRL_LOOP_MS) {
            hostMillis = base + k;
            float t = 124.6f - 0.44f * ((float)k / 1000.0f);
            if (t < 40.0f) t = 40.0f;
            checkRunaway(t, 60.0f, hostMillis, &req);
        }
        CHECK_INT(safetyFaultCode(), FAULT_NONE);
    }
}

/* ======================================================================= */
/* 14. PID anti-windup: saturated top/bottom, sign of the error            */
/* ======================================================================= */

static void testPidAntiWindup(void)
{
    section("pid anti-windup: saturated top/bottom, sign of the error");

    Pid p;

    /* (a) bottom of the range with a POSITIVE error must accumulate.  On the
     *     first call dutyTarget is still 0, which is exactly where the old
     *     inverted test skipped: the integral stayed 0 and the heater
     *     restarted late after a cooldown. */
    pidInit(&p, 100.0f, OPERATION_MODE_REMOTE_CONTROLLED);
    hostMillis += 200;
    (void)pidCompute(&p, 99.0f, hostMillis);
    CHECK(p.integral > 0.0f);

    /* (b) bottom of the range with a NEGATIVE error (the 120 -> 60 C case)
     *     must NOT wind down.  The old test let it run to the negative clamp,
     *     and the heater then stayed off at 43 C. */
    pidInit(&p, 60.0f, OPERATION_MODE_REMOTE_CONTROLLED);
    for (int i = 0; i < 60; ++i) {
        hostMillis += 200;
        (void)pidCompute(&p, 124.0f, hostMillis);
    }
    CHECK_NEAR(p.output, 0.0f, 0.001f);
    const float frozen = p.integral;
    CHECK(frozen >= 0.0f);
    for (int i = 0; i < 50; ++i) {
        hostMillis += 200;
        (void)pidCompute(&p, 124.0f, hostMillis);
    }
    CHECK_NEAR(p.integral, frozen, 0.001f);
    CHECK_NEAR(p.output, 0.0f, 0.001f);

    /* ... and a positive error at the bottom resumes accumulation at once */
    for (int i = 0; i < 5; ++i) {
        hostMillis += 200;
        (void)pidCompute(&p, 59.0f, hostMillis);
    }
    CHECK(p.integral > frozen);

    /* (c) top of the range with a POSITIVE error: the integral and the duty
     *     both stop at MAX_HEATER_DUTY.  The setpoint lead clamp holds the
     *     error at +10 C, so only the anti-windup and the clamp can stop it. */
    pidInit(&p, 245.0f, OPERATION_MODE_REMOTE_CONTROLLED);
    for (int i = 0; i < 1100; ++i) {
        hostMillis += 200;
        (void)pidCompute(&p, 20.0f, hostMillis);
    }
    CHECK_NEAR(p.dutyTarget, (float)MAX_HEATER_DUTY, 0.001f);
    CHECK_NEAR(p.output, (float)MAX_HEATER_DUTY, 0.001f);
    const float topped = p.integral;
    CHECK(topped <= (float)MAX_HEATER_DUTY + 0.001f);
    for (int i = 0; i < 50; ++i) {
        hostMillis += 200;
        (void)pidCompute(&p, 20.0f, hostMillis);
    }
    CHECK_NEAR(p.integral, topped, 0.001f);
}

/* ======================================================================= */

int main(void)
{
    printf("=== 3awedlou firmware host tests (PC, no hardware) ===\n");

    testCrc();
    testBuilders();
    testParsing();
    testMalformed();
    testSpeedUnits();
    testThermistor();
    testCommands();
    testStateMachine();
    testFaults();
    testColdStartGate();
    testFloatingInput();
    testFan();
    testRunawayGuard();
    testPidAntiWindup();

    printf("\n=== %d checks, %d failure(s) ===\n", gChecks, gFailures);
    if (gFailures != 0) {
        printf("RESULT: FAIL\n");
        return 1;
    }
    printf("RESULT: PASS\n");
    return 0;
}
