#include "TrainerParty.h"

#include <ArduinoJson.h>
#include <ESPmDNS.h>
#include <esp_mac.h>
#include <esp_random.h>
#include <mdns.h>
#include <mbedtls/md.h>

namespace party
{

namespace
{
constexpr const char *kPrefsNamespace = "dttparty";
constexpr const char *kSsidPrefix = "dtt-";
constexpr uint8_t kApChannel = 6;
constexpr uint8_t kApMaxClients = 4;
constexpr uint32_t kBrowseEveryMs = 15000;

} // namespace

void TrainerParty::begin(const char *firmware)
{
    _lock = xSemaphoreCreateMutex();
    snprintf(_fw, sizeof _fw, "%s", firmware != nullptr ? firmware : "");

    uint8_t mac[6] = {0, 0, 0, 0, 0, 0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    /* The id is the last three MAC bytes, so two devices never share one and the lexical order
     * of two ids is also their hardware order. The ad-hoc tiebreak depends on that. */
    snprintf(_id, sizeof _id, "dtt-%02x%02x%02x", mac[3], mac[4], mac[5]);
    uint8_t challenge[16];
    esp_fill_random(challenge, sizeof challenge);
    for (size_t i = 0; i < sizeof challenge; ++i)
        snprintf(_session + i * 2, 3, "%02x", challenge[i]);

    loadConfig();
    if (!_cfg.enabled || _cfg.mode == Mode::Off || strlen(_cfg.secret) < 16)
    {
        setRole("off");
        return;
    }

    xTaskCreatePinnedToCore(taskThunk, "party", 6144, this, 1, nullptr, 0);
}

void TrainerParty::taskThunk(void *arg)
{
    static_cast<TrainerParty *>(arg)->run();
    vTaskDelete(nullptr);
}

void TrainerParty::run()
{
    Serial.printf("party: id %s, party '%s', mode %s, fw %s\n", _id, _cfg.name,
                  modeName(_cfg.mode), _fw);

    if (_cfg.mode == Mode::Adhoc)
        startAdhoc();
    else
        startInfra();

    if (_yieldToHost)
    {
        /* A lower id already owns the access point. Leaving the interface up and half joined
         * produces a device that claims to be in the party and hears nothing, so restart into
         * station mode instead. The stored config is unchanged. */
        Serial.println("party: a lower id owns the AP, restarting to join it");
        vTaskDelay(pdMS_TO_TICKS(1500));
        ESP.restart();
    }

    startServices();
    if (!_udp.begin(kBeaconPort))
        Serial.printf("party: UDP port %u did not open, roster will stay empty\n",
                      (unsigned)kBeaconPort);

    for (;;)
    {
        if (_yieldToHost)
        {
            /* Another device with a lower id opened an AP while we were hosting. Only this
             * check inside the loop makes the guard real: addPeer sets the flag long after
             * startAdhoc returned. */
            Serial.println("party: a lower id owns the AP, restarting to join it");
            vTaskDelay(pdMS_TO_TICKS(300));
            ESP.restart();
        }
        sendBeacon();
        pumpEvents();
        pollBeacon();
        pollBrowse();
        prunePeers();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void TrainerParty::startInfra()
{
    setRole("station");
    snprintf(_ssid, sizeof _ssid, "%s", WiFi.SSID().c_str());

    /* The framework owns the station connection; this only waits for it. A party in infra mode
     * never changes the WiFi mode or the stored credentials. */
    const uint32_t deadline = millis() + 30000;
    while (WiFi.status() != WL_CONNECTED && (int32_t)(millis() - deadline) < 0)
        vTaskDelay(pdMS_TO_TICKS(250));

    if (WiFi.status() != WL_CONNECTED)
    {
        Serial.println("party: infra mode, but the station never joined");
        setRole("offline");
        return;
    }
    Serial.printf("party: infra on %s, ip %s\n", WiFi.SSID().c_str(),
                  WiFi.localIP().toString().c_str());
}

void TrainerParty::startAdhoc()
{
    WiFi.persistent(false);
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(true, true);
    vTaskDelay(pdMS_TO_TICKS(300));

    /* First look for a party that is already up. The owner may still be booting, so scan
     * twice with a pause before opening our own AP: two devices on one table usually boot
     * together, and the second one should join rather than compete. */
    String found;
    for (int attempt = 0; attempt < 2 && found.length() == 0; ++attempt)
    {
        if (attempt > 0)
            vTaskDelay(pdMS_TO_TICKS(3000)); /* plus the scan itself is a pause */
        const int count = WiFi.scanNetworks();
        for (int i = 0; i < count; ++i)
        {
            String ssid = WiFi.SSID(i);
            if (ssid.startsWith(kSsidPrefix))
            {
                found = ssid;
                break;
            }
        }
        WiFi.scanDelete();
    }

    if (found.length() > 0)
    {
        Serial.printf("party: joining %s\n", found.c_str());
        WiFi.begin(found.c_str(), _cfg.secret);
        const uint32_t deadline = millis() + 15000;
        while (WiFi.status() != WL_CONNECTED && (int32_t)(millis() - deadline) < 0)
            vTaskDelay(pdMS_TO_TICKS(250));

        if (WiFi.status() == WL_CONNECTED)
        {
            setRole("station");
            snprintf(_ssid, sizeof _ssid, "%s", found.c_str());
            Serial.printf("party: joined %s, ip %s\n", found.c_str(),
                          WiFi.localIP().toString().c_str());
            return;
        }
        Serial.println("party: join failed, opening our own AP");
        WiFi.disconnect(true, true);
    }

    WiFi.mode(WIFI_AP);
    snprintf(_ssid, sizeof _ssid, "%s%s", kSsidPrefix, _id + 4); /* dtt-1a2b3c */
    if (WiFi.softAP(_ssid, _cfg.secret, kApChannel, 0, kApMaxClients))
    {
        setRole("host");
        Serial.printf("party: hosting %s at %s\n", _ssid,
                      WiFi.softAPIP().toString().c_str());
    }
    else
    {
        setRole("offline");
        Serial.println("party: softAP failed");
    }
}

void TrainerParty::startServices()
{
    if (WiFi.status() != WL_CONNECTED && strcmp(_role, "host") != 0)
        return;

    /* Advertisement only. The roster comes from the beacon, so a phone that browses this
     * service sees the same fields the party uses, without either side depending on browse. */
    MDNS.addService("dtt-trainer", "tcp", 80);
    MDNS.addServiceTxt("dtt-trainer", "tcp", "id", (const char *)_id);
    MDNS.addServiceTxt("dtt-trainer", "tcp", "party", (const char *)_cfg.name);
    MDNS.addServiceTxt("dtt-trainer", "tcp", "fw", (const char *)_fw);
    MDNS.addServiceTxt("dtt-trainer", "tcp", "host",
                       (const char *)(strcmp(_role, "host") == 0 ? "1" : "0"));
    MDNS.addServiceTxt("dtt-trainer", "tcp", "name",
                       (const char *)(_cfg.device[0] != '\0' ? _cfg.device : _id));
    _servicesUp = true;
    Serial.println("party: mDNS service _dtt-trainer._tcp advertised");
}

void TrainerParty::sendBeacon()
{
    const uint32_t now = millis();
    if ((uint32_t)(now - _lastBeaconMs) < kBeaconEveryMs)
        return;
    _lastBeaconMs = now;

    JsonDocument doc;
    doc["v"] = 1;
    doc["party"] = _cfg.name;
    doc["id"] = _id;
    doc["name"] = _cfg.device[0] != '\0' ? _cfg.device : _id;
    doc["fw"] = _fw;
    doc["host"] = strcmp(_role, "host") == 0 ? 1 : 0;
    doc["ssid"] = _ssid;

    char buf[256];
    const size_t size = serializeJson(doc, buf, sizeof buf);
    if (size == 0)
        return;
    sendPacket(buf, size);
}

/* Broadcast for first contact, unicast to every known peer after it. The unicast is what
 * carries a party across an access point that drops broadcast between its clients. */
void TrainerParty::sendSigned(JsonDocument &doc, IPAddress target)
{
    if (_packetSeq == UINT32_MAX) return; /* never reuse a counter in this boot */
    ++_packetSeq;
    doc["session"] = _session;
    doc["counter"] = _packetSeq;
    String data;
    serializeJson(doc, data);
    unsigned char digest[32];
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info || mbedtls_md_hmac(info, (const unsigned char *)_cfg.secret, strlen(_cfg.secret),
                                 (const unsigned char *)data.c_str(), data.length(), digest) != 0)
        return;
    char mac[65];
    for (size_t i = 0; i < sizeof digest; ++i)
        snprintf(mac + i * 2, 3, "%02x", digest[i]);
    JsonDocument envelope;
    envelope["data"] = data;
    envelope["mac"] = mac;
    String packet;
    serializeJson(envelope, packet);
    _udp.beginPacket(target, kBeaconPort);
    _udp.write((const uint8_t *)packet.c_str(), packet.length());
    _udp.endPacket();
}

void TrainerParty::sendPacket(const char *buf, size_t size)
{
    JsonDocument doc;
    if (deserializeJson(doc, buf, size) != DeserializationError::Ok) return;
    const bool beacon = doc["kind"].isNull();
    if (beacon)
    {
        doc.remove("recipient");
        IPAddress base = strcmp(_role, "host") == 0 ? WiFi.softAPIP() : WiFi.localIP();
        if (base != IPAddress((uint32_t)0))
        {
            base[3] = 255;
            sendSigned(doc, base);
        }
        sendSigned(doc, IPAddress((uint32_t)0xFFFFFFFF));
    }

    Peer snapshot[kMaxPeers];
    xSemaphoreTake(_lock, portMAX_DELAY);
    const size_t count = _core.targetPeers(beacon, snapshot, kMaxPeers);
    xSemaphoreGive(_lock);
    for (size_t i = 0; i < count; ++i)
    {
        IPAddress target;
        if (!target.fromString(snapshot[i].ip)) continue;
        doc["recipient"] = snapshot[i].replay.session;
        sendSigned(doc, target);
    }
}

void TrainerParty::pollBeacon()
{
    int size = _udp.parsePacket();
    while (size > 0)
    {
        char buf[768];
        const int len = _udp.read(buf, sizeof buf - 1);
        if (len > 0)
        {
            buf[len] = '\0';
            const String fromIp = _udp.remoteIP().toString();
            JsonDocument envelope;
            if (deserializeJson(envelope, buf) != DeserializationError::Ok)
            {
                size = _udp.parsePacket();
                continue;
            }
            const char *data = envelope["data"] | "";
            const char *mac = envelope["mac"] | "";
            unsigned char digest[32];
            const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
            if (strlen(mac) != 64 || !info ||
                mbedtls_md_hmac(info, (const unsigned char *)_cfg.secret, strlen(_cfg.secret),
                                (const unsigned char *)data, strlen(data), digest) != 0)
            {
                size = _udp.parsePacket();
                continue;
            }
            char expected[65];
            for (size_t i = 0; i < sizeof digest; ++i)
                snprintf(expected + i * 2, 3, "%02x", digest[i]);
            unsigned char diff = 0;
            for (size_t i = 0; i < 64; ++i)
                diff |= expected[i] ^ mac[i];
            JsonDocument doc;
            if (diff == 0 && deserializeJson(doc, data) == DeserializationError::Ok &&
                acceptPacket(doc, fromIp))
            {
                if (doc["kind"].isNull())
                    addPeer(doc, fromIp);
                else
                    takeEvent(doc, fromIp); /* a peer's push or reward */
            }
        }
        size = _udp.parsePacket();
    }
}

bool TrainerParty::acceptPacket(JsonDocument &doc, const String &fromIp)
{
    const bool beacon = doc["kind"].isNull();
    IncomingPacket packet;
    packet.beacon = beacon;
    packet.id = beacon ? (doc["id"] | "") : (doc["from"] | "");
    packet.party = doc["party"] | "";
    packet.session = doc["session"] | "";
    packet.recipient = doc["recipient"] | "";
    packet.counter = doc["counter"] | 0u;
    packet.fromIp = fromIp.c_str();

    xSemaphoreTake(_lock, portMAX_DELAY);
    const bool accepted = _core.accept(packet, _id, _cfg.name, _session, millis());
    xSemaphoreGive(_lock);
    return accepted;
}

void TrainerParty::addPeer(JsonDocument &doc, const String &fromIp)
{
    PeerInfo info;
    info.id = doc["id"] | "";
    info.party = doc["party"] | "";
    info.name = doc["name"] | info.id;
    info.fw = doc["fw"] | "";
    info.ip = fromIp.c_str();
    info.host = (doc["host"] | 0) == 1;

    xSemaphoreTake(_lock, portMAX_DELAY);
    const AddPeerResult result = _core.addPeer(info, _id, _cfg.name, _role, _cfg.mode, millis());
    xSemaphoreGive(_lock);
    if (result == AddPeerResult::YieldToHost)
    {
        /* Two APs on one table. The lower id keeps it; the higher one restarts to join. */
        _yieldToHost = true;
    }
}

void TrainerParty::pollBrowse()
{
    const uint32_t now = millis();
    if (!_servicesUp || (uint32_t)(now - _lastBrowseMs) < kBrowseEveryMs)
        return;
    _lastBrowseMs = now;

    /* A health check, not the roster source: if this ever returns 0 while beacons arrive, the
     * party still works. The IDF call links under this core - proven before the module existed. */
    mdns_result_t *results = nullptr;
    const esp_err_t err = mdns_query_ptr("_dtt-trainer", "_tcp", 400, 8, &results);
    int found = 0;
    for (mdns_result_t *r = results; r != nullptr; r = r->next)
        ++found;
    if (results != nullptr)
        mdns_query_results_free(results);

    if (err == ESP_OK && found > 0 && strcmp(_role, "host") == 0)
        Serial.printf("party: browse sees %d service(s)\n", found);
}

void TrainerParty::prunePeers()
{
    xSemaphoreTake(_lock, portMAX_DELAY);
    _core.prune(millis());
    xSemaphoreGive(_lock);
}

void TrainerParty::setRole(const char *value)
{
    snprintf(_role, sizeof _role, "%s", value);
}

void TrainerParty::loadConfig()
{
    Preferences prefs;
    if (!prefs.begin(kPrefsNamespace, true))
        return;
    _cfg.enabled = prefs.getBool("enabled", false);
    _cfg.mode = static_cast<Mode>(prefs.getUChar("mode", 0));
    prefs.getString("party", _cfg.name, sizeof _cfg.name);
    prefs.getString("device", _cfg.device, sizeof _cfg.device);
    prefs.getString("secret", _cfg.secret, sizeof _cfg.secret);
    prefs.end();
}

bool TrainerParty::apply(const Config &next)
{
    if (strlen(next.name) > sizeof(next.name) - 1 || strlen(next.device) > sizeof(next.device) - 1)
        return false;

    Preferences prefs;
    if (!prefs.begin(kPrefsNamespace, false))
        return false;
    prefs.putBool("enabled", next.enabled);
    prefs.putUChar("mode", static_cast<uint8_t>(next.mode));
    prefs.putString("party", next.name);
    prefs.putString("device", next.device);
    prefs.putString("secret", next.secret);
    prefs.end();

    xSemaphoreTake(_lock, portMAX_DELAY);
    _cfg = next;
    xSemaphoreGive(_lock);
    return true;
}

bool TrainerParty::patchConfig(const char *json, const char **error)
{
    JsonDocument doc;
    if (deserializeJson(doc, json) != DeserializationError::Ok)
    {
        *error = "bad json";
        return false;
    }

    Config next = config();
    if (!doc["enabled"].isNull())
        next.enabled = doc["enabled"].as<bool>();

    const char *mode = doc["mode"] | "";
    if (mode[0] != '\0')
    {
        if (strcmp(mode, "off") == 0)
            next.mode = Mode::Off;
        else if (strcmp(mode, "infra") == 0)
            next.mode = Mode::Infra;
        else if (strcmp(mode, "adhoc") == 0)
            next.mode = Mode::Adhoc;
        else
        {
            *error = "mode is off, infra or adhoc";
            return false;
        }
    }

    const char *partyName = doc["party"] | "";
    if (partyName[0] != '\0')
        snprintf(next.name, sizeof next.name, "%s", partyName);
    if (!doc["device"].isNull())
    {
        const char *deviceName = doc["device"] | "";
        if (strlen(deviceName) >= sizeof next.device)
        {
            *error = "device name too long";
            return false;
        }
        snprintf(next.device, sizeof next.device, "%s", deviceName);
    }
    const char *secret = doc["secret"] | "";
    if (secret[0] != '\0')
    {
        if (strlen(secret) < 16 || strlen(secret) >= sizeof next.secret)
        {
            *error = "secret must be 16 to 63 characters";
            return false;
        }
        snprintf(next.secret, sizeof next.secret, "%s", secret);
    }

    const char *invalid = configError(next);
    if (invalid != nullptr)
    {
        *error = invalid;
        return false;
    }
    if (!apply(next))
    {
        *error = "rejected";
        return false;
    }
    return true;
}

Config TrainerParty::config() {
    Config copy;
    xSemaphoreTake(_lock, portMAX_DELAY);
    copy = _cfg;
    xSemaphoreGive(_lock);
    return copy;
}

String TrainerParty::statusJson()
{
    JsonDocument doc;
    JsonObject cfg = doc["config"].to<JsonObject>();
    cfg["enabled"] = _cfg.enabled;
    cfg["mode"] = modeName(_cfg.mode);
    cfg["party"] = _cfg.name;
    cfg["device"] = _cfg.device;

    doc["id"] = _id;
    doc["fw"] = _fw;
    doc["role"] = _role;
    doc["ssid"] = _ssid;
    doc["ip"] = strcmp(_role, "host") == 0 ? WiFi.softAPIP().toString()
                                           : WiFi.localIP().toString();
    doc["mdns"] = _servicesUp;

    xSemaphoreTake(_lock, portMAX_DELAY);
    const size_t count = _core.peerCount();
    xSemaphoreGive(_lock);
    doc["peers"] = count;

    String out;
    serializeJson(doc, out);
    return out;
}

String TrainerParty::peersJson()
{
    JsonDocument doc;
    JsonArray list = doc["peers"].to<JsonArray>();
    const uint32_t now = millis();

    Peer peers[kMaxPeers];
    xSemaphoreTake(_lock, portMAX_DELAY);
    const size_t count = _core.usedPeers(peers, kMaxPeers);
    xSemaphoreGive(_lock);

    for (size_t i = 0; i < count; ++i)
    {
        JsonObject item = list.add<JsonObject>();
        item["id"] = peers[i].id;
        item["name"] = peers[i].name;
        item["ip"] = peers[i].ip;
        item["fw"] = peers[i].fw;
        item["host"] = peers[i].host;
        item["ageMs"] = (uint32_t)(now - peers[i].lastSeenMs);
    }

    doc["count"] = list.size();
    String out;
    serializeJson(doc, out);
    return out;
}

void TrainerParty::append(uint8_t kind, const char *name, const char *payload, bool outgoing)
{
    char nameCopy[kEventName] = "";
    snprintf(nameCopy, sizeof nameCopy, "%s", name != nullptr ? name : "");

    xSemaphoreTake(_lock, portMAX_DELAY);
    const uint32_t seq = _core.appendEvent(kind, name, payload, outgoing, millis());
    xSemaphoreGive(_lock);

    Serial.printf("party: #%u %s %s %s\n", (unsigned)seq, kindName(kind), nameCopy,
                  outgoing ? "(sent)" : "(heard)");
}

void TrainerParty::emit(uint8_t kind, const char *name, const char *payload)
{
    /* A lone trainer has no party, so the game loop's calls cost one flag read and stop. */
    if (!_cfg.enabled || name == nullptr || name[0] == '\0')
        return;
    if (_cfg.mode == Mode::Off)
        return;
    append(kind, name, payload, true);
}

void TrainerParty::emitPush(const char *name, const char *payloadJson)
{
    emit(kKindPush, name, payloadJson);
}

void TrainerParty::emitReward(const char *name, const char *payloadJson)
{
    emit(kKindReward, name, payloadJson);
}

void TrainerParty::setGameMode(const char *mode)
{
    xSemaphoreTake(_lock, portMAX_DELAY);
    snprintf(_mode, sizeof _mode, "%s", mode != nullptr ? mode : "idle");
    xSemaphoreGive(_lock);
}

void TrainerParty::pumpEvents()
{
    Event batch[4];
    xSemaphoreTake(_lock, portMAX_DELAY);
    const size_t count = _core.takeUnsent(batch, 4);
    xSemaphoreGive(_lock);
    if (count == 0)
        return;

    for (size_t i = 0; i < count; ++i)
    {
        JsonDocument doc;
        doc["v"] = 1;
        doc["ts"] = batch[i].ms;
        doc["from"] = _id;
        doc["party"] = _cfg.name;
        doc["mode"] = _mode;
        doc["kind"] = kindName(batch[i].kind);
        doc["name"] = batch[i].name;
        JsonDocument payload;
        if (deserializeJson(payload, batch[i].payload) != DeserializationError::Ok)
            continue;
        doc["payload"] = payload.as<JsonVariant>();
        String packet;
        serializeJson(doc, packet);
        sendPacket(packet.c_str(), packet.length());
    }
}

void TrainerParty::takeEvent(JsonDocument &doc, const String &fromIp)
{
    const char *from = doc["from"] | "";
    const char *partyName = doc["party"] | "";
    const char *name = doc["name"] | "";
    if (from[0] == '\0' || strcmp(from, _id) == 0)
        return; /* our own event on the broadcast address */
    if (strcmp(partyName, _cfg.name) != 0 || name[0] == '\0')
        return;

    char payload[kEventPayload];
    payload[0] = '\0';
    if (!doc["payload"].isNull())
    {
        if (measureJson(doc["payload"]) >= sizeof payload)
            return;
        serializeJson(doc["payload"], payload, sizeof payload);
    }
    if (payload[0] == '\0')
        snprintf(payload, sizeof payload, "{}");

    const char *kind = doc["kind"] | "";
    append(strcmp(kind, "reward") == 0 ? kKindReward : kKindPush, name, payload, false);
}

bool TrainerParty::inject(const char *json)
{
    JsonDocument doc;
    if (deserializeJson(doc, json) != DeserializationError::Ok)
        return false;

    const char *name = doc["name"] | "";
    if (name[0] == '\0')
        return false;

    char payload[kEventPayload];
    payload[0] = '\0';
    if (!doc["payload"].isNull())
    {
        if (measureJson(doc["payload"]) >= sizeof payload)
            return false;
        serializeJson(doc["payload"], payload, sizeof payload);
    }
    if (payload[0] == '\0')
        snprintf(payload, sizeof payload, "{}");

    const char *kind = doc["kind"] | "";
    emit(strcmp(kind, "reward") == 0 ? kKindReward : kKindPush, name, payload);
    return true;
}

String TrainerParty::eventsJson(uint32_t sinceSeq)
{
    JsonDocument doc;
    JsonArray events = doc["events"].to<JsonArray>();
    uint32_t last = 0;

    Event stored[kMaxEvents];
    xSemaphoreTake(_lock, portMAX_DELAY);
    const size_t count = _core.eventsSince(sinceSeq, stored, kMaxEvents);
    xSemaphoreGive(_lock);

    for (size_t i = 0; i < count; ++i)
    {
        const Event &e = stored[i];
        JsonDocument payload;
        if (deserializeJson(payload, e.payload) != DeserializationError::Ok)
            continue;
        JsonObject item = events.add<JsonObject>();
        item["seq"] = e.seq;
        item["ts"] = e.ms;
        item["kind"] = kindName(e.kind);
        item["name"] = e.name;
        item["payload"] = payload.as<JsonVariant>();
        if (e.seq > last)
            last = e.seq;
    }

    doc["last"] = last;
    String out;
    serializeJson(doc, out);
    return out;
}

} // namespace party
