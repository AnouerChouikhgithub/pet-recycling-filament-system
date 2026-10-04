/*
 * secrets.example.h - EXAMPLE ONLY. Never commit real credentials.
 *
 * This file is UNTESTED on hardware.
 *
 * Copy to secrets.h (git-ignored) and fill in:
 *   - the ESP32 Wi-Fi SSID and password
 *   - the Wi-Fi station password
 *   - any MQTT broker username/password
 *
 * The GitHub repo keeps this file as a tracked placeholder with NO
 * secrets.  The git-ignored secrets.h is the only file that may hold
 * real values.  Never echo credentials to serial output.
 */

#pragma once

// Wi-Fi
#define WIFI_SSID             ""
#define WIFI_PASSWORD         ""

// MQTT broker (use the local dev broker: 127.0.0.1:1883 plaintext)
#define MQTT_BROKER_HOST      "127.0.0.1"
#define MQTT_BROKER_PORT      1883
#define MQTT_USERNAME         ""   // device username = Machine.identifier
#define MQTT_PASSWORD         ""

// Machine identity
#define MACHINE_IDENTIFIER    ""
