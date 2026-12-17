#pragma once

/*
 *   The two-point calibration guide as one state machine.
 *
 *   It owns the active step, the sliding window of range samples, the stability
 *   check and the two captures. The menu, touch handler and console only call
 *   start(), sample(), capture() and cancel(); the settings write and user-facing
 *   notices stay with the caller, which maps the returned outcome.
 *
 *   No Arduino headers: the host tests drive it directly.
 */

#include "trainer_math.h"

namespace trainer
{

enum class CalibrationOutcomeKind
{
    Idle,          /* nothing active, or capture while off */
    NotStable,     /* capture refused, the reading is still moving */
    ZeroCaptured,  /* first point recorded, now waiting for full */
    TravelRefused, /* second point produced no usable travel; back to zero */
    Calibrated,    /* both points accepted; step is now Done */
    Finished,      /* capture while Done ended the guide */
};

struct CalibrationOutcome
{
    CalibrationOutcomeKind kind = CalibrationOutcomeKind::Idle;
    float capturedMm = -1.0f;
    float zeroMm = -1.0f;
    float fullMm = -1.0f;
    float travelMm = 0.0f;
};

class TrainerCalibration
{
public:
    void start(float rangeMm)
    {
        _step = kCalStepZero;
        _zeroMm = -1.0f;
        _fullMm = -1.0f;
        _sampleCount = 0;
        _rangeMm = rangeMm;
        _stable = false;
    }

    /* Returns true when an active guide was cancelled. */
    bool cancel()
    {
        if (_step == kCalStepOff)
        {
            return false;
        }
        _step = kCalStepOff;
        return true;
    }

    bool active() const { return _step != kCalStepOff; }

    void sample(float rangeMm)
    {
        if (!rangeIsUsable(rangeMm))
        {
            return; /* a missing sample must not enter the window as a number */
        }
        for (int i = kCalibrationSamples - 1; i > 0; --i)
        {
            _samples[i] = _samples[i - 1];
        }
        _samples[0] = rangeMm;
        if (_sampleCount < kCalibrationSamples)
        {
            _sampleCount++;
        }
        _rangeMm = rangeMm; /* the newest first: what the sensor sees now */
        _stable = readingIsStable(_samples, _sampleCount);
    }

    CalibrationOutcome capture()
    {
        CalibrationOutcome outcome;
        if (_step == kCalStepOff)
        {
            return outcome;
        }

        if (_step == kCalStepDone)
        {
            _step = kCalStepOff;
            outcome.kind = CalibrationOutcomeKind::Finished;
            return outcome;
        }

        if (!_stable)
        {
            outcome.kind = CalibrationOutcomeKind::NotStable;
            return outcome;
        }

        const float captured = readingAverage(_samples, _sampleCount);
        outcome.capturedMm = captured;
        outcome.zeroMm = _zeroMm;
        outcome.fullMm = _fullMm;

        if (_step == kCalStepZero)
        {
            _zeroMm = captured;
            _step = kCalStepFull;
            _sampleCount = 0;
            _stable = false;
            outcome.kind = CalibrationOutcomeKind::ZeroCaptured;
            outcome.zeroMm = _zeroMm;
            return outcome;
        }

        /* The full position. */
        _fullMm = captured;
        outcome.fullMm = _fullMm;
        float travel = 0.0f;
        if (!calibrationTravel(_zeroMm, _fullMm, &travel))
        {
            outcome.kind = CalibrationOutcomeKind::TravelRefused;
            outcome.travelMm = travel;
            _step = kCalStepZero;
            _sampleCount = 0;
            _stable = false;
            return outcome;
        }

        outcome.kind = CalibrationOutcomeKind::Calibrated;
        outcome.travelMm = travel;
        _step = kCalStepDone;
        return outcome;
    }

    int step() const { return _step; }
    float rangeMm() const { return _rangeMm; }
    float zeroMm() const { return _zeroMm; }
    float fullMm() const { return _fullMm; }
    bool stable() const { return _stable; }

private:
    int _step = kCalStepOff;
    float _zeroMm = -1.0f;
    float _fullMm = -1.0f;
    float _rangeMm = -1.0f;
    float _samples[kCalibrationSamples] = {0};
    int _sampleCount = 0;
    bool _stable = false;
};

} // namespace trainer
