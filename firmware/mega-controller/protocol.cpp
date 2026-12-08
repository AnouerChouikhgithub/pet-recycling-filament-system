/* protocol.cpp - UART framing between the Mega and the ESP32.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C.  The UART receive/format
 * path in this file is verified on hardware (2026-12-01, TEST_MODE 1,
 * heater and stepper power disconnected).  Heater, PID, safety and
 * actuator paths are still NOT hardware-verified.
 *
 * Serial1 (Mega, TX1 pin 18 / RX1 pin 19) <-> UART1 (ESP32 GPIO16/17),
 * 115200 8N1, no flow control.  Mega TX1 -> 1k/2k divider -> ESP32 GPIO16;
 * ESP32 GPIO17 -> 330 ohm -> Mega RX1.
 *
 * Frame:  $3W,<ver>,<type>,<seq>,<payload...>*<CRC16-hex>\r\n
 *   - CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, xor-out 0) over ALL
 *     bytes from '$' (INCLUSIVE) up to but not including '*'.  The '$' is
 *     part of the CRC scope on both sides, so the receive buffer keeps it
 *     at rxFrame[0].
 *   - Sequencum numbers are per direction: the Mega counts only the
 *     frames it sends.
 *
 * Receive path (FINDING M1 FIXED):
 *   The old custom ISR(SERIAL1_RX_INTERRUPT) declared a function that no
 *   interrupt vector references (avr-libc's ISR() only decorates a named
 *   function; SERIAL1_RX_INTERRUPT is not an AVR vector), so the handler
 *   never ran.  This build instead uses the STANDARD Arduino Serial1
 *   receive mechanism (the core's USART1 RX ISR feeds the HardwareSerial
 *   ring) and polls Serial1 from the main loop with a non-blocking
 *   state machine:
 *
 *     IDLE  -> wait for '$'
 *     BODY  -> collect until '*' (drop oversize frames with an error)
 *     CRC   -> collect exactly 4 hex digits, then expect \r\n or \n
 *   Any framing error resynchronises on the next newline.  No blocking,
 *   no dynamic memory, no Serial output from the receive path.
 */

#include "config.h"
#include "protocol.h"

#include <Arduino.h>
#include <ctype.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

/* --- receive state machine ------------------------------------------------ */

enum RxState : uint8_t { RX_IDLE = 0, RX_BODY, RX_CRC, RX_EOL };

static RxState  rxState = RX_IDLE;
static char     rxFrame[MAX_FRAME_BYTES];
static uint8_t  rxLen = 0;
static char     rxCrcBuf[5];   /* 4 hex digits + NUL */
static uint8_t  rxCrcDigits = 0;

/* Counters surfaced by protocolCounters() (also part of bench tests). */
static uint16_t rxFrameCount = 0;
static uint16_t rxBadCrcCount = 0;
static uint16_t rxFramingErrorCount = 0;
static uint16_t rxOversizeCount = 0;

void protocolCounters(uint16_t *frames, uint16_t *badCrc,
                      uint16_t *framing, uint16_t *oversize)
{
    if (frames)   *frames   = rxFrameCount;
    if (badCrc)   *badCrc   = rxBadCrcCount;
    if (framing)  *framing  = rxFramingErrorCount;
    if (oversize) *oversize = rxOversizeCount;
}

static void rxReset(void)
{
    rxState = RX_IDLE;
    rxLen = 0;
    rxCrcDigits = 0;
}

static int rxHexDigit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, xor-out 0.
 * Vectors (verified against firmware/tests/crc16-check.ps1 and the
 * published check values): "" -> 0xFFFF, "A" -> 0xB915,
 * "123456789" -> 0x29B1. */
static uint16_t crc16Update(uint16_t crc, uint8_t data)
{
    crc ^= (uint16_t)data << 8;
    for (uint8_t i = 0; i < 8; ++i) {
        if (crc & 0x8000U) crc = (uint16_t)(crc << 1) ^ 0x1021U;
        else               crc = (uint16_t)(crc << 1);
    }
    return crc;
}

uint16_t protocolCrc16(const uint8_t *data, size_t len)
{
    uint16_t c = CRC16_INIT;
    for (size_t i = 0; i < len; ++i) c = crc16Update(c, data[i]);
    return c ^ CRC16_XOR_OUT;
}

/* Poll Serial1 for one complete frame.  Non-blocking state machine. */
int protocolPoll(char *frame, int maxLen, char *typeChar)
{
    if (!frame || maxLen < MAX_FRAME_BYTES || !typeChar) return 0;

    while (Serial1.available() > 0) {
        int ci = Serial1.read();
        if (ci < 0) break;
        char c = (char)ci;

        switch (rxState) {
        case RX_IDLE:
            if (c == '$') {
                /* Keep the '$' in the buffer: the CRC scope includes it
                 * ('$'..'*' exclusive), exactly as the sender computes it.
                 * Dropping it made every frame fail CRC (bench bug A). */
                rxFrame[0] = '$';
                rxLen = 1;
                rxCrcDigits = 0;
                rxState = RX_BODY;
            }
            /* anything else is garbage between frames: ignored */
            break;

        case RX_BODY:
            if (c == '\n' || c == '\r') {
                /* unterminated frame: drop and resync */
                rxFramingErrorCount++;
                rxReset();
            } else if (c == '*') {
                rxFrame[rxLen] = '\0';
                rxState = RX_CRC;
            } else if (rxLen >= (uint8_t)(maxLen - 8)) {
                /* no room left for "*CRC\r\n": oversize, drop + resync */
                rxOversizeCount++;
                rxReset();
            } else {
                rxFrame[rxLen++] = c;
            }
            break;

        case RX_CRC:
            if (rxHexDigit(c) >= 0 && rxCrcDigits < 4) {
                rxCrcBuf[rxCrcDigits++] = c;
                if (rxCrcDigits == 4) rxState = RX_EOL;
            } else {
                rxFramingErrorCount++;
                rxReset();
            }
            break;

        case RX_EOL:
            if (c == '\n' || c == '\r') {
                /* complete: verify CRC over rxFrame[0..rxLen) - from the
                 * '$' (inclusive) up to, not including, the '*' */
                uint16_t calc = protocolCrc16((const uint8_t *)rxFrame, rxLen);
                uint16_t recv = 0;
                for (uint8_t i = 0; i < 4; ++i) {
                    recv = (uint16_t)(recv << 4) | (uint16_t)rxHexDigit(rxCrcBuf[i]);
                }
                if (recv == calc) {
                    memcpy(frame, rxFrame, (size_t)rxLen + 1);
                    /* "$3W,1,<type>,...": the type is at index 6.  Index 4
                     * is the ',' after the version digit (bench bug B). */
                    *typeChar = (rxLen >= 7) ? rxFrame[6] : '\0';
                    rxFrameCount++;
                    rxReset();
                    return 1;
                }
                rxBadCrcCount++;
                rxReset();
                return -1;
            }
            rxFramingErrorCount++;
            rxReset();
            break;
        }
    }
    return 0;
}

/* Parse the field part of a C frame:
 *   C,<seq>,<commandId>,<type>,<value10>,<expiresAt>
 * fields points at the character AFTER the type char (rxFrame[5..]). */
int protocolParseCommand(const char *fields, char *commandId, int commandIdMax,
                         char *type, int typeMax,
                         int32_t *value10, uint32_t *expiresAt)
{
    if (!fields || !commandId || commandIdMax <= 0 || !type || typeMax <= 0 ||
        !value10 || !expiresAt) {
        return -1;
    }
    /* skip "C,<seq>," */
    if (fields[0] != 'C' || fields[1] != ',') return -1;
    const char *p = strchr(fields + 2, ',');
    if (!p) return -1;
    p++; /* first char of commandId */

    const char *q = strchr(p, ',');
    if (!q) return -1;
    size_t idLen = (size_t)(q - p);
    if (idLen == 0 || idLen >= (size_t)commandIdMax) return -1;
    memcpy(commandId, p, idLen);
    commandId[idLen] = '\0';

    p = q + 1;
    q = strchr(p, ',');
    if (!q) return -1;
    size_t typeLen = (size_t)(q - p);
    if (typeLen == 0 || typeLen >= (size_t)typeMax) return -1;
    memcpy(type, p, typeLen);
    type[typeLen] = '\0';

    p = q + 1;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p || *end != ',') return -1;
    *value10 = (int32_t)v;

    p = end + 1;
    char *end2 = NULL;
    unsigned long e = strtoul(p, &end2, 10);
    if (end2 == p || (*end2 != '\0' && *end2 != ',')) return -1;
    *expiresAt = (uint32_t)e;
    return 0;
}

/* --- builders ------------------------------------------------------------- */

static int frameAppendCrc(char *buf, int maxLen, int n)
{
    if (n < 0 || n >= maxLen - 7) return -1; /* need "*XXXX\r\n" + NUL room */
    uint16_t crc = protocolCrc16((const uint8_t *)buf, (size_t)n);
    int m = snprintf(buf + n, (size_t)(maxLen - n), "*%04X\r\n", crc);
    if (m < 0 || (n + m) >= maxLen) return -1;
    return n + m;
}

int protocolBuildTelemetry(char *buf, int maxLen, uint8_t seq,
                           int32_t temp10, int32_t setpoint, int32_t duty,
                           int32_t state, float stepsPerSec,
                           uint8_t activeFault, uint8_t flags,
                           uint32_t uptimeMs, int32_t fanPct, int32_t fanAPct,
                           int32_t fanBPct)
{
    if (!buf || maxLen < MAX_FRAME_BYTES) return -1;
    int n = snprintf(buf, (size_t)maxLen,
                     "$3W,%d,T,%u,%ld,%ld,%ld,%ld,%ld,%u,%u,%lu,%ld,%ld,%ld",
                     PROTOCOL_VERSION, (unsigned)seq,
                     (long)temp10, (long)setpoint, (long)duty, (long)state,
                     (long)(int32_t)(stepsPerSec + 0.5f),
                     (unsigned)activeFault, (unsigned)flags,
                     (unsigned long)uptimeMs, (long)fanPct, (long)fanAPct,
                     (long)fanBPct);
    return frameAppendCrc(buf, maxLen, n);
}

int protocolBuildHeartbeat(char *buf, int maxLen, uint8_t seq)
{
    if (!buf || maxLen < MAX_FRAME_BYTES) return -1;
    int n = snprintf(buf, (size_t)maxLen, "$3W,%d,H,%u",
                     PROTOCOL_VERSION, (unsigned)seq);
    return frameAppendCrc(buf, maxLen, n);
}

int protocolBuildAck(char *buf, int maxLen, uint8_t seq,
                     const char *commandId, uint8_t accepted, uint8_t reason)
{
    if (!buf || maxLen < MAX_FRAME_BYTES || !commandId) return -1;
    int n = snprintf(buf, (size_t)maxLen, "$3W,%d,A,%u,%s,%u,%u",
                     PROTOCOL_VERSION, (unsigned)seq, commandId,
                     (unsigned)accepted, (unsigned)reason);
    return frameAppendCrc(buf, maxLen, n);
}
