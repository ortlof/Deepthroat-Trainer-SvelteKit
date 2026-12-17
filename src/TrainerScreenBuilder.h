#pragma once

/*
 *   Assemble a TrainerScreen from the session's view and the panel inputs.
 *
 *   Presentation stays out of the trainer task: main.cpp gathers the current
 *   values and settings, this maps them to the snapshot the display draws, and
 *   the display owns the labels and drawing. Pure C++, so the host tests cover
 *   the mapping without a board.
 */

#include <cstdio>
#include <cstring>

#include "TrainerScreen.h"
#include "TrainerSession.h"

namespace trainer
{

struct ScreenInputs
{
    float depthMm = 0.0f;
    float maxDepthMm = 120.0f;
    int unit = 0;
    int playMode = 0;
    int levelCount = 5;
    bool sensorOk = false;
    bool batteryKnown = false;
    float batteryV = 0.0f;

    bool menuOpen = false;
    const char *menuNotice = "";
    uint32_t menuNoticeMs = 0;

    uint8_t calStep = 0;
    float calRangeMm = -1.0f;
    float calZeroMm = -1.0f;
    float calFullMm = -1.0f;
    bool calStable = false;

    uint8_t fx = 0;
    uint32_t fxStartMs = 0;
    uint16_t fxCount = 0;
    const char *fxText = "";

    const char *footer = "";
};

inline TrainerScreen buildScreen(const ScreenInputs &in, const SessionView &view)
{
    TrainerScreen screen;
    screen.depthMm = in.depthMm;
    screen.peakMm = view.peakMm;
    screen.maxDepthMm = in.maxDepthMm;
    screen.gauge = gaugeFraction(in.depthMm, in.maxDepthMm);
    screen.peakGauge = gaugeFraction(view.peakMm, in.maxDepthMm);
    screen.level = view.level;
    screen.goalLevel = view.goalLevel;
    screen.goalMm = view.goalMm;
    screen.goalLimitMm = view.goalLimitMm;
    screen.holdProgress = view.holdProgress;
    screen.holdSeconds = view.holdSecondsHeld;
    screen.holdNeeded = view.holdSecondsNeeded;
    screen.inZone = view.inZone;
    screen.holdComplete = view.holdComplete;
    screen.sessionActive = view.active;
    screen.sessionSeconds = view.seconds;
    screen.sessionAvgMm = view.avgMm;
    screen.sessionHolds = view.holds;
    screen.sensorOk = in.sensorOk;
    screen.batteryKnown = in.batteryKnown;
    screen.batteryV = in.batteryV;
    screen.unit = (uint8_t)in.unit;

    /* Rep mode: the count replaces the level name on the panel. */
    screen.repMode = (in.playMode == kPlayModeReps);
    screen.repCount = view.repCount;
    screen.repBreakS = view.breakS;
    screen.repTarget = view.repTarget;

    /* The panel menu. Its own flag and notice come from the trainer task; the mode and
     * the level it shows are the ones already in use, so the menu never displays a second truth. */
    screen.menuOpen = in.menuOpen;
    screen.menuLocked = !menuUsable(view.active);
    screen.menuMode = (uint8_t)clampPlayMode(in.playMode);
    screen.menuLevel = view.goalLevel;
    screen.levelCount = (uint8_t)levelCountInUse(in.levelCount);
    snprintf(screen.menuNotice, sizeof(screen.menuNotice), "%s", in.menuNotice != nullptr ? in.menuNotice : "");
    screen.menuNoticeMs = in.menuNoticeMs;

    /* The calibration guide, when it runs. It needs the same snapshot the other screens do. */
    screen.calStep = in.calStep;
    screen.calRangeMm = in.calRangeMm;
    screen.calZeroMm = in.calZeroMm;
    screen.calFullMm = in.calFullMm;
    screen.calStable = in.calStable;

    /* A panel animation in flight. Its start time lives in the state, so it survives
     * this snapshot being rebuilt ten times a second and ends on its own clock. */
    screen.fx = in.fx;
    screen.fxStartMs = in.fxStartMs;
    screen.fxCount = in.fxCount;
    snprintf(screen.fxText, sizeof(screen.fxText), "%s", in.fxText != nullptr ? in.fxText : "");

    /* The footer is one short line; the panel has room for about 28 characters
     * at this size. */
    snprintf(screen.footer, sizeof(screen.footer), "%s", in.footer != nullptr ? in.footer : "");
    return screen;
}

} // namespace trainer
