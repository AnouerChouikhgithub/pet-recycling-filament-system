#!/usr/bin/env python3
"""make_schematic.py - generate "Schematic Diagram v2.svg" and its PDF.

Source of truth: docs/wiring-netlist.csv (plus the pin layout table below).
Nothing here is measured from the real machine: the drawing is derived from
the netlist and from firmware/config.h, and says so in its title block.

A3 landscape (420 x 297 mm). Standard library only. ASCII only (project rule).

Usage:
    py docs/make_schematic.py            # SVG + PDF + PNG preview
    py docs/make_schematic.py --svg      # SVG only
"""

import csv
import datetime
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
NETLIST = os.path.join(HERE, "wiring-netlist.csv")
SVG_OUT = os.path.join(HERE, "Schematic Diagram v2.svg")
PDF_OUT = os.path.join(HERE, "Schematic Diagram v2.pdf")

PAGE_W, PAGE_H = 1587, 1123   # px at 96 dpi = 420 x 297 mm (A3 landscape)
MM_W, MM_H = 420, 297
FONT = "Arial, Helvetica, sans-serif"

# ---------------------------------------------------------------------------
# palette: one colour per net group (colour is never the only cue, every wire
# also carries its net name)
# ---------------------------------------------------------------------------
C = {
    "12V": "#c62828",
    "5V": "#e07b00",
    "GND": "#111111",
    "HEATER": "#1565c0",
    "STEPPER": "#6a1b9a",
    "FAN_A": "#2e7d32",
    "FAN_B": "#7a7a00",
    "UART": "#00838f",
    "ANALOG": "#6d4c41",
    "DC8V": "#5d4037",
    "NC": "#8a8a8a",
    "BLOCK": "#263238",
    "BLOCK_FILL": "#ffffff",
    "INK": "#1b1b1b",
    "MUTED": "#5f6a70",
}

NET_COLOUR = {
    "12V_RAIL": C["12V"], "12V_SW": C["12V"], "GND": C["GND"], "+5V": C["5V"],
    "8V_TBD": C["DC8V"],
    "SIG_HEATER_EN": C["HEATER"], "SIG_HEATER_PWM": C["HEATER"],
    "HEATER_A": C["HEATER"], "HEATER_B": C["HEATER"],
    "SIG_STEP_DIR": C["STEPPER"], "SIG_STEP_PULSE": C["STEPPER"],
    "SIG_STEP_CFG": C["STEPPER"], "COIL_A": C["STEPPER"], "COIL_B": C["STEPPER"],
    "SIG_FAN_A_PWM": C["FAN_A"], "SIG_FAN_A_DIR": C["FAN_A"], "FAN_A": C["FAN_A"],
    "PULLUP_FAN_A": C["FAN_A"],
    "SIG_FAN_B_PWM": C["FAN_B"], "SIG_FAN_B_DIR": C["FAN_B"], "FAN_B": C["FAN_B"],
    "PULLUP_FAN_B": C["FAN_B"],
    "UART_MEGA_TX": C["UART"], "UART_MEGA_RX": C["UART"],
    "UART_DIV_NODE": C["UART"], "UART_TO_ESP": C["UART"], "UART_FROM_ESP": C["UART"],
    "THERM_SENSE": C["ANALOG"], "THERM_SUPPLY": C["5V"],
    "NC": C["NC"],
}

STYLE = {  # status -> (dash array or None, width)
    "FITTED": (None, 1.7),
    "PLANNED": ("8 4", 1.5),
    "RECOMMENDED": ("13 4 3 4", 1.5),
}

# ---------------------------------------------------------------------------
# layout: rectangles, titles and pin tables
#   pin entry: pin name -> (side, offset along the side, label drawn in block)
# ---------------------------------------------------------------------------
BLOCKS = {
    "PS12": dict(r=(80, 145, 270, 205), title="12 V SUPPLY + PROTECTION",
                 sub="",
                 pins={"12V": ("L", 190, "12 V +"), "0V": ("L", 300, "0 V -")}),
    "BUCK": dict(r=(80, 380, 260, 120), title="BUCK CONVERTER",
                 sub="",
                 pins={"IN+": ("T", 120, "IN+"), "IN-": ("L", 460, "IN-"),
                       "OUT+": ("R", 440, "OUT+"), "OUT-": ("R", 480, "OUT-")}),
    "NTC": dict(r=(80, 530, 260, 120), title="THERMISTOR DIVIDER",
                sub="",
                pins={"5V": ("T", 140, "5 V"), "A7": ("R", 600, "A7 node")}),
    "L298N": dict(r=(80, 730, 410, 260), title="L298N + TWO FANS",
                  sub="",
                  pins={"12V": ("L", 790, "12 V terminal"), "GND": ("L", 880, "GND"),
                        "5V": ("L", 950, "5 V terminal"), "ENA": ("T", 140, "ENA"),
                        "IN1": ("T", 195, "IN1"), "IN2": ("T", 250, "IN2"),
                        "ENB": ("T", 305, "ENB"), "IN3": ("T", 360, "IN3"),
                        "IN4": ("T", 415, "IN4")}),
    "MEGA": dict(r=(580, 145, 250, 845), title="ARDUINO MEGA 2560",
                 sub="pins as in firmware/mega-controller/config.h",
                 pins={"5V": ("T", 640, "5 V"), "GND": ("B", 710, "GND"),
                       "DC_IN_PLUS": ("L", 480, "DC IN +"), "DC_IN_MINUS": ("L", 515, "DC IN -"),
                       "A7": ("L", 600, "A7"), "D44": ("L", 700, "D44"),
                       "D30": ("L", 735, "D30"), "D28": ("L", 770, "D28"),
                       "D45": ("L", 805, "D45"), "D26": ("L", 840, "D26"),
                       "D24": ("L", 875, "D24"),
                       "D10": ("R", 190, "R_EN D10"), "D11": ("R", 225, "L_EN D11"),
                       "D12": ("R", 260, "LPWM D12"), "D13": ("R", 295, "RPWM D13"),
                       "D2": ("R", 480, "DIR D2"), "D3": ("R", 515, "STEP D3"),
                       "D4": ("R", 550, "SLP/RES D4"), "D5": ("R", 585, "MS1 D5"),
                       "D6": ("R", 620, "MS2 D6"), "D7": ("R", 655, "MS3 D7"),
                       "D18": ("R", 800, "TX1 D18"), "D19": ("R", 835, "RX1 D19")}),
    "BTS7960": dict(r=(1200, 145, 340, 285), title="BTS7960 (IBT_2) + HEATER",
                    sub="heater H-bridge",
                    pins={"B+": ("L", 178, "B+"), "B-": ("L", 205, "B-"),
                          "VCC": ("L", 232, "VCC"), "GND": ("L", 259, "GND"),
                          "R_EN": ("L", 286, "R_EN"), "L_EN": ("L", 313, "L_EN"),
                          "LPWM": ("L", 340, "LPWM"), "RPWM": ("L", 367, "RPWM"),
                          "R_IS": ("L", 394, "R_IS"), "L_IS": ("L", 421, "L_IS"),
                          "M+": ("R", 250, ""), "M-": ("R", 390, "")}),
    "DRV8825": dict(r=(1200, 460, 340, 290), title="STEPPER DRIVER + MOTOR",
                    sub="",
                    pins={"VDD": ("T", 1250, "VDD"), "VMOT": ("T", 1290, "VMOT"),
                          "GND": ("R", 720, "GND"),
                          "DIR": ("L", 490, "DIR"), "STEP": ("L", 520, "STEP"),
                          "SLP": ("L", 550, "SLP"), "RES": ("L", 580, "RES"),
                          "MS1": ("L", 610, "MS1"), "MS2": ("L", 640, "MS2"),
                          "MS3": ("L", 670, "MS3"), "ENA": ("L", 690, "ENA"),
                          "1A": ("L", 705, ""), "1B": ("L", 720, ""),
                          "2A": ("L", 735, ""), "2B": ("L", 745, "")}),
    "ESP32": dict(r=(1200, 780, 340, 210), title="ESP32 GATEWAY + UART DIVIDER",
                  sub="own USB supply, only GND shared",
                  pins={"GND": ("B", 250, "GND"), "USB": ("L", 955, "USB 5 V"),
                        "GPIO16": ("L", 880, ""), "GPIO17": ("L", 920, "")}),
}

# pins of parts that are drawn inside a block (absolute page coordinates)
EXTRA_PINS = {
    "SW1": {"IN": (130, 190, "L"), "OUT": (200, 190, "R")},
    "F1": {"IN": (240, 190, "L"), "OUT": (350, 190, "R")},
    "TF1": {"IN": (1380, 262, "T"), "OUT": (1380, 310, "B")},
    "HEATER": {"+": (1380, 330, "T"), "-": (1380, 392, "B")},
    "NTC": {"TOP": (140, 530, "T"), "BOT": (340, 600, "R"),
            "GND": (140, 650, "B")},
    "R_4K7": {"1": (140, 600, "B"), "2": (140, 640, "B")},
    "CAP1": {"+": (505, 220, "T"), "-": (505, 300, "B")},
    "STEPPER": {"A+": (1400, 545, "L"), "A-": (1400, 565, "L"),
                "B+": (1400, 625, "L"), "B-": (1400, 645, "L")},
    "FAN_A": {"+": (245, 845, "L"), "-": (245, 845, "B")},
    "FAN_B": {"+": (245, 935, "L"), "-": (245, 935, "B")},
    "R_1K": {"1": (1200, 830, "L"), "2": (1310, 830, "R")},
    "J_UART": {"A": (1330, 830, "L")},
    "R_2K": {"1": (1330, 840, "T"), "2": (1330, 900, "B")},
    "R_330": {"1": (1392, 920, "R"), "2": (1200, 860, "L")},
    "R_PU_ENA": {"1": (345, 800, "T"), "2": (345, 812, "B")},
    "R_PU_IN1": {"1": (345, 830, "T"), "2": (345, 842, "B")},
    "R_PU_ENB": {"1": (345, 860, "T"), "2": (345, 872, "B")},
    "R_PU_IN3": {"1": (345, 890, "T"), "2": (345, 902, "B")},
    "R_PD_IN2": {"1": (440, 800, "T"), "2": (440, 812, "B")},
    "R_PD_IN4": {"1": (440, 830, "T"), "2": (440, 842, "B")},
}

# connections that are drawn inside a block (not routed across the sheet)
INTERNAL = {
    "W01", "W02", "W27", "W28", "W29", "W33", "W39", "W40", "W41", "W42",
    "W45", "W53", "W54", "W55", "W56",
    "W58", "W59", "W60", "W61", "W62", "W63", "W64", "W65", "W66", "W67",
    "W68", "W69", "W71", "W72", "W73", "W74", "W75",
}

# bus rows: id -> riser x used to reach the bus, plus optional lane y
BUS_ROWS = {
    "W03": dict(x=366, lane=190, side="T"),
    "W04": dict(x=1186, lane=178, side="T"),
    "W05": dict(x=1552, lane=452, side="T"),
    "W06": dict(x=42, lane=790, side="T"),
    "W07": dict(x=380, lane=366, side="T"),
    "W08": dict(x=26, lane=300, side="B"),
    "W09": dict(x=1172, lane=205, side="B"),
    "W10": dict(x=1544, lane=720, side="B"),
    "W11": dict(x=34, lane=880, side="B"),
    "W12": dict(x=58, lane=460, side="B"),
    "W13": dict(x=710, lane=990, side="B"),
    "W16": dict(x=505, lane=220, side="T"),
    "W17": dict(x=505, lane=300, side="B"),
    "W18": dict(x=1450, lane=990, side="B"),
    "W19": dict(x=1158, lane=232, side="T"),
    "W20": dict(x=1144, lane=259, side="B"),
    "W37": dict(x=1562, lane=440, side="T"),
    "W43": dict(x=70, lane=516, side="T"),
    "W78": dict(x=640, lane=145, side="T"),
    "W46": dict(x=50, lane=665, side="B", pin=("NTC", "GND")),
}

BUSES = {"RAIL12": (100, C["12V"], "+12 V RAIL  (after the fuse)"),
         "RAIL5V": (126, C["5V"], "+5 V RAIL  (from the Mega 5 V pin)"),
         "RAILGND": (1015, C["GND"], "GND RAIL  (supply negative)")}

TBD = [
    "Buck output voltage: set to about 8 V - confirm with a meter.",
    "Main fuse rating (A) - not chosen yet.",
    "Capacitor C1 value (large electrolytic across +12 V / GND).",
    "Thermal fuse or cutoff: fitted? which temperature rating?",
    "Stepper driver chip: DRV8825 drawn; docs also say A4988 / TMC2209.",
    "Stepper motor current rating (A/phase) and microstep setting.",
    "Thermistor nominal (about 100 kOhm at 25 C) and the 4.7 kOhm divider - measure both.",
    "Which fan, A or B, is the hotend fan.",
    "L298N pull resistor value: 4.7 kOhm to 47 kOhm.",
    "Master switch and main fuse: fitted? protection is RECOMMENDED only.",
]


def esc(t):
    return (t.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;"))


def tw(text, size):
    """rough text width estimate (Arial average advance)"""
    return 0.53 * size * len(text)


class Svg:
    def __init__(self):
        self.parts = []

    def add(self, s):
        self.parts.append(s)

    def rect(self, x, y, w, h, fill="#ffffff", stroke=C["BLOCK"], sw=1.4, dash=None, rx=4):
        d = ' stroke-dasharray="%s"' % dash if dash else ""
        self.add('<rect x="%.1f" y="%.1f" width="%.1f" height="%.1f" rx="%d" fill="%s" '
                 'stroke="%s" stroke-width="%.1f"%s/>' % (x, y, w, h, rx, fill, stroke, sw, d))

    def line(self, x1, y1, x2, y2, stroke, sw=1.5, dash=None):
        d = ' stroke-dasharray="%s"' % dash if dash else ""
        self.add('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="%s" '
                 'stroke-width="%.1f" stroke-linecap="round"%s/>' % (x1, y1, x2, y2, stroke, sw, d))

    def poly(self, pts, stroke, sw=1.5, dash=None):
        p = " ".join("%.1f,%.1f" % (x, y) for x, y in pts)
        d = ' stroke-dasharray="%s"' % dash if dash else ""
        self.add('<polyline points="%s" fill="none" stroke="%s" stroke-width="%.1f" '
                 'stroke-linejoin="round" stroke-linecap="round"%s/>' % (p, stroke, sw, d))

    def dot(self, x, y, r=3.2, fill=C["INK"]):
        self.add('<circle cx="%.1f" cy="%.1f" r="%.1f" fill="%s"/>' % (x, y, r, fill))

    def text(self, x, y, s, size=9, fill=C["INK"], anchor="start", weight="normal",
             rotate=None, bg=False, font=FONT):
        t = ' transform="rotate(%d %.1f %.1f)"' % (rotate, x, y) if rotate is not None else ""
        if bg:
            w = tw(s, size)
            bx = x if anchor == "start" else (x - w if anchor == "end" else x - w / 2)
            self.add('<rect x="%.1f" y="%.1f" width="%.1f" height="%.1f" fill="#ffffff" '
                     'fill-opacity="0.92" rx="1.5"/>' % (bx - 1.5, y - size + 0.5, w + 3, size + 2.5))
        self.add('<text x="%.1f" y="%.1f" font-family="%s" font-size="%.1f" fill="%s" '
                 'text-anchor="%s" font-weight="%s"%s>%s</text>'
                 % (x, y, font, size, fill, anchor, weight, t, esc(s)))


# ---------------------------------------------------------------------------
# pin coordinates
# ---------------------------------------------------------------------------
def build_pins():
    pins = {}
    for name, blk in BLOCKS.items():
        x, y, w, h = blk["r"]
        for pin, (side, pos, label) in blk["pins"].items():
            if side == "L":
                xy = (x, pos)
            elif side == "R":
                xy = (x + w, pos)
            elif side == "T":
                xy = (pos, y)
            else:
                xy = (pos, y + h)
            pins[(name, pin)] = (xy[0], xy[1], side, label)
    for part, table in EXTRA_PINS.items():
        for pin, (px, py, side) in table.items():
            pins[(part, pin)] = (px, py, side, "")
    return pins


PINS = build_pins()

DIRV = {"L": (-1, 0), "R": (1, 0), "T": (0, -1), "B": (0, 1)}
STUB = 15


def pin_at(part, pin):
    key = (part.strip(), pin.strip())
    if key not in PINS:
        raise KeyError("no layout for %s.%s" % key)
    return PINS[key]


# ---------------------------------------------------------------------------
# drawing helpers for internal components
# ---------------------------------------------------------------------------
def resistor_v(g, x, y, h, label, colour=C["BLOCK"], dash=None, w=26):
    g.line(x, y, x, y + h * 0.18, colour, 1.4, dash)
    g.rect(x - w / 2, y + h * 0.18, w, h * 0.64, "#ffffff", colour, 1.2, dash, 1)
    g.line(x, y + h * 0.82, x, y + h, colour, 1.4, dash)
    if label:
        g.text(x + w / 2 + 4, y + h * 0.58, label, 7.5, C["MUTED"])


def resistor_h(g, x, y, w, label, colour=C["BLOCK"], dash=None, h=20):
    g.line(x, y, x + w * 0.2, y, colour, 1.4, dash)
    g.rect(x + w * 0.2, y - h / 2, w * 0.6, h, "#ffffff", colour, 1.2, dash, 1)
    g.line(x + w * 0.8, y, x + w, y, colour, 1.4, dash)
    if label:
        g.text(x + w / 2, y - h / 2 - 4, label, 7.5, C["MUTED"], "middle")


def cap_symbol(g, x, y_top, y_bot, label):
    mid = (y_top + y_bot) / 2
    g.line(x, y_top, x, mid - 6, C["BLOCK"], 1.5)
    g.line(x - 20, mid - 6, x + 20, mid - 6, C["BLOCK"], 2.6)
    g.line(x - 20, mid + 4, x + 20, mid + 4, C["BLOCK"], 2.6)
    g.line(x, mid + 4, x, y_bot, C["BLOCK"], 1.5)
    g.text(x + 26, mid, label, 8, C["MUTED"])


def fan_symbol(g, cx, cy, r, label):
    g.add('<circle cx="%.1f" cy="%.1f" r="%.1f" fill="#f4f7f9" stroke="%s" '
          'stroke-width="1.4"/>' % (cx, cy, r, C["BLOCK"]))
    g.add('<circle cx="%.1f" cy="%.1f" r="3" fill="%s"/>' % (cx, cy, C["BLOCK"]))
    for k in range(3):
        a = k * 120
        g.add('<path d="M %.1f %.1f L %.1f %.1f" stroke="%s" stroke-width="2.4" '
              'transform="rotate(%d %.1f %.1f)"/>'
              % (cx, cy - 4, cx, cy - r + 5, C["BLOCK"], a, cx, cy))
    g.text(cx, cy + r + 11, label, 8, C["INK"], "middle")


def nc_marker(g, x, y, side, label=""):
    dx, dy = DIRV[side]
    ex, ey = x + dx * 16, y + dy * 16
    g.line(ex - 5, ey - 5, ex + 5, ey + 5, C["NC"], 1.8)
    g.line(ex - 5, ey + 5, ex + 5, ey - 5, C["NC"], 1.8)
    if label:
        if side in "LR":
            g.text(ex + dx * 8, ey + 3, label, 7.5, C["NC"],
                   "start" if dx > 0 else "end")
        else:
            g.text(ex + 4, ey + (8 if dy > 0 else -6), label, 7.5, C["NC"])


# ---------------------------------------------------------------------------
# block renderers (internal wiring of each module)
# ---------------------------------------------------------------------------
def draw_ps12(g, blk):
    x, y, w, h = blk["r"]
    # supply terminal -> switch -> fuse -> rail
    g.line(80, 190, 130, 190, C["12V"], 2.2)
    g.add('<circle cx="112" cy="190" r="4" fill="none" stroke="%s" stroke-width="1.6"/>'
          % C["12V"])
    g.text(96, 176, "+", 9, C["12V"], "middle")
    # switch SW1 (dashed: RECOMMENDED)
    g.line(130, 190, 168, 172, C["12V"], 1.7, "13 4 3 4")
    g.add('<circle cx="130" cy="190" r="3" fill="%s"/>' % C["12V"])
    g.add('<circle cx="200" cy="190" r="3" fill="%s"/>' % C["12V"])
    g.line(130, 190, 200, 190, "none", 0)
    g.text(165, 210, "SW1 master switch", 7.5, C["MUTED"], "middle")
    # fuse F1 (dashed: RECOMMENDED)
    g.rect(240, 179, 62, 22, "#ffffff", C["12V"], 1.5, "13 4 3 4", 2)
    g.line(240, 190, 240, 190, C["12V"], 1.7)
    g.line(206, 190, 240, 190, C["12V"], 1.7, "13 4 3 4")
    g.line(302, 190, 350, 190, C["12V"], 1.7, "13 4 3 4")
    g.line(252, 190, 292, 190, C["12V"], 1.3, "13 4 3 4")
    g.text(271, 215, "F1 main fuse", 7.5, C["MUTED"], "middle")
    g.text(x + 30, y + 160, "Protection is RECOMMENDED (dashed)", 7.5, C["MUTED"])
    g.text(x + 30, y + 171, "and TBD whether fitted. Without", 7.5, C["MUTED"])
    g.text(x + 30, y + 182, "them 12 V + goes straight to the rail.", 7.5, C["MUTED"])


def draw_buck(g, blk):
    x, y, w, h = blk["r"]
    g.rect(120, 428, 150, 50, "#eef4f8", C["BLOCK"], 1.2, None, 3)
    g.text(195, 448, "12 V -> about 8 V", 9, C["INK"], "middle", "bold")
    g.text(195, 464, "output TBD: confirm", 7.5, C["MUTED"], "middle")
    g.line(120, 380, 120, 430, C["BLOCK"], 1.5)
    g.line(80, 460, 120, 460, C["BLOCK"], 1.5)
    g.line(270, 440, 340, 440, C["BLOCK"], 1.5)
    g.line(270, 478, 300, 478, C["BLOCK"], 1.5)
    g.line(300, 478, 300, 480, C["BLOCK"], 1.5)
    g.line(300, 480, 340, 480, C["BLOCK"], 1.5)


def draw_ntc(g, blk):
    x, y, w, h = blk["r"]
    g.line(140, 530, 140, 552, C["BLOCK"], 1.5)
    g.rect(128, 552, 24, 38, "#ffffff", C["BLOCK"], 1.4, None, 1)
    g.line(124, 571, 156, 571, C["BLOCK"], 1.6)
    g.text(160, 558, "NTC", 8.5, C["INK"], weight="bold")
    g.text(160, 569, "100 kOhm at 25 C", 7, C["MUTED"])
    g.text(160, 578, "(TBD: measure)", 7, C["MUTED"])
    g.line(140, 590, 140, 600, C["BLOCK"], 1.5)
    g.add('<circle cx="140" cy="600" r="3.4" fill="%s"/>' % C["ANALOG"])
    g.line(140, 600, 340, 600, C["ANALOG"], 1.6)
    g.text(238, 594, "divider node = A7", 7.5, C["ANALOG"], "middle")
    resistor_v(g, 140, 600, 40, "R 4.7 kOhm", w=24)
    g.text(168, 632, "measure to confirm", 6.8, C["MUTED"])
    g.line(140, 640, 140, 650, C["GND"], 2)
    g.text(146, 647, "GND", 7, C["GND"], weight="bold")


def draw_l298n(g, blk):
    x, y, w, h = blk["r"]
    # pull resistor panel (PLANNED, dashed)
    px, py, pw, ph = 330, 772, 156, 190
    g.rect(px, py, pw, ph, "#fbfbfb", C["FAN_A"], 1.3, "8 4", 3)
    g.text(px + 7, py + 14, "PULL RESISTORS - PLANNED,", 7.2, C["FAN_A"], weight="bold")
    g.text(px + 7, py + 24, "NOT FITTED", 7.2, C["FAN_A"], weight="bold")
    rows = [("ENA", "R_PU", "5 V", C["5V"]), ("IN1", "R_PU", "5 V", C["5V"]),
            ("ENB", "R_PU", "5 V", C["5V"]), ("IN3", "R_PU", "5 V", C["5V"]),
            ("IN2", "R_PD", "GND", C["GND"]), ("IN4", "R_PD", "GND", C["GND"])]
    for i, (pin, kind, rail, col) in enumerate(rows):
        ly = py + 44 + i * 18
        g.text(px + 7, ly + 3, pin, 7.5, C["INK"], weight="bold")
        g.line(px + 29, ly, px + 40, ly, C["FAN_A"], 1.2, "8 4")
        g.rect(px + 40, ly - 6, 38, 12, "#ffffff", C["FAN_A"], 1.0, "8 4", 1)
        g.text(px + 59, ly + 2.6, kind, 6.4, C["FAN_A"], "middle")
        g.line(px + 78, ly, px + 96, ly, C["FAN_A"], 1.2, "8 4")
        g.text(px + 100, ly + 3, "to " + rail, 7.5, col, weight="bold")
    g.text(px + 7, py + ph - 6, "value TBD 4.7k..47k", 7, C["MUTED"])

    # fans
    g.text(252, 828, "OUT1/OUT2", 7, C["MUTED"])
    g.line(240, 845, 266, 845, C["FAN_A"], 1.6)
    fan_symbol(g, 212, 845, 28, "FAN A")
    g.text(252, 918, "OUT3/OUT4", 7, C["MUTED"])
    g.line(240, 935, 266, 935, C["FAN_B"], 1.6)
    fan_symbol(g, 212, 935, 28, "FAN B")
    g.text(96, 966, "which fan is the hotend", 7, C["MUTED"])
    g.text(96, 975, "fan: TBD", 7, C["MUTED"])


def draw_mega(g, blk):
    x, y, w, h = blk["r"]
    g.rect(x + 16, y + 58, w - 32, 44, "#eef4f8", C["BLOCK"], 1.0, None, 3)
    g.text(x + w / 2, y + 76, "ATmega2560", 9, C["INK"], "middle", "bold")
    g.text(x + w / 2, y + 91, "Serial1 = D18 / D19", 7.5, C["MUTED"], "middle")


def draw_bts(g, blk):
    x, y, w, h = blk["r"]
    # heater chain inside the block
    g.line(1380, 200, 1380, 262, C["HEATER"], 1.6)
    g.text(1392, 225, "M+", 8, C["HEATER"], weight="bold")
    g.rect(1352, 262, 56, 48, "#ffffff", C["HEATER"], 1.4, "13 4 3 4", 2)
    g.text(1420, 282, "TF1 thermal fuse", 7.5, C["MUTED"])
    g.text(1420, 291, "or cutoff (RECOMMENDED)", 7.5, C["MUTED"])
    g.text(1374, 290, "TF", 7.5, C["HEATER"], "middle")
    g.line(1380, 310, 1380, 330, C["HEATER"], 1.6)
    g.rect(1338, 330, 84, 62, "#fdf1f1", C["HEATER"], 1.5, None, 3)
    g.text(1380, 355, "HEATER", 9, C["HEATER"], "middle", "bold")
    g.text(1380, 368, "12 V", 8, C["HEATER"], "middle")
    g.text(1380, 380, "cartridge", 7.5, C["MUTED"], "middle")
    g.line(1380, 392, 1380, 392, C["HEATER"], 1.6)
    g.text(1392, 404, "M-", 8, C["HEATER"], weight="bold")


def draw_drv(g, blk):
    x, y, w, h = blk["r"]
    g.rect(1330, 478, 160, 46, "#f3eef9", C["STEPPER"], 1.0, None, 3)
    g.text(1410, 496, "DRV8825", 9.5, C["STEPPER"], "middle", "bold")
    g.text(1410, 512, "chip text unconfirmed (TBD)", 7, C["MUTED"], "middle")
    # coils
    for (label, ay, by) in (("COIL A", 545, 565), ("COIL B", 625, 645)):
        g.rect(1400, ay - 12, 118, 44, "#f7f4fb", C["STEPPER"], 1.3, None, 3)
        g.text(1459, ay + 8, label, 9, C["STEPPER"], "middle", "bold")
        g.text(1459, ay + 20, "1A/1B" if label == "COIL A" else "2A/2B", 7.5, C["MUTED"],
               "middle")
    g.line(1340, 545, 1400, 545, C["STEPPER"], 1.4)
    g.line(1340, 565, 1400, 565, C["STEPPER"], 1.4)
    g.line(1340, 625, 1400, 625, C["STEPPER"], 1.4)
    g.line(1340, 645, 1400, 645, C["STEPPER"], 1.4)
    for lbl, yy in (("1A", 548), ("1B", 568), ("2A", 628), ("2B", 648)):
        g.text(1344, yy, lbl, 7.5, C["STEPPER"])
    g.text(1214, 762, "motor current TBD", 7, C["MUTED"])


def draw_esp(g, blk):
    x, y, w, h = blk["r"]
    g.rect(1392, 815, 130, 150, "#eaf5f6", C["UART"], 1.2, None, 4)
    g.text(1457, 875, "ESP32", 10, C["UART"], "middle", "bold")
    g.text(1457, 889, "DevKit", 8, C["MUTED"], "middle")
    g.text(1457, 903, "USB power", 7.5, C["MUTED"], "middle")
    # 1 kOhm -> J
    g.line(1200, 830, 1224, 830, C["UART"], 1.6)
    resistor_h(g, 1224, 830, 78, "1 kOhm", C["UART"], None, 16)
    g.line(1302, 830, 1330, 830, C["UART"], 1.6)
    g.add('<circle cx="1330" cy="830" r="3.4" fill="%s"/>' % C["UART"])
    g.text(1318, 822, "J", 8, C["UART"], "middle", "bold")
    # J -> GPIO16
    g.poly([(1330, 830), (1362, 830), (1362, 880), (1392, 880)], C["UART"], 1.6)
    # J -> 2 kOhm -> GND
    resistor_v(g, 1330, 840, 60, "2 kOhm", C["UART"], None, 16)
    g.poly([(1330, 900), (1330, 940), (1450, 940), (1450, 990)], C["GND"], 2)
    g.text(1338, 934, "GND", 7.5, C["GND"])
    # GPIO17 -> 330 Ohm -> block edge
    g.poly([(1392, 920), (1352, 920), (1352, 860), (1310, 860)], C["UART"], 1.6)
    resistor_h(g, 1232, 860, 78, "330 Ohm", C["UART"], None, 16)
    g.line(1200, 860, 1232, 860, C["UART"], 1.6)


RENDER = {"PS12": draw_ps12, "BUCK": draw_buck, "NTC": draw_ntc, "L298N": draw_l298n,
          "MEGA": draw_mega, "BTS7960": draw_bts, "DRV8825": draw_drv, "ESP32": draw_esp}


def draw_block(g, name, blk):
    x, y, w, h = blk["r"]
    g.rect(x, y, w, h, C["BLOCK_FILL"], C["BLOCK"], 1.8, None, 5)
    g.rect(x, y, w, 22, "#eceff1", C["BLOCK"], 1.0, None, 5)
    g.text(x + 9, y + 15, blk["title"], 9.5, C["BLOCK"], weight="bold")
    if blk.get("sub"):
        g.text(x + w - 9, y + 33, blk["sub"], 7, C["MUTED"], "end")
    RENDER[name](g, blk)


def draw_pin_labels(g, name, blk):
    x, y, w, h = blk["r"]
    for pin, (side, pos, label) in blk["pins"].items():
        if not label:
            continue
        if side == "L":
            g.text(x + 7, pos + 3, label, 8, C["INK"])
        elif side == "R":
            g.text(x + w - 7, pos + 3, label, 8, C["INK"], "end")
        elif side == "T":
            g.text(pos + 7, y + 31 + tw(label, 7.5), label, 7.5, C["INK"], "start",
                   rotate=-90)
        else:
            g.text(pos + 2.6, y + h - 8, label, 7.5, C["INK"], "start", rotate=-90)


# ---------------------------------------------------------------------------
# routing
# ---------------------------------------------------------------------------
def route_wire(g, colour, dash, sw, p1, s1, p2, s2, slot):
    x1, y1 = p1
    x2, y2 = p2
    d1, d2 = DIRV[s1], DIRV[s2]
    a1 = (x1 + d1[0] * STUB, y1 + d1[1] * STUB)
    a2 = (x2 + d2[0] * STUB, y2 + d2[1] * STUB)

    if s1 in "LR" and s2 in "LR":
        lo, hi = sorted((a1[0], a2[0]))
        lane = (lo + hi) / 2 + (slot - 2.5) * 11
        pts = [p1, a1, (lane, a1[1]), (lane, a2[1]), a2, p2]
    elif s1 in "TB" and s2 in "TB":
        lo, hi = sorted((a1[1], a2[1]))
        lane = (lo + hi) / 2 + (slot - 2.5) * 11
        pts = [p1, a1, (a1[0], lane), (a2[0], lane), a2, p2]
    else:
        if s1 in "LR":
            lane_x = a1[0] + d1[0] * (slot * 12 + 4)
            lane_y = a2[1] + d2[1] * (STUB + 6 + slot * 13)
            pts = [p1, a1, (lane_x, a1[1]), (lane_x, lane_y), (a2[0], lane_y), a2, p2]
        else:
            lane_y = a1[1] + d1[1] * (slot * 12 + 4)
            lane_x = a2[0] + d2[0] * (STUB + 6 + slot * 13)
            pts = [p1, a1, (a1[0], lane_y), (lane_x, lane_y), (lane_x, a2[1]), a2, p2]

    clean = [pts[0]]
    for p in pts[1:]:
        if abs(p[0] - clean[-1][0]) > 0.4 or abs(p[1] - clean[-1][1]) > 0.4:
            clean.append(p)
    g.poly(clean, colour, sw, dash)
    return clean


def inside_block(x, y):
    for blk in BLOCKS.values():
        bx, by, bw, bh = blk["r"]
        if bx - 3 <= x <= bx + bw + 3 and by - 3 <= y <= by + bh + 3:
            return True
    return False


def net_tag(g, pts, net, colour):
    """net name on the longest segment that does not run through a block"""
    best, blen = None, -1
    for i in range(len(pts) - 1):
        (x1, y1), (x2, y2) = pts[i], pts[i + 1]
        if inside_block((x1 + x2) / 2, (y1 + y2) / 2):
            continue
        L = abs(x2 - x1) + abs(y2 - y1)
        if L > blen:
            best, blen = ((x1, y1), (x2, y2)), L
    if not best or blen < 34:
        return
    (x1, y1), (x2, y2) = best
    mx, my = (x1 + x2) / 2, (y1 + y2) / 2
    if abs(x2 - x1) > abs(y2 - y1):
        g.text(mx, my - 4, net, 6.8, colour, "middle", bg=True)
    else:
        g.text(mx + 2.6, my + tw(net, 6.8) / 2, net, 6.8, colour, "start", rotate=-90,
               bg=True)


def draw_buses(g):
    for key, (y, colour, label) in BUSES.items():
        g.line(22, y, 1567, y, colour, 3.0)
        g.text(92, y - 7, label, 8.5, colour, weight="bold")


# ---------------------------------------------------------------------------
# frame, legend, TBD box, title block
# ---------------------------------------------------------------------------
def draw_frame(g, today):
    g.rect(20, 14, 1547, 62, "#f5f7f8", C["BLOCK"], 1.6, None, 4)
    g.text(34, 40, "3awedlou wiring v2", 21, C["BLOCK"], weight="bold")
    g.text(34, 60, "PET recycling extruder - wiring diagram, A3 landscape. "
                   "Generated %s from docs/wiring-netlist.csv." % today, 9, C["MUTED"])
    g.text(1546, 40, "Derived from firmware config.h", 9, C["INK"], "end")
    g.text(1546, 53, "and the owner's wiring notes.", 9, C["INK"], "end")
    g.text(1546, 66, "NOT verified against the physical machine.", 9, C["12V"], "end",
           "bold")
    g.rect(11, 5, mm_px(MM_W) - 22, mm_px(MM_H) - 10, "none", "#9aa4aa", 1.0)


def mm_px(mm):
    return mm * 96.0 / 25.4


def draw_legend(g):
    x, y, w, h = 20, 1028, 700, 88
    g.rect(x, y, w, h, "#f5f7f8", C["BLOCK"], 1.2, None, 4)
    g.text(x + 10, y + 16, "LEGEND", 9, C["BLOCK"], weight="bold")
    g.text(x + 10, y + 32, "line style = status", 8, C["MUTED"])
    styles = [("FITTED", "wired / confirmed"),
              ("PLANNED", "not fitted yet"),
              ("RECOMMENDED", "TBD whether fitted")]
    for i, (st, note) in enumerate(styles):
        ly = y + 48 + i * 13
        dash, sw = STYLE[st]
        g.line(x + 78, ly, x + 132, ly, C["INK"], sw + 0.4, dash)
        g.text(x + 140, ly + 3, "%s - %s" % (st, note), 7.5, C["INK"])
    g.text(x + 300, y + 32, "colour = signal group", 8, C["MUTED"])
    cols = [("+12 V", C["12V"]), ("+5 V", C["5V"]), ("GND", C["GND"]),
            ("heater drive", C["HEATER"]), ("stepper", C["STEPPER"]),
            ("fan A", C["FAN_A"]), ("fan B", C["FAN_B"]), ("UART link", C["UART"]),
            ("analog / other", C["ANALOG"])]
    for i, (name, col) in enumerate(cols):
        cx = x + 300 + (i % 3) * 135
        cy = y + 48 + (i // 3) * 13
        g.line(cx, cy, cx + 26, cy, col, 3.2)
        g.text(cx + 32, cy + 3, name, 7.5, C["INK"])
    g.text(x + 300, y + 90 - 6, "Every wire also carries its net name: colour is a second "
                                "cue only. Same net name = same node.", 7, C["MUTED"])


def draw_tbd(g):
    x, y, w, h = 736, 1028, 831, 88
    g.rect(x, y, w, h, "#fff8e6", "#b26a00", 1.3, "13 4 3 4", 4)
    g.text(x + 10, y + 16, "TODO / TBD  (nothing here is a chosen value)", 9, "#8d5300",
           weight="bold")
    half = (len(TBD) + 1) // 2
    for i, item in enumerate(TBD):
        col, row = i // half, i % half
        g.text(x + 10 + col * 412, y + 34 + row * 11.5, "- " + item, 7.2, "#5d4200")


# ---------------------------------------------------------------------------
def main(argv):
    if not os.path.exists(NETLIST):
        print("missing " + NETLIST)
        return 2
    with open(NETLIST, newline="", encoding="utf-8") as fh:
        rows = [r for r in csv.DictReader(fh) if r.get("id")]

    today = datetime.date.today().isoformat()
    g = Svg()
    g.add('<?xml version="1.0" encoding="UTF-8"?>')
    g.add('<svg xmlns="http://www.w3.org/2000/svg" width="%dmm" height="%dmm" '
          'viewBox="0 0 %d %d">' % (MM_W, MM_H, PAGE_W, PAGE_H))
    g.add('<rect x="0" y="0" width="%d" height="%d" fill="#ffffff"/>' % (PAGE_W, PAGE_H))
    draw_frame(g, today)

    # blocks
    for name, blk in BLOCKS.items():
        draw_block(g, name, blk)

    # group signal wires so the router can space its lanes
    groups = {}
    for row in rows:
        rid = row["id"]
        if rid in INTERNAL or rid in BUS_ROWS:
            continue
        if row["to_part"].strip() in BUSES or row["from_part"].strip() in BUSES:
            continue
        key = tuple(sorted((row["from_part"].strip(), row["to_part"].strip())))
        groups.setdefault(key, []).append(rid)

    draw_buses(g)

    drawn, unknown = [], []
    for row in rows:
        rid = row["id"]
        net = row["net"].strip()
        colour = NET_COLOUR.get(net, C["INK"])
        dash, sw = STYLE.get(row["status"].strip(), (None, 1.5))
        if rid in INTERNAL:
            continue
        if rid in BUS_ROWS:
            spec = BUS_ROWS[rid]
            if "pin" in spec:
                part, pin = spec["pin"]
            else:
                part, pin = ((row["from_part"], row["from_pin"]) if
                             row["to_part"].strip() in BUSES else
                             (row["to_part"], row["to_pin"]))
            x, y, side, _ = pin_at(part, pin)
            bus_y = BUSES[row["to_part"].strip() if row["to_part"].strip() in BUSES
                          else row["from_part"].strip()][0]
            d = DIRV[side]
            a = (x + d[0] * STUB, y + d[1] * STUB)
            pts = [a, (a[0], spec["lane"]), (spec["x"], spec["lane"]), (spec["x"], bus_y)]
            g.poly(pts, colour, sw, dash)
            g.dot(spec["x"], bus_y, 3.4, colour)
            drawn.append(rid)
            continue
        if row["to_part"].strip() == "NC" or row["from_part"].strip() == "NC":
            part, pin = ((row["from_part"], row["from_pin"]) if
                         row["to_part"].strip() == "NC" else
                         (row["to_part"], row["to_pin"]))
            x, y, side, _ = pin_at(part, pin)
            nc_marker(g, x, y, side, "NC")
            drawn.append(rid)
            continue
        try:
            p1 = pin_at(row["from_part"], row["from_pin"])
            p2 = pin_at(row["to_part"], row["to_pin"])
        except KeyError as exc:
            unknown.append("%s (%s)" % (rid, exc))
            continue
        key = tuple(sorted((row["from_part"].strip(), row["to_part"].strip())))
        idx = groups[key].index(rid)
        slot = idx
        pts = route_wire(g, colour, dash, sw, (p1[0], p1[1]), p1[2],
                         (p2[0], p2[1]), p2[2], slot)
        net_tag(g, pts, net, colour)
        drawn.append(rid)

    for name, blk in BLOCKS.items():
        draw_pin_labels(g, name, blk)

    draw_legend(g)
    draw_tbd(g)
    g.add("</svg>")

    with open(SVG_OUT, "w", encoding="utf-8", newline="\n") as fh:
        fh.write("\n".join(g.parts))

    print("wrote " + SVG_OUT)
    print("wire rows: %d drawn, %d internal (drawn inside a block)"
          % (len(drawn), len(INTERNAL)))
    if unknown:
        print("UNRESOLVED ROWS: " + "; ".join(unknown))
        return 1

    if "--svg" in argv:
        return 0
    pdf_ok = make_pdf(SVG_OUT, PDF_OUT)
    if pdf_ok:
        png = os.path.join(tempfile.gettempdir(), "schematic-v2-preview.png")
        try:
            subprocess.run(["pdftoppm", "-r", "110", "-png", "-singlefile",
                            PDF_OUT, png[:-4]], check=True)
            print("preview PNG: " + png)
        except Exception as exc:
            print("PNG conversion skipped: %s" % exc)
    return 0


def draw_net_marker(g, row, colour):
    """a dashed stub + tag for a wire drawn inside a block"""
    part, pin = row["from_part"].strip(), row["from_pin"].strip()
    if (part, pin) not in PINS:
        return
    x, y, side, _ = PINS[(part, pin)]
    d = DIRV[side]
    ex, ey = x + d[0] * 10, y + d[1] * 10
    g.dot(ex, ey, 2.4, colour)


def make_pdf(svg_path, pdf_path):
    chrome = None
    for cand in (r"C:\Program Files\Google\Chrome\Application\chrome.exe",
                 r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
                 r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
                 "/usr/bin/google-chrome", "/usr/bin/chromium",
                 "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"):
        if os.path.exists(cand):
            chrome = cand
            break
    if not chrome:
        print("no Chrome/Edge found: SVG written, PDF not produced")
        return False
    with open(svg_path, "r", encoding="utf-8") as fh:
        svg = fh.read()
    svg = svg.split("?>", 1)[1] if svg.startswith("<?xml") else svg
    html = ("<!doctype html><meta charset='utf-8'><style>"
            "@page{size:A3 landscape;margin:0}"
            "html,body{margin:0;padding:0}"
            "svg{display:block;width:%dmm;height:%dmm}"
            "</style>%s" % (MM_W, MM_H, svg))
    tmp = os.path.join(tempfile.gettempdir(), "schematic-v2.html")
    with open(tmp, "w", encoding="utf-8") as fh:
        fh.write(html)
    cmd = [chrome, "--headless=new", "--disable-gpu", "--no-first-run",
           "--no-default-browser-check", "--no-pdf-header-footer",
           "--print-to-pdf=" + pdf_path, "--virtual-time-budget=4000",
           "file:///" + tmp.replace("\\", "/")]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if not os.path.exists(pdf_path):
        print("PDF generation failed: " + (res.stderr or "")[-600:])
        return False
    print("wrote " + pdf_path)
    return True


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
