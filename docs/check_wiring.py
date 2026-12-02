#!/usr/bin/env python3
"""check_wiring.py - compare docs/wiring-netlist.csv against the firmware pins.

Reads both config.h files and the netlist, and prints one line per pin:

    OK <name> config.h=<n> netlist=<pin>
    MISMATCH ...
    NOT IN FIRMWARE YET ...

Exit code is 0 only when every pin agrees (or is explicitly missing from the
firmware, e.g. the FAN_* defines that are not on this branch yet).

Standard library only. ASCII only (project rule in the firmware headers).
Usage:  py docs/check_wiring.py
"""

import csv
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
NETLIST = os.path.join(HERE, "wiring-netlist.csv")
MEGA_CONFIG = os.path.join(ROOT, "firmware", "mega-controller", "config.h")
ESP_CONFIG = os.path.join(ROOT, "firmware", "esp32-gateway", "config.h")

# define name -> (part, pin token in the netlist)
EXPECTED_MEGA = [
    ("DIR_PIN", "MEGA", "D2"),
    ("STEP_PIN", "MEGA", "D3"),
    ("SLEEP_RESET_PIN", "MEGA", "D4"),
    ("MS1_PIN", "MEGA", "D5"),
    ("MS2_PIN", "MEGA", "D6"),
    ("MS3_PIN", "MEGA", "D7"),
    ("R_EN", "MEGA", "D10"),
    ("L_EN", "MEGA", "D11"),
    ("LPWM", "MEGA", "D12"),
    ("RPWM", "MEGA", "D13"),
    ("THERMISTOR_PIN", "MEGA", "A7"),
]

# fan control is not in the firmware on this branch yet: report, do not fail
EXPECTED_FAN = [
    ("FAN_A_PWM", "MEGA", "D44"),
    ("FAN_A_IN1", "MEGA", "D30"),
    ("FAN_A_IN2", "MEGA", "D28"),
    ("FAN_B_PWM", "MEGA", "D45"),
    ("FAN_B_IN3", "MEGA", "D26"),
    ("FAN_B_IN4", "MEGA", "D24"),
]

EXPECTED_ESP = [
    ("UART_RX_PIN", "ESP32", "GPIO16"),
    ("UART_TX_PIN", "ESP32", "GPIO17"),
]

# Mega Serial1 pins are fixed in the ATmega2560 silicon, not a config define.
HARDWARE_SERIAL1 = {"MEGA": {"D18": "TX1", "D19": "RX1"}}

SIGNAL_PINS = ["D2", "D3", "D4", "D5", "D6", "D7", "D10", "D11", "D12", "D13",
               "D18", "D19", "D24", "D26", "D28", "D30", "D44", "D45", "A7"]


def read_defines(path):
    """Return {NAME: first_token_of_value} from a config.h, comments stripped."""
    defines = {}
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            line = re.sub(r"/\*.*?\*/", " ", line)
            line = line.split("//")[0]
            m = re.match(r"\s*#\s*define\s+([A-Za-z_]\w*)\s+(.+?)\s*$", line)
            if not m:
                continue
            name, value = m.group(1), m.group(2).strip()
            if name in defines:
                continue
            defines[name] = value
    return defines


def pin_number(token):
    """'D10' -> '10', 'A7' -> 'A7', 'GPIO16' -> '16'."""
    t = token.strip()
    if t.upper().startswith("GPIO"):
        return t[4:]
    if len(t) > 1 and t[0] in "Dd" and t[1:].isdigit():
        return t[1:]
    return t


def read_netlist(path):
    rows = []
    with open(path, newline="", encoding="utf-8") as fh:
        for row in csv.DictReader(fh):
            if row.get("id"):
                rows.append(row)
    return rows


def pins_used(rows, part):
    """{pin token: [net, ...]} for one part, ignoring 'to' endpoints."""
    used = {}
    for row in rows:
        for side in ("from", "to"):
            if row[side + "_part"].strip().upper() != part.upper():
                continue
            pin = row[side + "_pin"].strip()
            net = row["net"].strip()
            used.setdefault(pin, [])
            if net not in used[pin]:
                used[pin].append(net)
    return used


def main():
    for path in (NETLIST, MEGA_CONFIG, ESP_CONFIG):
        if not os.path.exists(path):
            print("MISSING FILE: " + path)
            return 2

    rows = read_netlist(NETLIST)
    mega = read_defines(MEGA_CONFIG)
    esp = read_defines(ESP_CONFIG)

    failures = 0
    print("check_wiring.py - netlist vs firmware config.h")
    print("netlist: " + os.path.relpath(NETLIST, ROOT))
    print("")

    print("MEGA 2560")
    for name, part, token in EXPECTED_MEGA:
        used = pins_used(rows, part)
        want = pin_number(token)
        if token not in used:
            print("MISMATCH %-17s config.h=%s  netlist: %s.%s not present"
                  % (name, mega.get(name, "<missing>"), part, token))
            failures += 1
            continue
        if name not in mega:
            print("MISMATCH %-17s config.h=<missing>  netlist=%s" % (name, token))
            failures += 1
            continue
        have = pin_number(mega[name])
        if have == want:
            print("OK       %-17s config.h=%s  netlist=%s  net=%s"
                  % (name, mega[name], token, ",".join(used[token])))
        else:
            print("MISMATCH %-17s config.h=%s  netlist=%s  net=%s"
                  % (name, mega[name], token, ",".join(used[token])))
            failures += 1

    print("")
    print("UART to the ESP32 (Serial1 on the Mega; hardware pins, no define)")
    used_mega = pins_used(rows, "MEGA")
    for token, role in HARDWARE_SERIAL1["MEGA"].items():
        if token in used_mega:
            print("OK       %-17s hardware=%s  netlist=%s  net=%s"
                  % ("Serial1 " + role, role, token, ",".join(used_mega[token])))
        else:
            print("MISMATCH %-17s netlist: %s not present" % ("Serial1 " + role, token))
            failures += 1

    print("")
    print("FANS via L298N (not in the firmware on this branch)")
    fan_defines = [n for n in mega if n.startswith("FAN")]
    for name, part, token in EXPECTED_FAN:
        used = pins_used(rows, part)
        if token not in used:
            print("MISMATCH %-17s netlist: %s.%s not present" % (name, part, token))
            failures += 1
            continue
        match = [n for n in fan_defines if n.upper() == name.upper()]
        if not match:
            print("NOT IN FIRMWARE YET  %-9s netlist=%s  net=%s"
                  % (token, token, ",".join(used[token])))
            continue
        have = pin_number(mega[match[0]])
        if have == pin_number(token):
            print("OK       %-17s config.h=%s  netlist=%s" % (match[0], mega[match[0]], token))
        else:
            print("MISMATCH %-17s config.h=%s  netlist=%s" % (match[0], mega[match[0]], token))
            failures += 1

    print("")
    print("ESP32 gateway")
    used_esp = pins_used(rows, "ESP32")
    for name, part, token in EXPECTED_ESP:
        if token not in used_esp:
            print("MISMATCH %-17s netlist: %s.%s not present" % (name, part, token))
            failures += 1
            continue
        if name not in esp:
            print("MISMATCH %-17s config.h=<missing>  netlist=%s" % (name, token))
            failures += 1
            continue
        if pin_number(esp[name]) == pin_number(token):
            print("OK       %-17s config.h=%s  netlist=%s  net=%s"
                  % (name, esp[name], token, ",".join(used_esp[token])))
        else:
            print("MISMATCH %-17s config.h=%s  netlist=%s  net=%s"
                  % (name, esp[name], token, ",".join(used_esp[token])))
            failures += 1

    print("")
    print("One signal per Mega pin (no pin drives two signals)")
    for token in SIGNAL_PINS:
        nets = used_mega.get(token, [])
        if len(nets) == 0:
            print("MISMATCH %-5s unused in the netlist" % token)
            failures += 1
        elif len(nets) > 1:
            print("MISMATCH %-5s used by %d nets: %s" % (token, len(nets), ",".join(nets)))
            failures += 1
        else:
            print("OK       %-5s one net (%s)" % (token, nets[0]))

    print("")
    if failures:
        print("RESULT: %d mismatch(es)" % failures)
        return 1
    print("RESULT: all pins agree with the firmware")
    return 0


if __name__ == "__main__":
    sys.exit(main())
