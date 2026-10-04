/*
 * config.h - ESP32 gateway configuration.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * UART2: GPIO16 (RX) = the Mega's Serial1 TX1 (pin 18); GPIO17 (TX) = the
 * Mega's Serial1 RX1 (pin 19).  Wired exactly as the documented bench link.
 *
 * DO NOT use GPIOs 6-11 (strapping / flash cache) or GPIOs 0, 2, 12, 15.
 * GPIO0: boot strap select.  GPIO2: pull-up, must not conflict with flash.
 * GPIO12: internal pull-down.  GPIO15: boot strap select.
 *
 * Wi-Fi / MQTT settings are read from secrets.h (git-ignored).
 * MQTT_PREFIX is "3awedlou" (contract default).  The machine identifier is
 * supplied at runtime (see main.cpp) and must equal the MQTT username.
 *
 * Telemetry period: default 2 s.  The backend accepts at most 2 msg/s per
 * machine (rolling second), so publish never faster than every 1 s.
 *
 * TLS: plaintext 1883 is for LOCAL broker tests only (dev broker binds
 * 127.0.0.1:1883).  A LAN test needs the PC's LAN IP + firewall rule and
 * must never be exposed to the internet.  MQTT_TLS=1 requires a CA
 * certificate; see docs/uart-protocol.md for handling.
 *
 * Hardware watchdog (esp_task_wdt) on the main task.  The ESP32 never
 * switches machine outputs - it only relays validated requests.
 */

#pragma once

#define STRINGIFY(x) x
#define MQTT_PREFIX           "3awedlou"
#define MQTT_DEFAULT_MACHINE  "3awedlou-" STRINGIFY(DEFAULT_MACHINE_ID)
#define DEFAULT_MACHINE_ID    1

// UART
#define UART_RX_PIN           16  // GPIO16 = TX1 pin 18 (Mega Serial1 TX)
#define UART_TX_PIN           17  // GPIO17 = RX1 pin 19 (Mega Serial1 RX)
#define UART_BAUD             115200
#define UART_RING_SIZE        128

// Command frame limits (max commandId len + envelope)
#define CMD_ID_LEN            64
#define MAX_PAYLOAD_LEN       128

// MQTT
#define MQTT_HOST_DEFAULT     "127.0.0.1"
#define MQTT_PORT_DEFAULT     1883
#define MQTT_QOS              1
#define MQTT_PREFIX_DEFAULT   "3awedlou"
#define MQTT_COMMAND_TTL_S    30
#define MQTT_LINK_TIMEOUT_S   5
#define TELEMETRY_PERIOD_S    2

// TLS (dev is plaintext loopback only; never expose 1883 to internet)
#define MQTT_TLS              0   // set 1 + CA path for a real broker
#define MQTT_CA_PATH          ""  // e.g. "/certs/ca.pem" (only if TLS=1)

// Last Will: {"online":false} retained on the status topic on disconnect.
#define WILL_PAYLOAD          "{\"online\":false}"

// Secrets file (git-ignored) - NOT tracked.
#include "secrets.h"  // git-ignored; real credentials
