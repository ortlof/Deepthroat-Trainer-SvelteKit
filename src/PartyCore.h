#pragma once

/*
 *   Party protocol and roster core: config shape, packet admission, peer roster
 *   and the event outbox/history.
 *
 *   No Arduino headers, no JSON, no network: TrainerParty owns Preferences, WiFi,
 *   UDP, mDNS and HMAC and drives this core under its lock. Keeping the rules here
 *   lets the host tests cover first contact, replay rejection, host election,
 *   peer expiry and the bounded event ring without a board or radio.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "PartyReplayGuard.h"

namespace party
{

enum class Mode : uint8_t
{
    Off = 0,
    Infra = 1,
    Adhoc = 2
};

constexpr uint16_t kBeaconPort = 4210;
constexpr uint32_t kBeaconEveryMs = 2000;
constexpr uint32_t kPeerExpireMs = 8000;
constexpr size_t kMaxPeers = 8;

/* Two kinds only: a push asks the player to do something, a reward says it was done.
 * Both are plain events on one envelope, so a panel, a phone and a later output box
 * consume the same message. */
constexpr uint8_t kKindPush = 1;
constexpr uint8_t kKindReward = 2;
constexpr size_t kMaxEvents = 16;
constexpr size_t kEventPayload = 96;
constexpr size_t kEventName = 24;

struct Config
{
    bool enabled = false;
    Mode mode = Mode::Off;
    char name[24] = "party"; /* the party's name, shared by all its members */
    char device[24] = "";    /* this device's name; empty means use the id */
    char secret[64] = "";    /* shared by party members, never returned by the API */
};

struct Peer
{
    bool used = false;
    char id[16] = "";
    char name[24] = "";
    char ip[16] = "";
    char fw[16] = "";
    bool host = false;
    uint32_t lastSeenMs = 0;
    ReplayGuard replay;
};

struct Event
{
    uint32_t seq = 0; /* 0 means the slot is empty; seq starts at 1 */
    uint32_t ms = 0;
    uint8_t kind = 0;
    char name[kEventName] = "";
    char payload[kEventPayload] = "{}";
    bool sent = false; /* still in the outbox */
};

struct IncomingPacket
{
    const char *id = "";
    bool beacon = false;
    const char *party = "";
    const char *session = "";
    const char *recipient = "";
    uint32_t counter = 0;
    const char *fromIp = "";
};

struct PeerInfo
{
    const char *id = "";
    const char *party = "";
    const char *name = "";
    const char *fw = "";
    const char *ip = "";
    bool host = false;
};

enum class AddPeerResult
{
    Ignored,
    Added,
    YieldToHost,
};

inline const char *modeName(Mode mode)
{
    switch (mode)
    {
    case Mode::Infra:
        return "infra";
    case Mode::Adhoc:
        return "adhoc";
    default:
        return "off";
    }
}

inline const char *kindName(uint8_t kind) { return kind == kKindReward ? "reward" : "push"; }

/* The config rules shared by persistence and the REST patch handler. Returns the
 * client-facing error, or null when the config can be stored. */
inline const char *configError(const Config &next)
{
    if (strlen(next.name) > sizeof(next.name) - 1 || strlen(next.device) > sizeof(next.device) - 1)
    {
        return "rejected";
    }
    if (next.enabled && next.mode != Mode::Off && strlen(next.secret) < 16)
    {
        return "party needs a shared secret";
    }
    return nullptr;
}

/* The roster and event rules, without locks or transport. The adapter must call these
 * under its lock. */
class PartyCore
{
public:
    /* Packet admission: validates the identity and party name, finds or opens the
     * peer slot, and asks the replay guard. On acceptance the slot learns the sender's
     * IP and last-seen time. Returns false without touching the slot when rejected. */
    bool accept(const IncomingPacket &packet, const char *selfId, const char *partyName,
                const char *ourSession, uint32_t nowMs)
    {
        if (packet.id == nullptr || packet.id[0] == '\0' ||
            strlen(packet.id) >= sizeof(_peers[0].id) ||
            strcmp(packet.id, selfId) == 0 || packet.party == nullptr ||
            strcmp(packet.party, partyName) != 0 || packet.session == nullptr ||
            strlen(packet.session) != 32)
        {
            return false;
        }

        Peer *slot = nullptr;
        for (size_t i = 0; i < kMaxPeers; ++i)
        {
            if (_peers[i].used && strcmp(_peers[i].id, packet.id) == 0)
            {
                slot = &_peers[i];
                break;
            }
        }
        if (slot == nullptr && packet.beacon)
        {
            for (size_t i = 0; i < kMaxPeers; ++i)
            {
                if (!_peers[i].used)
                {
                    slot = &_peers[i];
                    *slot = Peer{};
                    slot->used = true;
                    snprintf(slot->id, sizeof slot->id, "%s", packet.id);
                    break;
                }
            }
        }
        if (slot == nullptr || !slot->replay.discover(packet.session))
        {
            return false;
        }

        bool accepted = false;
        if (packet.recipient != nullptr && packet.recipient[0] != '\0')
        {
            accepted = slot->replay.accept(packet.session, packet.recipient, ourSession, packet.counter);
        }
        else if (packet.beacon && !slot->replay.verified)
        {
            accepted = true; /* first contact: let the roster learn the name and host flag */
        }
        if (accepted)
        {
            snprintf(slot->ip, sizeof slot->ip, "%s", packet.fromIp != nullptr ? packet.fromIp : "");
            slot->lastSeenMs = nowMs;
        }
        return accepted;
    }

    /* Record a beacon's fields. A lower id claiming the AP in ad-hoc mode wins the
     * host role and makes us yield. */
    AddPeerResult addPeer(const PeerInfo &info, const char *selfId, const char *expectedParty,
                          const char *role, Mode mode, uint32_t nowMs)
    {
        if (info.id == nullptr || info.id[0] == '\0' || strcmp(info.id, selfId) == 0)
        {
            return AddPeerResult::Ignored; /* our own beacon comes back on the broadcast address */
        }
        if (info.party == nullptr || strcmp(info.party, expectedParty) != 0)
        {
            return AddPeerResult::Ignored; /* another party in the same air, ignore it */
        }

        const bool claimsHost = info.host;
        if (claimsHost && strcmp(role, "host") == 0 && mode == Mode::Adhoc &&
            strcmp(info.id, selfId) < 0)
        {
            return AddPeerResult::YieldToHost;
        }

        Peer *slot = nullptr;
        for (size_t i = 0; i < kMaxPeers; ++i)
        {
            if (_peers[i].used && strcmp(_peers[i].id, info.id) == 0)
            {
                slot = &_peers[i];
                break;
            }
            if (!_peers[i].used && slot == nullptr)
            {
                slot = &_peers[i];
            }
        }
        if (slot == nullptr)
        {
            return AddPeerResult::Ignored;
        }

        slot->used = true;
        snprintf(slot->id, sizeof slot->id, "%s", info.id);
        snprintf(slot->name, sizeof slot->name, "%s", info.name != nullptr ? info.name : info.id);
        snprintf(slot->fw, sizeof slot->fw, "%s", info.fw != nullptr ? info.fw : "");
        snprintf(slot->ip, sizeof slot->ip, "%s", info.ip != nullptr ? info.ip : "");
        slot->host = claimsHost;
        slot->lastSeenMs = nowMs;
        return AddPeerResult::Added;
    }

    void prune(uint32_t nowMs)
    {
        for (size_t i = 0; i < kMaxPeers; ++i)
        {
            if (_peers[i].used && (uint32_t)(nowMs - _peers[i].lastSeenMs) > kPeerExpireMs)
            {
                _peers[i].used = false;
            }
        }
    }

    size_t usedPeers(Peer out[], size_t max) const
    {
        size_t count = 0;
        for (size_t i = 0; i < kMaxPeers && count < max; ++i)
        {
            if (_peers[i].used)
            {
                out[count++] = _peers[i];
            }
        }
        return count;
    }

    /* Peers a packet should be unicast to: a beacon goes to every known peer, an
     * event only to a peer whose session has been verified. */
    size_t targetPeers(bool beacon, Peer out[], size_t max) const
    {
        size_t count = 0;
        for (size_t i = 0; i < kMaxPeers && count < max; ++i)
        {
            if (_peers[i].used && (beacon || _peers[i].replay.verified))
            {
                out[count++] = _peers[i];
            }
        }
        return count;
    }

    size_t peerCount() const
    {
        size_t count = 0;
        for (size_t i = 0; i < kMaxPeers; ++i)
        {
            if (_peers[i].used)
            {
                count++;
            }
        }
        return count;
    }

    /* Add to the bounded event ring. Outgoing events start unsent; heard events
     * start sent. When full, the oldest seq is replaced. Returns the new seq. */
    uint32_t appendEvent(uint8_t kind, const char *name, const char *payload,
                         bool outgoing, uint32_t nowMs)
    {
        size_t slot = kMaxEvents;
        size_t oldest = 0;
        uint32_t oldestSeq = 0xFFFFFFFFu;
        for (size_t i = 0; i < kMaxEvents; ++i)
        {
            if (_events[i].seq == 0)
            {
                slot = i;
                break;
            }
            if (_events[i].seq < oldestSeq)
            {
                oldestSeq = _events[i].seq;
                oldest = i;
            }
        }
        if (slot == kMaxEvents)
        {
            slot = oldest; /* full: the oldest event is the one to lose */
        }

        Event &e = _events[slot];
        e.seq = ++_seq;
        e.ms = nowMs;
        e.kind = kind;
        snprintf(e.name, sizeof e.name, "%s", name != nullptr ? name : "");
        snprintf(e.payload, sizeof e.payload, "%s", payload != nullptr ? payload : "{}");
        e.sent = !outgoing;
        return e.seq;
    }

    /* Take up to max unsent outgoing events in slot order and mark them sent. */
    size_t takeUnsent(Event out[], size_t max)
    {
        size_t count = 0;
        for (size_t i = 0; i < kMaxEvents && count < max; ++i)
        {
            if (_events[i].seq != 0 && !_events[i].sent)
            {
                out[count++] = _events[i];
                _events[i].sent = true;
            }
        }
        return count;
    }

    /* Events newer than sinceSeq, in slot order. */
    size_t eventsSince(uint32_t sinceSeq, Event out[], size_t max) const
    {
        size_t count = 0;
        for (size_t i = 0; i < kMaxEvents && count < max; ++i)
        {
            if (_events[i].seq != 0 && _events[i].seq > sinceSeq)
            {
                out[count++] = _events[i];
            }
        }
        return count;
    }

private:
    Peer _peers[kMaxPeers];
    Event _events[kMaxEvents];
    uint32_t _seq = 0;
};

} // namespace party
