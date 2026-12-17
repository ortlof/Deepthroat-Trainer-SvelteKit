#pragma once

/*
 *   Panel crop geometry, shared by the HTTP /rest/frame endpoint and the serial console.
 *
 *   The copy itself belongs to TrainerDisplay, which owns the compose lock; this
 *   only clamps a request to the panel and names the failure. Pure C++, so the
 *   host tests cover the edge cases.
 */

#include <stdint.h>

struct CropRequest
{
    int x = 0;
    int y = 0;
    int w = 64;
    int h = 64;
    int maxSide = 240;
};

/* A copied crop of the panel's own pixels, RGB565 row-major, allocated with malloc
 * and freed by the caller. One implementation for /rest/frame and the serial console:
 * the copy happens under the compose lock, so neither can return a torn frame. */
struct PanelCrop
{
    uint8_t *pixels = nullptr;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int status = 503; /* HTTP status the caller should use on failure */
    const char *error = nullptr;
};

struct CropPlan
{
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int status = 503;
    const char *error = nullptr;

    bool ok() const { return error == nullptr; }
};

inline CropPlan planCrop(const CropRequest &request, int panelWidth, int panelHeight, bool hasFrame)
{
    CropPlan plan;
    if (!hasFrame)
    {
        plan.error = "no panel";
        return plan;
    }

    int x = request.x;
    int y = request.y;
    int w = request.w;
    int h = request.h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (request.maxSide > 0)
    {
        if (w > request.maxSide) w = request.maxSide;
        if (h > request.maxSide) h = request.maxSide;
    }
    if (x >= panelWidth || y >= panelHeight)
    {
        plan.status = 400;
        plan.error = "crop outside the panel";
        return plan;
    }
    if (w > panelWidth - x) w = panelWidth - x;
    if (h > panelHeight - y) h = panelHeight - y;
    if (w < 1 || h < 1)
    {
        plan.status = 400;
        plan.error = "crop outside the panel";
        return plan;
    }

    plan.x = x;
    plan.y = y;
    plan.w = w;
    plan.h = h;
    return plan;
}
