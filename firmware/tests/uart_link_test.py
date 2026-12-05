#!/usr/bin/env python3
"""uart_link_test.py - bench test for the Mega <-> ESP32 UART link.

Both boards must run their TEST_MODE=1 build (heater drive and stepper are
hard-disabled in TEST_MODE, so nothing can be energized from this script).

USB consoles (NOT the inter-board link, which is 115200 on both sides):
    Mega  USB console : 9600 8N1
    ESP32 USB console : 115200 8N1

Usage (Windows, pyserial required: py -3 -m pip install pyserial):
    py -3 firmware/tests/uart_link_test.py --mega COM14 --esp COM13
    py -3 firmware/tests/uart_link_test.py --mega COM14 --esp COM13 --link-loss
    py -3 firmware/tests/uart_link_test.py --mega COM14 --esp COM13 --sensor-open

Options:
    --noise-seconds N       length of TEST 5 (default 300 = 5 minutes)
    --stability-seconds N   length of TEST 13 (default 600 = 10 minutes)
    --link-loss             run ONLY TEST 14 (operator unplugs GPIO16)
    --sensor-open           run ONLY TEST 15 (operator unplugs the probe)
    --link-loss-seconds N   TEST 14 recording window (default 45 s)
    --unplug-seconds N      TEST 15 phase A window (default 30 s)
    --reconnect-seconds N   TEST 15 phase B window (default 45 s)

The 15 tests are the ones in firmware/docs/bench-test-plan.md:
     1 CRC vectors on both boards
     2 Mega -> ESP32 telemetry keeps rising, age < 2000 ms, badCrc 0
     3 ESP32 -> Mega heartbeat (hbRx +~10 per 10 s, no badCrc rise)
     4 temperature consistency (Mega temp= vs ESP32 temp10, 10 samples)
     5 temperature noise / statistics
     6 valid setpoint 245 C
     7 out-of-range setpoint 300 C
     8 fan applied values (requested vs applied, 20 % floor)
     9 fan invalid values (101, -1)
    10 fan safety floor on start / stop
    11 speed command (50, 0, 101) with steps= pinned at 0 (TEST_MODE)
    12 start / pause / resume / stop with duty= and steps= pinned at 0
    13 stability run (heartbeats only, no counters rising, no reboot)
    14 link loss (needs the operator: unplug GPIO16 for ~10 s)
    15 sensor-open fan floor (needs the operator, optional)

Tests 14 and 15 need a human at the bench, so they are NOT RUN in the
default suite; run them with --link-loss / --sensor-open.

Every run writes timestamped logs into firmware/tests/logs/:
    uart_link_<stamp>_mega.log, uart_link_<stamp>_esp32.log,
    uart_link_<stamp>_results.txt

Exit code: 0 when every executed test passed, 1 when any test failed.
A test that could not be executed is reported as NOT RUN (never PASS).
"""

import argparse
import os
import re
import sys
import threading
import time
from datetime import datetime

try:
    import serial
except ImportError:                                    # pragma: no cover
    sys.exit("pyserial is missing: py -3 -m pip install pyserial")

LOG_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "logs")
SETTLE_S = 5.0          # a port open can reset a board: wait before testing


class Reader(threading.Thread):
    """Reads one serial port, keeps timestamped lines, writes the log file."""

    def __init__(self, label, port, baud, logpath):
        super().__init__(daemon=True)
        self.label = label
        self.port = port
        self.baud = baud
        self.ser = serial.Serial(port, baud, timeout=0.1, write_timeout=2)
        # pyserial asserts DTR/RTS when it opens a port.  On these DevKit
        # boards EN and IO0 hang off those lines, so an asserted RTS holds
        # the chip in reset (and DTR low holds IO0 low = download mode).
        # Release both so the sketch actually runs, then clear stale bytes.
        self.ser.dtr = False
        self.ser.rts = False
        time.sleep(0.1)
        self.ser.reset_input_buffer()
        self.lines = []                     # (monotonic seconds, text)
        self.lock = threading.Lock()
        self.stop_evt = threading.Event()
        self.log = open(logpath, "w", encoding="utf-8", newline="\n")
        self.logpath = logpath
        self.error = None

    def run(self):
        buf = ""
        while not self.stop_evt.is_set():
            try:
                chunk = self.ser.read(512)
            except Exception as exc:        # unplugged, driver error, ...
                self.error = str(exc)
                self._log_line("<serial error: %s>" % exc)
                return
            if not chunk:
                continue
            buf += chunk.decode("ascii", errors="replace")
            while True:
                m = re.search(r"[\r\n]", buf)
                if not m:
                    break
                line = buf[:m.start()]
                buf = buf[m.end():]
                if line:
                    self._log_line(line)

    def _log_line(self, text):
        t = time.monotonic()
        with self.lock:
            self.lines.append((t, text))
        stamp = datetime.now().strftime("%H:%M:%S.%f")[:-3]
        self.log.write("%s %s\n" % (stamp, text))
        self.log.flush()

    def mark(self):
        with self.lock:
            return len(self.lines)

    def since(self, index):
        with self.lock:
            return list(self.lines[index:])

    def send(self, command):
        self._log_line(">>> " + command)
        self.ser.write((command + "\n").encode("ascii"))
        self.ser.flush()

    def close(self):
        self.stop_evt.set()
        time.sleep(0.15)
        try:
            self.ser.close()
        except Exception:
            pass
        try:
            self.log.close()
        except Exception:
            pass


class Result:
    def __init__(self, number, name):
        self.number = number
        self.name = name
        self.state = "NOT RUN"
        self.evidence = "test not executed"

    def passed(self, evidence):
        self.state = "PASS"
        self.evidence = evidence

    def failed(self, evidence):
        self.state = "FAIL"
        self.evidence = evidence


def wait_for(reader, pattern, timeout, start=0):
    """Return (line, match) for the first line matching pattern, else None."""
    rx = re.compile(pattern)
    deadline = time.time() + timeout
    while time.time() < deadline:
        for _t, text in reader.since(start):
            m = rx.search(text)
            if m:
                return (text, m)
        time.sleep(0.05)
    return None


def find_all(reader, pattern, start=0):
    rx = re.compile(pattern)
    return [text for _t, text in reader.since(start) if rx.search(text)]


COUNTERS_RE = (r"COUNTERS frames=(\d+) badCrc=(\d+) framing=(\d+) "
               r"oversize=(\d+) hbRx=(\d+)")
ESP_STATS_RE = r"STATS frames=(\d+) badCrc=(\d+) malformed=(\d+)"
ESP_TELEM_RE = (r"STATS temp10=(-?\d+) setpoint=(-?\d+) duty=(-?\d+) "
                r"state=(\d+) steps=(-?\d+) fault=(\d+) ageMs=(\d+)")
# Mega periodic debug line (mega-controller.ino):
#   state=.. temp=<dC> dC duty=<dP> dP steps=.. fault=.. fan=<percent>
MEGA_DEBUG_RE = (r"state=(-?\d+) temp=(-?\d+) dC duty=(-?\d+) dP "
                 r"steps=(-?\d+) fault=(-?\d+) fan=(-?\d+)")
GW_REJECT_RE = r"\[CMD\] reject: (.*)"


def mega_counters(mega):
    start = mega.mark()
    mega.send("COUNTERS")
    deadline = time.time() + 3.0
    while time.time() < deadline:
        for _t, text in mega.since(start):
            m = re.search(COUNTERS_RE, text)
            if m:
                return {
                    "line": text,
                    "frames": int(m.group(1)),
                    "badCrc": int(m.group(2)),
                    "framing": int(m.group(3)),
                    "oversize": int(m.group(4)),
                    "hbRx": int(m.group(5)),
                }
        time.sleep(0.05)
    return None


def esp_stats(esp, wait=1.5):
    """Send STATS once and collect the counter line plus the telemetry line."""
    start = esp.mark()
    esp.send("STATS")
    time.sleep(wait)
    stats = {}
    for _t, text in esp.since(start):
        m = re.search(ESP_STATS_RE, text)
        if m:
            stats["frames"] = int(m.group(1))
            stats["badCrc"] = int(m.group(2))
            stats["malformed"] = int(m.group(3))
            stats["counters_line"] = text
        m = re.search(ESP_TELEM_RE, text)
        if m:
            stats["temp10"] = int(m.group(1))
            stats["setpoint"] = int(m.group(2))
            stats["duty"] = int(m.group(3))
            stats["state"] = int(m.group(4))
            stats["steps"] = int(m.group(5))
            stats["fault"] = int(m.group(6))
            stats["ageMs"] = int(m.group(7))
            stats["telemetry_line"] = text
    if not stats:
        return None
    stats["line"] = stats.get("telemetry_line", stats.get("counters_line", ""))
    return stats


def send_and_ack(esp, keyword, ack_timeout=4.0):
    """SEND <keyword> on the ESP32; return (commandId, accepted, reason, lines).

    accepted/reason are None when no A frame arrived (for example when the
    gateway rejected the value itself before forwarding it).  `lines` keeps
    every console line of the exchange, so the log line can be quoted as
    evidence either way.
    """
    start = esp.mark()
    esp.send(keyword)
    sent = wait_for(esp, r"TEST: sent .* id=(t\d+)", 3.0, start)
    if not sent:
        return None, None, None, [t for _t, t in esp.since(start)][-4:]
    cmd_id = sent[1].group(1)
    ack = wait_for(esp, r"\[ACK\] %s accepted=(\d) reason=(\d+)" % re.escape(cmd_id),
                   ack_timeout, start)
    texts = [t for _t, t in esp.since(start)]
    if not ack:
        return cmd_id, None, None, texts[-4:]
    line, m = ack
    return cmd_id, int(m.group(1)), int(m.group(2)), texts[-4:]


def reject_note(lines):
    """Return the gateway-side '[CMD] reject: ...' line, if there was one."""
    for text in lines:
        if "[CMD] reject" in text:
            return text
    return None


def collect_debug(mega, start=0):
    """Every Mega periodic debug line since `start`, parsed."""
    rows = []
    rx = re.compile(MEGA_DEBUG_RE)
    for _t, text in mega.since(start):
        m = rx.search(text)
        if m:
            rows.append({
                "line": text,
                "state": int(m.group(1)),
                "temp10": int(m.group(2)),
                "duty10": int(m.group(3)),
                "steps": int(m.group(4)),
                "fault": int(m.group(5)),
                "fan": int(m.group(6)),
            })
    return rows


def mega_debug(mega, start=0):
    """Latest Mega periodic debug line since `start`, or None."""
    rows = collect_debug(mega, start)
    return rows[-1] if rows else None


def wait_mega_state(mega, states, start, timeout=6.0):
    """Wait until a Mega debug line reports one of `states`."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        d = mega_debug(mega, start)
        if d and d["state"] in states:
            return d
        time.sleep(0.1)
    return None


def test_link_loss(esp, mega, seconds=45):
    """Record for `seconds` and expect LINK FAULT, then frames resuming.

    The link must be UP before the recording starts: the ESP32 only raises
    LINK FAULT after it has seen frames (`never linked` raises nothing), so a
    run that starts with the wire already off would record frames=0 and no
    fault - that is NOT a result either way.
    """
    r = Result(14, "link loss (unplug GPIO16)")
    a = esp_stats(esp)
    time.sleep(6.0)
    b = esp_stats(esp)
    if not a or not b or "frames" not in a or "frames" not in b:
        r.evidence = "NOT RUN: no STATS answer from the ESP32"
        return r
    if b["frames"] <= a["frames"]:
        r.evidence = ("NOT RUN: the ESP32 is not receiving Mega frames "
                      "(frames %d -> %d); connect GPIO16 and retry" %
                      (a["frames"], b["frames"]))
        return r
    print("TEST 14: link is up (frames %d -> %d)." % (a["frames"], b["frames"]))
    print("TEST 14: unplug the GPIO16 wire NOW, keep it out ~10 s, reconnect.")
    print("         waiting up to %d s for LINK FAULT ..." % seconds, flush=True)
    start_esp = esp.mark()
    fault = None
    deadline = time.time() + seconds
    while time.time() < deadline and not fault:
        fault = wait_for(esp, r"LINK FAULT: no frames from Mega", 0.5, start_esp)
    restored = None
    if fault:
        print("         LINK FAULT seen; waiting up to 60 s for the restore ...",
              flush=True)
        restored = wait_for(esp, r"\[UART\] link restored", 60.0, start_esp)
    before = mega_counters(mega)
    time.sleep(2)
    after = mega_counters(mega)
    resumed = bool(before and after and after["frames"] > before["frames"])
    if fault and restored and resumed:
        r.passed("fault: %s | restored: %s | Mega frames %d -> %d" %
                 (fault[0], restored, before["frames"], after["frames"]))
    else:
        r.failed("fault=%s restored=%s frames resumed=%s" %
                 (fault[0] if fault else "NOT SEEN",
                  restored if restored else "NOT SEEN", resumed))
    return r


def test_sensor_open(esp, mega, unplug_s=30, reconnect_s=45):
    """Fan safety floor while the probe is open, then what the reset does."""
    r = Result(15, "sensor-open fan floor")
    cid, acc, rsn, lines = send_and_ack(esp, "SEND fan 30")
    time.sleep(1.8)
    base = mega_debug(mega)
    base_fan = fan_line_pct(base)
    print("TEST 15: SEND fan 30 ack=%s/%s, applied fan=%s" %
          (acc, rsn, base_fan), flush=True)
    if base and base["fault"] != 0:
        print("TEST 15: NOTE the Mega already reports fault=%d (fan=%s); the probe "
              "must be good BEFORE this test." % (base["fault"], base_fan),
              flush=True)
    print("TEST 15 phase A: unplug the thermistor wire from A7 NOW; this phase "
          "ends when fault!=0 AND fan=100 are seen (up to %d s) ..." % unplug_s,
          flush=True)
    start = mega.mark()
    fault_line = None
    fan100_line = None
    deadline = time.time() + unplug_s
    while time.time() < deadline:
        d = mega_debug(mega, start)
        if d:
            if d["fault"] != 0 and fault_line is None:
                fault_line = d
            if fault_line and d["fan"] == 100:
                fan100_line = d
                break
        time.sleep(0.2)

    print("TEST 15 phase B: reconnect the probe, then press the Mega RESET "
          "button (up to %d s) ..." % reconnect_s, flush=True)
    boot = wait_for(mega, r"Boot complete", reconnect_s, start)
    after = None
    if boot:
        time.sleep(6.0)
        after = mega_debug(mega, start)

    detail = ("fan30 applied=%s | phase A: fault=%s fan=%s | "
              "phase B: boot=%s fault=%s fan=%s" %
              (base_fan,
               fault_line["fault"] if fault_line else "not seen",
               fan_line_pct(fault_line),
               "seen" if boot else "not seen",
               after["fault"] if after else "n/a",
               fan_line_pct(after)))
    if fault_line and fan100_line and boot and after and after["fault"] == 0:
        r.passed(detail)
    else:
        r.failed(detail + " (want: fan=100 while the sensor is invalid, and "
                          "fault=0 after the probe is back and the Mega reset)")
    return r


def fan_line_pct(d):
    return d["fan"] if d else "n/a"


def watch_link(esp, mega, seconds=30):
    """Passive check (no test row): are Mega frames arriving again?"""
    print("WATCH: recording %d s ..." % seconds, flush=True)
    e0 = esp_stats(esp, wait=1.0)
    m0 = mega_counters(mega)
    start = esp.mark()
    time.sleep(seconds)
    e1 = esp_stats(esp, wait=1.0)
    m1 = mega_counters(mega)
    restored = [t for _t, t in esp.since(start) if "link restored" in t]
    df = (e1 or {}).get("frames", 0) - (e0 or {}).get("frames", 0)
    dh = (m1 or {}).get("hbRx", 0) - (m0 or {}).get("hbRx", 0)
    print("WATCH: esp frames +%d, mega hbRx +%d, restored line: %s" %
          (df, dh, restored[0] if restored else "NOT SEEN"))
    if e1:
        print("WATCH: %s" % e1.get("telemetry_line", "no telemetry line"))
    if m1:
        print("WATCH: %s" % m1["line"])
    return 0 if df > 0 else 1


def report(results, mega, esp, stamp):
    if mega and mega.error:
        print("Mega serial error: %s" % mega.error)
    if esp and esp.error:
        print("ESP32 serial error: %s" % esp.error)
    if mega:
        mega.close()
    if esp:
        esp.close()

    lines = []
    lines.append("=" * 78)
    lines.append("TEST RESULT TABLE  (%s)" % stamp)
    lines.append("=" * 78)
    for r in results:
        lines.append("%-2d %-28s %-8s %s" % (r.number, r.name, r.state, r.evidence))
    failed = [r for r in results if r.state == "FAIL"]
    lines.append("")
    lines.append("PASS: %d  FAIL: %d  NOT RUN: %d" %
                 (sum(1 for r in results if r.state == "PASS"), len(failed),
                  sum(1 for r in results if r.state == "NOT RUN")))
    if mega:
        lines.append("mega log:  %s" % mega.logpath)
    if esp:
        lines.append("esp32 log: %s" % esp.logpath)
    text = "\n".join(lines)
    print(text)
    path = os.path.join(LOG_DIR, "uart_link_%s_results.txt" % stamp)
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text + "\n")
    print("results: %s" % path)
    return 1 if failed else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description="Mega <-> ESP32 UART bench test")
    ap.add_argument("--mega", required=True, help="Mega USB COM port, e.g. COM14")
    ap.add_argument("--esp", required=True, help="ESP32 USB COM port, e.g. COM13")
    ap.add_argument("--noise-seconds", type=int, default=300,
                    help="TEST 5 duration (default 300 = 5 minutes)")
    ap.add_argument("--stability-seconds", type=int, default=600,
                    help="TEST 13 duration (default 600 = 10 minutes)")
    ap.add_argument("--link-loss", action="store_true",
                    help="run ONLY TEST 14 (unplug GPIO16 for 10 s)")
    ap.add_argument("--sensor-open", action="store_true",
                    help="run ONLY TEST 15 (unplug the thermistor from A7)")
    ap.add_argument("--link-loss-seconds", type=int, default=45,
                    help="TEST 14 recording window (default 45 s)")
    ap.add_argument("--unplug-seconds", type=int, default=30,
                    help="TEST 15 phase A window (default 30 s)")
    ap.add_argument("--reconnect-seconds", type=int, default=45,
                    help="TEST 15 phase B window (default 45 s)")
    ap.add_argument("--watch-seconds", type=int, default=0,
                    help="no test row: record N s and report link counters only")
    args = ap.parse_args(argv)

    os.makedirs(LOG_DIR, exist_ok=True)
    stamp = datetime.now().strftime("%Y%m%d_%H%M%S")
    mega_log = os.path.join(LOG_DIR, "uart_link_%s_mega.log" % stamp)
    esp_log = os.path.join(LOG_DIR, "uart_link_%s_esp32.log" % stamp)

    print("opening Mega %s @9600 and ESP32 %s @115200 ..." % (args.mega, args.esp))
    mega = esp = None
    results = []
    try:
        mega = Reader("MEGA", args.mega, 9600, mega_log)
        esp = Reader("ESP32", args.esp, 115200, esp_log)
    except serial.SerialException as exc:
        sys.exit("cannot open the serial ports: %s" % exc)
    mega.start()
    esp.start()
    print("logs: %s | %s" % (mega_log, esp_log))

    try:
        print("settling %.0f s (a port open can reset the boards) ..." % SETTLE_S,
              flush=True)
        time.sleep(SETTLE_S)

        # Errors during the settle window are REPORTED but not counted
        # against a test (the boards were just reset by the port open).
        for side, reader in (("Mega", mega), ("ESP32", esp)):
            early = find_all(reader, r"<serial error")
            if early:
                print("NOTE %s: %d serial error line(s) in the first %.0f s: %s"
                      % (side, len(early), SETTLE_S, early[0]))
            if reader.error:
                print("NOTE %s: reader stopped: %s" % (side, reader.error))

        # Startup snapshot.
        for side, snap in (("esp", esp_stats(esp)), ("mega", mega_counters(mega))):
            if snap:
                print("startup %-4s %s" % (side, snap["line"]))
            else:
                print("startup %-4s NO ANSWER to %s" % (
                    side, "STATS" if side == "esp" else "COUNTERS"))

        if args.watch_seconds:
            rc = watch_link(esp, mega, args.watch_seconds)
            mega.close()
            esp.close()
            return rc
        if args.link_loss:
            results.append(test_link_loss(esp, mega, args.link_loss_seconds))
            return report(results, mega, esp, stamp)
        if args.sensor_open:
            results.append(test_sensor_open(esp, mega, args.unplug_seconds,
                                            args.reconnect_seconds))
            return report(results, mega, esp, stamp)

        # ---------------- TEST 1: CRC vectors on both boards ---------------- #
        r = Result(1, "CRC vectors")
        esp_start, mega_start = esp.mark(), mega.mark()
        esp.send("CRC_TEST")
        mega.send("CRC_TEST")
        esp_hit = wait_for(esp, r"CRC_TEST FFFF A12B 29B1", 3.0, esp_start)
        mega_hit = wait_for(mega, r"CRC_TEST FFFF A12B 29B1", 3.0, mega_start)
        if esp_hit and mega_hit:
            r.passed("ESP32: %s | Mega: %s" % (esp_hit[0], mega_hit[0]))
        else:
            r.failed("ESP32: %s | Mega: %s" % (
                esp_hit[0] if esp_hit else "no CRC_TEST line",
                mega_hit[0] if mega_hit else "no CRC_TEST line"))
        results.append(r)

        # ---------------- TEST 2: Mega -> ESP32 telemetry ------------------- #
        r = Result(2, "Mega -> ESP32")
        print("TEST 2: listening 30 s for Mega T/H frames ...", flush=True)
        time.sleep(30)
        before = esp_stats(esp)
        time.sleep(6)
        after = esp_stats(esp)
        if not before or not after:
            r.failed("no STATS answer from the ESP32")
        else:
            age = after.get("ageMs")
            rising = after["frames"] > before["frames"]
            d_crc = after["badCrc"] - before["badCrc"]
            if rising and age is not None and age < 2000 and d_crc == 0:
                r.passed("frames %d -> %d, badCrc +%d; %s" %
                         (before["frames"], after["frames"], d_crc, after["line"]))
            else:
                r.failed("frames %d -> %d, badCrc +%d, telemetry age %s ms" %
                         (before["frames"], after["frames"], d_crc, age))
        results.append(r)

        # ---------------- TEST 3: ESP32 -> Mega heartbeat ------------------ #
        r = Result(3, "ESP32 -> Mega")
        c1 = mega_counters(mega)
        print("TEST 3: waiting 10 s for Mega hbRx to advance ...", flush=True)
        time.sleep(10)
        c2 = mega_counters(mega)
        if not c1 or not c2:
            r.failed("no COUNTERS answer from the Mega")
        else:
            d_hb = c2["hbRx"] - c1["hbRx"]
            d_frames = c2["frames"] - c1["frames"]
            d_crc = c2["badCrc"] - c1["badCrc"]
            detail = ("hbRx +%d, frames +%d, badCrc +%d | %s" %
                      (d_hb, d_frames, d_crc, c2["line"]))
            if 7 <= d_hb <= 13 and d_frames > 0 and d_crc == 0:
                r.passed(detail)
            else:
                r.failed(detail + " (want hbRx +~10, frames rising, badCrc +0)")
        results.append(r)

        # ---------------- TEST 4: temperature consistency ------------------ #
        # Mega temp=<dC> and ESP32 STATS temp10 are both 0.1 C units: they
        # must agree within 5 (0.5 C) sample by sample.
        r = Result(4, "temperature consistency")
        rows, misses = [], []
        for i in range(10):
            m_start = mega.mark()
            time.sleep(1.2)
            md = mega_debug(mega, m_start)
            es = esp_stats(esp, wait=1.0)
            if not md or not es or "temp10" not in es:
                misses.append("sample %d: mega=%s esp=%s" %
                              (i + 1, md and md["temp10"],
                               es and es.get("temp10")))
                time.sleep(0.5)
                continue
            rows.append((md["temp10"], es["temp10"],
                         es["temp10"] - md["temp10"]))
        worst = max((abs(x[2]) for x in rows), default=0)
        detail = ("%d/10 samples, worst |delta| %d dC; e.g. Mega %d / ESP32 %d | %s" %
                  (len(rows), worst,
                   rows[0][0] if rows else 0, rows[0][1] if rows else 0,
                   rows[0][2] if rows else "-"))
        if len(rows) == 10 and worst <= 5:
            r.passed(detail)
        else:
            r.failed(detail + (" | mismatched samples: %s" % "; ".join(misses)
                               if misses else ""))
        results.append(r)

        # ---------------- TEST 5: temperature noise / statistics ---------- #
        r = Result(5, "temperature noise %d s" % args.noise_seconds)
        print("TEST 5: logging the Mega temperature for %d s ..."
              % args.noise_seconds, flush=True)
        samples = []
        start = mega.mark()
        t_begin = time.monotonic()
        next_report = 60
        while True:
            elapsed = time.monotonic() - t_begin
            if elapsed >= max(10, args.noise_seconds):
                break
            time.sleep(1.0)
            md = mega_debug(mega, start)
            if md:
                samples.append(md["temp10"])
            elapsed = time.monotonic() - t_begin
            if elapsed >= next_report:
                print("  ... %d/%d s (%d samples)" %
                      (int(elapsed), args.noise_seconds, len(samples)),
                      flush=True)
                next_report += 60
        if len(samples) < 10:
            r.failed("only %d temperature samples collected" % len(samples))
        else:
            n = len(samples)
            mean = sum(samples) / float(n)
            var = sum((s - mean) ** 2 for s in samples) / float(n)
            std = var ** 0.5
            jumps = [abs(samples[i + 1] - samples[i]) for i in range(n - 1)]
            worst_jump = max(jumps) if jumps else 0
            detail = ("n=%d mean=%.1f dC (%.2f C) min=%d max=%d (span %d dC) "
                      "std=%.2f dC maxjump=%d dC" %
                      (n, mean, mean / 10.0, min(samples), max(samples),
                       max(samples) - min(samples), std / 10.0, worst_jump))
            if worst_jump <= 30:
                r.passed(detail + " (no jump > 3 C)")
            else:
                r.failed(detail + " (jump > 3 C)")
        results.append(r)

        # ---------------- TEST 6: valid setpoint --------------------------- #
        r = Result(6, "valid setpoint 245 C")
        cmd_id, accepted, reason, lines = send_and_ack(esp, "SEND temp 245")
        if accepted == 1 and reason == 0:
            r.passed("id=%s accepted=1 reason=0 | %s" % (cmd_id, lines[-1]))
        else:
            r.failed("id=%s accepted=%s reason=%s | %s" %
                     (cmd_id, accepted, reason, " / ".join(lines)))
        results.append(r)

        # ---------------- TEST 7: out of range setpoint -------------------- #
        r = Result(7, "out of range 300 C")
        cmd_id, accepted, reason, lines = send_and_ack(esp, "SEND temp 300")
        note = reject_note(lines)
        if accepted == 0 and reason == 3:
            r.passed("id=%s accepted=0 reason=3 | %s" % (cmd_id, lines[-1]))
        else:
            r.failed("id=%s accepted=%s reason=%s | %s" %
                     (cmd_id, accepted, reason,
                      (note if note else " / ".join(lines))))
        results.append(r)

        # ---------------- TEST 8: fan applied values ----------------------- #
        # The Mega reports the APPLIED percentage in fan=; a request below
        # FAN_MIN_RUN_PCT (20) is raised to 20, a request of 0 is off (cold
        # and idle only).
        r = Result(8, "fan applied values")
        dbg = mega_debug(mega)
        if dbg is None:
            r.failed("no Mega debug line (is the Mega printing?)")
        elif dbg["state"] != 0:
            r.failed("Mega is not IDLE (state=%d); fan values need IDLE: %s" %
                     (dbg["state"], dbg["line"]))
        else:
            wanted = [(0, 0), (5, 20), (20, 20), (50, 50), (100, 100)]
            notes, ok = [], True
            for req, exp in wanted:
                m = mega.mark()
                cid, acc, rsn, lines = send_and_ack(esp, "SEND fan %d" % req)
                time.sleep(1.6)
                d = mega_debug(mega, m)
                fan = d["fan"] if d else None
                notes.append("fan %d: ack=%s/%s applied=%s (want %d)" %
                             (req, acc, rsn, fan, exp))
                if acc != 1 or rsn != 0 or fan != exp:
                    ok = False
            (r.passed if ok else r.failed)("; ".join(notes))
        results.append(r)

        # ---------------- TEST 9: fan invalid values ----------------------- #
        r = Result(9, "fan invalid values")
        notes, ok = [], True
        for kw in ("SEND fan 101", "SEND fan -1"):
            cid, acc, rsn, lines = send_and_ack(esp, kw)
            note = reject_note(lines)
            notes.append("%s: ack=%s/%s%s" %
                         (kw.replace("SEND ", ""), acc, rsn,
                          (" gateway=%s" % note) if note else ""))
            if acc == 0 and rsn == 3:
                continue
            if acc is None and note:
                continue          # rejected, but by the gateway (no A frame)
            ok = False
        (r.passed if ok else r.failed)("; ".join(notes))
        results.append(r)

        # ---------------- TEST 10: fan safety floor ------------------------ #
        r = Result(10, "fan safety floor on start")
        seq, ok = [], True
        cid, acc, rsn, lines = send_and_ack(esp, "SEND fan 30")
        seq.append("fan 30 ack=%s/%s" % (acc, rsn))
        if acc != 1:
            ok = False
        time.sleep(1.6)
        d = mega_debug(mega)
        seq.append("applied fan=%s" % fan_line_pct(d))
        if not d or d["fan"] != 30:
            ok = False
        m = mega.mark()
        cid, acc, rsn, lines = send_and_ack(esp, "SEND start")
        seq.append("start ack=%s/%s" % (acc, rsn))
        left = wait_mega_state(mega, {1, 2, 3, 4, 5, 6}, m, 6.0)
        if left is None:
            seq.append("state stayed IDLE")
            if acc == 1:
                ok = False
        else:
            seq.append("state=%d fan=%d" % (left["state"], left["fan"]))
            if left["fan"] != 100:
                ok = False
        m = mega.mark()
        cid, acc, rsn, lines = send_and_ack(esp, "SEND stop")
        seq.append("stop ack=%s/%s" % (acc, rsn))
        time.sleep(4.0)
        rows = collect_debug(mega, m)
        if rows:
            step = max(1, len(rows) // 6)
            seq.append("after stop state/fan: %s" %
                       " ".join("%d/%d" % (x["state"], x["fan"])
                                for x in rows[::step]))
        for x in rows:
            if x["state"] != 0 and x["fan"] != 100:
                ok = False
                seq.append("VIOLATION %s" % x["line"])
        (r.passed if ok else r.failed)("; ".join(seq))
        results.append(r)

        # ---------------- TEST 11: speed command --------------------------- #
        r = Result(11, "speed command")
        notes, ok = [], True
        m = mega.mark()
        cid, acc, rsn, lines = send_and_ack(esp, "SEND speed 50")
        notes.append("speed 50: ack=%s/%s" % (acc, rsn))
        if acc != 1 or rsn != 0:
            ok = False
        time.sleep(2.0)
        rows = collect_debug(mega, m)
        worst_steps = max((abs(x["steps"]) for x in rows), default=0)
        notes.append("max |steps| %d over %d lines (TEST_MODE: must be 0)" %
                     (worst_steps, len(rows)))
        if worst_steps != 0:
            ok = False
        for kw in ("SEND speed 0", "SEND speed 101"):
            cid, acc, rsn, lines = send_and_ack(esp, kw)
            note = reject_note(lines)
            notes.append("%s: ack=%s/%s%s" %
                         (kw.replace("SEND ", ""), acc, rsn,
                          (" gateway=%s" % note) if note else ""))
            if acc == 1:
                ok = False                     # must be rejected
            elif acc == 0 and rsn != 3:
                ok = False
            elif acc is None and not note:
                ok = False
        (r.passed if ok else r.failed)("; ".join(notes))
        results.append(r)

        # ---------------- TEST 12: start / pause / resume / stop ----------- #
        r = Result(12, "start/pause/resume/stop")
        m = mega.mark()
        seq, ok = [], True
        for kw in ("SEND start", "SEND pause", "SEND resume", "SEND stop"):
            cid, acc, rsn, lines = send_and_ack(esp, kw)
            seq.append("%s ack=%s/%s" % (kw.replace("SEND ", ""), acc, rsn))
            if acc is None:
                ok = False
            time.sleep(1.2)
        rows = collect_debug(mega, m)
        duty = max((x["duty10"] for x in rows), default=0)
        steps = max((abs(x["steps"]) for x in rows), default=0)
        states = sorted(set(x["state"] for x in rows))
        seq.append("duty10 max=%d steps max=%d states=%s over %d lines" %
                   (duty, steps, states, len(rows)))
        if duty != 0 or steps != 0:
            ok = False
        (r.passed if ok else r.failed)("; ".join(seq))
        results.append(r)

        # ---------------- TEST 13: stability ------------------------------- #
        r = Result(13, "stability %d s" % args.stability_seconds)
        esp_before = esp_stats(esp)
        mega_before = mega_counters(mega)
        link_faults = len(find_all(esp, r"LINK FAULT"))
        esp_boots = len(find_all(esp, r"\[BOOT\] 3awedlou"))
        mega_boots = len(find_all(mega, r"Boot complete"))
        seconds = max(10, args.stability_seconds)
        window_start = time.monotonic()
        while True:
            elapsed = time.monotonic() - window_start
            if elapsed >= seconds:
                break
            time.sleep(int(min(60, max(1, seconds - elapsed))))
            print("  ... %d/%d s" % (int(time.monotonic() - window_start), seconds),
                  flush=True)
        esp_after = esp_stats(esp)
        mega_after = mega_counters(mega)
        if not (esp_before and esp_after and mega_before and mega_after):
            r.failed("missing STATS/COUNTERS snapshot")
        else:
            d_frames = esp_after["frames"] - esp_before["frames"]
            d_esp_crc = esp_after["badCrc"] - esp_before["badCrc"]
            d_esp_mal = esp_after["malformed"] - esp_before["malformed"]
            d_mega_crc = mega_after["badCrc"] - mega_before["badCrc"]
            d_hb = mega_after["hbRx"] - mega_before["hbRx"]
            new_faults = len(find_all(esp, r"LINK FAULT")) - link_faults
            new_esp_boots = len(find_all(esp, r"\[BOOT\] 3awedlou")) - esp_boots
            new_mega_boots = len(find_all(mega, r"Boot complete")) - mega_boots
            detail = ("esp frames +%d, badCrc +%d, malformed +%d, linkFaults +%d, "
                      "reboots esp=%d mega=%d, mega badCrc +%d, hbRx +%d, "
                      "last age %s ms" %
                      (d_frames, d_esp_crc, d_esp_mal, new_faults,
                       new_esp_boots, new_mega_boots, d_mega_crc, d_hb,
                       esp_after.get("ageMs")))
            ok = (d_frames > 0 and d_esp_crc == 0 and d_esp_mal == 0 and
                  d_mega_crc == 0 and d_hb > 0 and new_faults == 0 and
                  new_esp_boots == 0 and new_mega_boots == 0 and
                  (esp_after.get("ageMs") or 99999) < 2000)
            (r.passed if ok else r.failed)(detail)
        results.append(r)

        # ---------------- TEST 14 / 15: need the operator ------------------ #
        r = Result(14, "link loss (unplug GPIO16)")
        r.evidence = "NOT RUN: needs the operator; run --link-loss"
        results.append(r)
        r = Result(15, "sensor-open fan floor")
        r.evidence = "NOT RUN: needs the operator; run --sensor-open"
        results.append(r)
    finally:
        pass

    return report(results, mega, esp, stamp)


if __name__ == "__main__":
    sys.exit(main())
