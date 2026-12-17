# TrainerSession refactor: the agreed design

Status: implemented on branch `trainer-session-design`. This records the decisions
from the architecture review so the next session does not re-litigate them.
Vocabulary is in `GLOSSARY.md`.

## Why

`main.cpp` is 2,280 lines and holds the run's state machine inside the same task
loop as sensor polling, the menu, calibration, radio, console and party ticks.
The maths in `trainer_math.h` is tested; the sequencing around it is not, and
that is where the display and hold/rep bugs keep landing. `main.cpp` and
`TrainerDisplay.cpp` are the two hottest files in the history.

## Decisions

1. **One change for the session and commands.** Extract `TrainerSession` and the
   typed `Command` together; the session needs typed input. The device contract
   is a second, independent change.
2. **The wire contract does not change.** `POST /rest/trainerState` with
   `session_start`, `goal_level` and friends stays the transport, as does the
   `trainer` WebSocket event and the MQTT bridge. The existing handler translates
   flags into a `Command` and keeps today's consume-and-clear semantics.
3. **Scope of the session.** Holds, reps, breaks, levels, auto-advance, session
   start/stop/auto-end, peak and last-session summary. Calibration, the menu, the
   panel and effects stay outside. Play mode and the rep target arrive through
   `TrainingConfig`; they belong to the settings, so they are not commands.
4. **Input is depth, not range.** `Sample { depthMm, nowMs }`. `depthFromRange()`
   and the EMA stay in the sensor/maths path, shared with calibration. `zero`
   stays with calibration.
5. **Output is events plus a view.** `tick()` returns an ordered batch of up to
   four `SessionEvent`s; `view()` returns the training facts. No output
   parameters, no allocation.
6. **Narrow config.** `TrainingConfig` carries only what the session needs, built
   once per settings change.
7. **Compose the tested maths.** `TrainerSession` owns ordering, latches and
   events; `HoldTracker`, `RepCount`, `RepBreak` and `Session` remain the
   implementation.
8. **Header-only**, like `trainer_math.h`, so the host tests keep compiling one
   `.cpp` with `-I src`.
9. **`lastSessionAt` stays outside.** The loop stamps epoch seconds when it sees
   `Ended`.
10. **Presentation stays out.** `gauge`, `levelName`, footer strings and effect
    choice remain in the screen builder.

## Interface shape

```cpp
struct Sample     { float depthMm; uint32_t nowMs; };
struct TrainingConfig {
    float    levelLows[trainer::kMaxLevels];
    float    levelHighs[trainer::kMaxLevels];
    int      levelCount;
    float    minBandMm;
    float    holdSeconds;
    uint8_t  playMode;        // 0 hold, 1 reps
    uint16_t repTarget;
    float    breakSeconds, breakDepthMm, repReleaseMm;
    bool     autoAdvance, levelCountDown;
    float    sessionStopSeconds;
};

enum class CommandKind { Start, Stop, ResetPeak, SetGoal };
struct Command    { CommandKind kind; int value; uint32_t nowMs; };

enum class EventKind { Started, HoldCounted, RepCounted, SetDone, Ended, Notice };

struct SessionView {
    bool     active;
    float    seconds, avgMm, deepSeconds, peakMm;
    uint32_t holds;
    uint8_t  playMode;
    uint16_t repCount, repTarget, breakS;
    bool     repArmed;
    bool     holdComplete;
    float    holdProgress, holdSecondsHeld, holdSecondsNeeded;
    int      level;
    float    goalMm, goalLimitMm;
};

class TrainerSession {
public:
    void apply(const Command &command, const TrainingConfig &config);
    int  tick(const Sample &sample, const TrainingConfig &config, SessionEvent out[4]);
    const SessionView &view() const;
    const SessionSummary &lastSession() const;
    bool active() const;
    int  goalLevel() const;
};
```

The exact `SessionEvent` payload is small: kind plus `level`, `rep` and a notice
string where relevant.

## What the loop keeps

| Loop concern | Stays in `main.cpp` |
| --- | --- |
| Sensor read, filter, depth conversion | yes |
| Zero reference and calibration flow | yes |
| Menu, touch, console | yes |
| Panel effects and notices rendering | yes (from events) |
| Party payloads | yes (from events) |
| State publication | yes, reading `view()` |
| Task scheduling | yes |

## Device contract, second change

- One checked-in schema at `schema/trainer.json` covering state and settings.
- A plain-Node generator at `scripts/gen-types.mjs` emitting
  `interface/src/lib/types/trainer.generated.ts`. No new npm dependency.
- A host test that asserts the keys in `TrainerState::read/update` and
  `TrainerSettings::read/update` match the schema.
- One `trainerClient` store: subscribe, poll or WebSocket, and a single patch
  queue. Pages migrate `Trainer`, then `Game`, then `Setup`; each keeps its
  current transport until it moves.
- Remove the hand-declared partial `TrainerState`/`TrainerSettings` interfaces
  from the three pages as they migrate.

## Migration order

1. Add `TrainerSession.h` and host tests. No behaviour change, nothing wired.
2. Build the typed command path behind the existing REST handler.
3. Rewire the trainer task to call `tick()`, read `view()`, and act on events.
4. Delete the session globals and the duplicated branches from `main.cpp`.
5. Separate change: schema, generated types, `trainerClient`, page migration.

## Verification

- Host: new session tests plus the existing `test_trainer_math` and
  `test_frames` green via `test/host/run.sh`.
- Build: `pio run` for the AMOLED env.
- Bench: a session driven by the serial bench depth injection, at a few levels
  and rep counts, checking hold count, rep count, break, auto-advance and the
  auto-end rule on the glass. Host tests cannot see task ordering.

## Implementation notes

- `src/TrainerSession.h` is the module; `test/host/test_trainer_session.cpp` covers
  holds, auto-advance, reps, set end, break expiry, auto-end and goal changes.
- `main.cpp` keeps only I/O and presentation: it builds `TrainingConfig`, calls
  `tick()`, and turns events into notices, pushes, panel effects and party
  payloads.
- The auto-end rule was unreachable before: `main.cpp` zeroed
  `lastValidSampleMs` after 2 s, then required it to be non-zero after 8 s.
  The session tracks validity itself, so the documented rule now runs. The clock
  starts at the first usable sample, not at Start: a session that never measured
  anything is not treated as walked away from.
- At the end of the auto-advance ladder the hold latch stays set, so the last
  level counts once until the depth leaves its band. That is the pre-refactor
  behaviour, now covered by a test.

## Command hand-off

Commands from the network task are posted to a small FreeRTOS queue and carried
out on the trainer task, the only task that touches `TrainerSession`, the menu,
the calibration guide and the sensor. The REST handler clears the one-shot flags
and enqueues; it never calls `apply()` itself. Touch and the serial console post
through the same queue, so there is one owner and one order.

## Bench verification

Flashed over serial on the AMOLED-1.32 and driven from the serial console with
`g 1`, `p 0|1`, `n` and `d <mm>`:

- hold mode, bench depth 50 mm: session active, peak 50, summary `4 s, 1 holds`;
- reps mode, depth 50 -> 0 -> 50 -> 0 -> 50: `reps=2`, release/re-arm worked,
  summary `peak 50, avg 36, 19 s, 3 holds`;
- the bench state was restored afterwards (`d off`, `p 0`, `g 0`).

The first reps attempt lost the USB device mid-run; a second run on the same
cable completed 40 s including WiFi scans without a disconnect. Treat the drop as
physical until it repeats.

## Risks

- The event batch is a new interface. If a tick can produce more than four
  events, the count must grow or be logged; the session tests should cover it.
- The command shim is temporary. Removing the transient flags from telemetry is
  a later cleanup, not part of this change.
- The schema test is only as good as its key list; review both maps when a field
  is added.
