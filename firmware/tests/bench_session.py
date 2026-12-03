#!/usr/bin/env python3
"""bench_session.py - long-lived orchestrator for the 3awedlou tethered bench.

It keeps BOTH USB consoles open for the whole session (opening a port can
reset a board, so it is done exactly once) and is driven by single-word
commands on stdin, so the operator can insert a physical check between steps.

Reuses the readers/parsers from uart_link_test.py (same folder).

Commands (one per line on stdin):
    b                 phase B: CRC, 30 s frames, temp consistency, temp 245/300
    fan <pct>         SEND fan <pct>; print ACK + the Mega fan= within 3 s
    start | stop      SEND start / SEND stop; print ACK + Mega fan= line
    status            latest Mega debug line + one ESP32 STATS line
    reset-arm         note the last Mega boot line index (for the owner's reset)
    reset-check       print every line since reset-arm (boot lines, first fan=)
    d <tokenfile>     phase D API check (setFan 60/100/0/100, temp 245/400)
    soak <minutes> <tokenfile>   phase E: alternate 100/50 every 2 min, log 1/min
    q                 close and quit

Nothing here can energize the heater or the stepper: both boards run
TEST_MODE 1 and the heater cartridge and stepper are unplugged.
"""

import json
import os
import queue
import sys
import threading
import time
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import uart_link_test as U  # noqa: E402

API = "http://127.0.0.1:8000"
CMDFILE = os.path.join(U.LOG_DIR, "bench_cmd.txt")

def cmd_reader(q, stop):
    """Poll a command file (the PTY stdin is unreliable on Windows)."""
    while not stop.is_set():
        try:
            if os.path.exists(CMDFILE):
                with open(CMDFILE, "r", encoding="utf-8") as fh:
                    lines = fh.read().splitlines()
                os.remove(CMDFILE)
                for ln in lines:
                    if ln.strip():
                        q.put(ln.strip())
        except Exception:
            pass
        time.sleep(0.2)


def api(method, path, token, body=None, timeout=10):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(API + path, data=data, method=method)
    req.add_header("Authorization", "Bearer " + token)
    if data:
        req.add_header("Content-Type", "application/json")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8", "replace")
            return resp.status, (json.loads(raw) if raw.strip() else None), raw
    except urllib.error.HTTPError as exc:
        raw = exc.read().decode("utf-8", "replace")
        return exc.code, None, raw
    except Exception as exc:                                  # network
        return None, None, str(exc)


def read_token(path):
    with open(path, "r", encoding="utf-8") as fh:
        return fh.read().strip()


class Bench:
    def __init__(self, mega_port, esp_port):
        os.makedirs(U.LOG_DIR, exist_ok=True)
        stamp = time.strftime("%Y%m%d_%H%M%S")
        self.stamp = stamp
        self.mega_log = os.path.join(U.LOG_DIR, "bench_%s_mega.log" % stamp)
        self.esp_log = os.path.join(U.LOG_DIR, "bench_%s_esp32.log" % stamp)
        self.mega = U.Reader("MEGA", mega_port, 9600, self.mega_log)
        self.esp = U.Reader("ESP32", esp_port, 115200, self.esp_log)
        self.mega.start()
        self.esp.start()
        print("# logs: %s | %s" % (self.mega_log, self.esp_log), flush=True)
        print("# settling %.0f s ..." % U.SETTLE_S, flush=True)
        time.sleep(U.SETTLE_S)

    # ---------------------------------------------------------------- helpers
    def mega_row(self, start=0):
        return U.mega_debug(self.mega, start)

    def mega_since(self, start):
        return [t for _t, t in self.mega.since(start)]

    def fan_step(self, pct, dwell=0.0):
        m = self.mega.mark()
        cid, acc, rsn, lines = U.send_and_ack(self.esp, "SEND fan %s" % pct)
        row = None
        deadline = time.time() + 3.0
        while time.time() < deadline:
            row = self.mega_row(m)
            if row:
                break
            time.sleep(0.1)
        if dwell:
            time.sleep(dwell)
        ack = next((t for t in lines if "[ACK]" in t), lines[-1] if lines else "-")
        print("# fan %s: ack id=%s accepted=%s reason=%s | %s" %
              (pct, cid, acc, rsn, ack), flush=True)
        if row:
            print("# fan %s: mega %s" % (pct, row["line"]), flush=True)
        else:
            print("# fan %s: NO MEGA fan= LINE within 3 s" % pct, flush=True)
        return {"pct": pct, "id": cid, "accepted": acc, "reason": rsn,
                "ack": ack, "mega": row}

    def status(self):
        row = self.mega_row()
        print("# mega: %s" % (row["line"] if row else "NO DEBUG LINE"),
              flush=True)
        st = U.esp_stats(self.esp)
        print("# esp32: %s" % (st["line"] if st else "NO STATS LINE"),
              flush=True)
        return row, st

    # ------------------------------------------------------------------ B
    def phase_b(self):
        print("# ===== PHASE B =====", flush=True)
        # boot lines captured by the port open
        boot = [t for _t, t in self.mega.since(0) if "Boot complete" in t]
        mode = [t for _t, t in self.mega.since(0) if "TEST_MODE" in t]
        for t in boot[:2]:
            print("# B boot: %s" % t, flush=True)
        for t in mode[:2]:
            print("# B mode: %s" % t, flush=True)
        if not boot:
            print("# B boot: NOT SEEN (no Mega reset on port open)", flush=True)

        # 1 CRC
        e0, m0 = self.esp.mark(), self.mega.mark()
        self.esp.send("CRC_TEST")
        self.mega.send("CRC_TEST")
        eh = U.wait_for(self.esp, r"CRC_TEST FFFF A12B 29B1", 3.0, e0)
        mh = U.wait_for(self.mega, r"CRC_TEST FFFF A12B 29B1", 3.0, m0)
        print("# B CRC: esp=%s | mega=%s | %s" %
              ("OK" if eh else "MISSING", "OK" if mh else "MISSING",
               "PASS" if eh and mh else "FAIL"), flush=True)

        # 2 30 s of frames
        a = U.esp_stats(self.esp)
        print("# B frames: recording 30 s ...", flush=True)
        time.sleep(30)
        b = U.esp_stats(self.esp)
        if a and b and "frames" in a and "frames" in b:
            d = b["frames"] - a["frames"]
            dcrc = b["badCrc"] - a["badCrc"]
            print("# B frames: %d -> %d (+%d), badCrc +%d, malformed +%d | %s | %s"
                  % (a["frames"], b["frames"], d, dcrc,
                     b["malformed"] - a["malformed"], b["counters_line"],
                     "PASS" if d > 0 and dcrc == 0 else "FAIL"), flush=True)
        else:
            print("# B frames: FAIL (no STATS answer)", flush=True)

        # 3 temperature consistency (10 paired samples)
        rows = []
        for i in range(10):
            mm = self.mega.mark()
            time.sleep(1.2)
            md = self.mega_row(mm)
            es = U.esp_stats(self.esp, wait=1.0)
            if md and es and "temp10" in es:
                rows.append((md["temp10"], es["temp10"],
                             es["temp10"] - md["temp10"]))
        worst = max((abs(r[2]) for r in rows), default=None)
        print("# B temp: %d/10 pairs, worst |delta| %s dC | %s" %
              (len(rows), worst, rows[:5]), flush=True)

        # 4 setpoints
        cid, acc, rsn, lines = U.send_and_ack(self.esp, "SEND temp 245")
        print("# B temp245: id=%s accepted=%s reason=%s | %s" %
              (cid, acc, rsn, lines[-1] if lines else "-"), flush=True)
        cid, acc, rsn, lines = U.send_and_ack(self.esp, "SEND temp 300")
        print("# B temp300: id=%s accepted=%s reason=%s | %s" %
              (cid, acc, rsn, lines[-1] if lines else "-"), flush=True)

        # 5 IDLE / fault state
        row = self.mega_row()
        print("# B state: %s" % (row["line"] if row else "NO DEBUG LINE"),
              flush=True)
        if row:
            print("# B idle: state=%d fault=%d -> %s" %
                  (row["state"], row["fault"],
                   "PASS" if row["state"] == 0 and row["fault"] == 0 else "FAIL"),
                  flush=True)

    # ------------------------------------------------------------------ E
    def soak(self, minutes, token, machine):
        print("# ===== PHASE E soak %d min =====" % minutes, flush=True)
        print("# cmd path: POST %s/api/machines/%s/commands" % (API, machine),
              flush=True)
        start = time.monotonic()
        next_fan = 0
        fans = [100, 50]
        idx = 0
        while True:
            elapsed = time.monotonic() - start
            if elapsed >= minutes * 60:
                break
            if elapsed >= next_fan:
                pct = fans[idx % 2]
                idx += 1
                code, body, raw = api("POST", "/api/machines/%s/commands" % machine,
                                      token, {"command": "setFan", "value": pct})
                print("# E %5.0fs setFan %d -> http %s %s" %
                      (elapsed, pct, code, (raw or "")[:160]), flush=True)
                next_fan = elapsed + 120
            row = self.mega_row()
            st = U.esp_stats(self.esp, wait=1.0)
            code, body, raw = api("GET", "/api/machines/%s" % machine, token)
            seen = None
            if isinstance(body, dict):
                for k in ("secondsSinceLastSeen", "seconds_since_last_seen"):
                    if k in body:
                        seen = body[k]
            print("# E %5.0fs mega=%s | esp=%s | api=%s seen=%s" %
                  (elapsed, row["line"] if row else "NONE",
                   st["counters_line"] if st else "NONE", code, seen),
                  flush=True)
            time.sleep(60)
        print("# E soak done", flush=True)


def main():
    if len(sys.argv) < 3:
        sys.exit("usage: bench_session.py --mega COM14 --esp COM13")
    mega = esp = None
    for i, a in enumerate(sys.argv):
        if a == "--mega":
            mega = sys.argv[i + 1]
        if a == "--esp":
            esp = sys.argv[i + 1]
    b = Bench(mega, esp)
    arm = 0
    q = queue.Queue()
    stop = threading.Event()
    threading.Thread(target=cmd_reader, args=(q, stop), daemon=True).start()
    print("# ready: write commands to %s" % CMDFILE, flush=True)
    try:
        while True:
            cmd = q.get()
            print("# >>> %s" % cmd, flush=True)
            try:
                if cmd == "q":
                    break
                elif cmd == "b":
                    b.phase_b()
                elif cmd.startswith("fan "):
                    b.fan_step(cmd.split()[1])
                elif cmd == "start":
                    m = b.mega.mark()
                    cid, acc, rsn, lines = U.send_and_ack(b.esp, "SEND start")
                    left = U.wait_mega_state(b.mega, {1, 2, 3, 4, 5, 6}, m, 6.0)
                    print("# start: id=%s accepted=%s reason=%s | state=%s fan=%s | %s"
                          % (cid, acc, rsn,
                             left["state"] if left else "IDLE",
                             left["fan"] if left else "n/a",
                             (left or {}).get("line", lines[-1] if lines else "-")),
                          flush=True)
                elif cmd == "stop":
                    cid, acc, rsn, lines = U.send_and_ack(b.esp, "SEND stop")
                    time.sleep(3.0)
                    row = b.mega_row()
                    print("# stop: id=%s accepted=%s reason=%s | %s" %
                          (cid, acc, rsn,
                           row["line"] if row else "no debug line"), flush=True)
                elif cmd == "status":
                    b.status()
                elif cmd == "reset-arm":
                    arm = b.mega.mark()
                    print("# armed at mega line index %d" % arm, flush=True)
                elif cmd == "reset-check":
                    for t in b.mega_since(arm):
                        print("# post-reset: %s" % t, flush=True)
                elif cmd.startswith("soak "):
                    parts = cmd.split()
                    b.soak(int(parts[1]), read_token(parts[2]), parts[3])
                elif cmd.startswith("d "):
                    token = read_token(cmd.split()[1])
                    code, body, raw = api("GET", "/api/machines", token)
                    print("# D machines: http %s %s" % (code, (raw or "")[:400]),
                          flush=True)
                else:
                    print("# unknown command", flush=True)
            except Exception as exc:
                print("# ERROR: %r" % (exc,), flush=True)
    finally:
        stop.set()
        b.mega.close()
        b.esp.close()
        print("# closed", flush=True)


if __name__ == "__main__":
    main()
