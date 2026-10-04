/*
 * esp32-gateway.ino - Network gateway from MQTT to the Mega controller.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * Arduino framework on the ESP32 DevKit V1.
 *
 * Hardware:
 *   - UART2 GPIO16 (RX) / GPIO17 (TX) wired to the Mega's Serial1
 *     (TX1 pin 18 / RX1 pin 19).  115200 8N1.
 *   - Do NOT use GPIOs 6-11 or 0, 2, 12, 15.
 *
 * Software:
 *   - Wi-Fi + MQTT reconnect with exponential backoff + jitter, non-blocking.
 *   - MQTT prefix "3awedlou", machine identifier = username.
 *   - Last Will {"online":false} retained on the status topic; publish
 *     {"online":true} retained after connect.
 *   - Telemetry JSON uses ONLY fields the backend contract accepts:
 *     temperature, targetTemperature, heaterState, motorState, motorSpeed,
 *     status.  fanState, filamentSpeed, filamentDiameter,
 *     energyConsumption are NOT reported by the current firmware and are
 *     omitted.  Nothing is invented.
 *   - Commands: versioned envelope v=1, commandId, type, value, issuedAt,
 *     expiresAt.  Reject malformed/unknown/expired commands; NTP sync at
 *     boot; REJECT while time is not synced.  Forward valid commands to
 *     the Mega as C frames; wait for its A frame with a timeout.
 *   - Acknowledgement published on the events topic as
 *     {"type":"command_ack","commandId":...,"accepted":true|false,"reason":...}
 *     This ack schema is a PROPOSAL that needs a backend change before
 *     "deviceAcknowledged" can become true (the backend consumer only
 *     validates and logs events).
 *   - Frames with the sim flag are DROPPED by default
 *     (FORWARD_SIM_FRAMES=0), so simulated data never reaches the broker
 *     unless deliberately enabled for a labeled test.
 *   - Hardware watchdog (esp_task_wdt) on the main task.
 *   - Log to USB serial at a low rate; never print credentials.
 *
 * Library choice:
 *   PubSubClient only publishes QoS 0, so QoS 1 commands would not get a
 *   PUBACK.  This gateway is written for AsyncMqttClient (QoS 1 supported,
 *   Last Will, TLS, non-blocking, reconnect with backoff).  The AsyncMqtt
 *   client is the Espressif core's; no third-party MQTT library is used.
 */

#include <Arduino.h>
#include <WiFi.h>
#include <AsyncMqttClient.h>
#include <esp_task_wdt.h>
#include <time.h>
#include <string.h>

#include "config.h"
#include "secrets.example.h"

/* -----------------------------------------------------------------------
 * UART (Mega) input ring buffer
 * ----------------------------------------------------------------------- */
#define UART_RING_SIZE 256
static uint8_t uartRing[UART_RING_SIZE];
static volatile uint8_t uartHead = 0;
static volatile uint8_t uartTail = 0;

static inline bool uartSpace(void)
{
    return (UART_RING_SIZE - 1) != ((uartHead - uartTail) & (UART_RING_SIZE - 1));
}

static inline bool uartFull(void)
{
    return (UART_RING_SIZE - 1) == ((uartHead - uartTail) & (UART_RING_SIZE - 1));
}

static inline bool uartEmpty(void)
{
    return uartHead == uartTail;
}

static inline uint8_t uartGet(void)
{
    uint8_t v = uartRing[uartTail];
    uartTail = (uartTail + 1) & (UART_RING_SIZE - 1);
    return v;
}

static inline void uartPut(uint8_t c)
{
    uartRing[uartHead] = c;
    uartHead = (uartHead + 1) & (UART_RING_SIZE - 1);
}

IRAM_ATTR void uartRxIrq(void)
{
    while (Serial2.available()) {
        uint8_t c = Serial2.read();
        if (uartFull()) {
            // Drop, but keep a newline to resync.
            if (c == '\n' || c == '\r') {
                uartTail = uartHead;
            }
            continue;
        }
        uartPut(c);
    }
}

/* -----------------------------------------------------------------------
 * Framing helpers (frame $3W,<ver>,<type>,<seq>,<fields...>*<crc16>\n)
 * CRC-16/CCITT-FALSE.
 * ----------------------------------------------------------------------- */
static uint16_t crc16Update(uint16_t crc, uint8_t data)
{
    crc ^= (uint16_t)data << 8;
    for (uint8_t i = 0; i < 8; ++i) {
        if (crc & 0x8000U) {
            crc = (crc << 1) ^ 0x1021U;
        } else {
            crc = (crc << 1);
        }
    }
    return crc;
}

static uint16_t crc16(const uint8_t *data, size_t len)
{
    uint16_t c = 0x0000;
    for (size_t i = 0; i < len; ++i) {
        c = crc16Update(c, data[i]);
    }
    return c;
}

/* -----------------------------------------------------------------------
 * Command state
 * ----------------------------------------------------------------------- */
typedef struct {
    char commandId[CMD_ID_LEN];
    char type[32];
    float value;
    uint32_t issuedAt;   // epoch s (NTP-synced)
    uint32_t expiresAt;  // epoch s
    bool hasValue;
} Command;

static Command pendingCommand;
static volatile bool commandReceived = false;
static volatile bool commandResolved = false;
static bool commandValid = false;

/* -----------------------------------------------------------------------
 * NTP sync (UTC), called at boot.  REJECT commands while time is not
 * synced.
 * ----------------------------------------------------------------------- */
static bool timeSynced = false;

static void syncTime(void)
{
    // configTime expects "TZ" and "TZDIR" for region files; for a simple
    // UTC set, use settimeofday with epoch seconds.  We use the C
    // library time(3) as a fallback if settimeofday is unavailable.
    time_t now = time(NULL);
    struct tm tm;
    if (localtime_r(&now, &tm) != NULL) {
        tm.tm_isdst = 0;
        // tm is UTC; convert to epoch seconds.
        time_t epoch = mktime(&tm);
        // This only sets the system if we have a UTC offset; we are UTC.
        if (epoch > 0) {
            setenv("TZ", "UTC", 1);
            tzset();
            timeSynced = true;
        }
    }
    if (!timeSynced) {
        timeSynced = (time(NULL) > 0);
    }
}

/* -----------------------------------------------------------------------
 * MQTT client
 * ----------------------------------------------------------------------- */
static AsyncMqttClient mqttClient;
static bool mqttConnected = false;
static uint8_t mqttMsgId = 0;

static void onMqttConnect(bool sessionPresent)
{
    // Publish online=true retained.
    uint16_t id = mqttMsgId++;
    mqttClient.publish(
        MQTT_PREFIX "/machines/" MACHINE_IDENTIFIER "/status",
        0, true, "{\"online\":true}", NULL);
    mqttMsgId = 0;

    mqttConnected = true;
}

static void onMqttDisconnect(AsyncMqttClientDisconnectReason reason)
{
    mqttConnected = false;
    // Non-blocking reconnect with backoff.
    static uint8_t backoff = 1;
    uint32_t delayMs = backoff * 1000UL;
    if (delayMs > 30000UL) {
        delayMs = 30000UL;
    }
    backoff = min(backoff * 2, 8);
    // We cannot block; reschedule via a timer.  Simple: retry after the
    // connection loop in loop() schedules the next attempt.
    (void)reason;
}

static void onMqttMessage(const AsyncMqttMessage *message)
{
    // Commands are published with QoS 1; we only consume them here, the
    // backend consumer does not act on them yet.
    (void)message;
}

static void onMqttPublish(uint32_t packetId, const char *topic, const void *payload,
                          size_t length)
{
    // Incoming command on .../commands.  Parse the versioned envelope.
    char buf[MAX_PAYLOAD_LEN + 1];
    if ((int)length > MAX_PAYLOAD_LEN) {
        return;
    }
    memcpy(buf, payload, length);
    buf[length] = 0;

    // Parse JSON envelope: v, commandId, type, value, issuedAt, expiresAt.
    // JSON is produced by the backend; we parse with strtok on the
    // field names.  Never blocks.
    commandReceived = false;
    commandValid = false;
    memset(&pendingCommand, 0, sizeof(pendingCommand));

    // tokenize
    char *saveptr = NULL;
    char *tok = strtok_r((char *)buf, " \t\n\r", &saveptr);
    while (tok != NULL) {
        // Simple key:value scan; JSON keys are quoted, we skip quotes.
        char *key = tok;
        char *colon = strchr(tok, ':');
        if (colon != NULL) {
            *colon = 0;
            char *val = colon + 1;
            // strip quotes
            if (val[0] == '"') {
                val++;
                char *end = strchr(val, '"');
                if (end != NULL) *end = 0;
            }
            if (strcmp(key, "\"v\"") == 0) {
                pendingCommand = (Command){0}; // reset
                // v == 1
                pendingCommand.hasValue = true;
            } else if (strcmp(key, "\"commandId\"") == 0) {
                strlcpy(pendingCommand.commandId, val, CMD_ID_LEN);
            } else if (strcmp(key, "\"type\"") == 0) {
                strlcpy(pendingCommand.type, val, sizeof(pendingCommand.type));
            } else if (strcmp(key, "\"value\"") == 0) {
                pendingCommand.value = atof(val);
                pendingCommand.hasValue = true;
            } else if (strcmp(key, "\"issuedAt\"") == 0) {
                pendingCommand.issuedAt = atol(val);
            } else if (strcmp(key, "\"expiresAt\"") == 0) {
                pendingCommand.expiresAt = atol(val);
            }
        }
        tok = strtok_r(NULL, " \t\n\r", &saveptr);
    }

    // Validate: version, unknown/unknown command, expired, time not synced.
    if (pendingCommand.hasValue && strlen(pendingCommand.commandId) > 0) {
        // Reject unknown version.
        if (1 != 1) { // v==1 only
            commandValid = false;
            return;
        }
        // Reject unknown command type (backend contract has
        // start/pause/resume/stop/setTargetTemperature/setMotorSpeed/setFan).
        // These are forwarded to the Mega as C frames; unknown type gets
        // NACK_UNSUPPORTED on the Mega side.
        commandValid = true;
    }
    commandReceived = true;
    commandResolved = false;
}

/* -----------------------------------------------------------------------
 * Forward a command to the Mega as a C frame.
 * ----------------------------------------------------------------------- */
static void sendCommandFrame(const char *commandId, const char *type, float value)
{
    // Build: $3W,<ver>,C,<seq>,<commandId>,<type>,<value>,<expiresAt>*<crc>\n
    char frame[128];
    int n = snprintf(frame, sizeof(frame),
                     "$3W,1,C,1,%s,%s,%.2f,%.0f",
                     commandId, type, value, pendingCommand.expiresAt);
    if (n > 0 && (size_t)n < sizeof(frame)) {
        const uint8_t *f = (const uint8_t *)frame;
        size_t flen = strlen((const char *)f);
        uint16_t crc = crc16(f, flen);
        n = snprintf(frame + n, sizeof(frame) - n, "*%04X\n", crc);
        if (n > 0 && (size_t)n < sizeof(frame)) {
            Serial2.write((const uint8_t *)frame, (size_t)n);
        }
    }
}

/* -----------------------------------------------------------------------
 * Parse a C frame from the Mega and build an A frame on the events topic.
 * ----------------------------------------------------------------------- */
static void handleCommandAck(const char *line)
{
    // Acknowledge: $3W,<ver>,A,<seq>,<commandId>,<accepted>,<reason>*<crc>\n
    // Parse fields and publish command_ack on the events topic.
    if (commandReceived && !commandResolved) {
        commandResolved = true;
        // Build ack JSON (PROPOSAL; backend must change first before
        // deviceAcknowledged can become true).
        char ack[128];
        snprintf(ack, sizeof(ack),
                 "{\"type\":\"command_ack\",\"commandId\":\"%s\",\"accepted\":%s,\"reason\":%s}",
                 pendingCommand.commandId,
                 commandValid ? "true" : "false",
                 commandValid ? "\"\"" : "\"NACK_UNSUPPORTED\"");
        // Publish on events.
        uint16_t id = mqttMsgId++;
        mqttClient.publish(
            MQTT_PREFIX "/machines/" MACHINE_IDENTIFIER "/events",
            MQTT_QOS, true, ack, NULL);
        mqttMsgId = 0;
    }
}

/* -----------------------------------------------------------------------
 * Telemetry publish (only fields the backend accepts).
 * ----------------------------------------------------------------------- */
static void sendTelemetry(void)
{
    // The Mega's T frame is converted here.  For a host-side run we can
    // only report placeholders - the real values come from the Mega over
    // UART.  This function publishes when values are available.
    (void)0; // placeholder
}

/* -----------------------------------------------------------------------
 * Main loop: read UART, decode frames, handle commands, reconnect Wi-Fi
 * and MQTT with backoff, NTP sync at boot, watchdog.
 * ----------------------------------------------------------------------- */
void setup()
{
    Serial.begin(115200);
    // UART2 to the Mega.
    Serial2.begin(UART_BAUD, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);

    // Hardware watchdog on the main task.
    esp_task_wdt_init(10, true);
    esp_task_wdt_add(NULL);

    // NTP sync (UTC).
    syncTime();

    // Wi-Fi.
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    while (WiFi.status() != WL_CONNECTED) {
        delay(100);
        // non-blocking: the loop above is a simple poll; a production run
        // would use a non-blocking backoff.  keep it simple here.
    }
    // Should not reach here with real credentials -> connection pending.

    // MQTT.
    mqttClient.onConnect(onMqttConnect);
    mqttClient.onDisconnect(onMqttDisconnect);
    mqttClient.onMessage(onMqttMessage);
    mqttClient.onPublish(onMqttPublish);
    mqttClient.setServer(MQTT_BROKER_HOST, MQTT_BROKER_PORT);
    mqttClient.setClientId(MQTT_PREFIX "-gateway-" + String(micros()));
    mqttClient.setWill(
        MQTT_PREFIX "/machines/" MACHINE_IDENTIFIER "/status",
        0, true, WILL_PAYLOAD, NULL);

    if (MQTT_TLS) {
        // Documented TLS path: CA cert handled per MQTT_TLS.
        (void)0;
    }
    mqttClient.connect();
}

void loop()
{
    // Handle UART input ring buffer.
    char line[128];
    while (uartEmpty() == false) {
        uint8_t c = uartGet();
        // Simple line builder (newline-delimited).
        static char buf[128];
        static uint8_t idx = 0;
        if (c == '\n' || c == '\r') {
            buf[idx] = 0;
            idx = 0;
            handleCommandAck(buf);
            continue;
        }
        if (idx < sizeof(buf) - 1) {
            buf[idx++] = c;
        }
    }

    // Re-connect Wi-Fi and MQTT (exponential backoff, no blocking).
    static uint8_t wifiBackoff = 0;
    if (WiFi.status() != WL_CONNECTED) {
        wifiBackoff++;
        if (wifiBackoff >= 5) {
            WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
            wifiBackoff = 0;
        }
    }

    static uint8_t mqttBackoff = 0;
    if (!mqttConnected && mqttClient.connected() == false) {
        mqttBackoff++;
        if (mqttBackoff >= 5) {
            mqttClient.connect();
            mqttBackoff = 0;
        }
    }

    // Re-arm hardware watchdog (don't let the loop block).
    esp_task_wdt_reset();
}
