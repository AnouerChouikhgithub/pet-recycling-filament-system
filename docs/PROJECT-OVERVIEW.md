# 3awedlou - project overview

One machine, four repositories. This page says what each part is for, how the
parts talk, and how much of it is proven. It never claims more than the stored
evidence shows.

## The machine

A PET bottle extruder. A PID-controlled cartridge heater melts shredded PET near
245 C, and a stepper-driven feed roller pulls the filament out. The machine is
physical: 12 V rails, a live heater cartridge, and a hotend at the bench.

## The repositories

| Repository | What it holds | State |
|---|---|---|
| [pet-recycling-filament-system](https://github.com/AnouerChouikhgithub/pet-recycling-filament-system) | Arduino Mega firmware (heater, PID, safety, stepper, fans), ESP32 gateway (UART <-> MQTT), CAD, wiring docs | UART link verified on hardware; actuators and MQTT path untested |
| [PET-Recycling-Filament-System-Backend](https://github.com/AnouerChouikhgithub/PET-Recycling-Filament-System-Backend) | Symfony API, PostgreSQL, MQTT consumer/publisher, command guard and audit, AI assistant | Implemented with tests; MQTT proven against a local broker |
| [PET-Recycling-Filament-System-Web](https://github.com/AnouerChouikhgithub/PET-Recycling-Filament-System-Web) | React dashboard: readings, controls, history, impact | Implemented; browser tests and a live walk against the real API |
| [PET-Recycling-Filament-System-Mobile](https://github.com/AnouerChouikhgithub/PET-Recycling-Filament-System-Mobile) | React Native / Expo app, same API | Implemented; unit and render tests only, no phone run recorded |

A separate documentation or archive repository does not exist. The cleanup of
2026-12-08 moved old files to the owner's `_archive` folder outside every
repository.

## How the parts talk

```text
Mega 2560  --UART 115200-->  ESP32 gateway  --MQTT-->  broker  -->  Backend (Symfony)
   ^                                                                     |
   |                                                                     | REST + JWT
   +---------------------- validated commands <--------------------------+
                                                                         |
                                                        Web dashboard <--+--> Mobile app
```

* The **Mega** measures temperature, drives the heater and the stepper, and owns
  every safety latch. It never depends on the link to stay safe.
* The **ESP32** relays frames. It switches no machine output.
* The **backend** validates every command, stores it in the audit trail, and
  publishes it. The guard cannot be bypassed by a client.
* The **apps** show what the backend reports. Missing data renders as
  "Not reported", never as zero.

## What is proven, and what is not

| Claim | Proof |
|---|---|
| The two boards exchange frames without CRC or framing errors | `docs/evidence/SESSION-STATUS.md` in the firmware repository; 1132 frames, `badCrc=0` |
| The heater and stepper can be energised safely | **No.** `TEST_MODE` is 1 and those runs were never made |
| The cooling fans turn | **No.** The Mega applied the duty; both fans stayed off on 2026-12-03. The fault is downstream of the Mega |
| The backend rejects unsafe commands and audits them | Backend tests plus a live local broker run |
| The apps show only reported values | Web and mobile tests; the web walk against the real API |
| A phone runs the mobile app | **No phone or emulator run has been recorded** |

## Where the data lives

* `db_3awedlou` - the real machine: telemetry, command audit, logins. No demo
  rows (removed 2026-12-08 after a full dump).
* `db_3awedlou_demo` - demo rows only: machines `sim-001` to `sim-003`,
  sessions, batches and recycled mass. Screenshots in the READMEs come from
  here and say so.
* `db_3awedlou_test` - rebuilt by the test suite.

A guard stops `doctrine:fixtures:load` on any database whose name does not end
with `_demo`, before the purge step runs.

## Safety rules for anyone at the bench

1. The heater cartridge is live. Never leave the machine powered and unattended.
2. `TEST_MODE` 0 energises the actuators. Set it to 1 for any test that does not
   need real heat or motion.
3. Opening a COM port resets the boards. Open a port only when you mean to.
4. Never flash a board during a run, and never send `start` or a heater-on
   command to prove that the path works.
5. The PID gains are not tuned. Do not run unattended until they are.

## Related documents

* Firmware: `docs/evidence/SESSION-STATUS.md`, `firmware/docs/BUILD-AND-TEST.md`,
  `firmware/docs/bench-test-plan.md`, `firmware/docs/uart-protocol.md`,
  `firmware/docs/safety-analysis.md`
* Backend: `README.md` (the API and MQTT contract), `docs/connectivity-modes.md`
* Web: `README.md`, `docs/screenshots/`
* Mobile: `README.md`
