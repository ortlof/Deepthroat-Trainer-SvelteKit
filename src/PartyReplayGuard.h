#ifndef PartyReplayGuard_h
#define PartyReplayGuard_h

#include <stdint.h>
#include <string.h>

namespace party
{
/* A peer must echo our unpredictable boot challenge before any of its packets
 * can affect the roster or events. Counters reject repeats within that session. */
struct ReplayGuard
{
    char session[33] = "";
    uint32_t last = 0;
    bool verified = false;

    bool discover(const char *candidate)
    {
        if (!candidate || strlen(candidate) != 32) return false;
        if (session[0] && strcmp(session, candidate) != 0) return false;
        memcpy(session, candidate, sizeof session);
        return true;
    }

    bool accept(const char *candidate, const char *recipient, const char *ours, uint32_t counter)
    {
        if (!candidate || !recipient || !ours || !session[0] ||
            strcmp(session, candidate) != 0 || strcmp(recipient, ours) != 0 ||
            counter == 0 || counter <= last)
            return false;
        last = counter;
        verified = true;
        return true;
    }
};
}
#endif
