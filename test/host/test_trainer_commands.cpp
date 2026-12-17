/*
 *   Host test for src/TrainerCommands.h.
 *
 *   Covers the wire-flag decode order and clear mask, and the bounded queue's
 *   FIFO order, wrap-around and rejection when full.
 */

#include "../../src/TrainerCommands.h"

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

static void expectInt(const char *what, int got, int want)
{
    checks++;
    if (got != want)
    {
        std::printf("FAIL %-52s got %d want %d\n", what, got, want);
        failures++;
    }
}

static void expectAction(const char *what, const Action &got, ActionKind kind, int value)
{
    checks++;
    if (got.kind != kind || got.value != value)
    {
        std::printf("FAIL %-52s got kind %d value %d\n", what, (int)got.kind, got.value);
        failures++;
    }
}

int main()
{
    ClientIntent empty;
    CommandPlan plan = planClientCommands(empty);
    expectInt("empty intent still carries goal and menu", plan.count, 2);
    expectAction("goal always carried", plan.actions[0], ActionKind::SetGoal, 0);
    expectAction("menu always carried", plan.actions[1], ActionKind::SetMenu, 0);
    expectInt("empty intent clears nothing", plan.clearMask, 0);

    ClientIntent all;
    all.sessionStart = true;
    all.sessionStop = true;
    all.zero = true;
    all.resetPeak = true;
    all.goalLevel = 4;
    all.menuOpen = true;
    all.menuPress = 2;
    plan = planClientCommands(all);
    expectInt("all flags decode to seven actions", plan.count, 7);
    expectAction("start first", plan.actions[0], ActionKind::StartSession, 0);
    expectAction("stop second", plan.actions[1], ActionKind::StopSession, 0);
    expectAction("zero third", plan.actions[2], ActionKind::ZeroReference, 0);
    expectAction("reset peak fourth", plan.actions[3], ActionKind::ResetPeak, 0);
    expectAction("goal fifth", plan.actions[4], ActionKind::SetGoal, 4);
    expectAction("menu sixth", plan.actions[5], ActionKind::SetMenu, 1);
    expectAction("menu press seventh", plan.actions[6], ActionKind::MenuPress, 2);
    expectInt("all one-shots marked for clearing", plan.clearMask,
              kClearSessionStart | kClearSessionStop | kClearZero | kClearResetPeak | kClearMenuPress);

    ClientIntent pressNone;
    pressNone.menuPress = -1;
    plan = planClientCommands(pressNone);
    expectInt("no menu press action when absent", plan.count, 2);
    expectInt("no menu press clear when absent", plan.clearMask, 0);

    ClientIntent chip;
    chip.menuPress = 10;
    plan = planClientCommands(chip);
    expectInt("menu chip decoded", plan.count, 3);
    expectAction("menu chip value", plan.actions[2], ActionKind::MenuPress, 10);
    expectTrue("menu chip marked for clearing", (plan.clearMask & kClearMenuPress) != 0);

    ActionInbox inbox;
    Action got;
    expectTrue("new inbox is empty", !inbox.take(got));
    expectInt("size starts at zero", inbox.size(), 0);

    for (int i = 0; i < ActionInbox::kCapacity; ++i)
    {
        expectTrue("submit within capacity", inbox.submit(Action{ActionKind::MenuPress, i}));
    }
    expectInt("full inbox reports capacity", inbox.size(), ActionInbox::kCapacity);
    expectTrue("full inbox rejects next action", !inbox.submit(Action{ActionKind::MenuPress, 99}));
    expectInt("rejection counted as dropped", (int)inbox.dropped(), 1);

    for (int i = 0; i < ActionInbox::kCapacity; ++i)
    {
        expectTrue("take queued action", inbox.take(got));
        expectAction("FIFO order preserved", got, ActionKind::MenuPress, i);
    }
    expectTrue("emptied inbox rejects take", !inbox.take(got));

    /* A batch is all-or-nothing: no room for all of it rejects all of it. */
    for (int i = 0; i < ActionInbox::kCapacity - 1; ++i)
    {
        expectTrue("fill most of the inbox", inbox.submit(Action{ActionKind::SetMenu, i}));
    }
    expectInt("one slot left", inbox.size(), ActionInbox::kCapacity - 1);
    const Action batch[2] = {Action{ActionKind::SetGoal, 7}, Action{ActionKind::SetGoal, 8}};
    expectTrue("batch twice the free room rejected", !inbox.submitBatch(batch, 2));
    expectInt("rejected batch changes nothing", inbox.size(), ActionInbox::kCapacity - 1);
    expectInt("rejected batch counts every dropped action", (int)inbox.dropped(), 3);
    for (int i = 0; i < ActionInbox::kCapacity - 1; ++i)
    {
        expectTrue("existing actions intact after rejected batch", inbox.take(got));
        expectAction("existing order intact", got, ActionKind::SetMenu, i);
    }
    expectTrue("inbox empty again", !inbox.take(got));
    expectTrue("batch that fits accepted", inbox.submitBatch(batch, 2));
    expectTrue("take first accepted batch action", inbox.take(got));
    expectAction("first batch action", got, ActionKind::SetGoal, 7);
    expectTrue("take second accepted batch action", inbox.take(got));
    expectAction("second batch action", got, ActionKind::SetGoal, 8);

    /* Wrapping around the ring keeps order. */
    expectTrue("submit after drain", inbox.submit(Action{ActionKind::SetGoal, 1}));
    expectTrue("submit second", inbox.submit(Action{ActionKind::SetGoal, 2}));
    expectTrue("take first wrapped", inbox.take(got));
    expectAction("wrapped order first", got, ActionKind::SetGoal, 1);
    expectTrue("take second wrapped", inbox.take(got));
    expectAction("wrapped order second", got, ActionKind::SetGoal, 2);

    if (failures != 0)
    {
        std::printf("%d of %d checks failed\n", failures, checks);
        return 1;
    }
    std::printf("%d command intake checks passed\n", checks);
    return 0;
}
