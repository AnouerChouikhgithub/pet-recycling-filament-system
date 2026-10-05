/*
 * secrets.example.h - TEMPLATE ONLY. Never put real credentials here and
 * never commit secrets.h (it is git-ignored).
 *
 * UNTESTED on hardware.
 *
 * Setup (Windows):
 *   copy firmware\esp32-gateway\secrets.example.h firmware\esp32-gateway\secrets.h
 * ...then fill in the values in secrets.h.
 *
 * Include order (finding G7 fixed): config.h includes secrets.h when it
 * exists; otherwise it includes THIS file as a fallback and the sketch
 * runs in a clearly-logged DEGRADED mode (no Wi-Fi/MQTT).  The example
 * values can never override real credentials because only ONE of the two
 * files is ever included.
 *
 * Never echo credentials to serial output.
 */

#pragma once

// Wi-Fi
#define WIFI_SSID             ""
#define WIFI_PASSWORD         ""

// MQTT broker (dev: local Mosquitto, plaintext 1883, loopback only)
#define MQTT_BROKER_HOST      "127.0.0.1"
#define MQTT_BROKER_PORT      1883
#define MQTT_USERNAME         ""   // device username = Machine.identifier
#define MQTT_PASSWORD         ""

// Machine identity (must equal the MQTT username; e.g. "3awedlou-001")
#define MACHINE_IDENTIFIER    ""
