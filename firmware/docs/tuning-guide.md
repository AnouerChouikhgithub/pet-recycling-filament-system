# Tuning Guide (UNTESTED on hardware)

## Start from the legacy gains

The legacy sketch's starting point is Kp 5.0, Ki 0.1, Kd 30.0.  These are
documented as starting points only.  They MUST be re-tuned on the real
machine (process tests).  No auto-tune is provided in this session.

## PID

- Derivative on measurement, low-pass filtered (Tc 0.5 s).
- Conditional-integration anti-windup, integral clamp [-1000, 100].
- Output clamp [0, MAX_HEATER_DUTY] (config.h; default 255).  This is a
  PWM duty cap, NOT a temperature limit.  The hard over-temperature limit
  OVERTEMP_FAULT_C (default 260) is the real temperature ceiling.
- Output slew-rate limit (8 duty per loop).
- Bumpless transfer on HEATING/READY (integrator reset to current duty).
- Setpoint ramp (1 C per loop).
- Deadband accounts for ADC quantisation (0.35 C, ESTIMATE to confirm).

### ADC quantisation (computed from the beta formula)

At 245 C for R25=100k, B=3950, the thermistor resistance is approx
R ~= 330 ohm (estimated; confirm on the real part).  With Rs (series
resistor) = 100k:

- Divider current = 5/(100000+330) ~= 0.0498 mA.
- Thermistor voltage ~= 5 * 330/(103300) ~= 0.0163 V.
- One ADC count = 5/1023 ~= 4.888 mV.
- Resistance per count = Rs * dV / (Vcc - dV) ~= 100000 * 0.004888 /
  (5 - 0.004888) ~= 98 ohm.
- One ADC count ~= -1.75 C (temperature resolution of the ADC grid).

With Rs = 4.7k:

- Resistance per count ~= 4.7k * 0.004888 / (5 - 0.004888) ~= 4.5 ohm.
- One ADC count ~= -0.18 C.

With Rs = 1k:

- Resistance per count ~= 0.98 ohm.
- One ADC count ~= -0.017 C.

These are ESTIMATES to confirm on the real part.  The real thermistor,
series resistor and node capacitance decide the real resolution.

**Recommendation:** use a 100 nF capacitor from the ADC pin to GND to
filter the ADC and prevent aliasing at the digitiser.

## First order step-response procedure (safe)

1. Bench with no heater connected (and the hotend in a fume-safe area).
2. Set the target to the lowest safe PET temperature (e.g. 200 C, TODO).
3. Enable sim mode (SIM_SENSOR) and verify the loop reaches setpoint
   without overshoot.
4. Raise the setpoint in 5 C steps until the real heater is energised.
5. At each step record the peak overshoot, settling time and steady-state
   error.  Tune Kp to reduce overshoot, Kd to reduce the derivative kick,
   Ki to remove steady-state error.
6. Verify the soft over-temperature kill (duty forced 0 at setpoint +
   SOFT_MARGIN) and the hard latched limit.

## Tunable constants

| Parameter | Default | Note |
|---|---|---|
| CTRL_LOOP_MS | 200 | configurable |
| MAX_HEATER_DUTY | 255 | duty cap, NOT a temperature limit |
| OVERTEMP_FAULT_C | 260 | TODO confirm from process tests |
| TARGET_C | 245 | TODO confirm |
| SOFT_MARGIN_C | 2 | |
| Kp/Ki/Kd | 5.0 / 0.1 / 30.0 | legacy starting point, not tuned |
| PID_DEADBAND | 0.35 | ADC quantisation, ESTIMATE |
| MOTOR_MIN_TEMP_C | 40 | TODO confirm |
| WDT_TIMEOUT_S | 8 | fed only after the control loop runs |

## Firmware-only limits

- The PID output is a duty, not a temperature.  The firmware does NOT
  prevent a runaway heating event by itself; the safety layer provides the
  hard latched cut-off.
- The backend caps remote heater commands at 260 C.
