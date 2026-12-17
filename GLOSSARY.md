# Glossary

The words this project uses for its own ideas. Use these names in code, docs and
commits; the terms below are load-bearing, not decoration.

## The measurement

| Term | Meaning |
| --- | --- |
| **range** | The distance the VL53L4CD reports, in millimetres, measured from the sensor. Rejected samples carry `range status 4`. |
| **zero reference** | The range at which depth counts as zero. Set by the `zero` command at the current distance. |
| **calibration** | The two-point fit (`zero` and full travel) that turns a range into a depth. Lives in the calibration flow, not the session. |
| **depth** | `reference - (range + calibration)`, in millimetres: how far the body is past the reference plane. Smoothed by an EMA before the session sees it. |
| **peak** | The deepest depth reached in the current session. Reset by `reset_peak`. |

## The run

| Term | Meaning |
| --- | --- |
| **session** | One run: time, average depth, deep seconds, holds, peak. Started and stopped by the user or by the auto-end rule. |
| **hold** | Staying inside the goal's band for the configured hold time. A hold is counted once per entry. |
| **level** | A numbered band from the level list. `0` means free play. |
| **band** | The depth range of one level: from its low edge to the next level's low edge. |
| **goal** | The active level and its band. Depths above the band's top do not count. |
| **rep** | One completed hold, counted in rep mode. The depth must return below the release depth before the next rep can count. |
| **break** | The rest after a rep, timed while the depth sits at or below the break depth. It does not end the run. |
| **set** | A run of reps towards the rep target. A finished set does not end the session. |
| **peak marker**, **goal marker** | The two ticks on the panel's ring gauge. |

## The board

| Term | Meaning |
| --- | --- |
| **panel** | The round AMOLED and everything drawn on it. |
| **screen** | The value a display module draws: a snapshot, not the live state. |
| **effect** | A short animation on the panel, such as a counted rep or a finished set. Started by the trainer, or by a client for testing. |
| **menu chip** | The small control on the panel that opens the menu. |
| **bench depth** | A depth injected over the serial console in place of the sensor, so a session can be driven with no board. |

## The network

| Term | Meaning |
| --- | --- |
| **party** | Several trainers on one LAN sharing holds and reps, with one elected AP. |
| **roster** | The peers a trainer currently sees in party mode. |
| **event** | A `trainer` WebSocket message carrying live state. |

## The seams we are adding

| Term | Meaning | Interface lives in |
| --- | --- | --- |
| **TrainerSession** | The module that owns the run's rules and ordering: start/stop, holds, reps, breaks, levels, auto-advance, peak and the last-session summary. It composes the tested maths in `trainer_math.h`; it does not reimplement it. | `src/TrainerSession.h` |
| **TrainingConfig** | The narrow view of settings the session needs: level lows, level count, hold time, play mode, rep target, break depth, release depth, auto-advance. Built from `TrainerSettings` in one place. | `src/TrainerSession.h` |
| **Sample** | One tick's input: the smoothed depth and the clock. Range, filtering and the zero reference stay outside. | `src/TrainerSession.h` |
| **Command** | A typed intent (`Start`, `Stop`, `ResetPeak`, `SetGoal`). The existing REST flags are translated into it; the session never reads JSON or the state object. Play mode and the rep target are settings, and arrive through `TrainingConfig`. | `src/TrainerSession.h` |
| **SessionEvent** | What happened during a tick (`Started`, `HoldCounted`, `RepCounted`, `SetDone`, `Ended`, `Notice`), returned as a small ordered batch. The loop turns these into notices, panel effects and party pushes. | `src/TrainerSession.h` |
| **SessionView** | The training facts the rest of the firmware reads: active, seconds, average, deep seconds, holds, peak, play mode, rep count, break, rep target, armed, hold state, level, goal. Presentation (`gauge`, `levelName`, footer) stays out. | `src/TrainerSession.h` |
