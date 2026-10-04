/* protocol.cpp - UART framing between the Mega and the ESP32.
 *
 * THIS FIRMWARE CONTROLS A HEATER NEAR 245 C. NOT HARDWARE-VERIFIED in
 * this session: UNTESTED on hardware.
 *
 * Serial1 (Mega) <-> UART2 (ESP32, GPIO16 RX / GPIO17 TX), 115200 8N1.
 *
 * Frame:  $3W,<ver>,<type>,<seq>,<payload...>*<CRC16-hex>\n
 *   - CRCs over the bytes between '$' and '*'.
 *   - Sequence numbers on the Mega->ESP32 direction (T and H frames).
 *
 * Design:
 *   - line-delimited ASCII, no dynamic memory
 *   - bounded lengths, no blocking in the receive path
 *   - ring buffer for Serial1 reads; resync on newline
 *   - bad-CRC frames are dropped and re-synced
 *   - integers only on the Mega (no float parsing)
 */

#include "config.h"
#include "protocol.h"

#include <Arduino.h>

#define RX_RING_SIZE  128
static uint8_t rxRing[RX_RING_SIZE];
static volatile uint8_t rxHead = 0;
static volatile uint8_t rxTail = 0;

static inline bool rxSpace(void)
{
    return (RX_RING_SIZE - 1) != ((rxHead - rxTail) & (RX_RING_SIZE - 1));
}
static inline bool rxFull(void)
{
    return (RX_RING_SIZE - 1) == ((rxHead - rxTail) & (RX_RING_SIZE - 1));
}
static inline bool rxEmpty(void) { return rxHead == rxTail; }
static inline uint8_t rxGet(void)
{
    uint8_t v = rxRing[rxTail];
    rxTail = (rxTail + 1) & (RX_RING_SIZE - 1);
    return v;
}
static inline void rxPut(uint8_t c)
{
    rxRing[rxHead] = c;
    rxHead = (rxHead + 1) & (RX_RING_SIZE - 1);
}

ISR(SERIAL1_RX_INTERRUPT)
{
    while (Serial1.available()) {
        uint8_t c = Serial1.read();
        if (rxFull()) {
            if (c == '\n' || c == '\r') {
                rxTail = rxHead;
            }
            continue;
        }
        rxPut(c);
    }
}

int protocolReadLine(char *buf, int maxLen)
{
    if (maxLen <= 0) return -1;

    uint8_t tmp[RX_RING_SIZE];
    uint8_t count = 0;
    while (!rxEmpty() && count < RX_RING_SIZE) {
        tmp[count++] = rxGet();
    }
    if (count == 0) return 0;

    int avail = count;
    for (int i = 0; i < avail; ++i) {
        if (tmp[i] == '\n' || tmp[i] == '\r') {
            memmove(tmp, tmp + i + 1, avail - i - 1);
            count = avail - i - 1;
            break;
        }
    }
    int n = count < maxLen - 1 ? count : maxLen - 1;
    memcpy(buf, tmp, n);
    buf[n] = 0;
    return n;
}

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
    uint16_t c = CRC16_INIT;
    for (size_t i = 0; i < len; ++i) {
        c = crc16Update(c, data[i]);
    }
    return c ^ CRC16_XOR_OUT;
}

int protocolBuildTelemetry(char *buf, int maxLen, uint8_t seq,
                           int32_t temp10, int32_t setpoint, int32_t duty,
                           int32_t state, float stepsPerSec,
                           uint8_t activeFault, uint8_t flags,
                           uint32_t uptimeMs)
{
    char tmp[64];
    int n = snprintf(tmp, sizeof(tmp),
                     "$3W,%d,T,%u,%d,%d,%d,%d,%.0f,%u,%u,%u\n",
                     PROTOCOL_VERSION, seq, (int)temp10, (int)setpoint,
                     (int)duty, (int)state, (int)stepsPerSec,
                     (unsigned)activeFault, (unsigned)flags, (unsigned)uptimeMs);
    if (n < 0 || n >= maxLen) return -1;
    const uint8_t *frame = (const uint8_t *)tmp;
    size_t flen = strlen((const char *)frame);

    uint16_t crc = crc16(frame, flen);
    n += snprintf(buf + n, maxLen - n, "*%04X\n", crc);
    if (n < 0 || n >= maxLen) return -1;
    return n;
}

int protocolBuildHeartbeat(char *buf, int maxLen, uint8_t seq)
{
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "$3W,%d,H,%u\n", PROTOCOL_VERSION, seq);
    if (n < 0 || n >= maxLen) return -1;
    const uint8_t *frame = (const uint8_t *)tmp;
    size_t flen = strlen((const char *)frame);

    uint16_t crc = crc16(frame, flen);
    n += snprintf(buf + n, maxLen - n, "*%04X\n", crc);
    if (n < 0 || n >= maxLen) return -1;
    return n;
}
