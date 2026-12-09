# Heater overshoot - tuning plan (for the owner to apply)

Status: **PROPOSED, NOT APPLIED.** Written 2026-12-09 from two real runs on the
bench machine (`3awedlou-001`, Mega on COM14). Nothing in `pid.cpp` or the
control path is changed by this document.

No safety limit, pin or `TEST_MODE` value is touched by this plan.

---

## 1. What was measured

Both runs used the app path (`PUT /api/machines/{id}/controls` with
`targetTemperatureC` and `heaterOn: true`), so the Mega received
`setTargetTemperature` and `start`. The probe and the owner's thermometer agreed
(55 C on both while cooling), so this is a control problem, not a measurement
problem.

### Run 1 - target 60 C, starting with the controller's setpoint at 245 C

| Time (UTC) | Reading | Heater |
|---|---|---|
| 00:41:57 | 51.3 C | on |
| 00:42:03 | 62.2 C (target passed) | on |
| 00:42:15 | 79.7 C | on |
| 00:42:27 | 88.1 C | on |
| 00:42:29 | 88.8 C | off, `faultCode=4` |

Peak 88.8 C, **28.8 C over target**. `FAULT_THERMAL_RUNAWAY` latched.

### Run 2 - target 60 C, controller setpoint already near 60 C

| Time (UTC) | Reading | Heater | Motor |
|---|---|---|---|
| 00:54:43 | 64.2 C | on | off |
| 00:54:45 | 65.1 C | on | off |
| 00:54:47 | 65.7 C | on | **on** (`extruding`) |
| 00:54:55 | 67.7 C | off | on |
| 00:55:01 | **68.2 C peak** | off | off |
| 00:55:35 | 59.4 C | off | off |

**8.2 C over target**, `FAULT_THERMAL_RUNAWAY` (code 4) latched again.

The runaway rule is `RUNAWAY_MARGIN_C 5.0` for `RUNAWAY_SEC 10` (`config.h`
lines 142 and 153). Both overshoots are larger than the margin, so **with the
present tuning no heat run can avoid the fault**. At the real 245 C setpoint the
same +8 C behaviour trips the same rule.

---

## 2. Why it happens

1. **The controller keeps its own setpoint** (`Pid::setpoint` in `pid.h:20`) and
   moves it toward the saved target at `PID_SETPOINT_RAMP 1.0f` **per control
   loop** (`pid.cpp:75`, used at `pid.cpp:149/152`). The loop is
   `CTRL_LOOP_MS 200` (`config.h:78`), so the ramp runs at about 5 C per second.
2. **`pidSetTarget()` sets only the target, never the setpoint**
   (`pid.cpp:228`). At boot the setpoint is the 245 C default
   (`pid.cpp:86` via `pidInit`, called at `mega-controller.ino:546`). When the
   owner sets 60 C and starts, the controller still aims at 245 C and walks down
   over about 38 s. Run 1 is exactly that: full power until the block was
   already near 82 C.
3. **`Kp 5.0` saturates very early** (`pid.cpp:55`). With a duty cap of 255, any
   error above 51 C already commands full power. Run 2 shows the same effect on
   a smaller scale: the loop asks for full power until the reading is roughly
   8 C past the target, then the safety layer, not the controller, stops it.
4. The gains are untuned on purpose. `pid.cpp` header says so: "They are NOT
   tuned. They must be re-tuned by the owner on the real machine."

---

## 3. Recommended change (two edits, `pid.cpp` plus one line in the sketch)

The aim is a heater that never applies full power far from the target, so the
overshoot stays under the safety margin. It does not weaken any guard.

### Edit A - no stale ramp when heating starts

`firmware/mega-controller/mega-controller.ino`, in `controlHeater()`, the
`if (!heatEnabled)` block (line 160):

```cpp
    if (!heatEnabled) {
        p->integral = 0.0f;
        p->lastTimeMs = nowMs;
        p->setpoint = p->target;   /* NEW: start from the saved target, not a stale one */
        heaterOff();
        return 0.0f;
    }
```

Why: while the heater is off the controller setpoint follows the saved target,
so a run never begins with the 245 C boot value. This alone removes the run 1
failure (28.8 C over).

### Edit B - limit the setpoint lead over the measurement

`firmware/mega-controller/pid.cpp`, add one define next to the others (near
line 75):

```cpp
#define PID_LEAD_MAX_C  10.0f   /* max setpoint above the reading while heating */
```

and in `pidCompute()`, directly after `pidRampSetpoint(p, p->target);`
(line 166):

```cpp
    pidRampSetpoint(p, p->target);

    /* NEW: never demand more than PID_LEAD_MAX_C above the measurement.  Kp
     * saturates at a 51 C error, so a larger error only buys overshoot. */
    if (p->setpoint > temperature + PID_LEAD_MAX_C) {
        p->setpoint = temperature + PID_LEAD_MAX_C;
    }
```

Why: with a 10 C lead the largest error is 10 C, so the duty stays near
50/255 instead of 255/255. The heater still reaches the target: as the reading
rises, the allowed setpoint rises with it, and the integral finishes the last
few degrees.

This is the edit that removes the run 2 failure (8.2 C over).

### Optional C - make the ramp independent of the loop period

`PID_SETPOINT_RAMP` is per loop, so changing `CTRL_LOOP_MS` changes the ramp
speed. If you prefer, pass `dt` into `pidRampSetpoint()` and use
`p->setpoint += PID_RAMP_C_PER_S * dt;`. Not required for the fix above,
because Edit B caps the damage either way.

### If the approach feels too slow

Raise `PID_LEAD_MAX_C` to 15 and retest step 2 below. Do not raise it above 30:
at 30 C of error `Kp` is already back to full power.

---

## 4. What must NOT change

- `RUNAWAY_MARGIN_C`, `RUNAWAY_SEC`, `OVERTEMP_FAULT_C`, `TARGET_MAX_C`
- `MAX_HEATER_DUTY`, any pin, `TEST_MODE` (stays 0)
- The safety layer in `safety.cpp`

A test that only passes because a limit was widened is not a pass.

---

## 5. Retest procedure

1. Build the Mega firmware, flash with **12 V OFF**, then restore 12 V.
2. Confirm the boot line and `faultCode=0`, machine `idle`.
3. Set target 60 C and start heating. **Accept when:** peak stays at or below
   65 C, the reading settles within 60 +/- 2 C and holds for 60 s, and no fault
   latches.
4. If step 3 passes, repeat for 120, 200 and 245 C. Start each run from the
   previous settled value so no run begins with a large step.
5. Record the probe reading and the thermometer reading at each settled target.

If a run faults again, stop and record the peak. Do not widen the margin.

---

## 6. Open items not covered by this plan

- **Run 1 fired inside its own suppression window.** The setpoint change was
  noted at about 00:41:44, `RUNAWAY_SUPPRESS_S 60` (`config.h:154`) should have
  blocked the guard until 00:42:44, yet it latched at 00:42:29. Run 2 behaved as
  designed (crossed 65.1 C at 00:54:45, latched at 00:54:55). Cause not found.
- **The motor starts during heating.** In remote mode `SM_READY` goes straight
  to `SM_RUNNING` (`state_machine.cpp:219`), so `start` energises the stepper
  once the target is reached. The motor also toggled on and off every 2 s while
  the reading sat near the target. This is separate from the PID and is not
  changed here.
