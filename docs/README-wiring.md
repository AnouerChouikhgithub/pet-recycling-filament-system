# Wiring documentation (v2)

This folder holds the wiring documentation for the 3awedlou PET extruder: a
Fritzing breadboard-view picture of the machine as it should be wired, the
editable Fritzing source of that picture, and the connection list both are
built from.

**The old files are outdated and superseded:**

- `Schematic Diagram_bb.pdf` (March 2026 export)
- `Schematic Diagram.fzz` (the Fritzing source of that export)

They have **no ESP32, no L298N, no UART level shifting, and both fans wired
straight to 12 V**, so they no longer describe the machine. They are kept only
as history and were **not** modified. The v2 picture replaces them.

**The v2 picture is derived, not measured.** It is generated from
`wiring-netlist.csv`, whose pin numbers come from
`firmware/mega-controller/config.h` and `firmware/esp32-gateway/config.h`, and
from the owner's wiring notes. Nobody has compared it against the real machine
yet. Do not read it as proof of how the machine is wired.

## Files

| File | What it is |
|---|---|
| `wiring-netlist.csv` | the connection list: one row per connection (id, from_part, from_pin, to_part, to_pin, net, status, notes). Source of truth for both drawings. |
| `Schematic Diagram v2.fzz` | the editable Fritzing 1.0 sketch: 26 library parts and 299 wire segments, breadboard view. |
| `Schematic Diagram v2 bb.pdf` | the picture: A3 landscape, the Fritzing breadboard view plus legend, notes and title block. Generated. |
| `Schematic Diagram v2 bb.png` | the same picture as a PNG (110 dpi). Generated. |
| `build_fritzing.py` | generator: reads the CSV, writes the `.fzz`, renders it with Fritzing's own command line and wraps the result into the A3 sheet. |
| `check_fzz.py` | rebuilds the nets from the wires inside the `.fzz` and compares them with the CSV. |
| `check_wiring.py` | compares every Mega and ESP32 pin in the CSV with the firmware `config.h`. |
| `make_schematic.py` | the earlier generator of the block diagram (`Schematic Diagram v2.svg/pdf`), kept for history. |
| `README-wiring.md` | this file. |

The earlier block diagram (`Schematic Diagram v2.svg` and `.pdf`) is **not**
the wiring picture: it was rejected in favour of the Fritzing drawing. It is
left in place, untouched, for reference only.

## How the picture was built (method A)

An editable Fritzing sketch was produced, not a picture drawn by hand:

1. `build_fritzing.py` places one real part from the installed Fritzing
   library per component. Positions live in the `LAYOUT` table.
2. It reads `wiring-netlist.csv`, groups the rows into electrical nets
   (a bus pseudo-part such as `RAIL12` or `J_UART` joins the rows that touch
   it) and routes each net as a shortest-connection tree of orthogonally bent
   wire segments.
3. It writes `Schematic Diagram v2.fzz` - a zip holding one `.fz` file - with
   real connector ids taken from each part's `.fzp`.
4. It renders the sketch with Fritzing itself
   (`Fritzing.exe -svg <folder>`, which exports every view) and takes the
   breadboard SVG.
5. It places that SVG on an A3 landscape sheet, adds the legend, the notes and
the title block, prints it to PDF with headless Chrome and to PNG with
Poppler `pdftoppm`.

One export quirk is repaired on the way: for parts whose breadboard SVG states
its size in inches and its viewBox in pixels (the Heltec ESP32 board does),
Fritzing rewrites the artwork coordinates into its mil grid but keeps the pixel
viewBox on the nested `<svg>` wrappers, so the part comes out the wrong size and
lands off its wires. The sheet step drops those wrappers, which puts the
artwork back on its pins. The build prints `repaired N nested part viewport(s)`
when it does this.

Nothing is drawn by hand and no value is invented: every part, pin and wire
comes from the CSV or from the parts library.

## Open and edit it in Fritzing

1. Open `Schematic Diagram v2.fzz` in Fritzing 1.0 (File > Open).
2. The breadboard view is the drawing. Every wire is a normal Fritzing wire:
   select it and drag a segment to move a bend point, or delete it and draw a
   new one between the same two pins.
3. The parts are ordinary library parts, so you can move them and the wires
   stay attached to their pins.
4. Save, then re-run `py docs/check_fzz.py` to confirm the wires still match
   the netlist.

Wires in this sketch are machine-routed: they do not cross parts (the build
prints a warning if one does) but they are not hand-tidied. Expect to nudge a
few bend points by eye.

## Regenerate the picture

```
py docs/build_fritzing.py            # .fzz + PDF + PNG
py docs/build_fritzing.py --report   # geometry only: part sizes, wire crossings
py docs/build_fritzing.py --no-render  # .fzz only
```

Requirements:

- Python 3, standard library only.
- The Fritzing parts library (found automatically under
  `%LOCALAPPDATA%\Programs\Fritzing\fritzing-parts`, or set
  `FRITZING_PARTS`). The script needs it for part names, connector ids and
  pin positions.
- Fritzing itself, for the render step. If it is missing, the `.fzz` is still
  written and the script says so.
- Headless Chrome or Edge for the PDF, Poppler `pdftoppm` for the PNG. Without
  them the PDF step reports the failure and the `.fzz` stays usable.

## Run the checks

```
py docs/check_wiring.py    # CSV pins vs firmware config.h
py docs/check_fzz.py       # wires inside the .fzz vs the CSV
```

`check_wiring.py` prints one line per pin (`OK`, `MISMATCH`, or
`NOT IN FIRMWARE YET`) and exits 1 on a mismatch. `NOT IN FIRMWARE YET` means
the netlist uses a pin for a feature that does not exist in the firmware on
this branch yet - the six `FAN_*` lines driving the L298N.

`check_fzz.py` follows every wire in the sketch to the two connectors it
joins, rebuilds the nets and compares them with the nets of the CSV, row by
row (a row is one electrical connection, so the two ends of a motor coil are
two nets even though they share the `COIL_A` label). It also fails on a wire
end that connects to nothing. Exit code 0 means the drawing really does show
what the CSV says.

## Parts: real library parts and placeholders

Every part comes from the installed Fritzing library, but the library has no
BTS7960 module, no ESP32 DevKit and no L298N module board. Those three are
drawn with the closest real part, marked `*` on the picture and listed in the
notes box:

| Drawn as | Label on the sheet | Used for |
|---|---|---|
| `Dual_VNH2SP30_Motor_Driver` | `U2 BTS7960*` | the heater H-bridge. Mapped by function: `R_EN`=1DIAG/EN, `RPWM`=1PWM, `M+`=OUT1A, `L_EN`=2DIAG/EN, `LPWM`=2PWM, `M-`=OUT2B, `B+`=VIN+, `VCC`=+5V, `GND`=GND. The placeholder's direction inputs (1INa/1INb/2INa/2INb) have no BTS7960 counterpart and stay unconnected. |
| `sparkfun-poweric-l298_bridge_driver` | `U3 L298N*` | the fan driver, drawn as the bare L298N IC. Its pins carry exactly the module's names: `VS`=12 V, `VSS`=5 V, `ENA/IN1-4/ENB`, `OUT1-4`, `GND`. |
| `Heltec_WiFi_LoRa_32_V2` | `U1 ESP32*` | the ESP32 gateway. `GPIO16` and `GPIO17` are real GPIO pins of that board, so the UART wires land on the right pins and keep their real names. This is the one part whose artwork Fritzing mis-scales on export; see the note in "How the picture was built". |
| `sparkfun-passives-fuse-x20mm` | `TF1 thermal fuse*` | the thermal fuse / cutoff. It is a 20 mm fuse, not a thermal fuse. |
| `dc_motor` | `FAN_A*`, `FAN_B*` | the two fans (the library has no fan part). |
| `Arduino_ADK_MEGA_2560-Rev3(icsp)` | `MEGA1` | the Mega. Its D2-D53, A7, 5 V and GND pins are real. It has no DC-jack connector, so the buck output is drawn on `VIN` and the jack return on `GND`. |

The other parts are exact: DRV8825 breakout, bipolar stepper motor, LM2596
buck module, large electrolytic capacitor, 300 mil thermistor, 5-band
resistors, 2-pin screw terminal, toggle switch, 20 mm fuse and the barrel
power plug.

## Part licence

The part artwork is from the Fritzing parts library, which is licensed
**CC BY-SA 3.0** (see `LICENSE.CC-BY-SA` in the Fritzing installation, folder
`fritzing-parts`). The Fritzing application itself is GPL. If this drawing is
republished, the attribution to the Fritzing parts library must stay with it;
the title block of the sheet already carries it.

## Status words

Every row in the CSV carries one status:

- **FITTED** - drawn in the old schematic or confirmed by the owner: Mega,
  BTS7960, heater terminal, stepper driver, stepper motor, thermistor and its
  4.7 kOhm resistor, buck converter, capacitor, the 12 V wiring, the UART link
  and its resistors, the L298N control wires, the fans on the L298N outputs.
- **PLANNED** - designed, not fitted yet: the six L298N pull resistors
  (pull-ups on ENA, IN1, ENB, IN3; pull-downs on IN2, IN4). Their wires are
  drawn grey and the parts are tagged `(P)`.
- **RECOMMENDED** - protection that may or may not be fitted: master switch,
  main fuse, thermal fuse / cutoff in series with the heater. Tagged `(REC)`.

## TBD list

Nothing below is a chosen value. On the picture they appear as `?` or as
notes; they stay TBD until measured or decided.

1. Buck converter output voltage: set to about 8 V - confirm with a meter.
2. Main fuse rating (A).
3. Capacitor C1 value (large electrolytic across +12 V / GND, close to the
   stepper driver VMOT pin).
4. Thermal fuse or cutoff: fitted? which temperature rating?
5. Stepper driver chip: **A4988** (confirmed by the owner, 2026-12-02). The
   artwork draws a DRV8825 breakout; STEP, DIR, MS1-MS3 and SLEEP/RESET are
   pin-compatible, but `MS1 MS2 MS3` = H H H is 1/16 step on the A4988 and 1/32
   on the DRV8825. The A4988 current limit is current = Vref / (8 x Rsense).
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
non-zero: fix the CSV and regenerate, do not edit the `.fzz` or the PDF by
hand.
