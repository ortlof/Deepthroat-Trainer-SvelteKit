# Party mode — design

Status: design only. No code yet. Written before the code, because this session
has lost facts to compaction before.

## What it is for

Two or more trainers in one room, playing against or with each other, with no
manual pairing. Every game mode carries two outputs: a **push** and a
**reward**. Output hardware (lights, speakers on a separate box) comes later, so
both outputs must be plain events that anything can consume.

## Vocabulary

- **party** — one group of trainers that may talk to each other. Named.
- **host** — the device that runs the network in ad-hoc mode (it is the access
  point). Every device is a **peer**; the host is a peer too.
- **consumer** — anything that reads events and reacts: the phone UI, a laptop
  script, later a lamp or a speaker box.
- **game mode** — what the device asks of the body. Today: `hold` (hold the goal
  for N seconds) and `reps` (count repetitions with rests between).
- **push** — the device nags an *active* player towards the goal. Fires on its
  own timer, not on success.
- **reward** — the device celebrates a *completed* thing (a hold, a rep, a set).

`push` and `reward` are two message kinds with the same envelope. A game mode
declares how often and under which condition it uses each one.

## Transport: HTTP/JSON first, MQTT as a mapping

The firmware already runs an HTTP server (`PsychicHttp`) with REST and a
WebSocket, mDNS is started by the framework, and WiFi credentials, hostname and
AP settings are already stored and settable over REST. An event API is therefore
a small addition. MQTT is a feature flag (`FT_MQTT=0`) in `features.ini` and
needs a broker that does not exist in an ad-hoc party.

Decision: the event contract is transport-agnostic JSON, and HTTP is the
transport that ships first. MQTT becomes a mapping of the same JSON onto topics:

    dtt/<party>/event        events, QoS 1
    dtt/<party>/status       retained per-peer status, LWT for presence
    dtt/<party>/command      commands toward one device

Nothing in the party code may know which transport carried an event. That is
what keeps the MQTT promise real rather than decorative.

## Discovery

Hardware truth: the ESP32 WiFi stack in this core has **no IBSS (true ad-hoc)
mode**. The practical reading of the request is:

- **ad-hoc party** = one device opens a SoftAP (`DTT-Party-<4 hex>`) and the
  others join it as stations.
- **infra party** = all devices join an existing network (the house WiFi) and
  find each other there.

Both need the same advertisement:

    hostname   dtt-<mac6>.local
    service    _dtt-trainer._tcp  port 80
    TXT        name, model, fw, modes, party, host=0|1

Registration is easy: `MDNS.addService` already exists in the framework
(`ESP32SvelteKit.cpp:176-181`), so a second service with TXT records is
incremental.

**Browsing is the risk.** `ESPmDNS` has no browse API; the IDF C API
(`mdns.h`, `mdns_query_ptr`) must be proven to link under pioarduino core 3.x /
IDF 5.5 before the roster depends on it. Two fallbacks, in order:

1. **Host roster (reliable, works today).** In ad-hoc mode the host can list its
   associated stations (`esp_wifi_ap_get_sta_list`), resolve each by ARP and
   answer `GET /rest/party/peers`. In infra mode each peer registers itself with
   the host over HTTP, so the roster does not depend on multicast at all.
2. **UDP beacon.** Every 2 s, a broadcast datagram on a fixed port carrying
   `{"party":…,"name":…,"fw":…,"host":…}`. Cheap, testable from a laptop,
   survives multicast-hostile APs.

So: mDNS advertises (nice, browsable from a phone), roster and beacon discover
(reliable). A party never depends on mDNS browse alone.

**Host election (ad-hoc only).** On boot: scan for an existing `DTT-Party-*` AP.
If one is found, join it as a station. If not, wait a random 3–8 s and re-scan
once; if still nothing, open the AP and become host. Two devices that boot
together therefore usually converge on one host. A host that loses all stations
for 60 s closes its AP.

## API

All under the existing REST (behind the existing login, `FT_SECURITY=1`).

    GET  /rest/party                  party name, role, transport, members seen
    POST /rest/party/config           {enabled, party, mode:"adhoc"|"infra", device, secret}
    GET  /rest/party/peers            roster: [{id, name, ip, fw, modes, lastSeenMs}]
    POST /rest/party/event            publish one event (any member may)
    GET  /rest/party/events?sse=1     event stream (SSE) for consumers
    POST /rest/party/command          addressed command: {to, kind, payload}

`enabled` is false by default, so a lone device on the bench behaves exactly as
today. Discovery and the beacon only run when a party is on.

Each member must be configured with the same randomly generated secret (16–63
characters). Supply `secret` to the authenticated config endpoint on each device;
the endpoint never returns it. Ad-hoc Wi-Fi uses this as its password, and party
packets carry an HMAC-SHA256 authentication tag. Existing configurations without
a secret remain off until configured. Update all party members together; older
firmware cannot join. Each device uses a fresh boot challenge and checks packet
counters to reject replayed commands. Party configuration uses HTTP, so configure
the secret only on a trusted network.

## Event envelope

    {
      "v": 1,
      "ts": 21437,                       // sender uptime in ms, not wall clock
      "from": "dtt-1a2b3c",
      "party": "keller",
      "mode": "reps",                    // game mode that produced it
      "kind": "push" | "reward" | "state",
      "name": "rep",                     // what happened
      "payload": { "level": 2, "rep": 7, "mm": 96.4 }
    }

Timestamps are uptime-based on purpose: a party has no shared clock, rewards
only need onset ordering within a few hundred ms, and NTP may be absent in an
ad-hoc party. Consumers must not compare `ts` across devices as wall clock.

Budget: state changes and reward/push events only. Per-bounce samples stay on
the device. A party of 4 devices must not produce more than a few events per
second in the worst case.

## Game modes and their two outputs

| mode | push | reward |
|---|---|---|
| `hold` | "hold it" nudge when the player has left the band for >1.5 s, at most every 5 s | hold complete, carrying seconds held and level |
| `reps` | "one more" nudge when a rest is about to end (last 3 s of the break) | one per completed rep, plus one for the finished set |

Both are fired through one pipeline: a local trigger and a remote event take the
same path, so the screen, the (later) speaker and any consumer see identical
sequences. That is the property that makes output devices a plug-in rather than
a rewrite.

## Non-goals for this milestone

- No output hardware: no lamp, no speaker box, no protocol for them beyond the
  event stream.
- No scoring or leaderboard: rewards are events, not points.
- No MQTT broker shipped; MQTT is a later mapping.
- No cross-device calibration or shared sensor frame: each device measures its
  own player.

## Open questions

1. **"push" meaning** — taken here as "the device nags the active player", not
   "a push-up style movement". If the other reading is meant, modes change shape
   and this document is wrong from the table down.
2. Should a reward be *broadcast* to all peers (everyone celebrates) or
   addressed to the player who earned it? Default: broadcast, with the address
   in the payload so a consumer can filter.
