/*
 *   Host test for src/TrainerCrop.h.
 */

#include "../../src/TrainerCrop.h"

#include <cstdio>
#include <cstring>

static int failures = 0;
static int checks = 0;

static void expectInt(const char *what, int got, int want)
{
    checks++;
    if (got != want)
    {
        std::printf("FAIL %-52s got %d want %d\n", what, got, want);
        failures++;
    }
}

static void expectError(const char *what, const CropPlan &plan, int status, const char *error)
{
    checks++;
    if (plan.ok() || plan.status != status || error == nullptr ||
        plan.error == nullptr || std::strcmp(plan.error, error) != 0)
    {
        std::printf("FAIL %-52s got status %d error '%s'\n", what, plan.status,
                    plan.error != nullptr ? plan.error : "(none)");
        failures++;
    }
}

int main()
{
    CropRequest request;
    request.x = 10;
    request.y = 20;
    request.w = 300;
    request.h = 400;
    request.maxSide = 240;
    CropPlan plan = planCrop(request, 466, 466, true);
    expectInt("clamped width to maxSide", plan.w, 240);
    expectInt("clamped height to maxSide", plan.h, 240);
    expectInt("x kept", plan.x, 10);
    expectInt("y kept", plan.y, 20);
    expectInt("valid plan", plan.ok() ? 1 : 0, 1);

    CropRequest negative;
    negative.x = -5;
    negative.y = -9;
    negative.w = 0;
    negative.h = -3;
    negative.maxSide = 0;
    plan = planCrop(negative, 466, 466, true);
    expectInt("negative x clamped", plan.x, 0);
    expectInt("negative y clamped", plan.y, 0);
    expectInt("width at least one", plan.w, 1);
    expectInt("height at least one", plan.h, 1);
    expectInt("maxSide zero does not clamp", plan.ok() ? 1 : 0, 1);

    CropRequest edge;
    edge.x = 460;
    edge.y = 460;
    edge.w = 100;
    edge.h = 100;
    edge.maxSide = 240;
    plan = planCrop(edge, 466, 466, true);
    expectInt("width clipped to panel edge", plan.w, 6);
    expectInt("height clipped to panel edge", plan.h, 6);
    expectInt("edge plan valid", plan.ok() ? 1 : 0, 1);

    CropRequest outside;
    outside.x = 466;
    outside.y = 0;
    plan = planCrop(outside, 466, 466, true);
    expectError("x outside panel", plan, 400, "crop outside the panel");

    CropRequest below;
    below.y = 500;
    plan = planCrop(below, 466, 466, true);
    expectError("y outside panel", plan, 400, "crop outside the panel");

    plan = planCrop(request, 466, 466, false);
    expectError("no framebuffer", plan, 503, "no panel");

    if (failures != 0)
    {
        std::printf("%d of %d checks failed\n", failures, checks);
        return 1;
    }
    std::printf("%d crop checks passed\n", checks);
    return 0;
}
