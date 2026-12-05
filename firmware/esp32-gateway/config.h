/*
 * config.h - ESP32 gateway configuration.
 *
 * THIS FIRMWARE TALKS TO A CONTROLLER THAT DRIVES A HEATER NEAR 245 C.
 * UART link verified on hardware 2026-12-01 (TEST_MODE 1, heater and
 * stepper power disconnected).  MQTT/backend paths are still untested.
 *
 * UART1: GPIO16 (RX) = the Mega's Serial1 TX1 (pin 18) through a 1k/2k
 * resistor divider (5 V -> 3.3 V); GPIO17 (TX) = the Mega's Serial1 RX1
 * (pin 19) through a 330 ohm series resistor.  GND is shared (and ONLY
 * GND: never tie the Mega 5 V rail to the ESP32 while both are on USB).
 * The code follows the wiring that is actually built on the bench.
 *
 * GPIO16/17 are the classic DevKit UART2 pair.  On a WROVER module the
 * PSRAM owns GPIO16/17, so a WROVER cannot use this wiring: the gateway
 * checks psramFound() at boot and refuses to start UART1 if PSRAM is
 * present.
 *
 * DO NOT use GPIOs 6-11 (strapping / flash cache) or GPIOs 0, 2, 12, 15.
 * GPIO0: boot strap select.  GPIO2: pull-up, must not conflict with flash.
 * GPIO12: internal pull-down.  GPIO15: boot strap select.
 *
 * Credentials (finding G7 fixed): include secrets.h when it exists,
 * otherwise include secrets.example.h and run in a clearly-logged
 * DEGRADED mode (no Wi-Fi/MQTT).  Only ONE of the two files is ever
 * included, so example values can never override real ones.  All values
 * are validated at compile time in esp32-gateway.ino.
 *
 * Telemetry period: default 2 s.  The backend accepts at most 2 msg/s per
 * machine (rolling second), so publish never faster than every 1 s.
 *
 * TLS: plaintext 1883 is for LOCAL broker tests only (dev broker binds
 * 127.0.0.1:1883).  A LAN test needs the PC's LAN IP + firewall rule and
 * must never be exposed to the internet.  MQTT_TLS=1 requires a CA
 * certificate (not implemented in this build; see docs/BUILD-AND-TEST.md).
 *
 * Hardware watchdog (esp_task_wdt) on the main task.  The ESP32 never
 * switches machine outputs - it only relays validated requests.
 */

#pragma once

/* --- identity / topics -----------------------------------------------------
 * MQTT_PREFIX must match the backend MqttTopicBuilder default ("3awedlou")
 * and docker/mosquitto/acl.  MACHINE_IDENTIFIER comes from secrets.h and
 * must equal the MQTT username (broker ACL pattern %u). */
#define MQTT_PREFIX           "3awedlou"

// UART
#define UART_RX_PIN           16  // GPIO16 <- Mega TX1 pin 18 (1k/2k divider)
#define UART_TX_PIN           17  // GPIO17 -> Mega RX1 pin 19 (330 ohm series)
#define UART_BAUD             115200
#define UART_RING_SIZE        128   // single definition (G8 fixed)

// Command frame limits (max commandId len + envelope)
#define CMD_ID_LEN            64    // must match Mega PROTOCOL_COMMAND_ID_MAX+1
#define MAX_PAYLOAD_LEN       512   // MQTT command payload cap (<= backend 4096)

// UART protocol (mirror of firmware/mega-controller/config.h - keep in sync)
#define PROTOCOL_VERSION      1
#define MAX_FRAME_BYTES       96
#define CRC16_INIT            0xFFFF   // CRC-16/CCITT-FALSE (poly 0x1021)
#define UART_FRAME_TIMEOUT_MS 2        // interbyte gap that ends a line
#define UART_LINK_TIMEOUT_MS  6000UL   // no Mega frame for this long = link fault

// MQTT
#define MQTT_PORT_DEFAULT     1883
#define MQTT_QOS              1
#define MQTT_COMMAND_TTL_S    30
#define TELEMETRY_PERIOD_MS   2000UL   // <= backend 2 msg/s budget
#define WIFI_RETRY_MS         4000UL   // non-blocking Wi-Fi re-try cadence
#define MQTT_RETRY_MS         3000UL   // non-blocking MQTT re-try cadence
#define MQTT_RETRY_MAX_MS     30000UL  // backoff ceiling
#define ACK_WAIT_MS           2000UL   // Mega ACK timeout

// TLS (dev is plaintext loopback only; never expose 1883 to internet)
#define MQTT_TLS              0   // set 1 + CA cert for a real broker (TODO)

// Last Will: {"online":false} retained on the status topic on disconnect.
#define WILL_PAYLOAD          "{\"online\":false}"

/* --- credentials: exactly one of the two files is included ----------------- */
#if __has_include("secrets.h")
#include "secrets.h"          // git-ignored; real credentials
#define SECRETS_REAL 1
#else
#include "secrets.example.h"  // template fallback -> DEGRADED mode
#define SECRETS_REAL 0
#endif

/* --- broker host override (LAN benches, build flag only) -------------------
 * Point the gateway at the bench PC without editing secrets.h:
 *
 *   arduino-cli compile --fqbn esp32:esp32:esp32 \
 *     --build-property "compiler.cpp.extra_flags=-DMQTT_BROKER_HOST_Q=192.168.1.109" \
 *     firmware/esp32-gateway
 *
 * The quad is stringized, so no quote escaping is needed on any shell.
 * ONLY the host can be overridden here: SSID, password, MQTT user/password
 * and MACHINE_IDENTIFIER always come from secrets.h.  The override is a
 * compile-time flag, so the value can never leak into a committed file.
 * ------------------------------------------------------------------------- */
#ifdef MQTT_BROKER_HOST_Q
#define MQTT_STRINGIFY_(x) #x
#define MQTT_STRINGIFY(x)  MQTT_STRINGIFY_(x)
#undef MQTT_BROKER_HOST
#define MQTT_BROKER_HOST MQTT_STRINGIFY(MQTT_BROKER_HOST_Q)
#endif
