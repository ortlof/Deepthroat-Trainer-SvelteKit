/* Party mode: discover other trainers and exchange events, with no manual pairing.
 *
 * Design: docs/party-mode.md. Two WiFi modes, both real:
 *   infra - every device joins the house network. There is no host: every device beacons,
 *           every device hears, and each keeps its own roster. Unicast to known peers makes
 *           the roster survive access points that drop broadcast between clients.
 *   adhoc - the ESP32 has no true ad-hoc (IBSS) mode, so one device opens a SoftAP named
 *           DTT-Party-<hex> and the others join it. That device is the host.
 *
 * The UDP beacon is the discovery mechanism, not a fallback: it works on both modes and needs
 * no multicast. mDNS advertises the device so a phone can find it by name; the browse call is
 * used as a health check only, never as the roster's source.
 *
 * Nothing here runs unless a party is enabled, so a lone trainer on the bench behaves exactly
 * as before. A party also has no clock in common: timestamps are uptime, per sender. */

#ifndef TrainerParty_h
#define TrainerParty_h

#include <Arduino.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include "PartyCore.h"

namespace party
{

class TrainerParty
{
public:
    /* Reads the stored config and starts the network task when a party is on. */
    void begin(const char *firmware);

    Config config();
    /* Stores the config. The device must restart for it to take effect: switching WiFi mode
     * under a running HTTP server and an open socket is the kind of live change that fails
     * for reasons nobody reads in a log. Returns false when the values were rejected. */
    bool apply(const Config &next);
    /* Parses a REST config patch, validates it and applies it. On failure sets error
     * to the client-facing reason and returns false. */
    bool patchConfig(const char *json, const char **error);

    /* not const: they take the roster lock */
    String statusJson();
    String peersJson();

    /* The game modes report through these two. They do nothing when no party is on, so a
     * lone trainer behaves exactly as before. Safe to call from the game loop: the packet
     * goes out from the party task, not from here. */
    void emitPush(const char *name, const char *payloadJson = nullptr);
    void emitReward(const char *name, const char *payloadJson = nullptr);
    void setGameMode(const char *mode);

    /* A peer or a consumer hands in an event. Same pipeline as a local trigger. */
    bool inject(const char *json);
    /* Events newer than sinceSeq, with the highest seq present so a poller can page. */
    String eventsJson(uint32_t sinceSeq);

    const char *role() const { return _role; }
    const char *ssid() const { return _ssid; }
    const char *deviceId() const { return _id; }
    bool enabled() const { return _cfg.enabled; }

private:
    static void taskThunk(void *arg);
    void run();
    static void restartThunk(void *arg);

    void loadConfig();
    void startAdhoc();
    void startInfra();
    void startServices();
    void sendBeacon();
    void pollBeacon();
    bool acceptPacket(JsonDocument &doc, const String &fromIp);
    void pollBrowse();
    void prunePeers();
    void addPeer(JsonDocument &doc, const String &fromIp);
    void takeEvent(JsonDocument &doc, const String &fromIp);
    void append(uint8_t kind, const char *name, const char *payload, bool outgoing);
    void emit(uint8_t kind, const char *name, const char *payload);
    void pumpEvents();
    void sendPacket(const char *buf, size_t size);
    void sendSigned(JsonDocument &doc, IPAddress target);
    void setRole(const char *value);

    Config _cfg;
    char _id[16] = "";
    char _fw[16] = "";
    char _role[10] = "off";
    char _ssid[24] = "";
    PartyCore _core;
    SemaphoreHandle_t _lock = nullptr;
    WiFiUDP _udp;
    uint32_t _packetSeq = 0;
    char _session[33] = "";
    char _mode[12] = "idle";
    uint32_t _lastBeaconMs = 0;
    uint32_t _lastBrowseMs = 0;
    bool _servicesUp = false;
    bool _yieldToHost = false; /* set when a lower id owns the AP; the task restarts */
};

} // namespace party

#endif // end TrainerParty_h
