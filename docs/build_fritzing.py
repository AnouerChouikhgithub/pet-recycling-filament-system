#!/usr/bin/env python3
# ASCII only (the repository asks for it).
"""Build the v2 wiring picture as an editable Fritzing sketch.

Reads docs/wiring-netlist.csv, places one real Fritzing library part per
component, routes every connection as Fritzing wires, writes
"Schematic Diagram v2.fzz", then renders it with Fritzing's own command line
(-svg) and wraps the result in an A3 landscape sheet.

Nothing here invents a value: every part, pin and connection comes from the
CSV or from the installed parts library. Unknown values stay "TBD" as text.

Usage:
    py docs/build_fritzing.py --report     # geometry only, no files written
    py docs/build_fritzing.py              # .fzz + render + PDF + PNG
    py docs/build_fritzing.py --no-render  # .fzz only
"""

import csv
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile
import datetime
import xml.etree.ElementTree as ET
from xml.sax.saxutils import escape

HERE = os.path.dirname(os.path.abspath(__file__))
CSV_PATH = os.path.join(HERE, "wiring-netlist.csv")
FZZ_PATH = os.path.join(HERE, "Schematic Diagram v2.fzz")
PDF_PATH = os.path.join(HERE, "Schematic Diagram v2 bb.pdf")
PNG_PATH = os.path.join(HERE, "Schematic Diagram v2 bb.png")
Z1_PANEL = os.path.join(HERE, "Schematic Diagram v2 panel.svg")

# A3 landscape at 90 dpi: drawing units are 1/90 inch (the Fritzing unit).
PAGE_W, PAGE_H = 1587.0, 1122.0
MARGIN = 26.0

NS = "{http://www.w3.org/2000/svg}"
ET.register_namespace("", "http://www.w3.org/2000/svg")


# ---------------------------------------------------------------- the library
def find_library():
    env = os.environ.get("FRITZING_PARTS")
    cands = []
    if env:
        cands.append(env)
    local = os.environ.get("LOCALAPPDATA") or ""
    appdata = os.environ.get("APPDATA") or ""
    for base in (local, appdata):
        if base:
            cands += [
                os.path.join(base, "Programs", "Fritzing", "fritzing-parts"),
                os.path.join(base, "Fritzing", "fritzing-parts"),
            ]
    cands += [
        r"C:\Program Files\Fritzing\fritzing-parts",
        r"C:\Program Files (x86)\Fritzing\fritzing-parts",
        "/usr/share/fritzing/fritzing-parts",
        "/usr/local/share/fritzing/fritzing-parts",
    ]
    for c in cands:
        if c and os.path.isdir(os.path.join(c, "core")):
            return c
    return None


LIB = find_library()


def find_fritzing():
    if not LIB:
        return None
    root = os.path.dirname(LIB)
    for name in ("Fritzing.exe", "fritzing"):
        p = os.path.join(root, name)
        if os.path.isfile(p):
            return p
    return None


# ------------------------------------------------------------- svg measuring
def _mul(a, b):
    return (
        a[0] * b[0] + a[2] * b[1],
        a[1] * b[0] + a[3] * b[1],
        a[0] * b[2] + a[2] * b[3],
        a[1] * b[2] + a[3] * b[3],
        a[0] * b[4] + a[2] * b[5] + a[4],
        a[1] * b[4] + a[3] * b[5] + a[5],
    )


def _transform(text):
    m = (1, 0, 0, 1, 0, 0)
    for fn, args in re.findall(r"(\w+)\s*\(([^)]*)\)", text or ""):
        v = [float(x) for x in re.split(r"[,\s]+", args.strip()) if x]
        if fn == "translate":
            n = (1, 0, 0, 1, v[0], v[1] if len(v) > 1 else 0.0)
        elif fn == "scale":
            n = (v[0], 0, 0, v[1] if len(v) > 1 else v[0], 0, 0)
        elif fn == "matrix" and len(v) == 6:
            n = tuple(v)
        elif fn == "rotate":
            import math

            a = math.radians(v[0])
            c, s = math.cos(a), math.sin(a)
            n = (c, s, -s, c, 0, 0)
            if len(v) == 3:
                n = _mul(_mul((1, 0, 0, 1, v[1], v[2]), n), (1, 0, 0, 1, -v[1], -v[2]))
        else:
            continue
        m = _mul(m, n)
    return m


def _unit_factor(root):
    """SVG user units -> Fritzing units (1/90 inch)."""
    w = root.get("width") or ""
    vb = root.get("viewBox") or ""
    m = re.match(r"([\d.]+)\s*(px|in|mm|pt)?", w)
    v = re.split(r"[,\s]+", vb.strip()) if vb else []
    if not m or len(v) < 4:
        return 1.0
    val = float(m.group(1))
    unit = m.group(2) or "px"
    inches = {"px": 1 / 72.0, "in": 1.0, "mm": 1 / 25.4, "pt": 1 / 72.0}[unit] * val
    vbw = float(v[2])
    return (inches * 90.0) / vbw if vbw else 1.0


def _anchor(el, m):
    """First drawable anchor inside el, with matrix m applied. None if empty."""
    mm = _mul(m, _transform(el.get("transform"))) if el.get("transform") else m
    tag = el.tag.replace(NS, "")
    if tag == "circle" or tag == "ellipse":
        return (mm[0] * float(el.get("cx", 0)) + mm[2] * float(el.get("cy", 0)) + mm[4],
                mm[1] * float(el.get("cx", 0)) + mm[3] * float(el.get("cy", 0)) + mm[5])
    if tag in ("rect", "image", "use"):
        x = float(el.get("x", 0)) + float(el.get("width", 0)) / 2.0
        y = float(el.get("y", 0)) + float(el.get("height", 0)) / 2.0
        return (mm[0] * x + mm[2] * y + mm[4], mm[1] * x + mm[3] * y + mm[5])
    if tag == "path":
        m2 = re.search(r"[Mm]\s*(-?[\d.]+)[,\s]+(-?[\d.]+)", el.get("d") or "")
        if m2:
            x, y = float(m2.group(1)), float(m2.group(2))
            return (mm[0] * x + mm[2] * y + mm[4], mm[1] * x + mm[3] * y + mm[5])
    for ch in el:
        got = _anchor(ch, mm)
        if got is not None:
            return got
    return None


def svg_pins(path):
    """{connector number as str: (x, y)} in Fritzing units from the part origin."""
    root = ET.parse(path).getroot()
    f = _unit_factor(root)
    out = {}

    def walk(el, m):
        mm = _mul(m, _transform(el.get("transform"))) if el.get("transform") else m
        mo = re.match(r"connector(\d+)(?:pin)?$", el.get("id") or "")
        if mo and mo.group(1) not in out:
            got = _anchor(el, m)
            if got is not None:
                out[mo.group(1)] = got
        for ch in el:
            walk(ch, mm)

    walk(root, (1, 0, 0, 1, 0, 0))
    return {k: (round(v[0] * f, 4), round(v[1] * f, 4)) for k, v in out.items()}


def svg_size(path):
    root = ET.parse(path).getroot()
    f = _unit_factor(root)
    v = re.split(r"[,\s]+", (root.get("viewBox") or "").strip())
    if len(v) < 4:
        return (0.0, 0.0)
    return (round(float(v[2]) * f, 3), round(float(v[3]) * f, 3))


# -------------------------------------------------------------- part records
class Part:
    def __init__(self, key, fzp_name, title, pins, note=""):
        self.key = key
        self.fzp_name = fzp_name
        self.title = title
        self.note = note
        self.path = os.path.join(LIB, "core", fzp_name + ".fzp")
        root = ET.parse(self.path).getroot()
        self.module_id = root.get("moduleId")
        bb = root.find("views/breadboardView")
        layers = bb.find("layers")
        self.layer = "breadboard"
        lay = layers.find("layer")
        if lay is not None and lay.get("layerId"):
            self.layer = lay.get("layerId")
        image = layers.get("image") or ""
        self.image = os.path.join(LIB, "svg", "core", image)
        self.size = svg_size(self.image) if os.path.isfile(self.image) else (0.0, 0.0)
        self.pins_xy = svg_pins(self.image) if os.path.isfile(self.image) else {}
        self.csv_pins = pins          # csv pin name -> connector number (str)
        self.x = 0.0
        self.y = 0.0
        self.model = None
        self.conn = {}                # csv pin -> connector id string ("connector312")
        for csv_pin, num in pins.items():
            self.conn[csv_pin] = "connector" + str(num)

    def pin_xy(self, csv_pin):
        num = str(self.csv_pins[csv_pin])
        if num not in self.pins_xy:
            raise SystemExit("part %s has no artwork position for connector %s" % (self.key, num))
        dx, dy = self.pins_xy[num]
        return (self.x + dx, self.y + dy)

    def rect(self):
        return (self.x, self.y, self.x + self.size[0], self.y + self.size[1])

    def exit_dir(self, csv_pin):
        num = str(self.csv_pins[csv_pin])
        dx, dy = self.pins_xy[num]
        w, h = self.size
        dist = {"L": dx, "R": w - dx, "T": dy, "B": h - dy}
        return min(dist, key=lambda k: dist[k])


def build_parts():
    p = {}
    # part name in the CSV -> library part, visible label, csv pin -> connector no.
    p["PS12"] = Part("PS12", "Power plug", "PS1 12V in", {"12V": 1, "0V": 0})
    p["SW1"] = Part("SW1", "basic-toggle-switch", "SW1 switch", {"IN": 1, "OUT": 0})
    p["F1"] = Part("F1", "sparkfun-passives-fuse-x20mm", "F1 fuse", {"IN": 0, "OUT": 2})
    p["TF1"] = Part("TF1", "sparkfun-passives-fuse-x20mm", "TF1 thermal fuse*", {"IN": 0, "OUT": 2})
    p["BTS7960"] = Part(
        "BTS7960", "Dual_VNH2SP30_Motor_Driver_23a2baa_2", "U2 BTS7960*",
        {"B+": 5, "B-": 6, "VCC": 7, "GND": 8, "R_EN": 0, "L_EN": 14, "LPWM": 11, "RPWM": 3,
         "M+": 20, "M-": 15, "R_IS": 4, "L_IS": 10},
        note="VNH2SP30 module artwork stands in for the BTS7960 (IBT-2) module",
    )
    p["HEATER"] = Part("HEATER", "screw_terminal_2_200mil", "HTR1 heater", {"+": 0, "-": 1})
    p["DRV8825"] = Part(
        "DRV8825", "DRV8825_breakout_1be7926_002", "U4 DRV8825",
        {"VMOT": 140, "GND": 141, "GNDL": 147, "VDD": 146, "DIR": 137, "STEP": 136,
         "SLP": 135, "RES": 134, "MS1": 131, "MS2": 132, "MS3": 133, "ENA": 130,
         "1A": 144, "1B": 145, "2A": 143, "2B": 142},
    )
    p["STEPPER"] = Part("STEPPER", "stepper_motor_bipolar", "M1 stepper",
                        {"A+": 0, "A-": 1, "B+": 2, "B-": 3})
    p["L298N"] = Part(
        "L298N", "sparkfun-poweric-l298_bridge_driver-", "U3 L298N*",
        {"12V": 5, "GND": 0, "5V": 11, "ENA": 7, "IN1": 6, "IN2": 8, "IN3": 12,
         "IN4": 14, "ENB": 13, "OUT1": 3, "OUT2": 4, "OUT3": 15, "OUT4": 16},
        note="bare L298N IC artwork stands in for the L298N module board",
    )
    p["FAN_A"] = Part("FAN_A", "dc_motor", "FAN_A*", {"+": 0, "-": 1})
    p["FAN_B"] = Part("FAN_B", "dc_motor", "FAN_B*", {"+": 0, "-": 1})
    p["ESP32"] = Part(
        "ESP32", "Heltec_WiFi_LoRa_32_V2", "U1 ESP32*",
        {"GPIO16": 35, "GPIO17": 34, "GND": 17},
        note="Heltec WiFi LoRa 32 V2 artwork stands in for the ESP32 DevKit; GPIO16/GPIO17 are real pins of it",
    )
    p["MEGA"] = Part(
        "MEGA", "Arduino_ADK_MEGA_2560-Rev3(icsp)", "MEGA1",
        {"D2": 312, "D3": 313, "D4": 314, "D5": 315, "D6": 316, "D7": 317,
         "D10": 287, "D11": 286, "D12": 285, "D13": 284,
         "D18": 71, "D19": 70,
         "D24": 466, "D26": 468, "D28": 470, "D30": 472, "D44": 486, "D45": 487,
         "A7": 15, "5V": 306, "GND": 307, "DC_IN_PLUS": 309, "DC_IN_MINUS": 308},
        note="DC_IN_PLUS is the VIN pin: this part has no DC-jack connector",
    )
    p["BUCK"] = Part("BUCK", "RioRand_LM2596_94ce9810d0922bc731e2f315085d46ab_1", "U5 LM2596 8V?",
                     {"IN+": 0, "IN-": 1, "OUT+": 2, "OUT-": 3})
    p["CAP1"] = Part("CAP1", "capacitor_electrolytic_large", "C1 value?", {"+": 1, "-": 0})
    p["NTC"] = Part("NTC", "thermistor_300mil", "TH1 100k?", {"TOP": 0, "BOT": 1})
    p["R_4K7"] = Part("R_4K7", "resistor_5band", "R2 4k7", {"1": 0, "2": 1})
    p["R_1K"] = Part("R_1K", "resistor_5band", "R3 1k", {"1": 0, "2": 1})
    p["R_2K"] = Part("R_2K", "resistor_5band", "R4 2k", {"1": 0, "2": 1})
    p["R_330"] = Part("R_330", "resistor_5band", "R5 330R", {"1": 0, "2": 1})
    for key, label in (
        ("R_PU_ENA", "R6 ENA pull-up (P)"),
        ("R_PU_IN1", "R7 IN1 pull-up (P)"),
        ("R_PU_ENB", "R8 ENB pull-up (P)"),
        ("R_PU_IN3", "R9 IN3 pull-up (P)"),
        ("R_PD_IN2", "R10 IN2 pull-down (P)"),
        ("R_PD_IN4", "R11 IN4 pull-down (P)"),
    ):
        p[key] = Part(key, "resistor_5band", label, {"1": 0, "2": 1})
    return p


# ------------------------------------------------------------------- layout
# Top-left corner of each part, in Fritzing units. Tuned by hand so that no two
# parts overlap and the wire channels between them stay clear.
LAYOUT = {
    # power entry, top left
    "PS12": (60, 90),
    "SW1": (70, 200),
    "F1": (40, 300),
    # heater chain, top middle
    "BTS7960": (430, 60),
    "TF1": (620, 100),
    "HEATER": (730, 105),
    # fans, top right
    "L298N": (1000, 60),
    "FAN_A": (1180, 40),
    "FAN_B": (1180, 160),
    # stepper and power conversion, middle
    "DRV8825": (430, 330),
    "STEPPER": (540, 300),
    "BUCK": (720, 380),
    "CAP1": (920, 340),
    "ESP32": (1180, 330),
    # Mega and its small parts, bottom
    "MEGA": (150, 640),
    "NTC": (640, 700),
    "R_4K7": (720, 706),
    "R_1K": (640, 800),
    "R_2K": (640, 860),
    "R_330": (760, 860),
    "R_PU_ENA": (1080, 640),
    "R_PU_IN1": (1080, 700),
    "R_PU_ENB": (1080, 760),
    "R_PU_IN3": (1080, 820),
    "R_PD_IN2": (1240, 700),
    "R_PD_IN4": (1240, 760),
}


# --------------------------------------------------------------- net colours
# Distinct colour per signal group, as asked for in the brief.
NET_COLOUR = {
    "12V_SW": "#d40000",
    "12V_RAIL": "#d40000",
    "8V_TBD": "#d40000",
    "GND": "#000000",
    "+5V": "#f07800",
    "HEATER_A": "#7b1fa2",
    "HEATER_B": "#7b1fa2",
    "SIG_HEATER_EN": "#ba68c8",
    "SIG_HEATER_PWM": "#ba68c8",
    "SIG_STEP_DIR": "#2e7d32",
    "SIG_STEP_PULSE": "#2e7d32",
    "SIG_STEP_CFG": "#81c784",
    "COIL_A": "#1b5e20",
    "COIL_B": "#1b5e20",
    "THERM_SUPPLY": "#00695c",
    "THERM_SENSE": "#00897b",
    "SIG_FAN_A_PWM": "#1565c0",
    "SIG_FAN_A_DIR": "#42a5f5",
    "SIG_FAN_B_PWM": "#0d47a1",
    "SIG_FAN_B_DIR": "#64b5f6",
    "FAN_A": "#0277bd",
    "FAN_B": "#0277bd",
    "PULLUP_FAN_A": "#9e9e9e",
    "PULLUP_FAN_B": "#9e9e9e",
    "UART_MEGA_TX": "#c8a800",
    "UART_MEGA_RX": "#c8a800",
    "UART_DIV_NODE": "#c8a800",
    "UART_TO_ESP": "#c8a800",
    "UART_FROM_ESP": "#c8a800",
}
DEFAULT_COLOUR = "#555555"

RAIL_PARTS = {"RAIL12", "RAIL5V", "RAILGND", "J_UART"}


# ------------------------------------------------------------- the netlist
def load_netlist():
    rows = []
    with open(CSV_PATH, newline="", encoding="utf-8") as fh:
        for row in csv.DictReader(fh):
            rows.append(row)
    return rows


class Nodes:
    def __init__(self):
        self.parent = {}

    def add(self, n):
        self.parent.setdefault(n, n)

    def find(self, n):
        self.add(n)
        while self.parent[n] != n:
            self.parent[n] = self.parent[self.parent[n]]
            n = self.parent[n]
        return n

    def union(self, a, b):
        ra, rb = self.find(a), self.find(b)
        if ra != rb:
            self.parent[rb] = ra

    def groups(self):
        out = {}
        for n in list(self.parent):
            out.setdefault(self.find(n), []).append(n)
        return out


def csv_nets(rows):
    """Group CSV rows into electrical nets (pseudo parts join them)."""
    g = Nodes()
    edges = []
    for r in rows:
        a = _node(r["from_part"], r["from_pin"])
        b = _node(r["to_part"], r["to_pin"])
        if b[1] == "NC" or b[0] == "NC":
            continue
        g.add(a)
        g.add(b)
        g.union(a, b)
        edges.append(r)
    return g, edges


def _node(part, pin):
    """All pins of a bus pseudo-part are one node (a rail has one wire)."""
    if part in RAIL_PARTS:
        return (part, "*")
    return (part, pin)


# --------------------------------------------------------------- the router
def seg_line(a, b):
    return (a, b)


def _inside(rect, pt, pad=1.0):
    return (rect[0] - pad <= pt[0] <= rect[2] + pad
            and rect[1] - pad <= pt[1] <= rect[3] + pad)


def crosses_rect(p, q, rect, pad=2.0):
    x0, y0, x1, y1 = rect[0] - pad, rect[1] - pad, rect[2] + pad, rect[3] + pad
    ax, ay = p
    bx, by = q
    if abs(ay - by) < 0.01:  # horizontal
        lo, hi = sorted((ax, bx))
        return y0 < ay < y1 and lo < x1 and hi > x0
    if abs(ax - bx) < 0.01:  # vertical
        lo, hi = sorted((ay, by))
        return x0 < ax < x1 and lo < y1 and hi > y0
    return False


class Router:
    def __init__(self, parts):
        self.parts = parts
        self.rects = [(k, p.rect()) for k, p in parts.items()]
        self.segments = []   # (net, colour, p0, p1)
        self.used_spines = []   # (y, x0, x1)
        self.warnings = []

    def blocked(self, p, q, ignore=()):
        """First part whose body the segment runs through, or None.

        A part is only excused for the segment that actually reaches one of its
        pins: a wire that merely passes over the body is sent around it, even
        when the wire belongs to the same net as one of those pins.
        """
        for key, rect in self.rects:
            if crosses_rect(p, q, rect):
                if key in ignore and (_inside(rect, p) or _inside(rect, q)):
                    continue
                return key
        return None

    def free_y(self, x0, x1, y, ignore):
        for key, rect in self.rects:
            if key in ignore:
                continue
            if rect[1] < y < rect[3] and x0 < rect[2] and x1 > rect[0]:
                return False
        return True

    def l_route(self, a, b, lane, ignore):
        """Short orthogonal path between two points, picking the clear side.

        Tries the two L shapes and a few wider detours so a wire can go around
        a part instead of through it.
        """
        if abs(a[0] - b[0]) < 1.0 or abs(a[1] - b[1]) < 1.0:
            return [a, b]

        def cost(path):
            return sum(1 for i in range(len(path) - 1)
                       if self.blocked(path[i], path[i + 1], ignore))

        base = lane * 8.0
        best = None
        for step in (0.0, 12.0, -12.0, 24.0, -24.0, 40.0, -40.0, 60.0, -60.0,
                     85.0, -85.0, 115.0, -115.0, 150.0, -150.0, 190.0, -190.0,
                     235.0, -235.0, 290.0, -290.0):
            off = base + step
            # horizontal run in the middle
            h = [a, (a[0], a[1] + off), (b[0], a[1] + off), b]
            # vertical run in the middle
            v = [a, (a[0] + off, a[1]), (a[0] + off, b[1]), b]
            for path in (h, v):
                c = cost(path)
                if best is None or c < best[0]:
                    best = (c, path)
                    if c == 0:
                        return path
        return best[1]

    @staticmethod
    def mst(points):
        """Prim's algorithm on Manhattan distance; returns index pairs."""
        n = len(points)
        if n < 2:
            return []
        inside = [0]
        outside = list(range(1, n))
        edges = []
        while outside:
            best = None
            for i in inside:
                for j in outside:
                    d = abs(points[i][0] - points[j][0]) + abs(points[i][1] - points[j][1])
                    if best is None or d < best[0]:
                        best = (d, i, j)
            d, i, j = best
            edges.append((i, j))
            inside.append(j)
            outside.remove(j)
        return edges

    def corners(self, p, q):
        """Orthogonal polyline from p to q, with a bend in the middle."""
        if abs(p[0] - q[0]) < 0.5 or abs(p[1] - q[1]) < 0.5:
            return [p, q]
        return [p, (p[0], q[1]), q]

    def add_path(self, gid, name, colour, pts, ignore=()):
        """gid identifies one electrical node; name is only a display label."""
        for i in range(len(pts) - 1):
            p, q = pts[i], pts[i + 1]
            if abs(p[0] - q[0]) < 0.01 and abs(p[1] - q[1]) < 0.01:
                continue
            hit = self.blocked(p, q, ignore)
            if hit:
                self.warnings.append("net %s wire crosses part %s" % (name, hit))
            self.segments.append((gid, colour, name, p, q))

    def route_net(self, gid, name, ends):
        """ends: list of (partkey, csvpin, point, direction)."""
        colour = NET_COLOUR.get(name, DEFAULT_COLOUR)
        ignore = tuple(e[0] for e in ends)
        stub = 16.0
        ports = []
        for part_key, pin, pt, direction in ends:
            if direction == "T":
                port = (pt[0], pt[1] - stub)
            elif direction == "B":
                port = (pt[0], pt[1] + stub)
            elif direction == "L":
                port = (pt[0] - stub, pt[1])
            else:
                port = (pt[0] + stub, pt[1])
            ports.append((part_key, pin, pt, port))
            self.add_path(gid, name, colour, [pt, port], ignore)

        pts = [p[3] for p in ports]
        for k, (i, j) in enumerate(self.mst(pts)):
            lane = (k % 5) - 2
            self.add_path(gid, name, colour,
                          self.l_route(pts[i], pts[j], lane, ignore), ignore)


# ------------------------------------------------------------------ the .fz
def build_points(parts, rows):
    """Return {(part, csvpin): (x, y, dir)} for every real part pin in the CSV."""
    pts = {}
    for r in rows:
        if r["to_part"] == "NC" or r["to_pin"] == "NC":
            continue
        for side in ("from", "to"):
            key = r[side + "_part"]
            pin = r[side + "_pin"]
            if key in RAIL_PARTS or pin == "NC":
                continue
            part = parts.get(key)
            if part is None:
                raise SystemExit("unknown part in CSV: %s" % key)
            if pin not in part.conn:
                raise SystemExit("part %s has no CSV pin %s" % (key, pin))
            xy = part.pin_xy(pin)
            pts[(key, pin)] = (xy[0], xy[1], part.exit_dir(pin))
    return pts


def write_fz(parts, segments):
    WIRE_BASE = 900000
    out = ['<?xml version="1.0" encoding="UTF-8"?>']
    out.append('<module fritzingVersion="1.0.5.2025-04-02.CD-2185-0-b9add9ea">')
    out.append("    <views>")
    for name, colour, grid in (("breadboardView", "#ffffff", "0.1in"),
                               ("schematicView", "#ffffff", "0.1in"),
                               ("pcbView", "#333333", "0.1in")):
        out.append('        <view name="%s" backgroundColor="%s" gridSize="%s" showGrid="1" '
                   'alignToGrid="1" viewFromBelow="0"/>' % (name, colour, grid))
    out.append("    </views>")
    out.append("    <instances>")

    # wires: model index per segment
    wire_index = {}
    for i, (gid, colour, name, p, q) in enumerate(segments):
        wire_index[i] = WIRE_BASE + i

    # which wire ends touch which pin
    pin_wires = {}
    for i, (gid, colour, name, p, q) in enumerate(segments):
        for end, point in ((0, p), (1, q)):
            for key, part in parts.items():
                hit = None
                for csv_pin in part.conn:
                    if _same(point, part.pin_xy(csv_pin)):
                        hit = csv_pin
                        break
                if hit:
                    pin_wires.setdefault((key, hit), []).append((i, end))

    for key, part in parts.items():
        out.append('        <instance moduleIdRef="%s" modelIndex="%d" '
                   'path=":/resources/parts/core/%s.fzp">'
                   % (escape(part.module_id), part.model, part.fzp_name))
        out.append("            <title>%s</title>" % escape(part.title))
        out.append('            <views>')
        out.append('                <breadboardView layer="%s">' % part.layer)
        out.append('                    <geometry z="2" x="%.3f" y="%.3f"/>' % (part.x, part.y))
        used = {pin: w for (k, pin), w in pin_wires.items() if k == key}
        if used:
            out.append("                    <connectors>")
            for pin, wires in sorted(used.items(), key=lambda kv: kv[0]):
                out.append('                        <connector connectorId="%s" layer="%s">'
                           % (part.conn[pin], part.layer))
                out.append('                            <geometry x="0" y="0"/>')
                out.append("                            <connects>")
                for wi, end in wires:
                    out.append('                                <connect connectorId="connector%d" '
                               'modelIndex="%d" layer="breadboardWire"/>'
                               % (end, wire_index[wi]))
                out.append("                            </connects>")
                out.append("                        </connector>")
            out.append("                    </connectors>")
        out.append("                </breadboardView>")
        out.append("            </views>")
        out.append("        </instance>")

    # wire instances
    for i, (gid, colour, name, p, q) in enumerate(segments):
        out.append('        <instance moduleIdRef="WireModuleID" modelIndex="%d" '
                   'path=":/resources/parts/core/wire.fzp">' % wire_index[i])
        out.append("            <title>W%d %s</title>" % (i + 1, escape(name)))
        out.append('            <views>')
        out.append('                <breadboardView layer="breadboardWire">')
        out.append('                    <geometry z="3" x="%.3f" y="%.3f" x1="0" y1="0" '
                   'x2="%.3f" y2="%.3f" wireFlags="64"/>'
                   % (p[0], p[1], q[0] - p[0], q[1] - p[1]))
        out.append('                    <wireExtras mils="22.2222" color="%s" opacity="1" banded="0"/>'
                   % colour)
        out.append("                    <connectors>")
        for end, point in ((0, p), (1, q)):
            out.append('                        <connector connectorId="connector%d" '
                       'layer="breadboardWire">' % end)
            out.append('                            <geometry x="0" y="0"/>')
            out.append("                            <connects>")
            target = _find_target(point, parts, wire_index, i, gid, segments)
            if target is not None:
                tid, tmodel, tlayer = target
                out.append('                                <connect connectorId="%s" '
                           'modelIndex="%d" layer="%s"/>' % (tid, tmodel, tlayer))
            out.append("                            </connects>")
            out.append("                        </connector>")
        out.append("                    </connectors>")
        out.append("                </breadboardView>")
        out.append("            </views>")
        out.append("        </instance>")

    out.append("    </instances>")
    out.append("</module>")
    return "\n".join(out) + "\n"


def _same(a, b, tol=0.75):
    return abs(a[0] - b[0]) <= tol and abs(a[1] - b[1]) <= tol


def _find_target(point, parts, wire_index, self_i, gid, segments):
    """Resolve one wire end to (connectorId, modelIndex, layer).

    Only segments of the same net are joined, so two different nets that
    happen to share a corner stay separate.
    """
    for key, part in parts.items():
        for csv_pin, cid in part.conn.items():
            if _same(point, part.pin_xy(csv_pin)):
                return (cid, part.model, part.layer)
    for j, (other_gid, colour, name, p, q) in enumerate(segments):
        if j == self_i or other_gid != gid:
            continue
        if _same(point, p):
            return ("connector0", wire_index[j], "breadboardWire")
        if _same(point, q):
            return ("connector1", wire_index[j], "breadboardWire")
    return None


def main(argv):
    if not LIB:
        print("Fritzing parts library not found; set FRITZING_PARTS to the fritzing-parts folder.")
        return 2
    rows = load_netlist()
    parts = build_parts()
    for key in LAYOUT:
        if key not in parts:
            raise SystemExit("layout refers to unknown part %s" % key)
    for key, (x, y) in LAYOUT.items():
        parts[key].x, parts[key].y = float(x), float(y)
    for i, key in enumerate(sorted(parts, key=lambda k: LAYOUT.get(k, (0, 0)))):
        parts[key].model = 5000 + i * 10

    missing = [k for k in parts if k not in LAYOUT]
    if missing:
        raise SystemExit("no layout position for: %s" % ", ".join(missing))

    pts = build_points(parts, rows)
    g, edges = csv_nets(rows)

    # one route per electrical net
    router = Router(parts)
    for gi, (root, members) in enumerate(sorted(g.groups().items(), key=lambda kv: str(kv[0]))):
        ends = []
        for (part_key, pin) in members:
            if part_key in RAIL_PARTS:
                continue
            x, y, d = pts[(part_key, pin)]
            ends.append((part_key, pin, (x, y), d))
        if len(ends) < 2:
            continue
        net_name = None
        for r in edges:
            if (_node(r["from_part"], r["from_pin"]) in members
                    or _node(r["to_part"], r["to_pin"]) in members):
                net_name = r["net"]
                break
        router.route_net(gi, net_name or ("net%d" % gi), ends)

    print("parts: %d   wires: %d" % (len(parts), len(router.segments)))
    if router.warnings:
        print("WARNINGS:")
        for w in sorted(set(router.warnings)):
            print("  " + w)

    if "--report" in argv:
        for key in sorted(parts, key=lambda k: LAYOUT[k]):
            p = parts[key]
            print("  %-9s %-24s size=%6.1f x %6.1f  at (%6.1f,%6.1f)" %
                  (key, p.title[:24], p.size[0], p.size[1], p.x, p.y))
        return 0

    fz = write_fz(parts, router.segments)
    tmp = tempfile.mkdtemp(prefix="fzbuild")
    fz_name = "Schematic Diagram v2.fz"
    with open(os.path.join(tmp, fz_name), "w", encoding="utf-8") as fh:
        fh.write(fz)
    if "--no-render" in argv:
        _zip(tmp, fz_name)
        return 0

    _zip(tmp, fz_name)
    svg = render(tmp, fz_name)
    if not svg:
        return 1
    sheet = build_sheet(svg, parts, len(router.segments))
    with open(Z1_PANEL, "w", encoding="utf-8") as fh:
        fh.write(sheet)
    make_pdf_and_png(sheet)
    shutil.rmtree(tmp, ignore_errors=True)
    return 0


def _zip(tmp, fz_name):
    if os.path.exists(FZZ_PATH):
        os.remove(FZZ_PATH)
    with zipfile.ZipFile(FZZ_PATH, "w", zipfile.ZIP_DEFLATED) as z:
        z.write(os.path.join(tmp, fz_name), fz_name)
    print("wrote " + FZZ_PATH)


def render(tmp, fz_name):
    exe = find_fritzing()
    if not exe:
        print("Fritzing executable not found; cannot render. The .fzz is written.")
        return None
    # Fritzing exports every sketch in the folder to SVG. It keeps its window
    # open afterwards, so poll for the file and then close it.
    for attempt in range(3):
        folder = os.path.join(tmp, "export%d" % attempt)
        os.makedirs(folder, exist_ok=True)
        shutil.copy(FZZ_PATH, os.path.join(folder, fz_name + "z"))
        print("rendering with Fritzing (attempt %d) ..." % (attempt + 1))
        # -d keeps Fritzing's export path deterministic on this build.
        dbg = os.path.join(tmp, "fritzing-%d.log" % attempt)
        proc = subprocess.Popen([exe, "-d", dbg, "-svg", folder.replace("/", "\\")],
                                cwd=os.path.dirname(exe), stdout=subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL)
        want = os.path.join(folder, os.path.splitext(fz_name)[0] + "_breadboard.svg")
        deadline = time.time() + 90
        while time.time() < deadline:
            if os.path.isfile(want) and os.path.getsize(want) > 1000:
                break
            if proc.poll() is not None:
                time.sleep(2.0)
                break
            time.sleep(1.5)
        time.sleep(2.5)      # let Fritzing finish writing the file
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=20)
            except subprocess.TimeoutExpired:
                proc.kill()
        if os.path.isfile(want):
            print("rendered " + want)
            return want
        for name in sorted(os.listdir(folder)):
            if name.endswith("_breadboard.svg"):
                print("rendered " + os.path.join(folder, name))
                return os.path.join(folder, name)
        time.sleep(3.0)
    print("Fritzing did not write a breadboard SVG")
    return None


# -------------------------------------------------------------- the sheet
TITLE_H = 96.0
INFO_H = 150.0


def _unwrap_nested_svgs(root):
    """Drop the nested <svg> wrappers Fritzing puts around some part artwork.

    For a part whose breadboard SVG carries its size in inches and its viewBox
    in pixels (the Heltec ESP32 board does) Fritzing rewrites the artwork
    coordinates into the export's mil grid but keeps the pixel viewBox and an
    inch width on two nested <svg> elements. An inch width on a nested svg is
    resolved at 96 px/in, so the board comes out the wrong size and lands off
    its wires. The converted content is already in the export's own units, so
    the wrappers are dropped and the artwork sits on the part's rectangle.
    """
    dropped = 0
    while True:
        victim = None
        for parent in list(root.iter()):
            for idx, ch in enumerate(list(parent)):
                if ch.tag.replace(NS, "") == "svg" and not ch.get("transform"):
                    victim = (parent, idx, ch)
                    break
            if victim:
                break
        if not victim:
            break
        parent, idx, ch = victim
        kids = list(ch)
        parent.remove(ch)
        for k, kid in enumerate(kids):
            parent.insert(idx + k, kid)
        dropped += 1
    return dropped


def build_sheet(fritzing_svg, parts, nwires):
    src = ET.parse(fritzing_svg).getroot()
    nfixed = _unwrap_nested_svgs(src)
    if nfixed:
        print("repaired %d nested part viewport(s) in the export" % nfixed)
    vb = [float(v) for v in re.split(r"[,\s]+", src.get("viewBox").strip())]
    content_w, content_h = vb[2], vb[3]
    area_x = MARGIN
    area_y = MARGIN + 4
    area_w = PAGE_W - 2 * MARGIN
    area_h = PAGE_H - 2 * MARGIN - TITLE_H - INFO_H - 12
    scale = min(area_w / content_w, area_h / content_h)
    draw_w, draw_h = content_w * scale, content_h * scale
    dx = area_x + (area_w - draw_w) / 2.0
    dy = area_y

    # Place the Fritzing drawing as a nested viewport that fills the area.
    for attr in ("width", "height", "x", "y"):
        src.attrib.pop(attr, None)
    src.set("width", "%.3f" % draw_w)
    src.set("height", "%.3f" % draw_h)
    src.set("x", "%.3f" % dx)
    src.set("y", "%.3f" % dy)
    src.set("preserveAspectRatio", "xMidYMid meet")
    body = _inline(src)

    out = []
    out.append('<?xml version="1.0" encoding="UTF-8"?>')
    out.append('<svg xmlns="http://www.w3.org/2000/svg" width="420mm" height="297mm" '
               'viewBox="0 0 %.2f %.2f">' % (PAGE_W, PAGE_H))
    out.append('<rect x="0" y="0" width="%.2f" height="%.2f" fill="#ffffff"/>' % (PAGE_W, PAGE_H))
    out.append(body)
    out.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="none" '
               'stroke="#222222" stroke-width="0.5"/>'
               % (area_x - 2, area_y - 2, area_w + 4, area_h + 4))
    out.append(_part_labels(parts, dx - vb[0] * scale, dy - vb[1] * scale, scale, area_y, area_h))
    out.append(_legend())
    out.append(_notes())
    out.append(_title_block(len(parts), nwires))
    out.append("</svg>")
    return "\n".join(out)


def _inline(root):
    s = ET.tostring(root, encoding="unicode")
    s = re.sub(r"<\?xml[^>]*\?>", "", s)
    s = re.sub(r"<!DOCTYPE[^>]*>", "", s)
    return s


FONT = 'font-family="DejaVu Sans, Arial, Helvetica, sans-serif"'


def _text(x, y, size, s, weight="normal", fill="#111111", anchor="start"):
    return ('<text x="%.2f" y="%.2f" font-size="%.2f" %s font-weight="%s" fill="%s" '
            'text-anchor="%s">%s</text>' % (x, y, size, FONT, weight, fill, anchor, escape(s)))


def _title_block(nparts, nwires):
    x0 = MARGIN
    w = PAGE_W - 2 * MARGIN
    y0 = PAGE_H - MARGIN - TITLE_H
    o = ['<g>']
    o.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="none" '
             'stroke="#222222" stroke-width="0.7"/>' % (x0, y0, w, TITLE_H))
    o.append(_text(x0 + 10, y0 + 26, 21, "3awedlou PET filament extruder - wiring v2", "bold"))
    o.append(_text(x0 + 10, y0 + 46, 12,
                   "Breadboard view, drawn with Fritzing 1.0 parts. %d parts, %d wire segments."
                   % (nparts, nwires)))
    o.append(_text(x0 + 10, y0 + 64, 12,
                   "Derived from firmware config.h and the owner's wiring notes. "
                   "NOT verified against the physical machine."))
    o.append(_text(x0 + 10, y0 + 82, 12,
                   "Values still unknown are marked TBD. Part artwork: Fritzing parts library "
                   "(CC BY-SA 3.0)."))
    o.append(_text(x0 + w - 10, y0 + 26, 12, datetime.date.today().isoformat(), anchor="end"))
    o.append(_text(x0 + w - 10, y0 + 80, 10, "A3 landscape - print at 100%", anchor="end"))
    o.append(_text(x0 + w - 10, y0 + 44, 12, "Source: docs/wiring-netlist.csv", anchor="end"))
    o.append(_text(x0 + w - 10, y0 + 62, 12, "Generator: docs/build_fritzing.py", anchor="end"))
    o.append("</g>")
    return "\n".join(o)


LEGEND = [
    ("#d40000", "12 V power (+12 V rail)"),
    ("#f07800", "5 V logic (+5 V rail)"),
    ("#000000", "ground"),
    ("#7b1fa2", "heater bridge output"),
    ("#ba68c8", "heater control (D10-D13)"),
    ("#2e7d32", "stepper step/dir"),
    ("#81c784", "stepper microstep and sleep"),
    ("#1b5e20", "stepper coils"),
    ("#1565c0", "fan A control"),
    ("#0d47a1", "fan B control"),
    ("#0277bd", "fan motors (L298N outputs)"),
    ("#00897b", "thermistor"),
    ("#c8a800", "UART Mega <-> ESP32"),
    ("#9e9e9e", "pull resistors (PLANNED)"),
]


PLANNED_PARTS = {"R_PU_ENA", "R_PU_IN1", "R_PU_ENB", "R_PU_IN3", "R_PD_IN2", "R_PD_IN4"}
RECOMMENDED_PARTS = {"SW1", "F1", "TF1"}
MIL = 1000.0 / 90.0     # sketch unit (1/90 in) -> Fritzing export unit (1/1000 in)


def _part_labels(parts, ox, oy, scale, top, height):
    """Part names under each part, in sheet coordinates."""
    o = ['<g>']
    for key, part in parts.items():
        px = part.x * MIL * scale
        py = part.y * MIL * scale
        ph = part.size[1] * MIL * scale
        x = ox + px
        y = oy + py + ph + 10
        if y > top + height - 8:
            y = oy + py - 5
        label = part.title
        if key in PLANNED_PARTS:
            label = label.replace(" (P)", "") + " (P)"
        elif key in RECOMMENDED_PARTS:
            label += " (REC)"
        o.append('<text x="%.2f" y="%.2f" font-size="8.2" %s fill="#111111" '
                 'stroke="#ffffff" stroke-width="2.2" stroke-linejoin="round" '
                 'paint-order="stroke">%s</text>'
                 % (x, y, FONT, escape(label)))
    o.append("</g>")
    return "\n".join(o)


def _legend():
    bw = 470.0
    x0 = MARGIN
    y0 = PAGE_H - MARGIN - TITLE_H - INFO_H
    o = ['<g>']
    o.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="#ffffff" '
             'stroke="#222222" stroke-width="0.6"/>' % (x0, y0, bw, INFO_H))
    o.append(_text(x0 + 10, y0 + 17, 13, "Wire colours", "bold"))
    half = (len(LEGEND) + 1) // 2
    for i, (colour, label) in enumerate(LEGEND):
        col, row = divmod(i, half)
        cx = x0 + 10 + col * (bw / 2.0)
        y = y0 + 38 + row * 16.0
        o.append('<line x1="%.2f" y1="%.2f" x2="%.2f" y2="%.2f" stroke="%s" '
                 'stroke-width="3.4" stroke-linecap="round"/>'
                 % (cx, y, cx + 22, y, colour))
        o.append(_text(cx + 28, y + 4, 10, label))
    o.append("</g>")
    return "\n".join(o)


NOTES = [
    "* = placeholder part   ? = value TBD",
    "(P) = PLANNED, not fitted   (REC) = RECOMMENDED",
    "R6-R11 pull resistors draw grey wires (PLANNED).",
    "SW1, F1, TF1 may not be fitted yet.",
    "Placeholder artwork, no such part in the library:",
    "U2 BTS7960 -> VNH2SP30 module board",
    "  R_EN=1DIAG/EN RPWM=1PWM M+=OUT1A",
    "  L_EN=2DIAG/EN LPWM=2PWM M-=OUT2B",
    "  B+=VIN+ VCC=+5V GND=GND",
    "U3 L298N module -> bare L298N IC",
    "U1 ESP32 DevKit -> Heltec LoRa 32 board;",
    "  GPIO16/GPIO17 are real pins of that board",
    "TF1 thermal fuse -> 20 mm fuse   FAN_A/B -> motor",
    "MEGA1 DC jack is drawn on VIN (no jack pin).",
]


def _notes():
    lw = 470.0
    x0 = MARGIN + lw + 10
    w = PAGE_W - 2 * MARGIN - lw - 10
    y0 = PAGE_H - MARGIN - TITLE_H - INFO_H
    o = ['<g>']
    o.append('<rect x="%.2f" y="%.2f" width="%.2f" height="%.2f" fill="#ffffff" '
             'stroke="#222222" stroke-width="0.6"/>' % (x0, y0, w, INFO_H))
    o.append(_text(x0 + 10, y0 + 17, 13, "Notes, placeholder parts and TBD", "bold"))
    half = (len(NOTES) + 1) // 2
    for i, line in enumerate(NOTES):
        col, row = divmod(i, half)
        o.append(_text(x0 + 10 + col * (w / 2.0), y0 + 36 + row * 15.0, 9.8, line))
    o.append("</g>")
    return "\n".join(o)


def make_pdf_and_png(svg_text):
    chrome = None
    for cand in (r"C:\Program Files\Google\Chrome\Application\chrome.exe",
                 r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
                 r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
                 "/usr/bin/google-chrome", "/usr/bin/chromium"):
        if os.path.isfile(cand):
            chrome = cand
            break
    html = os.path.join(os.path.dirname(Z1_PANEL), ".sheet.html")
    with open(html, "w", encoding="utf-8") as fh:
        fh.write("<!doctype html><html><head><meta charset='utf-8'><style>"
                 "@page{size:420mm 297mm;margin:0}html,body{margin:0;padding:0}"
                 "svg{display:block;width:420mm;height:297mm}</style></head><body>")
        fh.write(svg_text)
        fh.write("</body></html>")
    if chrome:
        try:
            subprocess.run([chrome, "--headless=new", "--disable-gpu", "--no-first-run",
                            "--no-pdf-header-footer",
                            "--print-to-pdf=" + PDF_PATH,
                            "file:///" + html.replace("\\", "/")],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120)
        except subprocess.TimeoutExpired:
            print("PDF generation timed out")
        print("wrote " + PDF_PATH if os.path.isfile(PDF_PATH) else "PDF generation failed")
    else:
        print("no Chrome/Edge found; SVG written only")
    if os.path.isfile(PDF_PATH) and shutil.which("pdftoppm"):
        subprocess.run(["pdftoppm", "-r", "110", "-png", "-singlefile", PDF_PATH,
                        PNG_PATH[:-4]], timeout=180)
        print("wrote " + PNG_PATH)
    os.remove(html)
    os.remove(Z1_PANEL)   # the sheet SVG is an intermediate, the PDF is the deliverable


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
