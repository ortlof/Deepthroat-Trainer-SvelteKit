#include "../../src/PartyReplayGuard.h"
#include <cassert>

int main()
{
    const char *peer = "0123456789abcdef0123456789abcdef";
    const char *ours = "fedcba9876543210fedcba9876543210";
    party::ReplayGuard guard;
    assert(!guard.accept(peer, ours, ours, 1));
    assert(guard.discover(peer));
    assert(!guard.accept(peer, peer, ours, 1));
    assert(guard.accept(peer, ours, ours, 1));
    assert(!guard.accept(peer, ours, ours, 1));
    assert(!guard.accept(peer, ours, ours, 0));
    assert(guard.accept(peer, ours, ours, 2));
    assert(!guard.discover(ours));
    party::ReplayGuard afterRestart;
    assert(afterRestart.discover(peer));
    assert(!afterRestart.accept(peer, ours, peer, 3));

    // Two members discover each other, exchange challenges, and reject a replay.
    party::ReplayGuard atA, atB;
    assert(atA.discover(peer));
    assert(atB.discover(ours));
    assert(atA.accept(peer, ours, ours, 10));
    assert(atB.accept(ours, peer, peer, 11));
    assert(!atA.accept(peer, ours, ours, 10));
    // A packet recorded before A restarted targets its old challenge.
    const char *newA = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    party::ReplayGuard restartedA;
    assert(restartedA.discover(peer));
    assert(!restartedA.accept(peer, ours, newA, 12));
    assert(restartedA.accept(peer, newA, newA, 13));
}
