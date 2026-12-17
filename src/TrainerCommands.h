#pragma once

/*
 *   The trainer's command intake: translate the wire flags into typed actions, queue
 *   them with rejection when full, and drain them in arrival order on the trainer
 *   task.
 *
 *   REST, touch and the serial console all submit typed actions here. The wire
 *   contract stays unchanged: planClientCommands() keeps the one-shot flags and
 *   tells the caller which ones to clear. No Arduino headers, so the host tests
 *   drive the planning and the queue directly.
 */

#include <stdint.h>

#include <atomic>

namespace trainer
{

enum class ActionKind : uint8_t
{
    StartSession,
    StopSession,
    ZeroReference,
    ResetPeak,
    SetGoal,
    SetMenu,
    MenuPress,
};

struct Action
{
    ActionKind kind = ActionKind::StartSession;
    int value = 0;

    bool operator==(const Action &other) const { return kind == other.kind && value == other.value; }
};

/* The current client-facing flags from TrainerState, copied out under its lock. */
struct ClientIntent
{
    bool sessionStart = false;
    bool sessionStop = false;
    bool zero = false;
    bool resetPeak = false;
    int goalLevel = 0;
    bool menuOpen = false;
    int menuPress = -1;
};

constexpr uint8_t kClearSessionStart = 1u << 0;
constexpr uint8_t kClearSessionStop = 1u << 1;
constexpr uint8_t kClearZero = 1u << 2;
constexpr uint8_t kClearResetPeak = 1u << 3;
constexpr uint8_t kClearMenuPress = 1u << 4;

struct CommandPlan
{
    Action actions[7];
    int count = 0;
    uint8_t clearMask = 0;
};

/* Decode the wire flags in the same order the trainer task has always applied them.
 * One-shot flags are reported for clearing so a duplicate body cannot queue twice;
 * goal and menu are state and are always carried so the task can compare them. */
inline CommandPlan planClientCommands(const ClientIntent &intent)
{
    CommandPlan plan;
    if (intent.sessionStart)
    {
        plan.actions[plan.count++] = Action{ActionKind::StartSession, 0};
        plan.clearMask |= kClearSessionStart;
    }
    if (intent.sessionStop)
    {
        plan.actions[plan.count++] = Action{ActionKind::StopSession, 0};
        plan.clearMask |= kClearSessionStop;
    }
    if (intent.zero)
    {
        plan.actions[plan.count++] = Action{ActionKind::ZeroReference, 0};
        plan.clearMask |= kClearZero;
    }
    if (intent.resetPeak)
    {
        plan.actions[plan.count++] = Action{ActionKind::ResetPeak, 0};
        plan.clearMask |= kClearResetPeak;
    }
    plan.actions[plan.count++] = Action{ActionKind::SetGoal, intent.goalLevel};
    plan.actions[plan.count++] = Action{ActionKind::SetMenu, intent.menuOpen ? 1 : 0};
    if (intent.menuPress >= 0)
    {
        plan.actions[plan.count++] = Action{ActionKind::MenuPress, intent.menuPress};
        plan.clearMask |= kClearMenuPress;
    }
    return plan;
}

/* Fixed-capacity queue shared by the network handler and the trainer task. The
 * critical section is tiny (copy one action or update the indices), and a full
 * queue rejects the new action instead of overwriting an older one. */
class ActionInbox
{
public:
    static constexpr int kCapacity = 8;

    bool submit(const Action &action)
    {
        lock();
        if (_count == kCapacity)
        {
            _dropped++;
            unlock();
            return false;
        }
        _items[_head] = action;
        _head = (uint8_t)((_head + 1) % kCapacity);
        _count++;
        unlock();
        return true;
    }

    /* Submit a whole decoded plan atomically: if the queue cannot hold all of it,
     * none of it is posted, matching the old single-command hand-off. */
    bool submitBatch(const Action *actions, int count)
    {
        if (count <= 0)
        {
            return true;
        }
        lock();
        if (_count + count > kCapacity)
        {
            _dropped += (uint32_t)count;
            unlock();
            return false;
        }
        for (int i = 0; i < count; ++i)
        {
            _items[_head] = actions[i];
            _head = (uint8_t)((_head + 1) % kCapacity);
            _count++;
        }
        unlock();
        return true;
    }

    bool take(Action &action)
    {
        lock();
        if (_count == 0)
        {
            unlock();
            return false;
        }
        action = _items[_tail];
        _tail = (uint8_t)((_tail + 1) % kCapacity);
        _count--;
        unlock();
        return true;
    }

    uint32_t dropped() const { return _dropped; }
    int size() const { return _count; }

private:
    void lock()
    {
        while (_locked.exchange(1, std::memory_order_acquire) != 0)
        {
        }
    }

    void unlock() { _locked.store(0, std::memory_order_release); }

    Action _items[kCapacity];
    uint8_t _head = 0;
    uint8_t _tail = 0;
    uint8_t _count = 0;
    uint32_t _dropped = 0;
    std::atomic<uint8_t> _locked{0};
};

} // namespace trainer
