#pragma once

/*
 *   The run's rules: start and stop, holds, reps, breaks, levels, auto-advance,
 *   peak and the last-session summary.
 *
 *   The maths lives in trainer_math.h and stays there; this module owns the
 *   ordering and the latches around it. main.cpp feeds it a smoothed depth and a
 *   clock, and turns the events it returns into notices, panel effects and party
 *   pushes. No Arduino headers, no hardware, no JSON: the host tests drive it
 *   directly (test/host/test_trainer_session.cpp).
 *
 *   Depth is an input. The range, the zero reference, the filter and the
 *   calibration stay outside; a session is about training, not measuring.
 */

#include <cstdint>
#include <cstdio>

#include "trainer_math.h"

namespace trainer
{

constexpr int kSessionEventsPerTick = 4;
constexpr int kSessionPendingEvents = 8;

enum class CommandKind
{
    Start,
    Stop,
    ResetPeak,
    SetGoal,
};

struct Command
{
    CommandKind kind = CommandKind::Start;
    int value = 0;       /* SetGoal: 0 free play, 1..levelCount */
    uint32_t nowMs = 0;  /* the clock at the moment the command arrived */
};

enum class SessionEventKind
{
    Started,
    HoldCounted,
    RepCounted,
    SetDone,
    Ended,
    Notice,
};

struct SessionEvent
{
    SessionEventKind kind = SessionEventKind::Notice;
    uint8_t level = 0;    /* the level the event is about, or the next level for SetDone */
    uint16_t rep = 0;
    uint16_t target = 0;
    float seconds = 0.0f;
    char text[64] = "";
};

struct Sample
{
    float depthMm = 0.0f;
    float dtSeconds = 0.0f;
    uint32_t nowMs = 0;
    bool valid = false; /* a new usable sample this pass */
};

/* The narrow view of the settings the session needs. Built from TrainerSettings
 * once per call in main.cpp; tests construct it directly. */
struct TrainingConfig
{
    float levelLows[kMaxLevels] = {40.0f, 60.0f, 80.0f, 100.0f, 120.0f,
                                   140.0f, 160.0f, 180.0f, 200.0f, 200.0f};
    float levelHighs[kMaxLevels] = {60.0f, 80.0f, 100.0f, 120.0f, 140.0f,
                                    160.0f, 180.0f, 200.0f, 220.0f, 220.0f};
    int levelCount = 5;
    float minBandMm = 10.0f;
    float holdSeconds = 3.0f;
    uint8_t playMode = 0; /* 0 hold the goal, 1 count reps */
    uint16_t repTarget = 0;
    float breakSeconds = 0.0f;
    float breakDepthMm = 8.0f;
    float repReleaseMm = 8.0f;
    bool autoAdvance = false;
    bool levelCountDown = false;
    float sessionStopSeconds = 8.0f;
};

/* What the rest of the firmware reads: training facts, no presentation. */
struct SessionView
{
    bool active = false;
    float seconds = 0.0f;
    float avgMm = 0.0f;
    float deepSeconds = 0.0f;
    float peakMm = 0.0f;
    uint32_t holds = 0;

    uint16_t repCount = 0;
    uint16_t repTarget = 0;
    uint16_t breakS = 0;
    bool repArmed = true;

    bool holdComplete = false;
    float holdProgress = 0.0f;
    float holdSecondsHeld = 0.0f;
    float holdSecondsNeeded = 3.0f;
    bool inZone = false;

    int level = 0;     /* the level the current depth is at, 0 below every level */
    int goalLevel = 0; /* the level being trained, 0 for free play */
    float goalMm = 0.0f;
    float goalLimitMm = 0.0f;
};

class TrainerSession
{
public:
    /* A client intent. Start and Stop act at once; the event they produce is
     * drained by the next tick(), like every other event. */
    void apply(const Command &command, const TrainingConfig &config)
    {
        switch (command.kind)
        {
        case CommandKind::Start:
            if (_session.active())
            {
                return;
            }
            _session.begin();
            _peakMm = 0.0f;
            _hold.reset(config.holdSeconds);
            _holdCounted = false;
            _reps.reset(config.repTarget);
            /* The clock starts with the first usable sample, not with the button:
             * a session that never measured anything is not "walked away from". */
            _lastValidMs = 0;
            _hasValid = false;
            _view.active = true;
            _view.seconds = 0.0f;
            _view.avgMm = 0.0f;
            _view.deepSeconds = 0.0f;
            _view.peakMm = 0.0f;
            _view.holds = 0;
            _view.repCount = 0;
            _view.repArmed = true;
            _view.breakS = 0;
            _view.holdComplete = false;
            _view.holdProgress = 0.0f;
            _view.holdSecondsHeld = 0.0f;
            _view.inZone = false;
            push(SessionEventKind::Started);
            break;

        case CommandKind::Stop:
            if (!_session.active())
            {
                return;
            }
            endSession();
            break;

        case CommandKind::ResetPeak:
            clearPeak();
            pushText(SessionEventKind::Notice, "peak cleared");
            break;

        case CommandKind::SetGoal:
            if (command.value == _goalLevel)
            {
                return;
            }
            _goalLevel = command.value;
            _hold.reset(config.holdSeconds);
            _holdCounted = false;
            const LevelBand band = goalBand(config);
            _view.goalLevel = _goalLevel;
            _view.goalMm = band.low;
            _view.goalLimitMm = band.high;
            _view.holdComplete = false;
            _view.holdProgress = 0.0f;
            _view.holdSecondsHeld = 0.0f;
            pushGoal(command.value, config);
            break;
        }
    }

    /* One pass. Takes the sample (or says there was none), returns the events in
     * the order they happened. Any events from commands arrive first, so a Start
     * is seen before the first sample's hold. */
    int tick(const Sample &sample, const TrainingConfig &config,
             SessionEvent out[kSessionEventsPerTick])
    {
        syncConfig(config);

        int count = drain(out, kSessionEventsPerTick);

        /* Reps need something to hold. Free play has no goal, so a set would count
         * nothing; take the first level of the walk instead. */
        if (config.playMode == kPlayModeReps && _goalLevel == 0)
        {
            _goalLevel = firstLevel(config.levelCount, config.levelCountDown);
            _reps.reset(config.repTarget);
            _hold.reset(config.holdSeconds);
            _holdCounted = false;
            pushText(SessionEventKind::Notice, "reps: taking the first level");
        }

        if (sample.valid)
        {
            _lastValidMs = sample.nowMs;
            _hasValid = true;

            if (_session.active())
            {
                _session.addSample(sample.depthMm, sample.dtSeconds, goalBand(config).low);
            }
            if (sample.depthMm > _peakMm)
            {
                _peakMm = sample.depthMm;
            }

            const LevelBand band = goalBand(config);
            const bool atGoal = _session.active() && inBand(sample.depthMm, band);
            _hold.update(atGoal, sample.dtSeconds);

            if (_hold.complete() && !_holdCounted)
            {
                _holdCounted = true;
                _hold.acknowledge();
                _session.countHold(config.holdSeconds);

                if (config.playMode == kPlayModeReps)
                {
                    countReps(config);
                }
                else
                {
                    countHold(config);
                }
            }
            else if (!atGoal)
            {
                _holdCounted = false;
            }

            if (config.playMode == kPlayModeReps)
            {
                _reps.release(sample.depthMm, config.repReleaseMm);
            }

            const bool settled = sample.depthMm <= config.breakDepthMm;
            _break.update(settled, _session.active(), _reps.count, config.breakSeconds,
                          sample.nowMs);
        }

        /* The rest ran out with the head still at the start. A break is the pause
         * between reps, not a deadline: it only stops the countdown. */
        if (_break.expired(sample.nowMs, config.breakSeconds))
        {
            _break.exhaust();
            pushText(SessionEventKind::Notice, "break over - next rep when ready");
        }

        /* Walking away closes the run. */
        if (_session.active() && _hasValid &&
            (sample.nowMs - _lastValidMs) > (uint32_t)(config.sessionStopSeconds * 1000.0f))
        {
            endSession();
        }

        /* Anything produced above that did not fit in this batch waits for the
         * next tick rather than being dropped. */
        count += drain(out + count, kSessionEventsPerTick - count);

        updateView(config, sample);

        return count;
    }

    /* Zeroing the reference also forgets the peak, without a notice. */
    void clearPeak()
    {
        _peakMm = 0.0f;
        _view.peakMm = 0.0f;
    }

    const SessionView &view() const { return _view; }
    const SessionSummary &lastSession() const { return _lastSession; }
    bool active() const { return _session.active(); }
    int goalLevel() const { return _goalLevel; }

private:
    LevelBand goalBand(const TrainingConfig &config) const
    {
        return bandForLevel(_goalLevel, config.levelLows, config.levelHighs,
                            config.levelCount, config.minBandMm);
    }

    void syncConfig(const TrainingConfig &config)
    {
        if (config.holdSeconds != _holdSeconds)
        {
            _holdSeconds = config.holdSeconds;
            _hold.retarget(config.holdSeconds);
        }
    }

    void endSession()
    {
        _session.end();
        _view.active = false;
        _lastSession = _session.summary();
        _session.clear();
        _hold.reset(_holdSeconds);
        _holdCounted = false;

        char text[64];
        snprintf(text, sizeof(text), "session: peak %d mm, avg %d mm, %d s, %u holds",
                 (int)lroundf(_lastSession.peakMm), (int)lroundf(_lastSession.averageMm()),
                 (int)lroundf(_lastSession.elapsedSeconds), (unsigned)_lastSession.holds);
        pushText(SessionEventKind::Ended, text);
    }

    void countHold(const TrainingConfig &config)
    {
        const int heldLevel = _goalLevel;
        const char *name = levelName(heldLevel);
        char text[64];
        snprintf(text, sizeof(text), "%s held for %.1f s", name, (double)config.holdSeconds);
        pushText(SessionEventKind::HoldCounted, text, (uint8_t)heldLevel, 0, 0,
                 config.holdSeconds);

        if (config.autoAdvance)
        {
            const int next = nextLevel(heldLevel, config.levelCount, config.levelCountDown);
            if (next > 0)
            {
                _goalLevel = next;
                _hold.reset(config.holdSeconds);
                _holdCounted = false;
            }
            else
            {
                /* Do not clear the latch: the walk is finished, so the last level
                 * counts once until the depth leaves the band. */
                _holdCounted = true;
            }
        }
        else
        {
            _holdCounted = false;
        }
    }

    void countReps(const TrainingConfig &config)
    {
        const uint16_t target = config.repTarget;
        if (!_reps.countRep(target))
        {
            _holdCounted = false;
            return;
        }

        char text[64];
        if (target > 0)
        {
            snprintf(text, sizeof(text), "rep %u of %u", (unsigned)_reps.count, (unsigned)target);
        }
        else
        {
            snprintf(text, sizeof(text), "rep %u", (unsigned)_reps.count);
        }
        pushText(SessionEventKind::RepCounted, text, (uint8_t)_goalLevel, _reps.count, target);

        if (_reps.targetReached)
        {
            const uint16_t done = _reps.count;
            const int next = config.autoAdvance
                                 ? nextLevel(_goalLevel, config.levelCount, config.levelCountDown)
                                 : 0;
            if (next > 0)
            {
                snprintf(text, sizeof(text), "set done - %u reps, next %s", (unsigned)done,
                         levelName(next));
                pushText(SessionEventKind::SetDone, text, (uint8_t)next, done, target);
                _goalLevel = next;
                _reps.reset(target);
                _hold.reset(config.holdSeconds);
                _holdCounted = false;
            }
            else
            {
                snprintf(text, sizeof(text), "set done - %u reps", (unsigned)done);
                pushText(SessionEventKind::SetDone, text, 0, done, target);
                _holdCounted = false;
                endSession();
            }
        }
        else
        {
            _holdCounted = false;
        }
    }

    void pushGoal(int level, const TrainingConfig &config)
    {
        char text[64];
        if (level > 0)
        {
            const LevelBand band = goalBand(config);
            snprintf(text, sizeof(text), "goal %s: %d-%d mm", levelName(level),
                     (int)lroundf(band.low), (int)lroundf(band.high));
        }
        else
        {
            snprintf(text, sizeof(text), "free play, no goal");
        }
        pushText(SessionEventKind::Notice, text);
    }

    SessionEvent *append(SessionEventKind kind, uint8_t level, uint16_t rep,
                         uint16_t target, float seconds)
    {
        if (_pendingCount >= kSessionPendingEvents)
        {
            return nullptr;
        }
        SessionEvent &event = _pending[_pendingCount++];
        event = SessionEvent();
        event.kind = kind;
        event.level = level;
        event.rep = rep;
        event.target = target;
        event.seconds = seconds;
        return &event;
    }

    void push(SessionEventKind kind, uint8_t level = 0, uint16_t rep = 0, uint16_t target = 0,
              float seconds = 0.0f)
    {
        append(kind, level, rep, target, seconds);
    }

    void pushText(SessionEventKind kind, const char *text, uint8_t level = 0, uint16_t rep = 0,
                  uint16_t target = 0, float seconds = 0.0f)
    {
        SessionEvent *event = append(kind, level, rep, target, seconds);
        if (event != nullptr)
        {
            snprintf(event->text, sizeof(event->text), "%s", (text != nullptr) ? text : "");
        }
    }

    int drain(SessionEvent out[kSessionEventsPerTick], int max)
    {
        int moved = 0;
        while (moved < max && _pendingRead < _pendingCount)
        {
            out[moved++] = _pending[_pendingRead++];
        }
        if (_pendingRead >= _pendingCount)
        {
            _pendingRead = 0;
            _pendingCount = 0;
        }
        return moved;
    }

    void updateView(const TrainingConfig &config, const Sample &sample)
    {
        const SessionSummary &summary = _session.summary();
        _view.active = _session.active();
        _view.seconds = summary.elapsedSeconds;
        _view.avgMm = summary.averageMm();
        _view.deepSeconds = summary.deepSeconds;
        _view.peakMm = _peakMm;
        _view.holds = summary.holds;

        _view.repCount = _reps.count;
        _view.repTarget = config.repTarget;
        _view.breakS = _break.left(sample.nowMs, config.breakSeconds);
        _view.repArmed = _reps.armed;

        _view.holdComplete = _hold.complete();
        _view.holdProgress = _hold.progress();
        _view.holdSecondsHeld = _hold.heldSeconds();
        _view.holdSecondsNeeded = _hold.neededSeconds();
        _view.inZone = _hold.inZone();

        _view.level = levelForDepth(sample.depthMm, config.levelLows, config.levelCount);
        _view.goalLevel = _goalLevel;
        const LevelBand band = goalBand(config);
        _view.goalMm = band.low;
        _view.goalLimitMm = band.high;
    }

    Session _session;
    HoldTracker _hold;
    RepCount _reps;
    RepBreak _break;

    float _peakMm = 0.0f;
    float _holdSeconds = 3.0f;
    int _goalLevel = 0;
    uint32_t _lastValidMs = 0;
    bool _hasValid = false;
    bool _holdCounted = false;

    SessionSummary _lastSession;
    SessionView _view;

    SessionEvent _pending[kSessionPendingEvents];
    int _pendingRead = 0;
    int _pendingCount = 0;
};

} /* namespace trainer */
