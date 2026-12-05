/*
 * Arduino.h - MINIMAL host (PC) shim for the firmware unit tests.
 *
 * This is NOT a simulator: it only provides the handful of Arduino
 * primitives the tested modules touch (millis, ADC, pins, Serial1), so
 * firmware/mega-controller/{protocol,thermistor,safety,state_machine}.cpp
 * can be compiled by a normal desktop C++ compiler and exercised without
 * a board.  The module source files are included UNCHANGED - the tests
 * run the real code, not a copy of it.
 *
 * Not compiled for AVR: firmware/tests/host is only on the host test
 * include path.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#ifndef F_CPU
#define F_CPU 16000000UL
#endif

#define HIGH 0x1
#define LOW  0x0
#define INPUT 0x0
#define OUTPUT 0x1
#define INPUT_PULLUP 0x2

/* Mega 2560 analog pin numbers (A0 = 54 ... A7 = 61). */
#define A0 54
#define A1 55
#define A2 56
#define A3 57
#define A4 58
#define A5 59
#define A6 60
#define A7 61

/* --- time / pins / ADC (implemented in test_main.cpp) -------------------- */
extern unsigned long hostMillis;
unsigned long millis(void);
unsigned long micros(void);
void delay(unsigned long ms);

/* Pin state is recorded so tests can assert on it if ever needed. */
void pinMode(uint8_t pin, uint8_t mode);
void digitalWrite(uint8_t pin, uint8_t value);
int digitalRead(uint8_t pin);
void analogWrite(uint8_t pin, int value);

/* ADC: the test sets hostAnalogReadValue before calling the sensor code. */
extern int hostAnalogReadValue;
int analogRead(uint8_t pin);

/* --- byte-queue serial used for Serial1 -------------------------------- */
class HostSerial {
public:
    void begin(unsigned long baud) { (void)baud; }
    int available(void);
    int read(void);
    int availableForWrite(void) { return (int)(sizeof(buf_) - used_); }
    size_t write(uint8_t b);
    size_t write(const uint8_t *data, size_t len);
    void flush(void) {}

    /* test helpers */
    void push(const char *text);
    void clear(void);

private:
    unsigned char buf_[4096];
    size_t used_ = 0;
    size_t head_ = 0;
};

extern HostSerial Serial;
extern HostSerial Serial1;
