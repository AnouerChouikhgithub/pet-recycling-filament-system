#!/usr/bin/env python3
"""esp32_reset.py - bring an ESP32 out of ROM download mode into the sketch.

The CH9102-based DevKit boards on this bench sometimes stay in
DOWNLOAD_BOOT after an upload ("waiting for download" on the console,
no [BOOT] line).  This pulses EN (RTS) while keeping IO0 (DTR) high,
then prints the first seconds of the console.

Usage: py -3 firmware/tests/esp32_reset.py COM13
"""

import sys
import time

import serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM13"
ser = serial.Serial(port, 115200, timeout=0.2)
# IO0 high, EN low for 150 ms, then EN high -> normal boot from flash.
ser.setDTR(False)
ser.setRTS(True)
time.sleep(0.15)
ser.setRTS(False)
time.sleep(0.15)
ser.setDTR(False)

deadline = time.time() + 8
buf = b""
while time.time() < deadline:
    chunk = ser.read(256)
    if chunk:
        buf += chunk
sys.stdout.buffer.write(buf)   # raw: boot ROM output is not always printable
ser.close()
