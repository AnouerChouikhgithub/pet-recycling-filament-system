/* protocol.h - UART protocol API.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C.  The UART framing in this
 * API is verified on hardware (2026-12-01, TEST_MODE 1, no actuator
 * power).  Heater, PID, safety and actuator paths remain unverified.
 *
 * Serial1 (Mega, RX1 pin 19 / TX1 pin 18) <-> UART1 (ESP32, GPIO16 RX /
 * GPIO17 TX), 115200 8N1, no flow control.  Mega TX1 -> 1k/2k divider ->
 * ESP32 GPIO16; ESP32 GPIO17 -> 330 ohm -> Mega RX1; GND shared only.
 *
 * Frame:  $3W,<ver>,<type>,<seq>,<fields...>*<CRC16-hex>\r\n
 *
 *   - CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, xor-out 0) over ALL
 *     bytes from '$' (INCLUSIVE) up to but not including '*'.  The '$' is
 *     inside the CRC scope on both sides.
 *   - Max frame MAX_FRAME_BYTES (96) bytes including terminator.
 *   - seq: one per-direction counter (Mega counts only frames it sends;
 *     the ESP32 mirrors its own counter on C frames).
 *   - Types Mega->ESP32: T (telemetry, 1 Hz), H (heartbeat, 1 Hz),
 *     A (command ACK).  Types ESP32->Mega: C (command), H (heartbeat).
 *
 * Receive path: the Mega polls Serial1 (the standard Arduino core RX ISR
 * + 64-byte FIFO is the receive mechanism; no custom vector is used) and
 * byte-wise scans for '$'...'\\n' lines, enforcing MAX_FRAME_BYTES.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PROTOCOL_VERSION 1
#define MAX_FRAME_BYTES  96

/* --- builders (Mega -> ESP32) ------------------------------------------- */

/* "$3W,<ver>,T,<seq>,<temp10>,<setpoint>,<dutyPct>,<state>,<steps>,<fault>,<flags>,<uptime>,<fanPct>,<fanAPct>,<fanBPct>*<CRC>\r\n" */
/* The T frame carries three appended fields after uptimeMs, all APPLIED
 * percents (0..100, after the per-channel floor in fan.cpp): fanPct = the
 * higher of the two (max), then fanAPct and fanBPct.  They are additive and
 * the version stays 1: an older gateway stops parsing after uptimeMs and an
 * older Mega omits them (a missing value is "not reported", never 0 %). */
int protocolBuildTelemetry(char *buf, int maxLen, uint8_t seq,
                           int32_t temp10, int32_t setpoint, int32_t duty,
                           int32_t state, float stepsPerSec,
                           uint8_t activeFault, uint8_t flags,
                           uint32_t uptimeMs, int32_t fanPct, int32_t fanAPct,
                           int32_t fanBPct);

/* "$3W,<ver>,H,<seq>*<CRC>\r\n" */
int protocolBuildHeartbeat(char *buf, int maxLen, uint8_t seq);

/* "$3W,<ver>,A,<seq>,<commandId>,<accepted 0|1>,<reason>*<CRC>\r\n" */
int protocolBuildAck(char *buf, int maxLen, uint8_t seq,
                     const char *commandId, uint8_t accepted, uint8_t reason);

/* --- CRC-16/CCITT-FALSE -------------------------------------------------- */
uint16_t protocolCrc16(const uint8_t *data, size_t len);

/* --- receive / parse (ESP32 -> Mega) -------------------------------------- */

/* Poll Serial1 for one complete frame.  Non-blocking.  Returns
 *   1 = a frame was received (frame[] keeps its leading '$' and has no
 *       '*'/CRC/CRLF; a C frame's fields start at frame + 6),
 *       typeChar is the frame type (rxFrame[6]),
 *   0 = no complete frame yet,
 *  -1 = malformed/oversize frame dropped (framing errors counter++). */
int protocolPoll(char *frame, int maxLen, char *typeChar);

/* Parse a validated C frame's fields into out parameters.
 * commandId is a NUL-terminated string (<= protocolCommandIdMax()).
 * Returns 0 on success, -1 on malformed fields. */
int protocolParseCommand(const char *fields, char *commandId,
                         int commandIdMax, char *type, int typeMax,
                         int32_t *value10, uint32_t *expiresAt);

/* Receive-path counters (diagnostics; safe to pass NULL). */
void protocolCounters(uint16_t *frames, uint16_t *badCrc,
                      uint16_t *framing, uint16_t *oversize);

/* Reason codes (mirrored on the ESP32; see docs/uart-protocol.md). */
#define NACK_OK              0
#define NACK_UNSUPPORTED     1
#define NACK_INVALID_STATE   2
#define NACK_INVALID_VALUE   3
#define NACK_BAD_CRC         4
#define NACK_BAD_FORMAT      5
#define NACK_UNKNOWN_COMMAND 6
#define NACK_EXPIRED         7
#define NACK_TIMEOUT         8
#define NACK_UNHEALTHY       9

/* Longest commandId the Mega stores (must match the ESP32 CMD_ID_LEN-1). */
#define PROTOCOL_COMMAND_ID_MAX 63

#ifdef __cplusplus
}
#endif
