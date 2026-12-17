/*
 *   Host test for src/TrainerCalibration.h.
 *
 *   Covers the guide's ordering: a moving reading cannot be captured, the first
 *   capture resets the window, an impossible travel sends the guide back to zero,
 *   and a good pair produces the calibrated outcome.
 */

#include "../../src/TrainerCalibration.h"

#include <cmath>
#include <cstdio>

using namespace trainer;

static int failures = 0;
static int checks = 0;

static void expectTrue(const char *what, bool got)
{
    checks++;
    if (!got)
    {
        std::printf("FAIL %-52s expected true\n", what);
        failures++;
    }
}

static void expectNear(const char *what, float got, float want, float tolerance = 0.001f)
{
    checks++;
    if (!(std::fabs(got - want) <= tolerance))
    {
        std::printf("FAIL %-52s got %.4f want %.4f\n", what, got, want);
        failures++;
    }
}

static void expectKind(const char *what, CalibrationOutcome got, CalibrationOutcomeKind want)
{
    checks++;
    if (got.kind != want)
    {
        std::printf("FAIL %-52s wrong outcome kind %d want %d\n", what, (int)got.kind, (int)want);
        failures++;
    }
}

static void feed(TrainerCalibration &cal, float rangeMm, int count)
{
    for (int i = 0; i < count; ++i)
    {
        cal.sample(rangeMm);
    }
}

int main()
{
    TrainerCalibration cal;
    expectTrue("starts inactive", !cal.active());
    expectKind("capture while off is idle", cal.capture(), CalibrationOutcomeKind::Idle);
    expectTrue("cancel while off does nothing", !cal.cancel());

    cal.start(-1.0f);
    expectTrue("start activates", cal.active());
    expectTrue("step starts at zero", cal.step() == kCalStepZero);
    expectNear("start keeps initial range", cal.rangeMm(), -1.0f);

    /* Missing samples do not enter the window. */
    cal.sample(-1.0f);
    cal.sample(NAN);
    feed(cal, 50.0f, kCalibrationSamples - 1);
    expectTrue("not stable before a full window", !cal.stable());
    expectKind("capture refused while moving", cal.capture(), CalibrationOutcomeKind::NotStable);

    /* Exactly a full window of steady samples is stable. */
    cal.sample(50.0f);
    expectTrue("stable after a full window", cal.stable());
    expectNear("range is newest sample", cal.rangeMm(), 50.0f);

    /* A wobble beyond tolerance makes it moving again. */
    cal.sample(57.0f);
    expectTrue("wobble breaks stability", !cal.stable());
    feed(cal, 50.0f, kCalibrationSamples);
    expectTrue("steady again after wobble leaves the window", cal.stable());

    CalibrationOutcome zero = cal.capture();
    expectKind("zero captured", zero, CalibrationOutcomeKind::ZeroCaptured);
    expectNear("zero captured value", zero.zeroMm, 50.0f);
    expectTrue("step moves to full", cal.step() == kCalStepFull);
    expectTrue("zero capture resets window", !cal.stable());

    /* The window has to fill again before the full point can be taken. */
    feed(cal, 20.0f, kCalibrationSamples - 1);
    expectKind("full refused before window fills", cal.capture(), CalibrationOutcomeKind::NotStable);
    cal.sample(20.0f);
    expectTrue("full point stable", cal.stable());

    /* Too little travel is refused and the guide returns to zero. */
    cal.start(50.0f);
    feed(cal, 50.0f, kCalibrationSamples);
    expectKind("zero again", cal.capture(), CalibrationOutcomeKind::ZeroCaptured);
    feed(cal, 45.0f, kCalibrationSamples);
    CalibrationOutcome refused = cal.capture();
    expectKind("short travel refused", refused, CalibrationOutcomeKind::TravelRefused);
    expectNear("refused travel", refused.travelMm, 5.0f);
    expectTrue("refusal returns to zero", cal.step() == kCalStepZero);
    expectTrue("refusal resets window", !cal.stable());

    /* A sane pair produces the calibration result and waits on Done. */
    cal.start(50.0f);
    feed(cal, 50.0f, kCalibrationSamples);
    expectKind("capture zero", cal.capture(), CalibrationOutcomeKind::ZeroCaptured);
    feed(cal, 20.0f, kCalibrationSamples);
    CalibrationOutcome done = cal.capture();
    expectKind("calibrated", done, CalibrationOutcomeKind::Calibrated);
    expectNear("calibrated zero", done.zeroMm, 50.0f);
    expectNear("calibrated full", done.fullMm, 20.0f);
    expectNear("calibrated travel", done.travelMm, 30.0f);
    expectTrue("step is done", cal.step() == kCalStepDone);
    expectNear("zero persists", cal.zeroMm(), 50.0f);
    expectNear("full persists", cal.fullMm(), 20.0f);

    expectKind("capture on done finishes", cal.capture(), CalibrationOutcomeKind::Finished);
    expectTrue("finished guide is inactive", !cal.active());

    /* Cancel from an active step stops it; cancel again is a no-op. */
    cal.start(50.0f);
    expectTrue("active before cancel", cal.active());
    expectTrue("cancel returns true", cal.cancel());
    expectTrue("inactive after cancel", !cal.active());
    expectTrue("second cancel returns false", !cal.cancel());

    if (failures != 0)
    {
        std::printf("%d of %d checks failed\n", failures, checks);
        return 1;
    }
    std::printf("%d calibration checks passed\n", checks);
    return 0;
}
