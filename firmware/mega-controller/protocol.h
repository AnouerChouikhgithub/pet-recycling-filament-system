/* protocol.h - UART protocol API.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * Serial1 (Mega) <-> UART2 (ESP32, GPIO16 RX / GPIO17 TX), 115200 8N1.
 *
 * Frame:  $3W,<ver>,<type>,<seq>,<fields...>*<CRC16-hex>\n
 *   - CRC-16/CCITT-FALSE over the bytes between '$' and '*'.
 *   - Max frame 96 bytes.
 *   - Types on the Mega->ESP32 direction:
 *       T = telemetry, H = heartbeat (1 Hz, both directions).
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PROTOCOL_VERSION 1
#define MAX_FRAME_BYTES  96

int protocolBuildTelemetry(char *buf, int maxLen, uint8_t seq,
                           int32_t temp10, int32_t setpoint, int32_t duty,
                           int32_t state, float stepsPerSec,
                           uint8_t activeFault, uint8_t flags,
                           uint32_t uptimeMs);

int protocolBuildHeartbeat(char *buf, int maxLen, uint8_t seq);

#ifdef __cplusplus
}
#endif
