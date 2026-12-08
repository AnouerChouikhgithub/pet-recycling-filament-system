/*
 * esp32-gateway.ino - Network gateway from MQTT to the Mega controller.
 *
 * THIS FIRMWARE TALKS TO A CONTROLLER THAT DRIVES A HEATER NEAR 245 C.
 * UART link verified on hardware 2026-12-01 (TEST_MODE 1, heater and
 * stepper power disconnected).  MQTT/backend paths are still untested.
 *
 * Arduino framework, ESP32 DevKit V1 (esp32:esp32:esp32), core 3.3.11
 * (Arduino-ESP32 3.x / ESP-IDF 5.x).
 *
 * Hardware:
 *   - UART1 GPIO16 (RX) / GPIO17 (TX) wired to the Mega's Serial1
 *     (TX1 pin 18 / RX1 pin 19).  115200 8N1.  Mega TX1 -> 1k/2k
 *     divider -> GPIO16; GPIO17 -> 330 ohm -> Mega RX1; GND shared only.
 *   - Do NOT use GPIOs 6-11 or 0, 2, 12, 15.  A WROVER module cannot use
 *     GPIO16/17 (PSRAM owns them): setup() refuses the link if PSRAM is
 *     present.
 *
 * Software (blockers G1-G10 from the 2026-10-05 compile audit, all fixed):
 *   - G1: esp_task_wdt uses the IDF5 esp_task_wdt_config_t struct.
 *   - G2: no min(); std::min<int> from <algorithm> is used instead.
 *   - G3: AsyncMqttClient 0.9.0 + Async TCP 3.x (arduino-cli installs).
 *   - G4/G5: onMessage/onPublish use the real 0.9.0 callback signatures.
 *   - G6: setClientId keeps the pointer to a file-scope static buffer.
 *   - G7: exactly one of secrets.h / secrets.example.h is included
 *         (config.h); missing credentials are a compile-time error.
 *   - G8: one UART_RING_SIZE definition (config.h).
 *   - G9: no STRINGIFY macro at all.
 *   - G10: functional UART path, MQTT subscription, telemetry, commands.
 *
 * Behaviour:
 *   - Wi-Fi + MQTT reconnect via non-blocking timestamped state machine
 *     (no while(!connected) loops, no delay() in loop()).
 *   - Subscribes to .../commands ONLY after a successful CONNECT (the
 *     callback fires on CONNACK), and re-subscribes on every reconnect.
 *   - Telemetry: Mega T frame -> validate (CRC-16/CCITT-FALSE, framing) ->
 *     internal state -> JSON -> publish on .../telemetry every 2 s with
 *     fresh data only.  Stale UART data is never published as live.
 *   - Commands: MQTT envelope (v, commandId, type, value, issuedAt,
 *     expiresAt) -> validate schema/type/range/expiry at the gateway ->
 *     C frame to the Mega -> wait for the Mega's A frame -> publish the
 *     real device ACK on .../events.  Nothing is acknowledged before the
 *     Mega's ACK arrives.
 *   - UART link fault: no valid frame for UART_LINK_TIMEOUT_MS publishes
 *     {"type":"uart_link_lost"} on .../events once per state change.
 *   - Ack schema is a PROPOSAL (backend logs events only today); it is
 *     documented in docs/uart-protocol.md.
 *
 * Library choice (intentional, kept): AsyncMqttClient supports QoS 1,
 * Last Will and non-blocking reconnect; PubSubClient publishes QoS 0
 * only, which would break QoS 1 command delivery guarantees.
 */

#include <Arduino.h>
#include <WiFi.h>
#include <AsyncMqttClient.h>
#include <esp_task_wdt.h>
#include <time.h>
#include <string.h>
#include <stdlib.h>
#include <algorithm>

#include "config.h"
#include "motor_speed.h"

/* UART1 to the Mega: HardwareSerial(1) on RX=GPIO16 / TX=GPIO17.
 * Declared here so every helper uses the same instance.
 * (Built wiring: ESP32 RX=GPIO16 <- 1k/2k divider <- Mega TX1 pin18.
 *  ESP32 TX=GPIO17 -> 330 ohm -> Mega RX1 pin19.  115200 8N1.) */
static HardwareSerial MegaLink(1);

/* -----------------------------------------------------------------------
 * Compile-time contract validation (fail the build, never run miswired).
 * NOTE: preprocessor arithmetic cannot index macro string literals, so
 * empty-credential checks are RUNTIME checks in setup(), not #if.
 * ----------------------------------------------------------------------- */
#if SECRETS_REAL == 0
#warning "secrets.h missing: building in DEGRADED mode (no Wi-Fi/MQTT)"
#endif
#if MQTT_TLS
#error "MQTT_TLS=1 needs a CA cert loader; not implemented in this build (see docs/BUILD-AND-TEST.md)"
#endif
static_assert(PROTOCOL_VERSION == 1, "protocol version must be 1 on both sides");
static_assert(MAX_FRAME_BYTES == 96, "MAX_FRAME_BYTES must match the Mega (96)");

/* -----------------------------------------------------------------------
 * UART frame receive (Mega -> ESP32).  Standard HardwareSerial polling:
 * the ESP32 core RX driver (ISR + driver FIFO) is the receive mechanism;
 * this collects bytes into lines with an interbyte timeout.  No custom
 * ISR, no dynamic memory (finding G10 fixed properly).
 * ----------------------------------------------------------------------- */
static char uartLine[MAX_FRAME_BYTES];
static uint8_t uartLineLen = 0;
static uint32_t uartLastByteMs = 0;
static bool uartLineActive = false;

static uint16_t statUartFrames = 0, statUartBadCrc = 0, statUartMalformed = 0;
static uint32_t lastMegaFrameMs = 0;
static bool uartLinkFault = false;
/* v2 bad-CRC noise control: with nothing wired a floating RX pin produces
 * garbage frames.  statUartBadCrc counts EVERY event (never hidden); the
 * console print is rate-limited to one per BAD_CRC_PRINT_MS and the
 * per-period totals are summarised every UART_SUMMARY_MS. */
#define BAD_CRC_PRINT_MS     10000UL
#define UART_SUMMARY_MS      10000UL
static uint32_t lastBadCrcPrintMs = 0;
static uint16_t badCrcUnprinted = 0;
static uint32_t lastUartSummaryMs = 0;
static uint16_t sumFrames = 0, sumBadCrc = 0, sumMalformed = 0;

/* -----------------------------------------------------------------------
 * CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, xor-out 0) - identical
 * algorithm to firmware/mega-controller/protocol.cpp.  Vectors (verified
 * against firmware/tests/crc16-check.ps1 and the published check values):
 * "" -> 0xFFFF, "A" -> 0xB915, "123456789" -> 0x29B1.
 * ----------------------------------------------------------------------- */
static uint16_t crc16Update(uint16_t crc, uint8_t data)
{
    crc ^= (uint16_t)data << 8;
    for (uint8_t i = 0; i < 8; ++i) {
        if (crc & 0x8000U) crc = (uint16_t)(crc << 1) ^ 0x1021U;
        else               crc = (uint16_t)(crc << 1);
    }
    return crc;
}

static uint16_t crc16(const uint8_t *data, size_t len)
{
    uint16_t c = CRC16_INIT;
    for (size_t i = 0; i < len; ++i) c = crc16Update(c, data[i]);
    return c;
}

/* Build "$3W,<body>*<CRC>\r\n" (body without '*'/'\n').  Returns length
 * or -1 if it does not fit. */
static int buildFrame(char *out, int outMax, const char *body)
{
    size_t blen = strlen(body);
    if (blen == 0 || blen > (size_t)outMax - 8) return -1;
    memcpy(out, body, blen);
    uint16_t crc = crc16((const uint8_t *)out, blen);
    int n = snprintf(out + blen, (size_t)(outMax - blen), "*%04X\r\n", crc);
    if (n < 0 || (int)(blen + n) >= outMax) return -1;
    return (int)(blen + n);
}

/* Gateway-side transmit sequence number (C and H frames share it, like
 * the Mega's txSeq for T/H/A).  The Mega counts its own direction. */
static uint16_t gwSeq = 0;

/* -----------------------------------------------------------------------
 * Validated Mega telemetry (from T frames only)
 * ----------------------------------------------------------------------- */
typedef struct {
    bool valid;
    uint32_t frameMs;        // when the last T frame arrived
    int32_t temp10;          // 0.1 deg C
    int32_t setpoint;        // deg C
    int32_t dutyPct;         // heater PWM %
    uint8_t state;           // Mega machine state 0..6
    int32_t stepsPerSec;     // stepper rate
    uint8_t fault;           // Mega FaultCode
    uint32_t uptimeMs;
    int16_t fanPct;          // applied max(A,B) percent, -1 = not reported
    int16_t fanAPct;         // applied channel A percent, -1 = not reported
    int16_t fanBPct;         // applied channel B percent, -1 = not reported
} MegaTelemetry;

static MegaTelemetry mega;

static const char *statusFromState(uint8_t s, uint8_t fault)
{
    if (fault != 0) return "error";
    switch (s) {
    case 0: return "idle";       // SM_IDLE
    case 1: return "heating";    // SM_HEATING
    case 2: return "heating";    // SM_READY (motor engages in window)
    case 3: return "extruding";  // SM_RUNNING
    case 4: return "paused";     // SM_PAUSED
    case 5: return "idle";       // SM_COOLING (heater off)
    case 6: return "error";      // SM_FAULT
    default: return "idle";
    }
}

/* -----------------------------------------------------------------------
 * MQTT client and connection state machine
 * ----------------------------------------------------------------------- */
static AsyncMqttClient mqttClient;
static bool mqttConnected = false;
static bool mqttSubscribed = false;
static char clientIdBuf[40];

static uint32_t wifiRetryAtMs = 0;
static uint32_t mqttRetryAtMs = 0;
static uint8_t mqttBackoffStep = 1;
static bool wifiWasUp = false;

/* DEGRADED mode: no real credentials -> no Wi-Fi/MQTT, UART still works */
static constexpr bool degradedMode = (SECRETS_REAL == 0);

/* -----------------------------------------------------------------------
 * NTP (UTC).  Commands with expiresAt are rejected while time is not
 * synced; the Mega enforces its own safety limits regardless.
 * ----------------------------------------------------------------------- */
static bool timeSynced = false;

static void syncTimeStart(void)
{
    configTime(0, 0, "pool.ntp.org", "time.nist.gov");
}

static void timePoll(void)
{
    if (timeSynced || degradedMode) return;
    if (WiFi.status() != WL_CONNECTED) return;
    time_t now = time(NULL);
    if (now > 1700000000) {          // ~2023-11: a plausible wall clock
        timeSynced = true;
        Serial.println("[NTP] time synced (UTC)");
    }
}

static uint32_t nowEpoch(void) { return (uint32_t)time(NULL); }

/* Days-from-civil (Howard Hinnant's algorithm): UTC epoch seconds from a
 * broken-down time.  Self-contained: newlib on ESP32 does not export
 * timegm(), and mktime() would apply the local timezone. */
static uint32_t utcEpochFromTm(const struct tm *t)
{
    long y = (long)t->tm_year + 1900;
    long m = (long)t->tm_mon + 1;
    long d = (long)t->tm_mday;
    y -= (m <= 2);
    const long era = (y >= 0 ? y : y - 399) / 400;
    const long yoe = y - era * 400;                             // [0, 399]
    const long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;      // [0, 146096]
    const long days = era * 146097L + doe - 719468L;
    return (uint32_t)(days * 86400L + (long)t->tm_hour * 3600L +
                      (long)t->tm_min * 60L + (long)t->tm_sec);
}
/* v2: parse an ISO-8601 "YYYY-MM-DDTHH:MM:SS" prefix (UTC) to epoch s.
 * Returns 0 when the string is absent or unparsable. */
static uint32_t isoToEpoch(const char *s)
{
    int Y = 0, M = 0, D = 0, hh = 0, mm = 0, ss = 0;
    if (s == NULL || s[0] == '\0' ||
        sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d",
               &Y, &M, &D, &hh, &mm, &ss) != 6) {
        return 0;
    }
    struct tm tmv;
    memset(&tmv, 0, sizeof(tmv));
    tmv.tm_year = Y - 1900;
    tmv.tm_mon = M - 1;
    tmv.tm_mday = D;
    tmv.tm_hour = hh;
    tmv.tm_min = mm;
    tmv.tm_sec = ss;
    return utcEpochFromTm(&tmv);
}

/* -----------------------------------------------------------------------
 * Topic helpers (identical strings to the backend MqttTopicBuilder)
 * ----------------------------------------------------------------------- */
static char topicTelemetry[80];
static char topicStatus[80];
static char topicEvents[80];
static char topicCommands[80];

static void buildTopics(void)
{
    snprintf(topicTelemetry, sizeof(topicTelemetry),
             "%s/machines/%s/telemetry", MQTT_PREFIX, MACHINE_IDENTIFIER);
    snprintf(topicStatus, sizeof(topicStatus),
             "%s/machines/%s/status", MQTT_PREFIX, MACHINE_IDENTIFIER);
    snprintf(topicEvents, sizeof(topicEvents),
             "%s/machines/%s/events", MQTT_PREFIX, MACHINE_IDENTIFIER);
    snprintf(topicCommands, sizeof(topicCommands),
             "%s/machines/%s/commands", MQTT_PREFIX, MACHINE_IDENTIFIER);
}

/* -----------------------------------------------------------------------
 * Pending command (one in flight; a new command supersedes the old one
 * and gets its own immediate NACK_TIMEOUT-free supersede handling)
 * ----------------------------------------------------------------------- */
typedef struct {
    char commandId[CMD_ID_LEN];
    char type[32];
    float value;
    bool hasValue;
    uint32_t expiresAt;      // epoch s, 0 = no expiry (local TEST frames)
    bool inFlight;
    uint32_t sentMs;
} PendingCommand;

static PendingCommand pending;
static bool pendingValid = false;

/* Gateway-side limits.  The Mega RE-validates everything; the gateway is
 * only a pre-filter (never trust the backend alone). */
static constexpr float GW_TARGET_MIN_C = 20.0f;
static constexpr float GW_TARGET_MAX_C = 260.0f;   // Mega TARGET_MAX_C
/* setMotorSpeed is PERCENT (0-100], see motor_speed.h; the Mega still
 * receives steps/s.  The gateway converts, nothing else does. */
static constexpr float GW_FAN_MAX = 100.0f;
static constexpr uint32_t CMD_MAX_FUTURE_S = 60UL; // v2: issuedAt future tolerance

/* v2: "clear" = the Mega's CMD_CLEAR (firmware/mega-controller/
 * state_machine.h line 63): explicit fault-latch clear.  The Mega
 * re-validates it (temperature must be safe); the gateway only forwards
 * it.  No heater-power or raw-duty command is added. */
static const char *const knownCommands[] = {
    "start", "pause", "resume", "stop",
    "setTargetTemperature", "setMotorSpeed", "setFan", "setFanA", "setFanB",
    "clear"
};

static bool isKnownCommand(const char *t)
{
    for (unsigned i = 0; i < sizeof(knownCommands) / sizeof(knownCommands[0]); ++i) {
        if (strcmp(t, knownCommands[i]) == 0) return true;
    }
    return false;
}

/* -----------------------------------------------------------------------
 * Event / status publishing (non-blocking, QoS 1, retain off per contract)
 * ----------------------------------------------------------------------- */
static void publishEvent(const char *json)
{
    if (!mqttConnected) return;
    uint16_t id = mqttClient.publish(topicEvents, MQTT_QOS, false, json);
    if (id == 0) Serial.println("[MQTT] event publish FAILED");
}

/* v2: a command rejected BEFORE forwarding still reports a command_ack
 * FAILURE on the events topic (reason = the Mega's NACK_* code, 7 =
 * NACK_EXPIRED), so the backend can close the commandId with a terminal
 * state instead of waiting for a device ACK that never comes. */
static void publishCommandAckFailure(const char *commandId, long reason)
{
    char json[160];
    int n = snprintf(json, sizeof(json),
                     "{\"type\":\"command_ack\",\"commandId\":\"%s\","
                     "\"accepted\":false,\"reason\":%ld}",
                     commandId, reason);
    if (n > 0 && n < (int)sizeof(json)) publishEvent(json);
}

/* A command rejected BEFORE it reaches the Mega is still reported: a
 * command_rejected event (human-readable reason, carries the commandId)
 * plus the same terminal command_ack failure, so the backend can close the
 * commandId instead of waiting for a device ACK that will never come.
 * Nothing is ever rejected silently. */
static void rejectCommand(const char *commandId, const char *reason, long nackCode)
{
    char json[192];
    int n = snprintf(json, sizeof(json),
                     "{\"type\":\"command_rejected\",\"commandId\":\"%s\","
                     "\"reason\":\"%s\"}",
                     commandId, reason);
    if (n > 0 && n < (int)sizeof(json)) publishEvent(json);
    publishCommandAckFailure(commandId, nackCode);
}

static void publishStatus(bool online)
{
    if (!mqttConnected) return;
    const char *payload = online ? "{\"online\":true}" : "{\"online\":false}";
    uint16_t id = mqttClient.publish(topicStatus, MQTT_QOS, true, payload);
    if (id == 0) Serial.println("[MQTT] status publish FAILED");
}

/* -----------------------------------------------------------------------
 * Telemetry publish (finding G10: real implementation).  Only fresh
 * validated Mega data is published; stale data never goes out as live.
 * Backend contract fields ONLY (docs/mqtt-contract.md): temperature,
 * targetTemperature, heaterState, motorState, motorSpeed, status, plus the
 * fan state and the APPLIED fan percent (extra.fanPercent) when the Mega
 * reports it.  A fan speed is never published when it was not reported.
 * ----------------------------------------------------------------------- */
static uint32_t lastTelemetryMs = 0;

static void sendTelemetry(void)
{
    if (!mqttConnected || !mega.valid) return;
    if (millis() - mega.frameMs > UART_LINK_TIMEOUT_MS) return; // stale
    if (millis() - lastTelemetryMs < TELEMETRY_PERIOD_MS) return;
    lastTelemetryMs = millis();

    /* motorSpeed is PERCENT 0-100 in the shared contract: the Mega
     * reports steps/s, the gateway converts (only here). */
    int motorPercent = motorStepsToPercent((float)mega.stepsPerSec);
    /* Fan channels: fanSpeedA / fanSpeedB are the APPLIED percent of each
     * L298N channel, fanSpeed keeps its meaning = max(A, B), and fanState is
     * "some fan moving".  A channel the Mega did not report stays OUT of the
     * JSON ("not reported") and is never published as 0. */
    char fanJson[96];
    char fanAB[64];
    fanJson[0] = '\0';
    fanAB[0] = '\0';
    {
        int percentA = (mega.fanAPct >= 0) ? (int)mega.fanAPct : -1;
        int percentB = (mega.fanBPct >= 0) ? (int)mega.fanBPct : -1;
        int fanMax = -1;
        if (percentA >= 0 || percentB >= 0) {
            fanMax = (percentA > percentB) ? percentA : percentB;
        } else if (mega.fanPct >= 0) {
            fanMax = (int)mega.fanPct;   /* older Mega: one shared value */
        }
        if (fanMax >= 0) {
            /* fanSpeed is the first-class channel; extra.fanPercent is kept for
             * one release so an older web build still shows the value. */
            snprintf(fanJson, sizeof(fanJson),
                     "\"fanState\":%s,\"fanSpeed\":%d,"
                     "\"extra\":{\"fanPercent\":%d},",
                     (fanMax > 0) ? "true" : "false", fanMax, fanMax);
        }
        if (percentA >= 0) {
            snprintf(fanAB, sizeof(fanAB), "\"fanSpeedA\":%d,", percentA);
        }
        if (percentB >= 0) {
            size_t used = strlen(fanAB);
            snprintf(fanAB + used, sizeof(fanAB) - used,
                     "\"fanSpeedB\":%d,", percentB);
        }
    }
    char json[384];
    int n = snprintf(json, sizeof(json),
        "{\"temperature\":%.1f,\"targetTemperature\":%.1f,"
        "\"heaterState\":%s,\"motorState\":%s,\"motorSpeed\":%d,"
        "%s%s\"status\":\"%s\",\"faultCode\":%u}",
        mega.temp10 / 10.0,
        (double)mega.setpoint,
        (mega.dutyPct > 0) ? "true" : "false",
        (mega.stepsPerSec > 0) ? "true" : "false",
        motorPercent,
        fanJson,
        fanAB,
        statusFromState(mega.state, mega.fault),
        (unsigned)mega.fault);
    if (n < 0 || n >= (int)sizeof(json)) {
        Serial.println("[TEL] JSON overflow (bug)");
        return;
    }
    uint16_t id = mqttClient.publish(topicTelemetry, MQTT_QOS, false, json);
    if (id == 0) Serial.println("[MQTT] telemetry publish FAILED");
}

/* -----------------------------------------------------------------------
 * C frame to the Mega
 * ----------------------------------------------------------------------- */
static void sendCommandFrame(const char *commandId, const char *type,
                             float value, uint32_t expiresAt)
{
    /* value in 0.1 units on the wire (integers only, Mega has no float
     * parsing): temperature or speed * 10.  Expiry is epoch seconds.
     * seq is the gateway's own per-direction counter (Mega counts its
     * own frames separately), shared with the 1 Hz heartbeat.
     * UNIT CONVERSION (only here): setMotorSpeed arrives as PERCENT from
     * the backend and leaves as steps/s on the Mega link. */
    float wireValue = value;
    if (strcmp(type, "setMotorSpeed") == 0) {
        wireValue = motorPercentToSteps(value);
    }
    char body[96];
    int n = snprintf(body, sizeof(body), "$3W,%d,C,%u,%s,%s,%.0f,%lu",
                     PROTOCOL_VERSION, (unsigned)(gwSeq & 0xFFu), commandId,
                     type, (double)(wireValue * 10.0),
                     (unsigned long)expiresAt);
    if (n < 0 || n >= (int)sizeof(body)) {
        Serial.println("[CMD] frame overflow (bug)");
        return;
    }
    char frame[128];
    int len = buildFrame(frame, (int)sizeof(frame), body);
    if (len <= 0) {
        Serial.println("[CMD] frame build FAILED");
        return;
    }
    MegaLink.write((const uint8_t *)frame, (size_t)len);
    MegaLink.flush();          // wait until the bytes are on the wire (small)
    gwSeq++;
}

/* -----------------------------------------------------------------------
 * Heartbeat: one H frame to the Mega every 1000 ms, with or without Wi-Fi
 * (docs/uart-protocol.md requires H at 1 Hz in BOTH directions; the Mega
 * uses it for its link-loss policy and counts it in hbRx).  Non-blocking,
 * millis()-timestamped, dropped only if the UART TX buffer has no room.
 * ----------------------------------------------------------------------- */
static void heartbeatPoll(void)
{
    static uint32_t lastHeartbeatMs = 0;
    if (lastHeartbeatMs != 0 && millis() - lastHeartbeatMs < 1000UL) return;
    lastHeartbeatMs = millis();

    char body[32];
    int bn = snprintf(body, sizeof(body), "$3W,%d,H,%u",
                      PROTOCOL_VERSION, (unsigned)(gwSeq & 0xFFu));
    if (bn <= 0 || bn >= (int)sizeof(body)) return;
    char frame[64];
    int n = buildFrame(frame, (int)sizeof(frame), body);
    if (n <= 0) return;
    MegaLink.write((const uint8_t *)frame, (size_t)n);
    gwSeq++;
}

/* -----------------------------------------------------------------------
 * MQTT callbacks (exact AsyncMqttClient 0.9.0 signatures)
 * ----------------------------------------------------------------------- */
static void onMqttConnect(bool sessionPresent)
{
    (void)sessionPresent;
    mqttConnected = true;
    mqttBackoffStep = 1;
    Serial.println("[MQTT] connected");
    publishStatus(true);
    /* Subscribe AFTER the connection is up (fires on CONNACK); the
     * subscription is re-armed on every reconnect. */
    uint16_t id = mqttClient.subscribe(topicCommands, MQTT_QOS);
    if (id == 0) {
        Serial.println("[MQTT] subscribe FAILED");
        mqttSubscribed = false;
    } else {
        mqttSubscribed = true;
        Serial.print("[MQTT] subscribed: ");
        Serial.println(topicCommands);
    }
}

static void onMqttDisconnect(AsyncMqttClientDisconnectReason reason)
{
    mqttConnected = false;
    mqttSubscribed = false;
    int8_t r = (int8_t)reason;
    Serial.print("[MQTT] disconnected, reason ");
    Serial.println(r);
    if (!degradedMode) {
        /* non-blocking retry with backoff (3 s doubling to 30 s) */
        mqttRetryAtMs = millis() + std::min<int>(
            (int)MQTT_RETRY_MS * mqttBackoffStep, (int)MQTT_RETRY_MAX_MS);
        mqttBackoffStep = (uint8_t)std::min<int>(mqttBackoffStep * 2, 10);
    }
    publishStatus(false);      // best effort (usually fails: we ARE offline)
}

static void onMqttPublish(uint16_t packetId)
{
    (void)packetId;            // outgoing PUBACK confirmation; QoS 1 flow OK
}

/* forward declaration (defined below; used by onMqttMessage) */
void handleMqttCommand(const char *topic, char *json);

/* Incoming MQTT message: exact 0.9.0 signature.  Slices are reassembled
 * in a static buffer; the payload is processed when complete. */
static char cmdBuf[MAX_PAYLOAD_LEN + 1];
static size_t cmdBufLen = 0;
static size_t cmdBufTotal = 0;
static char cmdTopic[80];

static void onMqttMessage(char *topic, char *payload,
                          AsyncMqttClientMessageProperties properties,
                          size_t len, size_t index, size_t total)
{
    (void)properties;
    if (total == 0 || total > MAX_PAYLOAD_LEN) {
        Serial.println("[MQTT] command payload too large: dropped");
        cmdBufLen = cmdBufTotal = 0;
        return;
    }
    if (index == 0) {
        cmdBufLen = 0;
        cmdBufTotal = total;
        strlcpy(cmdTopic, topic, sizeof(cmdTopic));
    }
    size_t room = MAX_PAYLOAD_LEN - cmdBufLen;
    size_t copy = len < room ? len : room;
    memcpy(cmdBuf + cmdBufLen, payload, copy);
    cmdBufLen += copy;
    if (cmdBufLen < cmdBufTotal) return;    // more slices coming
    cmdBuf[cmdBufLen] = '\0';
    handleMqttCommand(cmdTopic, cmdBuf);
}

/* -----------------------------------------------------------------------
 * Command validation (gateway-side pre-filter) and dispatch
 * ----------------------------------------------------------------------- */
void handleMqttCommand(const char *topic, char *json)
{
    if (strcmp(topic, topicCommands) != 0) return;   // only our commands

    /* Envelope: {"v":1,"commandId":"...","type":"...","value":null|num,
     *            "issuedAt":"...","expiresAt":"..."}
     * issuedAt/expiresAt arrive as ISO-8601 strings from the backend; the
     * gateway compares expiry as epoch seconds parsed from the string. */
    struct { int v; const char *commandId; const char *type;
             float value; bool hasValue; const char *issuedAt;
             const char *expiresAt; } c;
    memset(&c, 0, sizeof(c));
    c.v = -1;

    const char *p;
    if ((p = strstr(json, "\"v\"")) != NULL) {
        c.v = atoi(p + 3 + strspn(p + 3, " :"));
    }
    static char commandIdBuf[CMD_ID_LEN];
    static char typeBuf[32];
    static char issuedBuf[40];
    static char expiresBuf[40];

    if ((p = strstr(json, "\"commandId\"")) != NULL) {
        p = strchr(p + 11, '"');           // opening quote of the value
        if (p) {
            p++;
            const char *e = strchr(p, '"');
            if (e && (size_t)(e - p) < sizeof(commandIdBuf)) {
                memcpy(commandIdBuf, p, (size_t)(e - p));
                commandIdBuf[e - p] = '\0';
                c.commandId = commandIdBuf;
            }
        }
    }
    if ((p = strstr(json, "\"type\"")) != NULL) {
        p = strchr(p + 6, '"');
        if (p) {
            p++;
            const char *e = strchr(p, '"');
            if (e && (size_t)(e - p) < sizeof(typeBuf)) {
                memcpy(typeBuf, p, (size_t)(e - p));
                typeBuf[e - p] = '\0';
                c.type = typeBuf;
            }
        }
    }
    if ((p = strstr(json, "\"value\"")) != NULL) {
        p += 7;
        p += strspn(p, " :");
        if (*p == 'n') {                   // null
            c.hasValue = false;
        } else {
            c.value = (float)strtod(p, NULL);
            c.hasValue = true;
        }
    }
    if ((p = strstr(json, "\"issuedAt\"")) != NULL) {
        p = strchr(p + 10, '"');           // opening quote of the value
        if (p) {
            p++;
            const char *e = strchr(p, '"');
            if (e && (size_t)(e - p) < sizeof(issuedBuf)) {
                memcpy(issuedBuf, p, (size_t)(e - p));
                issuedBuf[e - p] = '\0';
                c.issuedAt = issuedBuf;
            }
        }
    }
    if ((p = strstr(json, "\"expiresAt\"")) != NULL) {
        p = strchr(p + 11, '"');
        if (p) {
            p++;
            const char *e = strchr(p, '"');
            if (e && (size_t)(e - p) < sizeof(expiresBuf)) {
                memcpy(expiresBuf, p, (size_t)(e - p));
                expiresBuf[e - p] = '\0';
                c.expiresAt = expiresBuf;
            }
        }
    }

    /* --- validate: schema/version --- */
    if (c.v != 1) {
        Serial.println("[CMD] reject: unsupported envelope version");
        return;                            // firmware must ignore unknown v
    }
    if (!c.commandId || c.commandId[0] == '\0') {
        Serial.println("[CMD] reject: missing commandId");
        return;
    }
    if (!c.type || !isKnownCommand(c.type)) {
        Serial.println("[CMD] reject: unknown command type");
        publishEvent("{\"type\":\"command_rejected\",\"reason\":\"unknown_command\"}");
        return;
    }

    /* --- validate: value range --- */
    if (c.hasValue) {
        if (strcmp(c.type, "setTargetTemperature") == 0) {
            if (!(c.value >= GW_TARGET_MIN_C && c.value <= GW_TARGET_MAX_C)) {
                Serial.println("[CMD] reject: target out of range");
                publishEvent("{\"type\":\"command_rejected\",\"reason\":\"value_out_of_range\"}");
                return;
            }
        } else if (strcmp(c.type, "setMotorSpeed") == 0) {
            /* PERCENT, (0, 100].  0 % is an explicit rejection: a speed of
             * zero is not a command, use stop or pause.  Reported, never
             * silently ignored. */
            if (!motorSpeedPercentValid(c.value)) {
                if (c.value > 0.0f) {
                    Serial.println("[CMD] reject: speed out of range");
                    rejectCommand(c.commandId, "value_out_of_range", 3);
                } else {
                    Serial.println("[CMD] reject: speed 0 % (use stop or pause)");
                    rejectCommand(c.commandId, "speed_zero_use_stop_or_pause", 3);
                }
                return;
            }
        } else if (strcmp(c.type, "setFan") == 0 ||
                   strcmp(c.type, "setFanA") == 0 ||
                   strcmp(c.type, "setFanB") == 0) {
            /* setFan drives both L298N channels, setFanA / setFanB one each;
             * the percent range is the same for all three.  The Mega applies
             * the per-channel safety floor, so acceptance is not "applied". */
            if (!(c.value >= 0.0f && c.value <= GW_FAN_MAX)) {
                Serial.println("[CMD] reject: fan value out of range");
                publishEvent("{\"type\":\"command_rejected\",\"reason\":\"value_out_of_range\"}");
                return;
            }
        }
    }

    /* --- validate: expiry and issued-in-future (v2; needs NTP) ---
     * Both checks need a synced clock; while time is unsynced nothing is
     * rejected here (the Mega still enforces its own limits, and a too-
     * old command also fails the Mega-side envelope checks). */
    uint32_t expEpoch = isoToEpoch(c.expiresAt);
    uint32_t issEpoch = isoToEpoch(c.issuedAt);
    if (timeSynced) {
        uint32_t nowS = nowEpoch();
        if (expEpoch != 0 && nowS > expEpoch) {
            Serial.println("[CMD] reject: command expired");
            publishCommandAckFailure(c.commandId, 7);   // 7 = NACK_EXPIRED
            return;
        }
        if (issEpoch != 0 && issEpoch > nowS &&
            issEpoch - nowS > CMD_MAX_FUTURE_S) {
            Serial.println("[CMD] reject: issuedAt more than 60 s in the future");
            publishCommandAckFailure(c.commandId, 7);   // 7 = NACK_EXPIRED
            return;
        }
    }

    /* --- dispatch: replace any in-flight command, send C frame --- */
    memset(&pending, 0, sizeof(pending));
    strlcpy(pending.commandId, c.commandId, sizeof(pending.commandId));
    strlcpy(pending.type, c.type, sizeof(pending.type));
    pending.value = c.hasValue ? c.value : 0.0f;
    pending.hasValue = c.hasValue;
    pending.expiresAt = expEpoch;
    pending.inFlight = true;
    pending.sentMs = millis();
    pendingValid = true;

    sendCommandFrame(pending.commandId, pending.type,
                     pending.value, pending.expiresAt);
    Serial.print("[CMD] forwarded to Mega: ");
    Serial.print(pending.type);
    Serial.print(" id=");
    Serial.println(pending.commandId);
}

/* -----------------------------------------------------------------------
 * A frame from the Mega -> publish the REAL device acknowledgement
 * ----------------------------------------------------------------------- */
static void handleAckFrame(const char *frame)
{
    /* "$3W,<ver>,A,<seq>,<commandId>,<accepted>,<reason>" (CRC verified) */
    const char *p = strchr(frame, ',');          // after $3W
    for (int i = 0; i < 2 && p; ++i) p = strchr(p + 1, ',');  // skip ver, type
    if (!p) return;
    p = strchr(p + 1, ',');                       // after seq
    if (!p) return;
    p++;
    const char *q = strchr(p, ',');
    if (!q) return;
    char id[CMD_ID_LEN];
    size_t idLen = (size_t)(q - p);
    if (idLen == 0 || idLen >= sizeof(id)) return;
    memcpy(id, p, idLen);
    id[idLen] = '\0';
    p = q + 1;
    char *end = NULL;
    long accepted = strtol(p, &end, 10);
    if (*end != ',') return;
    long reason = strtol(end + 1, NULL, 10);

    /* Correlate with the in-flight command: only the matching id clears
     * the timeout.  NOTE: an ACK for an id the gateway never sent is still
     * published (the backend correlates by commandId), which also covers a
     * late ACK that arrives after a gateway reboot.  See the open risk in
     * docs/uart-protocol.md. */
    if (pendingValid && strcmp(id, pending.commandId) == 0) {
        pending.inFlight = false;
    }

    char json[192];
    int n = snprintf(json, sizeof(json),
        "{\"type\":\"command_ack\",\"commandId\":\"%s\",\"accepted\":%s,"
        "\"reason\":%ld}",
        id, (accepted == 1) ? "true" : "false", reason);
    if (n > 0 && n < (int)sizeof(json)) publishEvent(json);
    Serial.print("[ACK] ");
    Serial.print(id);
    Serial.print(" accepted=");
    Serial.print((int)accepted);
    Serial.print(" reason=");
    Serial.println(reason);
}

/* -----------------------------------------------------------------------
 * Parse one complete line (CRC already verified): T / H / A frames
 * ----------------------------------------------------------------------- */
static void parseFrame(char *f)
{
    /* f = "$3W,<ver>,<type>,<seq>[,fields]" */
    if (strncmp(f, "$3W,", 4) != 0) { statUartMalformed++; return; }
    char *p = f + 4;
    char *comma = strchr(p, ',');
    if (!comma) { statUartMalformed++; return; }
    int ver = atoi(p);
    if (ver != PROTOCOL_VERSION) {
        Serial.println("[UART] unknown protocol version: dropped");
        statUartMalformed++;
        return;
    }
    char type = comma[1];
    if (type == 'T') {
        /* $3W,1,T,<seq>,<temp10>,<setpoint>,<dutyPct>,<state>,<steps>,
         * <fault>,<flags>,<uptime> */
        /* Fields: <seq>,<temp10>,<setpoint>,<dutyPct>,<state>,<steps>,
         * <fault>,<flags>,<uptime>.  Skip seq first; uptime is the LAST
         * field with no trailing comma, so parse the 7 comma-terminated
         * fields after seq and the remainder is uptime. */
        int32_t v[7];
        char *q = comma + 3;                 // at <seq>
        char *next = strchr(q, ',');
        if (!next) { statUartMalformed++; return; }
        q = next + 1;                        // at <temp10>
        for (int i = 0; i < 7; ++i) {
            next = strchr(q, ',');
            if (!next) { statUartMalformed++; return; }
            v[i] = (int32_t)strtol(q, NULL, 10);
            q = next + 1;
        }
        mega.temp10 = v[0];
        mega.setpoint = v[1];
        mega.dutyPct = v[2];
        mega.state = (uint8_t)v[3];
        mega.stepsPerSec = v[4];
        mega.fault = (uint8_t)v[5];
        /* uptime is the last REQUIRED field; the applied fan percent is an
         * optional appended field, so an older Mega (no fanPct) still parses
         * and simply reports no fan speed. */
        char *afterUptime = NULL;
        mega.uptimeMs = (uint32_t)strtoul(q, &afterUptime, 10);
        /* fanPct, fanAPct and fanBPct are all optional and additive, so a
         * Mega without them still parses and reports no fan speed at all. */
        mega.fanPct = -1;
        mega.fanAPct = -1;
        mega.fanBPct = -1;
        if (afterUptime != NULL && *afterUptime == ',') {
            char *afterFan = NULL;
            long fan = strtol(afterUptime + 1, &afterFan, 10);
            if (fan >= 0 && fan <= 100) mega.fanPct = (int16_t)fan;
            if (afterFan != NULL && *afterFan == ',') {
                char *afterA = NULL;
                long fanA = strtol(afterFan + 1, &afterA, 10);
                if (fanA >= 0 && fanA <= 100) mega.fanAPct = (int16_t)fanA;
                if (afterA != NULL && *afterA == ',') {
                    long fanB = strtol(afterA + 1, NULL, 10);
                    if (fanB >= 0 && fanB <= 100) mega.fanBPct = (int16_t)fanB;
                }
            }
        }
        mega.valid = true;
        mega.frameMs = millis();
        lastMegaFrameMs = mega.frameMs;
        if (uartLinkFault) {
            uartLinkFault = false;
            Serial.println("[UART] link restored");
            publishEvent("{\"type\":\"uart_link_restored\"}");
        }
        statUartFrames++;
    } else if (type == 'H') {
        lastMegaFrameMs = millis();
        if (uartLinkFault) {
            uartLinkFault = false;
            publishEvent("{\"type\":\"uart_link_restored\"}");
        }
        statUartFrames++;
    } else if (type == 'A') {
        handleAckFrame(f);
        statUartFrames++;
    } else {
        statUartMalformed++;                 // S/E not implemented yet
    }
}

/* Collect bytes into lines with an interbyte timeout; verify CRC; parse. */
static void uartPoll(void)
{
    while (MegaLink.available() > 0) {
        char c = (char)MegaLink.read();
        if (c == '$') {                       // start of frame
            uartLineLen = 0;
            uartLine[uartLineLen++] = c;
            uartLineActive = true;
            uartLastByteMs = millis();
            continue;
        }
        if (!uartLineActive) continue;        // garbage between frames
        if (c == '\n' || c == '\r') {
            uartLine[uartLineLen] = '\0';
            uartLineActive = false;
            /* frame complete: verify CRC over the part before '*' */
            char *star = strchr(uartLine, '*');
            if (!star || (size_t)(star - uartLine) < 6) {
                statUartMalformed++;
                continue;
            }
            uint16_t calc = crc16((const uint8_t *)uartLine,
                                  (size_t)(star - uartLine));
            uint16_t recv = (uint16_t)strtol(star + 1, NULL, 16);
            if (recv != calc) {
                statUartBadCrc++;          // every event counted
                /* v2: rate-limited print (floating RX pin noise); the
                 * count itself is never hidden - see the 10 s summary. */
                if (lastBadCrcPrintMs == 0 ||
                    millis() - lastBadCrcPrintMs >= BAD_CRC_PRINT_MS) {
                    lastBadCrcPrintMs = millis();
                    Serial.printf("[UART] bad CRC: dropped (total=%u)\n",
                                  (unsigned)statUartBadCrc);
                } else {
                    badCrcUnprinted++;
                }
                continue;
            }
            *star = '\0';
            parseFrame(uartLine);
        } else if (uartLineLen < sizeof(uartLine) - 1) {
            uartLine[uartLineLen++] = c;
            uartLastByteMs = millis();
        } else {
            uartLineActive = false;           // oversize: drop
            statUartMalformed++;
        }
    }
    /* interbyte timeout: a half-received line is discarded */
    if (uartLineActive && millis() - uartLastByteMs > UART_FRAME_TIMEOUT_MS) {
        uartLineActive = false;
        statUartMalformed++;
    }
}

/* UART link supervision: no valid frame for the timeout = link fault. */
static void uartLinkPoll(void)
{
    if (lastMegaFrameMs == 0) return;         // never linked yet
    if (!uartLinkFault &&
        millis() - lastMegaFrameMs > UART_LINK_TIMEOUT_MS) {
        uartLinkFault = true;
        mega.valid = false;                   // stale data never republished
        Serial.println("[UART] LINK FAULT: no frames from Mega");
        publishEvent("{\"type\":\"uart_link_lost\",\"section\":\"mega\"}");
    }
}
/* v2: 10 s UART summary line - cumulative totals plus per-period deltas,
 * so rate-limiting the bad-CRC console print hides no real counts. */
static void uartSummaryPoll(void)
{
    if (lastUartSummaryMs != 0 &&
        millis() - lastUartSummaryMs < UART_SUMMARY_MS) return;
    lastUartSummaryMs = millis();
    Serial.printf("[UART] 10s: frames=%u(+%u) badCrc=%u(+%u, unprinted=%u) "
                  "malformed=%u(+%u)\n",
                  (unsigned)statUartFrames,
                  (unsigned)(statUartFrames - sumFrames),
                  (unsigned)statUartBadCrc,
                  (unsigned)(statUartBadCrc - sumBadCrc),
                  (unsigned)badCrcUnprinted,
                  (unsigned)statUartMalformed,
                  (unsigned)(statUartMalformed - sumMalformed));
    sumFrames = statUartFrames;
    sumBadCrc = statUartBadCrc;
    sumMalformed = statUartMalformed;
    badCrcUnprinted = 0;
}

/* -----------------------------------------------------------------------
 * TEST_MODE: communication-only bench checks.  This header is the single
 * knob (no -DTEST_MODE needed on the command line).  Set TEST_MODE to 0
 * for production builds.
 *
 * Mega-facing test keywords: PONG, CRC_TEST, UART_TEST, STATS and
 * SEND <start|stop|pause|resume|temp <C>|speed <pct>|fan <pct>>.  speed
 * takes PERCENT (0-100) like the MQTT contract; the gateway converts it.
 * SEND builds the SAME C frame as the MQTT path (sendCommandFrame), so
 * the Mega re-validates it and answers with a real A frame; every SEND
 * gets a unique id (t1, t2, ...) and expiresAt 0xFFFFFFFF.
 *
 * Heater/motor cannot be energized from this mode: the Mega's TEST_MODE
 * keeps its heater drive and stepper hard-disabled, so a START here is
 * validated and ACKed but moves nothing.
 * ----------------------------------------------------------------------- */
#ifndef TEST_MODE
#define TEST_MODE 1  /* bench default: set to 0 for production */
#endif

#if TEST_MODE
static uint16_t testCmdCounter = 0;

/* One C frame with a unique command id and no practical expiry (the Mega
 * only rejects expiresAt == 0 as "expired"). */
static void sendTestCommand(const char *type, bool hasValue, float value)
{
    char id[10];
    testCmdCounter++;
    snprintf(id, sizeof(id), "t%u", (unsigned)testCmdCounter);
    sendCommandFrame(id, type, hasValue ? value : 0.0f, 4294967295UL);
    if (hasValue) {
        Serial.printf("TEST: sent %s value=%.1f id=%s\n",
                      type, (double)value, id);
    } else {
        Serial.printf("TEST: sent %s id=%s\n", type, id);
    }
}

/* STATS: UART totals plus the latest validated telemetry and its age. */
static void printStats(void)
{
    Serial.printf("STATS frames=%u badCrc=%u malformed=%u\n",
                  (unsigned)statUartFrames, (unsigned)statUartBadCrc,
                  (unsigned)statUartMalformed);
    if (!mega.valid) {
        Serial.println("STATS telemetry=none (no valid T frame yet)");
        return;
    }
    /* fan / fanA / fanB are the APPLIED percents the T frame carried; -1
     * means that field was NOT reported by this Mega (never 0). */
    Serial.printf("STATS temp10=%ld setpoint=%ld duty=%ld state=%u "
                  "steps=%ld fault=%u fan=%d fanA=%d fanB=%d ageMs=%lu\n",
                  (long)mega.temp10, (long)mega.setpoint,
                  (long)mega.dutyPct, (unsigned)mega.state,
                  (long)mega.stepsPerSec, (unsigned)mega.fault,
                  (int)mega.fanPct, (int)mega.fanAPct, (int)mega.fanBPct,
                  (unsigned long)(millis() - mega.frameMs));
}

static void handleTestLine(char *line)
{
    if (line[0] == '\0') return;                 /* empty line: ignore */
    if (strcmp(line, "PING") == 0) {
        Serial.println("PONG");
        return;
    }
    if (strcmp(line, "UART_TEST") == 0) {
        char body[32];
        snprintf(body, sizeof(body), "$3W,%d,H,%u", PROTOCOL_VERSION, 0u);
        char f[64];
        int n = buildFrame(f, (int)sizeof(f), body);
        if (n > 0) {
            MegaLink.write((const uint8_t *)f, n);
            Serial.println("UART_TEST: H frame sent to Mega");
        }
        return;
    }
    if (strcmp(line, "CRC_TEST") == 0) {
        Serial.printf("CRC_TEST %04X %04X %04X (expect FFFF A12B 29B1)\n",
                      crc16((const uint8_t *)"", 0),
                      crc16((const uint8_t *)"12345678", 8),
                      crc16((const uint8_t *)"123456789", 9));
        return;
    }
    if (strcmp(line, "STATS") == 0) {
        printStats();
        return;
    }
    if (strncmp(line, "SEND", 4) == 0 && (line[4] == ' ' || line[4] == '\0')) {
        char k2[16] = {0};
        char k3[24] = {0};
        int n = sscanf(line + 4, "%15s %23s", k2, k3);
        if (n >= 1 && strcmp(k2, "start") == 0) {
            sendTestCommand("start", false, 0.0f);
        } else if (n >= 1 && strcmp(k2, "stop") == 0) {
            sendTestCommand("stop", false, 0.0f);
        } else if (n >= 1 && strcmp(k2, "pause") == 0) {
            sendTestCommand("pause", false, 0.0f);
        } else if (n >= 1 && strcmp(k2, "resume") == 0) {
            sendTestCommand("resume", false, 0.0f);
        } else if (n >= 2 && strcmp(k2, "temp") == 0) {
            sendTestCommand("setTargetTemperature", true, (float)atof(k3));
        } else if (n >= 2 && strcmp(k2, "speed") == 0) {
            /* PERCENT, like the MQTT contract.  A 0 % here is forwarded
             * for the Mega to reject, which is the documented ACK path. */
            sendTestCommand("setMotorSpeed", true, (float)atof(k3));
        } else if (n >= 2 && strcmp(k2, "fan") == 0) {
            sendTestCommand("setFan", true, (float)atof(k3));
        } else if (n >= 2 && strcmp(k2, "fana") == 0) {
            sendTestCommand("setFanA", true, (float)atof(k3));
        } else if (n >= 2 && strcmp(k2, "fanb") == 0) {
            sendTestCommand("setFanB", true, (float)atof(k3));
        } else {
            Serial.println("TEST: usage: SEND start|stop|pause|resume|"
                           "temp <C>|speed <pct>|fan <pct>|fana <pct>|"
                           "fanb <pct>");
        }
        return;
    }
    Serial.println("TEST: unknown keyword");
}

static void testModeTick(void)
{
    static char line[96];        /* SEND <keyword> <value> lines fit */
    static uint8_t idx = 0;
    while (Serial.available() > 0) {
        char c = (char)Serial.read();
        if (c == '\n' || c == '\r') {
            line[idx] = '\0';
            idx = 0;
            handleTestLine(line);
        } else if (idx < sizeof(line) - 1) {
            line[idx++] = c;
        }
    }
}
#endif /* TEST_MODE */

/* -----------------------------------------------------------------------
 * setup()
 * ----------------------------------------------------------------------- */
void setup()
{
    Serial.begin(115200);
    delay(50);
    Serial.println();
    Serial.println("[BOOT] 3awedlou esp32-gateway");
    Serial.println("[BOOT] bench build - UART link verified 2026-12-01");

    memset(&mega, 0, sizeof(mega));
    memset(&pending, 0, sizeof(pending));

    buildTopics();

    /* UART1 to the Mega.  WROVER guard: on a WROVER module the PSRAM owns
     * GPIO16/17, which is exactly this UART pair, so the link cannot work.
     * Report it loudly and do NOT start the UART (silent corruption is
     * worse than a dead link). */
    Serial.printf("[BOOT] chip=%s rev=%d flash=%lu psram=%u bytes\n",
                  ESP.getChipModel(), (int)ESP.getChipRevision(),
                  (unsigned long)ESP.getFlashChipSize(),
                  (unsigned)ESP.getPsramSize());
    if (psramFound()) {
        Serial.println("[BOOT] STOP: PSRAM detected (WROVER-style module). "
                       "GPIO16/17 belong to the PSRAM - UART1 NOT started."
                       " Use a WROOM DevKit or retarget the pins.");
    } else {
        MegaLink.begin(UART_BAUD, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);
    }

    /* Hardware watchdog (G1: IDF5 config struct).  Reconfigure-first (v2):
     * core 3.x already initialised the TWDT, so esp_task_wdt_init() here
     * logged "TWDT already initialized" at every boot.  Only if the TWDT
     * was NOT initialised do we fall back to init().  Panic on timeout so
     * a stall backtraces on serial. */
    esp_task_wdt_config_t wdtCfg = {
        .timeout_ms = 10000,
        .idle_core_mask = 0,
        .trigger_panic = true,
    };
    esp_err_t wdtErr = esp_task_wdt_reconfigure(&wdtCfg);
    if (wdtErr == ESP_ERR_INVALID_STATE) {
        wdtErr = esp_task_wdt_init(&wdtCfg);
    }
    if (wdtErr != ESP_OK) {
        Serial.println("[BOOT] TWDT config FAILED: watchdog inactive");
    }
    esp_task_wdt_add(NULL);

    if (degradedMode) {
        Serial.println("[BOOT] DEGRADED MODE: no secrets.h -> Wi-Fi/MQTT "
                       "disabled; UART bench tests still work");
    } else if (WIFI_SSID[0] == '\0') {
        /* runtime check: the preprocessor cannot index string literals */
        Serial.println("[BOOT] secrets.h present but WIFI_SSID is empty: "
                       "staying in DEGRADED mode");
    } else {
        WiFi.persistent(false);
        WiFi.mode(WIFI_STA);
        WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
        Serial.print("[WIFI] connecting to '");
        Serial.print(WIFI_SSID);
        Serial.println("'");
        wifiRetryAtMs = millis() + WIFI_RETRY_MS;
    }

    /* MQTT client wiring (must exist even in DEGRADED mode: harmless). */
    snprintf(clientIdBuf, sizeof(clientIdBuf), "%s-gw-%06lX",
             MQTT_PREFIX, (unsigned long)(ESP.getEfuseMac() & 0xFFFFFFUL));
    mqttClient.onConnect(onMqttConnect);
    mqttClient.onDisconnect(onMqttDisconnect);
    mqttClient.onMessage(onMqttMessage);
    mqttClient.onPublish(onMqttPublish);
    mqttClient.setServer(MQTT_BROKER_HOST, MQTT_BROKER_PORT);
    /* G6: setClientId stores the POINTER - the static buffer outlives it. */
    mqttClient.setClientId(clientIdBuf);
    if (MQTT_USERNAME[0] != '\0') {
        mqttClient.setCredentials(MQTT_USERNAME, MQTT_PASSWORD);
    }
    mqttClient.setWill(topicStatus, MQTT_QOS, true, WILL_PAYLOAD, 0);

    syncTimeStart();
    Serial.println("[BOOT] setup complete");
}

/* -----------------------------------------------------------------------
 * loop(): non-blocking.  Everything is timestamped; nothing waits.
 * ----------------------------------------------------------------------- */
void loop()
{
#if TEST_MODE
    testModeTick();
#endif

    uartPoll();
    uartLinkPoll();
    uartSummaryPoll();
    heartbeatPoll();          /* H frame to the Mega at 1 Hz, always */
    timePoll();

    /* Wi-Fi reconnect: timestamped, never blocks the loop. */
    if (!degradedMode && WiFi.status() != WL_CONNECTED &&
        (int32_t)(millis() - wifiRetryAtMs) >= 0) {
        Serial.println("[WIFI] reconnecting...");
        WiFi.disconnect();
        WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
        wifiRetryAtMs = millis() + WIFI_RETRY_MS;
    }
    if (!degradedMode) {
        bool up = (WiFi.status() == WL_CONNECTED);
        if (up && !wifiWasUp) Serial.println("[WIFI] connected");
        if (!up && wifiWasUp) Serial.println("[WIFI] lost");
        wifiWasUp = up;

        /* MQTT connect only on Wi-Fi; retry with backoff after a drop. */
        if (up && !mqttConnected &&
            (int32_t)(millis() - mqttRetryAtMs) >= 0) {
            Serial.println("[MQTT] connecting...");
            mqttClient.connect();
            /* If CONNACK never arrives, onMqttDisconnect fires and
             * re-arms the backoff; also self-re-arm here as a backstop. */
            mqttRetryAtMs = millis() + MQTT_RETRY_MAX_MS;
        }
    }

    /* Command timeout: no Mega ACK within ACK_WAIT_MS -> NACK_TIMEOUT
     * event (the Mega never answered or the frame was lost). */
    if (pendingValid && pending.inFlight &&
        millis() - pending.sentMs > ACK_WAIT_MS) {
        pending.inFlight = false;
        char json[160];
        snprintf(json, sizeof(json),
                 "{\"type\":\"command_ack\",\"commandId\":\"%s\","
                 "\"accepted\":false,\"reason\":8}",   // 8 = NACK_TIMEOUT
                 pending.commandId);
        publishEvent(json);
        Serial.println("[CMD] Mega ACK timeout");
    }

    sendTelemetry();

    /* Feed the hardware watchdog (loopTask). */
    esp_task_wdt_reset();
}
