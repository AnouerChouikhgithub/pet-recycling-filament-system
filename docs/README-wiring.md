# Wiring documentation (v2)

This folder holds the current, generated wiring documentation for the 3awedlou
PET extruder, plus the older Fritzing drawing that it replaces.

**The old files are outdated and superseded:**

- `Schematic Diagram_bb.pdf` (March 2026 export)
- `Schematic Diagram.fzz` (the Fritzing source of that export)

They have **no ESP32, no L298N, no UART level shifting, and both fans wired
straight to 12 V**, so they no longer describe the machine. They are kept only
as history. They were **not** edited in this change: updating the Fritzing
source needs the Fritzing editor, and a hand-edited `.fzz` cannot be verified
here.

**The v2 drawing is derived, not measured.** It is generated from
`wiring-netlist.csv`, whose pin numbers come from
`firmware/mega-controller/config.h` and `firmware/esp32-gateway/config.h`, and
from the owner's wiring notes. Nobody has compared it against the real machine
yet. Do not read it as proof of how the machine is wired.

## Files

| File | What it is |
|---|---|
| `wiring-netlist.csv` | the connection list: one row per connection (id, from_part, from_pin, to_part, to_pin, net, status, notes). This is the source of truth for the diagram. |
| `make_schematic.py` | generator: reads the CSV, writes the SVG and the PDF, renders a PNG preview. |
| `Schematic Diagram v2.svg` | the diagram (A3 landscape). Generated - do not hand-edit. |
| `Schematic Diagram v2.pdf` | the same diagram as PDF (A3 landscape). Generated. |
| `check_wiring.py` | compares every Mega and ESP32 pin in the CSV with the firmware `config.h`. |
| `README-wiring.md` | this file. |

## Regenerate the diagram

```
py docs/make_schematic.py          # SVG + PDF + PNG preview
py docs/make_schematic.py --svg    # SVG only (no PDF)
```

Requirements, all optional except Python:

- Python 3 (standard library only, no packages to install).
- The PDF step uses headless Chrome (or Edge) via `--headless=new
  --print-to-pdf`; if neither is installed the SVG is still written and the
  script says so.
- The PNG preview step uses Poppler `pdftoppm`; the PDF is still written
  without it. The preview lands in the system temp folder and is only for
  checking the drawing, not a deliverable.

Rendering is fixed-layout: block rectangles and pin positions live in the
`BLOCKS` / `EXTRA_PINS` tables at the top of `make_schematic.py`, and the CSV
rows are routed between those pins. Adding a connection to the CSV means adding
the two pin names it uses to those tables; the script prints any row it could
not resolve and exits non-zero.

## Run the pin check

```
py docs/check_wiring.py
```

It prints one line per pin (`OK`, `MISMATCH`, or `NOT IN FIRMWARE YET`) and
also verifies that each Mega signal pin carries exactly one net. It exits 0
when everything agrees and 1 on any mismatch.

`NOT IN FIRMWARE YET` means the netlist uses a pin (the six `FAN_*` lines
driving the L298N) for a feature that does not exist in the firmware on this
branch yet. Those lines are reported and do **not** fail the check.

## Status words

Every row in the CSV, and every wire in the drawing, carries one status:

- **FITTED** - drawn in the old schematic or confirmed by the owner: Mega,
  BTS7960, heater terminal, stepper driver, stepper motor, thermistor and its
  4.7 kOhm resistor, buck converter, capacitor, the 12 V wiring, the fans' 12 V
  feed, the UART link and its resistors, the L298N control wires.
  Drawn as a solid line.
- **PLANNED** - designed, not fitted yet: the six L298N pull resistors
  (pull-ups on ENA, IN1, ENB, IN3; pull-downs on IN2, IN4). Drawn dashed.
- **RECOMMENDED** - protection that may or may not be fitted: master switch,
  main fuse, thermal fuse / cutoff in series with the heater. Drawn dash-dot.

The pull resistors and the heater's thermal fuse are also shown dashed
*because they are not fitted yet*; if they are fitted, change their status in
the CSV to FITTED and regenerate.

## TBD list

Nothing below is a chosen value. They stay "TBD" on the drawing until measured
or decided.

1. Buck converter output voltage: set to about 8 V - confirm with a meter.
2. Main fuse rating (A).
3. Capacitor C1 value (large electrolytic across +12 V / GND, close to the
   DRV8825 VMOT pin).
4. Thermal fuse or cutoff: fitted? which temperature rating?
5. Stepper driver chip: the diagram draws a DRV8825, but the docs also mention
   A4988 and TMC2209; the chip text is unconfirmed.
6. Stepper motor current rating (A/phase) and the microstep setting.
7. Thermistor nominal (about 100 kOhm at 25 C) and the 4.7 kOhm divider
   resistor - measure both with a multimeter.
8. Which fan, A or B, is the hotend fan.
9. L298N pull resistor value: 4.7 kOhm to 47 kOhm.
10. Master switch and main fuse: fitted? Protection is RECOMMENDED only.

## Pin numbers vs the firmware

Pin numbers in the netlist follow `firmware/mega-controller/config.h` and
`firmware/esp32-gateway/config.h`. The Mega UART pins (D18 = TX1,
D19 = RX1) are fixed in the ATmega2560 silicon rather than set by a define, and
are checked against `Serial1` in the check script's output.

If a firmware define and the netlist ever disagree, `check_wiring.py` exits
non-zero: fix the CSV and regenerate, do not edit the generated SVG or PDF.
