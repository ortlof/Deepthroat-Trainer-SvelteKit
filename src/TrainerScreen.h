#pragma once

/*
 *   The snapshot a display draws: plain data, no hardware, no JSON.
 *
 *   Built by TrainerScreenBuilder from the session view, settings and panel
 *   state, copied under the snapshot lock, and passed to TrainerDisplay.
 */

#include <stdint.h>

struct TrainerScreen
{
    float depthMm = 0.0f;
    float peakMm = 0.0f;
    float maxDepthMm = 120.0f;
    float gauge = 0.0f;     /* depth / maxDepth, 0..1 */
    float peakGauge = 0.0f; /* peak / maxDepth, 0..1 */

    int level = 0;      /* level the depth is at now, 0..5 */
    int goalLevel = 0;  /* goal the user picked, 0 = free play */
    float goalMm = 0.0f;
    float goalLimitMm = 0.0f; /* the top of the goal's band: above this it is not the goal */

    float holdProgress = 0.0f; /* 0..1 of the hold at the goal */
    float holdSeconds = 0.0f;
    float holdNeeded = 0.0f;
    bool inZone = false;
    bool holdComplete = false;

    bool sessionActive = false;
    float sessionSeconds = 0.0f;
    float sessionAvgMm = 0.0f;
    uint32_t sessionHolds = 0;

    /* Rep mode: the count takes the place of the level name on the panel. */
    bool repMode = false;
    uint16_t repCount = 0;
    uint16_t repTarget = 0; /* 0 = count up */

    /* A panel animation in flight: 0 none, 1 a rep counted, 2 the set is finished. The
     * start time is the device clock, so the display ends it by itself and the normal
     * layout returns - even if the client that asked for it is long gone. */
    uint8_t fx = 0;
    uint32_t fxStartMs = 0;
    uint16_t fxCount = 0;
    char fxText[24] = "";

    bool sensorOk = false;
    bool batteryKnown = false;
    float batteryV = 0.0f;

    /* The panel menu: play mode and level, picked with a finger. The menu is only open
     * when no session runs, so it never competes with a running set for the glass. */
    bool menuOpen = false;
    bool menuLocked = false; /* a session runs: the button refuses and says so */
    uint8_t menuMode = 0;
    int menuLevel = 0;    /* 0 = free play */
    uint8_t levelCount = 5;
    char menuNotice[28] = "";  /* shown for a couple of seconds after a refused tap */
    uint32_t menuNoticeMs = 0;

    /* The calibration guide, when it is running. It takes the panel from the menu, and it needs
     * the sensor awake: the point of it is to record what the sensor reads at each end. */
    uint8_t calStep = 0;      /* 0 off, else trainer::kCalStepZero/Full/Done */
    float calRangeMm = -1.0f; /* the live reading, so the operator can see it settle */
    float calZeroMm = -1.0f;  /* captured at the 0 position */
    float calFullMm = -1.0f;  /* captured at the full position */
    bool calStable = false;   /* true when the reading has stopped moving */

    /* One line at the bottom: network and sensor. A plain char array, because
     * this struct is copied between the trainer task and the display task and
     * must stay a POD (see the snapshot lock in main.cpp). */
    char footer[40] = "booting";
    /* Seconds of the rest between reps, 0 when there is none. Shown on the unit line, which is
     * the one piece of the panel a break has room for. */
    uint16_t repBreakS = 0;
    uint8_t unit = 0; /* 0 mm, 1 cm, 2 in */
};
