# Bench UART/link test report - TEST-ONLY session

Date: 2026-10-06. Branch: feat/firmware-v2. All logs in firmware/tests/logs/.
Boards: Mega 2560 on COM9 (arduino-cli FQBN arduino:avr:mega), ESP32 on COM15
(arduino-cli shows "Unknown"). Wiring per session brief: Mega TX1 pin18 ->
ESP32 GPIO26 RX, ESP32 GPIO25 TX -> Mega RX1 pin19, common GND. Heater 12 V and
motor 12 V supplies physically disconnected (operator-stated; not verifiable
over serial). Mega runs the TEST_MODE=1 build (operator-stated; consistent with
keyword behavior in T2). No upload/flash was performed. No tracked file was
changed by this session.

Port check (arduino-cli board list, real ports):
  COM15 serial   Serial Port (USB) Unknown
  COM9  serial   Serial Port (USB) Arduino Mega or Mega 2560 arduino:avr:mega

## 1. Results

| ID | What was run | Verdict | Evidence (log file + quoted lines) |
|----|--------------|---------|------------------------------------|
| T1 | Mega alone, 20 s passive capture (2 runs; 2nd from port open) | PASS (expected repeating lines, no reboot); boot lines: none observed | T1-mega-passive-20s.log: "23:23:46.340 sta=0 temp=339 dC duty=0 dP steps=0 fault=0" (mid-stream fragment, capture opened mid-line), "23:23:46.341 state=0 temp=339 dC duty=0 dP steps=0 fault=0", "23:24:06.074 state=0 temp=338 dC duty=0 dP steps=0 fault=0" |
| T2 | Mega keywords PING, UART_TEST, CRC_TEST, TELEMETRY_TEST, COMMAND_TEST (one per run, 5 s capture after send) | PASS (all 5 exact expected outputs; "cmd ..." line NOT observed, see note) | T2-mega-PING.log: "23:24:20.048 PONG" - T2-mega-UART_TEST.log: "23:24:28.491 UART_TEST_OK" - T2-mega-CRC_TEST.log: "23:24:36.998 CRC_TEST FFFF A12B 29B1" - T2-mega-TELEMETRY_TEST.log: "23:24:45.429 TELEMETRY_TEST_SENT" - T2-mega-COMMAND_TEST.log: "23:24:53.925 $3W,1,C,1,testcmd,setTargetTemperature,2450,4294967295*9ED6" and "23:24:53.925 COMMAND_TEST_SENT" |
| T3 | ESP32 alone, 30 s passive capture after RTS reset pulse | PASS (boot lines + G1 TWDT error observed; Wi-Fi OK; NTP OK; MQTT failing as expected; bad CRC=0; LINK FAULT=0; link restored=0) | T3-esp32-passive-30s.log: "23:25:29.475 rst:0x1 (POWERON_RESET),boot:0x13 (SPI_FAST_FLASH_BOOT)", "23:25:29.852 [BOOT] 3awedlou esp32-gateway", "23:25:29.852 [BOOT] UNTESTED on hardware - bench build", "23:25:29.852 E (68) task_wdt: esp_task_wdt_init(517): TWDT already initialized", "23:25:29.946 [WIFI] connecting to 'MAXBOX5G_251C'", "23:25:37.343 [WIFI] connected", "23:25:37.343 [MQTT] connecting...", "23:25:37.343 [MQTT] disconnected, reason 0", "23:25:47.081 [NTP] time synced (UTC)" |
| T4 | ESP32 keywords PING, CRC_TEST, UART_TEST (5 s capture each) | NOT RUN - keyword handler not compiled into flashed build; no response observed | T4-esp32-PING.log: only "23:28:36.261 ### SENT: 'PING'" then nothing until "23:28:41.307 ### capture end" - T4-esp32-CRC_TEST.log: same silence - T4-esp32-UART_TEST.log: same silence (only periodic MQTT lines). Code: esp32-gateway.ino:855 "#define TEST_MODE 0" + :857 "#if TEST_MODE" (handler compiled out) |
| T5 | Link test, 60 s, both ports captured simultaneously, no keywords | UNCLEAR (non-discriminating silence, see note) - LINK FAULT lines: 0; bad CRC lines: 0 | T5-link-esp32-60s.log: only "23:29:22.355 [MQTT] connecting...", "23:29:22.357 [MQTT] disconnected, reason 0", "23:29:52.366 [MQTT] connecting...", "23:29:52.367 [MQTT] disconnected, reason 0" (no [UART] lines at all) - T5-link-mega-60s.log: 113 "state=..." lines, e.g. "23:29:11.357 state=0 temp=308 dC duty=0 dP steps=0 fault=0" |
| T6 | Both captured; TELEMETRY_TEST sent on Mega; watch ESP32 next 5 s | UNCLEAR (nothing printed; code prints nothing on success - does not prove reception) | T6-mega-telemetrytest.log: "23:31:04.313 ### SENT: 'TELEMETRY_TEST'", "23:31:04.373 TELEMETRY_TEST_SENT" - T6-esp32-watch.log: zero device lines between "23:30:56.280 ### capture start ..." and "23:31:19.325 ### capture end" |
| T7 | Both captured; UART_TEST sent on ESP32; watch Mega | NOT RUN - ESP32 keyword handler compiled out, no H frame could be triggered (same root cause as T4) | T7-esp32-uarttest.log: "23:33:41.682 ### SENT: 'UART_TEST'" then only MQTT lines - T7-mega-watch.log: only "state=..." lines, e.g. "23:33:55.305 state=0 temp=321 dC duty=0 dP steps=0 fault=0" |
| T8 | Does any serial output expose Mega protocolCounters()? | NOT RUN (code inspection only) - exists but NOT exposed anywhere; see proposed changes | firmware/mega-controller/protocol.cpp:56 "void protocolCounters(uint16_t *frames, uint16_t *badCrc,"; grep shows no caller in the sketch (only protocol.cpp/protocol.h) |
| T9 | Repeat T5 for 5 minutes, count totals | PASS as observed: bad CRC=0, LINK FAULT=0, reboots=0 on both boards (same non-discriminating caveat as T5) | T9-soak-esp32-300s.log: 10x "[MQTT] connecting..." / "[MQTT] disconnected, reason 0" pairs, zero [UART] lines, e.g. "23:35:22.383 [MQTT] connecting...", "23:35:22.385 [MQTT] disconnected, reason 0" - T9-soak-mega-300s.log: 509 "state=" lines, no boot lines, last state line "23:40:08.156 state=0 temp=304 dC duty=0 dP steps=0 fault=0" |

## Notes on specific results (interpretation, code-cited)

T1 boot lines / reboot: no boot lines appeared in either run. In the second run
(capture started at port open) the first line was a mid-stream fragment
("sta=0 temp=339 ..."), so the board was already running: no reboot observed in
the 20 s window, and no DTR reset occurred on this port open. The temp field is
tenths of a deg C (337-339 observed = 33.7-33.9): it is the Mega's raw
thermistor reading, NOT a verified temperature (sensor uncalibrated/unverified).

T2 "cmd testcmd ... reason N": NOT observed after COMMAND_TEST. Code-based
explanation (not an observed fact): the print goes through the rate-limited
debugPrint() - mega-controller.ino:96 "if (debugLastPrintMs != 0UL && now -
debugLastPrintMs < DEBUG_RATE_MS) return;" with DEBUG_RATE_MS=500
(config.h:79) - and the "state=..." debug line fires on the same limiter every
~500 ms (mega-controller.ino:332 is the "cmd %s %s -> reason %u" call), so the
cmd line is almost always dropped. The canned command ran through the real
apply+ACK path (mega-controller.ino:424-437); in TEST_MODE the heater driver is
hard-disabled every control cycle (mega-controller.ino controlHeater TEST_MODE
branch) and the motor is stopped, and state stayed 0 / fault=0 / duty=0 in the
log. Nothing heated or moved.

T3 open items: G1 CONFIRMED still present on the flashed build: "E (68)
task_wdt: esp_task_wdt_init(517): TWDT already initialized". No "[UART] 10s:"
summary line appeared in 30 s (nor in any later capture). Current source
initializes lastUartSummaryMs=0 (esp32-gateway.ino:103) and uartSummaryPoll()
(esp32-gateway.ino:828) would print "[UART] 10s: ..." on the first loop
iteration and every 10 s after that. Therefore the flashed ESP32 build appears
to predate the working-tree source (the 10 s summary feature is absent from
it). MQTT "disconnected, reason 0" repeating every ~30 s (backoff ceiling
MQTT_RETRY_MAX_MS) is the expected no-LAN-broker behavior.

T5/T6/T9 silence semantics (esp32-gateway.ino, read as instructed):
- "LINK FAULT" prints ONLY from uartLinkPoll() (esp32-gateway.ino:815), and
  line 817 is "if (lastMegaFrameMs == 0) return;  // never linked yet".
  A link that has NEVER delivered a valid frame stays SILENT forever; the
  fault print fires only after at least one valid T/H/A frame was received and
  then none arrive for UART_LINK_TIMEOUT_MS = 6000 ms (esp32-gateway/config.h).
- "link restored" prints ONLY in the T-frame branch of parseFrame()
  (esp32-gateway.ino:739), and only when uartLinkFault was latched. The
  H-frame branch (743-749) clears the fault and publishes an MQTT event but
  prints nothing on Serial.
- A VALID T frame prints nothing on success (T branch 736-742: state update,
  then statUartFrames++ at :742; no Serial print). With MQTT down, the
  telemetry publisher also returns before printing anything:
  esp32-gateway.ino:356 "if (!mqttConnected || !mega.valid) return;".
- bad-CRC prints are rate-limited to 1 per 10 s (BAD_CRC_PRINT_MS,
  esp32-gateway.ino:99) and counted regardless (statUartBadCrc).

Consequence: zero [UART] output from the ESP32 is consistent BOTH with a fully
working link (success is silent; the flashed build lacks the 10 s summary) AND
with a completely dead link (never-seen links stay silent). T5/T9 therefore
cannot discriminate, and T6's silence does not prove or disprove frame
reception. This is not a firmware bug - it is an observability gap.

T9 totals (300 s, both ports): Mega 509 "state=" debug lines (~1.7/s, rate-
limited at 500 ms), no boot lines (no Mega reboot). ESP32: 0 bad CRC, 0
LINK FAULT, 0 "link restored", 0 "[UART] 10s" summaries, no [BOOT] lines (no
ESP32 reboot), 10 MQTT connect/disconnect pairs.

## 2. What this does NOT prove

- That the Mega->ESP32 UART link physically delivers frames. The ESP32 prints
  nothing on success and stays silent on a never-seen link, and the flashed
  build lacks the 10 s counter summary, so no positive reception evidence was
  obtainable without flashing new firmware (forbidden this session).
- That the ESP32->Mega link works (T7 could not be triggered; no H frame sent).
- Frame parsing under load (no burst/stress test was run; only 1 Hz T + 1 Hz H).
- The command path end to end (no C frame ever crossed the link; COMMAND_TEST
  on the Mega exercised only the Mega-local apply+ACK path, and the ESP32
  keyword that sends a real C frame is compiled out in the flashed build).
- The MQTT command path (no LAN broker; MQTT never connected).
- Real temperature: the temp field (tenths of a deg C) is an unverified raw
  thermistor reading. No sensor calibration or plausibility check was done.
- Heater/motor behavior: supplies physically disconnected; TEST_MODE hard-
  disables both. Nothing here speaks to drive hardware.
- Watchdog behavior beyond boot (no stall was induced).
- That the flashed ESP32 binary matches the working tree: evidence (missing
  10 s summary, missing keyword handler) suggests it is OLDER than the source.

## 3. Proposed code changes (NONE applied)

P1. ESP32-side proof of received T frames.
    File: firmware/esp32-gateway/esp32-gateway.ino, parseFrame(), T branch,
    immediately after "statUartFrames++;" at line 742 (T branch ends at 743).
    Add one line: Serial.printf("[UART] T frame: temp10=%ld state=%ld "
    "uptime=%lu\n", (long)mega.temp10, (long)mega.state,
    (unsigned long)mega.uptimeMs);
    Reason: gives direct, positive evidence a valid T frame was received and
    parsed (T6 was non-discriminating). Note: the T stream is 1 Hz, so this
    adds ~1 console line/s; acceptable for bench builds, or gate it behind a
    debug flag.

P2. Mega-side proof of received H frames.
    File: firmware/mega-controller/mega-controller.ino, pollUart(), H branch,
    lines 379-380 ("} else if (type == 'H') { linkHeartbeat(); ... }").
    Add a counter + one-line print, e.g. "static uint32_t hbRx = 0; ..." then
    Serial.print("[UART] H rx total="); Serial.println(++hbRx);
    Reason: T7 showed the Mega prints NOTHING when an H frame arrives
    (linkHeartbeat() only feeds linkLostActive()), so reception is unprovable
    from the console today. Smallest change: one counter and one print in the
    existing H branch. (1 print/s at the 1 Hz H rate - bench-only acceptable,
    or print every Nth frame.)

P3. Expose the Mega receive-path counters (T8).
    File: firmware/mega-controller/mega-controller.ino, testModeTick(), in the
    USB-keyword else-if chain, before the fallback "else if (idx == 0)" at
    line 439 (i.e. after the COMMAND_TEST branch ending at line 438).
    Add a "COUNTERS" keyword that calls
    protocolCounters(&f, &badCrc, &framing, &oversize) (protocol.cpp:56) and
    prints the four uint16_t values.
    Reason: protocolCounters() exists but has no caller anywhere in the
    sketch, so frames/badCrc/framing/oversize are invisible from the console.
    A keyword keeps it out of the control path.

P4. (Root cause of T4/T7 being NOT RUN; a build/flash decision, not a code
    edit.) Enable the ESP32 bench keywords by building the gateway with
    TEST_MODE enabled (esp32-gateway.ino:855 currently "#define TEST_MODE 0",
    config.h does not define it) and re-flash, or confirm the flashed build is
    intentionally older. No source change is strictly required if the build
    flag can be passed as -DTEST_MODE=1 (note the in-file "#define TEST_MODE
    0" would then need guarding to avoid redefinition).

P5. (G1 follow-up, optional.) The flashed build still logs
    "esp_task_wdt_init(517): TWDT already initialized". Current source's
    reconfigure-first path (esp32-gateway.ino:928 "esp_err_t wdtErr = esp_task_wdt_reconfigure(&wdtCfg);" / :930 fallback "wdtErr = esp_task_wdt_init(&wdtCfg);") should avoid the
    fallback init() when reconfigure succeeds; re-verify on a freshly flashed
    build whether the message disappears, which will also confirm the build
    actually matches the source.

## 4. Exact commands used

Ports: Mega = COM9 (9600 8N1), ESP32 = COM15 (115200 8N1). NewLine "\n".
Helper (only file created besides logs): firmware/tests/logs/serial-capture.ps1
- opens the port, waits 3 s after open (unless -SettleSec 0, used only for
  passive boot capture where nothing is sent), optionally sends ONE line
  (marked "### SENT:"), captures N seconds with a per-line timestamp, closes
  the port. Simultaneous captures were two PowerShell processes started from
  bash with & and wait; timestamps come from the same PC clock.

1) arduino-cli board list
2) T1: powershell.exe -NoProfile -File serial-capture.ps1 -Port COM9 -Baud 9600 -Seconds 20 -Log T1-mega-passive-20s.log          (run 1, default 3 s settle)
       powershell.exe -NoProfile -File serial-capture.ps1 -Port COM9 -Baud 9600 -Seconds 20 -Log T1-mega-passive-20s.log -SettleSec 0   (run 2, from port open)
3) T2 (per keyword K in PING UART_TEST CRC_TEST TELEMETRY_TEST COMMAND_TEST):
       powershell.exe -NoProfile -File serial-capture.ps1 -Port COM9 -Baud 9600 -Seconds 5 -Send "K" -Log T2-mega-K.log
4) T3: powershell.exe -NoProfile -File serial-capture.ps1 -Port COM15 -Baud 115200 -Seconds 30 -Log T3-esp32-passive-30s.log -Reset -SettleSec 0
5) T4 (per keyword K in PING CRC_TEST UART_TEST):
       powershell.exe -NoProfile -File serial-capture.ps1 -Port COM15 -Baud 115200 -Seconds 5 -Send "K" -Log T4-esp32-K.log
6) T5: two background captures, COM9/9600/60s -> T5-link-mega-60s.log and COM15/115200/60s -> T5-link-esp32-60s.log, no keywords
7) T6: COM9 -Seconds 20 -Send "TELEMETRY_TEST" -SendDelaySec 5 -> T6-mega-telemetrytest.log; COM15 -Seconds 20 passive -> T6-esp32-watch.log (both started together)
8) T7: COM15 -Seconds 20 -Send "UART_TEST" -SendDelaySec 5 -> T7-esp32-uarttest.log; COM9 -Seconds 20 passive -> T7-mega-watch.log (both started together)
9) T9: two background captures, COM9/9600/300s -> T9-soak-mega-300s.log and COM15/115200/300s -> T9-soak-esp32-300s.log, no keywords
10) Log inspection: cat / grep / wc -l on the log files (exact quoted lines are in the table above)
11) git status --short (final, shown below)

Nothing was uploaded to either board. No machine command other than the
built-in keyword handlers was sent (Mega: the five allowed keywords only;
ESP32: PING/CRC_TEST/UART_TEST only - TELEMETRY_TEST and COMMAND_TEST were
deliberately NOT sent to the ESP32). No process was killed; all ports were
closed by the script at the end of each run.

## 5. Git state at session end

Pre-existing before this session (NOT created by it; left untouched):
  M firmware/mega-controller/config.h   (TEST_MODE 0 -> 1, the bench build
                                         setting; verified via git diff)
  ?? compile-esp.txt, compile-mega.txt, compile-mega-w.txt (compile logs)

Created by this session (untracked): firmware/tests/logs/ with serial-capture.ps1,
REPORT.md, and the T1-T9 *.log files. No tracked file was modified.
