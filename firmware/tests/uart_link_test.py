#!/usr/bin/env python3
"""uart_link_test.py - bench test for the Mega <-> ESP32 UART link.

Both boards must run their TEST_MODE=1 build (heater drive and stepper are
hard-disabled in TEST_MODE, so nothing can be energized from this script).

USB consoles (NOT the inter-board link, which is 115200 on both sides):
    Mega  USB console : 9600 8N1
    ESP32 USB console : 115200 8N1

Usage (Windows, pyserial required: py -3 -m pip install pyserial):
    py -3 firmware/tests/uart_link_test.py --mega COM14 --esp COM13
    py -3 firmware/tests/uart_link_test.py --mega COM14 --esp COM13 --skip-9
    py -3 firmware/tests/uart_link_test.py --mega COM14 --esp COM13 --link-loss

Options:
    --stability-seconds N   length of TEST 8 (default 600 = 10 minutes)
    --skip-9                do not run TEST 9 (interactive link-loss)
    --link-loss             run ONLY TEST 9 (unplug GPIO16 for 10 s)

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


def send_and_ack(esp, keyword):
    """SEND <keyword> on the ESP32; return (commandId, accepted, reason, lines)."""
    start = esp.mark()
    esp.send(keyword)
    sent = wait_for(esp, r"TEST: sent .* id=(t\d+)", 3.0, start)
    if not sent:
        return None, None, None, ["no 'TEST: sent' line for %s" % keyword]
    cmd_id = sent[1].group(1)
    ack = wait_for(esp, r"\[ACK\] %s accepted=(\d) reason=(\d+)" % re.escape(cmd_id),
                   4.0, start)
    if not ack:
        return cmd_id, None, None, [sent[0],
                                    "no [ACK] within 4 s for id=%s" % cmd_id]
    line, m = ack
    return cmd_id, int(m.group(1)), int(m.group(2)), [sent[0], line]


def test_link_loss(esp, mega, seconds=45):
    """Record for `seconds` and expect LINK FAULT, then frames resuming."""
    r = Result(9, "link loss (unplug GPIO16)")
    print("TEST 9: unplug the GPIO16 wire NOW, keep it out ~10 s, reconnect.")
    print("         recording %d s ..." % seconds, flush=True)
    start_esp = esp.mark()
    time.sleep(seconds)
    fault = wait_for(esp, r"LINK FAULT: no frames from Mega", 1.0, start_esp)
    restored = None
    for _t, text in esp.since(start_esp):
        if "link restored" in text:
            restored = text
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
        lines.append("%-2d %-26s %-8s %s" % (r.number, r.name, r.state, r.evidence))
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
    ap = argparse.ArgumentParser(description="Mega <-> ESP32 UART link bench test")
    ap.add_argument("--mega", required=True, help="Mega USB COM port, e.g. COM14")
    ap.add_argument("--esp", required=True, help="ESP32 USB COM port, e.g. COM13")
    ap.add_argument("--stability-seconds", type=int, default=600,
                    help="TEST 8 duration (default 600 = 10 minutes)")
    ap.add_argument("--skip-9", action="store_true", help="skip TEST 9")
    ap.add_argument("--link-loss", action="store_true",
                    help="run ONLY TEST 9 (unplug GPIO16 for 10 s)")
    ap.add_argument("--link-loss-seconds", type=int, default=45,
                    help="TEST 9 recording window (default 45 s)")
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
        print("settling %.0f s (a port open can reset the boards) ..." % SETTLE_S)
        time.sleep(SETTLE_S)

        # Startup snapshot: errors before this point are REPORTED but not
        # counted against a test (the boards were just reset by the port open).
        for side, snap in (("esp", esp_stats(esp)), ("mega", mega_counters(mega))):
            if snap:
                print("startup %-4s %s" % (side, snap["line"]))
            else:
                print("startup %-4s NO ANSWER to %s" % (
                    side, "STATS" if side == "esp" else "COUNTERS"))

        if args.link_loss:
            results.append(test_link_loss(esp, mega, args.link_loss_seconds))
            return report(results, mega, esp, stamp)

        # ---------------- TEST 1: CRC vectors on both boards ----------------
        r = Result(1, "CRC")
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

        # ---------------- TEST 2: Mega -> ESP32 telemetry -------------------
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
            if rising and age is not None and age < 2000:
                r.passed("frames %d -> %d; %s" %
                         (before["frames"], after["frames"], after["line"]))
            else:
                r.failed("frames %d -> %d, telemetry age %s ms" %
                         (before["frames"], after["frames"], age))
        results.append(r)

        # ---------------- TEST 3: ESP32 -> Mega heartbeat ------------------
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

        # ---------------- TEST 4: valid setpoint ---------------------------
        r = Result(4, "valid setpoint 245 C")
        cmd_id, accepted, reason, lines = send_and_ack(esp, "SEND temp 245")
        if accepted == 1 and reason == 0:
            r.passed("id=%s accepted=1 reason=0 | %s" % (cmd_id, lines[-1]))
        else:
            r.failed("id=%s accepted=%s reason=%s | %s" %
                     (cmd_id, accepted, reason, " / ".join(lines)))
        results.append(r)

        # ---------------- TEST 5: out of range -----------------------------
        r = Result(5, "out of range 300 C")
        cmd_id, accepted, reason, lines = send_and_ack(esp, "SEND temp 300")
        if accepted == 0 and reason == 3:
            r.passed("id=%s accepted=0 reason=3 (NACK_INVALID_VALUE) | %s" %
                     (cmd_id, lines[-1]))
        else:
            r.failed("id=%s accepted=%s reason=%s | %s" %
                     (cmd_id, accepted, reason, " / ".join(lines)))
        results.append(r)

        # ---------------- TEST 6: unsupported command ----------------------
        r = Result(6, "unsupported setFan")
        cmd_id, accepted, reason, lines = send_and_ack(esp, "SEND fan 50")
        if accepted == 0 and reason == 1:
            r.passed("id=%s accepted=0 reason=1 (NACK_UNSUPPORTED) | %s" %
                     (cmd_id, lines[-1]))
        else:
            r.failed("id=%s accepted=%s reason=%s | %s" %
                     (cmd_id, accepted, reason, " / ".join(lines)))
        results.append(r)

        # ---------------- TEST 7: start then stop --------------------------
        r = Result(7, "start / stop")
        s_id, s_acc, s_rsn, s_lines = send_and_ack(esp, "SEND start")
        time.sleep(1.0)
        t_id, t_acc, t_rsn, t_lines = send_and_ack(esp, "SEND stop")
        detail = ("start id=%s accepted=%s reason=%s | stop id=%s accepted=%s "
                  "reason=%s" % (s_id, s_acc, s_rsn, t_id, t_acc, t_rsn))
        if s_acc is not None and t_acc is not None:
            r.passed(detail)
        else:
            r.failed(detail + " | " + " / ".join(s_lines + t_lines))
        results.append(r)

        # ---------------- TEST 8: stability --------------------------------
        r = Result(8, "stability %d s" % args.stability_seconds)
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
            chunk = int(min(60, max(1, seconds - elapsed)))
            time.sleep(chunk)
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

        # ---------------- TEST 9: link loss --------------------------------
        if args.skip_9:
            r = Result(9, "link loss (unplug GPIO16)")
            r.evidence = "skipped (--skip-9)"
            results.append(r)
        else:
            print("")
            print("TEST 9 - LINK LOSS")
            print("  You will unplug the Mega TX1 -> GPIO16 wire for ~10 s.")
            print("  (Heater and stepper power must already be disconnected.)")
            answer = input("  Ready? type y then Enter to start the 45 s window: ")
            if answer.strip().lower().startswith("y"):
                results.append(test_link_loss(esp, mega, args.link_loss_seconds))
            else:
                r = Result(9, "link loss (unplug GPIO16)")
                r.evidence = "user declined"
                results.append(r)
    finally:
        pass

    return report(results, mega, esp, stamp)


if __name__ == "__main__":
    sys.exit(main())
