/*
 *   Host test for src/PartyCore.h.
 *
 *   Covers the rules that used to be private inside TrainerParty.cpp: first
 *   contact, signed-packet admission and replay rejection, host election, peer
 *   expiry, unicast target filtering, the bounded event ring and config validation.
 */

#include "../../src/PartyCore.h"

#include <cstdio>
#include <cstring>

using namespace party;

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

static void expectText(const char *what, const char *got, const char *want)
{
    checks++;
    if (std::strcmp(got, want) != 0)
    {
        std::printf("FAIL %-52s got '%s' want '%s'\n", what, got, want);
        failures++;
    }
}

static IncomingPacket beacon(const char *id, const char *session, const char *ip)
{
    IncomingPacket p;
    p.id = id;
    p.beacon = true;
    p.party = "keller";
    p.session = session;
    p.recipient = "";
    p.counter = 0;
    p.fromIp = ip;
    return p;
}

int main()
{
    const char *selfId = "dtt-000001";
    const char *peerId = "dtt-000002";
    const char *peerSession = "0123456789abcdef0123456789abcdef";
    const char *otherSession = "fedcba9876543210fedcba9876543210";
    const char *ourSession = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

    PartyCore core;
    expectInt("empty roster", (int)core.peerCount(), 0);

    /* Reject malformed, self and wrong-party beacons. */
    expectTrue("reject empty id", !core.accept(beacon("", peerSession, "10.0.0.2"), selfId, "keller", ourSession, 100));
    expectTrue("reject self id", !core.accept(beacon(selfId, peerSession, "10.0.0.2"), selfId, "keller", ourSession, 100));
    expectTrue("reject short session", !core.accept(beacon(peerId, "short", "10.0.0.2"), selfId, "keller", ourSession, 100));
    IncomingPacket wrongParty = beacon(peerId, peerSession, "10.0.0.2");
    wrongParty.party = "other";
    expectTrue("reject wrong party", !core.accept(wrongParty, selfId, "keller", ourSession, 100));
    expectInt("rejected packets leave roster empty", (int)core.peerCount(), 0);

    /* First contact opens a slot and is accepted, but not yet verified for events. */
    expectTrue("first contact beacon accepted",
               core.accept(beacon(peerId, peerSession, "10.0.0.2"), selfId, "keller", ourSession, 100));
    expectInt("first contact adds a peer", (int)core.peerCount(), 1);

    Peer peers[kMaxPeers];
    expectInt("unverified peer not a unicast event target", (int)core.targetPeers(false, peers, kMaxPeers), 0);
    expectInt("beacon goes to every known peer", (int)core.targetPeers(true, peers, kMaxPeers), 1);
    expectText("peer ip learned", peers[0].ip, "10.0.0.2");

    /* A signed packet echoed to our session verifies the peer and advances the counter. */
    IncomingPacket signedPacket;
    signedPacket.id = peerId;
    signedPacket.beacon = false;
    signedPacket.party = "keller";
    signedPacket.session = peerSession;
    signedPacket.recipient = ourSession;
    signedPacket.counter = 1;
    signedPacket.fromIp = "10.0.0.3";
    expectTrue("signed packet accepted", core.accept(signedPacket, selfId, "keller", ourSession, 200));
    expectInt("verified peer becomes an event target", (int)core.targetPeers(false, peers, kMaxPeers), 1);
    expectText("acceptance refreshes peer ip", peers[0].ip, "10.0.0.3");

    /* Replay protection: same counter, zero counter, wrong recipient, wrong session. */
    expectTrue("replayed counter rejected", !core.accept(signedPacket, selfId, "keller", ourSession, 300));
    IncomingPacket zeroCounter = signedPacket;
    zeroCounter.counter = 0;
    expectTrue("zero counter rejected", !core.accept(zeroCounter, selfId, "keller", ourSession, 300));
    IncomingPacket wrongRecipient = signedPacket;
    wrongRecipient.counter = 2;
    wrongRecipient.recipient = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    expectTrue("wrong recipient rejected", !core.accept(wrongRecipient, selfId, "keller", ourSession, 300));
    IncomingPacket switchedSession = signedPacket;
    switchedSession.session = otherSession;
    switchedSession.counter = 2;
    expectTrue("existing peer cannot switch session", !core.accept(switchedSession, selfId, "keller", ourSession, 300));
    signedPacket.counter = 3;
    expectTrue("next counter accepted", core.accept(signedPacket, selfId, "keller", ourSession, 400));

    /* Unknown non-beacon packets cannot invent a roster slot. */
    IncomingPacket stranger = signedPacket;
    stranger.id = "dtt-000009";
    expectTrue("unknown event packet rejected", !core.accept(stranger, selfId, "keller", ourSession, 400));
    expectInt("stranger did not add a peer", (int)core.peerCount(), 1);

    /* addPeer records the beacon fields. */
    PeerInfo info;
    info.id = peerId;
    info.party = "keller";
    info.name = "bench-b";
    info.fw = "0.58.1";
    info.ip = "10.0.0.2";
    info.host = false;
    expectTrue("beacon updates existing peer", core.addPeer(info, selfId, "keller", "station", Mode::Infra, 500) == AddPeerResult::Added);
    Peer listed[kMaxPeers];
    expectInt("one peer listed", (int)core.usedPeers(listed, kMaxPeers), 1);
    expectText("peer name stored", listed[0].name, "bench-b");
    expectText("peer fw stored", listed[0].fw, "0.58.1");
    expectInt("peer last seen updated", (int)listed[0].lastSeenMs, 500);

    expectTrue("own beacon ignored", core.addPeer(info, peerId, "keller", "station", Mode::Infra, 500) == AddPeerResult::Ignored);
    PeerInfo otherParty = info;
    otherParty.party = "other";
    expectTrue("other party ignored", core.addPeer(otherParty, selfId, "keller", "station", Mode::Infra, 500) == AddPeerResult::Ignored);

    /* Host election: in ad-hoc, a lower id claiming the AP makes the higher host yield. */
    PeerInfo lowerHost = info;
    lowerHost.id = "dtt-000000";
    lowerHost.host = true;
    expectTrue("lower host makes us yield", core.addPeer(lowerHost, selfId, "keller", "host", Mode::Adhoc, 600) == AddPeerResult::YieldToHost);
    PeerInfo higherHost = info;
    higherHost.id = "dtt-000009";
    higherHost.host = true;
    expectTrue("higher host is just a peer", core.addPeer(higherHost, selfId, "keller", "host", Mode::Adhoc, 600) == AddPeerResult::Added);
    PeerInfo infraHost = info;
    infraHost.host = true;
    infraHost.id = "dtt-000000";
    expectTrue("infra has no AP election", core.addPeer(infraHost, selfId, "keller", "host", Mode::Infra, 600) == AddPeerResult::Added);
    expectInt("roster has three peers", (int)core.peerCount(), 3);

    /* Expiry is based on last-seen time; the boundary still counts. */
    core = PartyCore();
    expectTrue("add expiring peer", core.accept(beacon(peerId, peerSession, "10.0.0.2"), selfId, "keller", ourSession, 1000));
    core.prune(1000 + kPeerExpireMs);
    expectInt("peer survives at the expiry boundary", (int)core.peerCount(), 1);
    core.prune(1000 + kPeerExpireMs + 1);
    expectInt("peer expires after the boundary", (int)core.peerCount(), 0);

    /* Event ring: incoming events are already sent; outgoing wait for pump; the
     * oldest event is replaced when full. */
    PartyCore events;
    const uint32_t seq1 = events.appendEvent(kKindReward, "rep", "{\"count\":1}", false, 10);
    expectInt("seq starts at one", (int)seq1, 1);
    Event taken[4];
    expectInt("heard event is already sent", (int)events.takeUnsent(taken, 4), 0);
    const uint32_t seq2 = events.appendEvent(kKindPush, "out_of_range", "{\"zone\":false}", true, 20);
    expectInt("second seq", (int)seq2, 2);
    expectInt("outgoing event waits for pump", (int)events.takeUnsent(taken, 2), 1);
    expectText("outgoing event name", taken[0].name, "out_of_range");
    expectInt("outgoing event kind", (int)taken[0].kind, kKindPush);
    expectInt("outgoing event timestamp", (int)taken[0].ms, 20);
    expectInt("pump marks it sent", (int)events.takeUnsent(taken, 2), 0);

    for (int i = 0; i < (int)kMaxEvents + 3; ++i)
    {
        char name[24];
        std::snprintf(name, sizeof(name), "e%d", i);
        events.appendEvent(kKindPush, name, "{}", false, (uint32_t)(100 + i));
    }
    Event since[kMaxEvents];
    const size_t storedCount = events.eventsSince(0, since, kMaxEvents);
    expectInt("ring holds max events", (int)storedCount, (int)kMaxEvents);
    bool hasOldestKept = false;
    bool hasNewest = false;
    bool hasDropped = false;
    for (size_t i = 0; i < storedCount; ++i)
    {
        if (std::strcmp(since[i].name, "e3") == 0) hasOldestKept = true;
        if (std::strcmp(since[i].name, "e18") == 0) hasNewest = true;
        if (std::strcmp(since[i].name, "e2") == 0) hasDropped = true;
    }
    expectTrue("oldest kept event is e3", hasOldestKept);
    expectTrue("newest event is kept", hasNewest);
    expectTrue("oldest event e2 was dropped", !hasDropped);
    expectInt("since filters old events", (int)events.eventsSince(seq2 + kMaxEvents, since, kMaxEvents), 3);
    bool sinceInSlotOrder = std::strcmp(since[0].name, "e16") == 0 &&
                            std::strcmp(since[1].name, "e17") == 0 &&
                            std::strcmp(since[2].name, "e18") == 0;
    expectTrue("since returns newer events in slot order", sinceInSlotOrder);

    /* Config rules. */
    Config valid;
    valid.enabled = true;
    valid.mode = Mode::Infra;
    std::snprintf(valid.secret, sizeof(valid.secret), "0123456789abcdef");
    expectTrue("valid config accepted", configError(valid) == nullptr);
    Config noSecret = valid;
    noSecret.secret[0] = '\0';
    expectText("enabled party needs a secret", configError(noSecret), "party needs a shared secret");
    Config disabledNoSecret = noSecret;
    disabledNoSecret.enabled = false;
    expectTrue("disabled party can keep empty secret", configError(disabledNoSecret) == nullptr);
    Config tooLong;
    std::memset(tooLong.device, 'x', sizeof(tooLong.device) - 1);
    tooLong.device[sizeof(tooLong.device) - 1] = '\0';
    expectTrue("long name is accepted only when within 23 bytes",
               configError(tooLong) == nullptr); /* 23 chars fits; appended NUL at last slot */

    if (failures != 0)
    {
        std::printf("%d of %d checks failed\n", failures, checks);
        return 1;
    }
    std::printf("%d party protocol checks passed\n", checks);
    return 0;
}
