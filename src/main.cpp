/*
 *   DTT-Trainer -- deepthroat trainer on the Waveshare ESP32-S3-Touch-LCD-1.85.
 *
 *   The board measures how close the trainer is with a time-of-flight sensor,
 *   turns that distance into a depth in millimetres, and shows the depth on the
 *   round panel as a ring gauge. A session counts time, peak, average
 *   depth and completed holds; the browser UI shows the same data and holds the
 *   configuration.
 *
 *   Division of work:
 *     core 0: ESP32-SvelteKit (WiFi, HTTP, WebSocket, the web server)
 *     core 1: trainerTask (sensor, session, touch) and displayTask (panel)
 *
 *   Only ONE task touches the I2C bus: the sensor, the touch controller and the
 *   IMU share it on this board, and the Arduino Wire library has no locking.
 *   That task is trainerTask.
 *
 *   The distance-to-depth and level maths lives in src/trainer_math.h; the run's
 *   ordering (holds, reps, breaks, auto-end) lives in src/TrainerSession.h. Both
 *   are tested on the host (test/host/run.sh).
 */

#include <Arduino.h>
#include <ArduinoJson.h>
#include <esp_partition.h>
#include "FlashSafety.h"
#include <WiFi.h>
#include <LittleFS.h>
#include <esp_log.h>
#include <esp_wifi.h>

#include <ESP32SvelteKit.h>
#include <NotificationService.h>
#include <PsychicHttpServer.h>

#include "TrainerConfig.h"
#include "TrainerDisplay.h"
#include "TrainerConsole.h"
#include "TrainerSettingsService.h"
#include "TrainerStateService.h"
#include "TrainerTouch.h"
#include "TrainerParty.h"
#include "TrainerSensor.h"
#include "TrainerShock.h"
#include "TrainerSession.h"
#include "TrainerCalibration.h"
#include "TrainerCommands.h"
#include "TrainerScreenBuilder.h"
#include "trainer_math.h"

#define SERIAL_BAUD_RATE 115200

/* The framework allocates the HTTP endpoints statically, so this count must
 * cover every server.on() in the framework, in the front end data routes and in
 * this project, plus spare. */
#define NUMBER_OF_ENDPOINTS 64

/* How often the browser is pushed a new state. The panel snapshot is rebuilt
 * faster than that, so the display task always has a recent sample to draw. */
#define STATE_PUSH_INTERVAL_MS 100
#define SNAPSHOT_INTERVAL_MS 50

/* A depth change smaller than this does not count as activity and is not worth
 * an event; without the threshold every sample would be a push. */
#define DEPTH_PUSH_THRESHOLD_MM 0.4f

/* How long a notice stays on the state object. */
#define NOTICE_TIMEOUT_MS 12000

/* Set from the WiFi event task when a driver session starts or ends, so the radio
 * settings are applied from this project's own task and not inside a callback. */
static volatile bool radioReportDone = false;
static uint32_t lastStatusMs = 0;
static uint32_t lastRadioAttemptMs = 0;

PsychicHttpServer server;
ESP32SvelteKit esp32sveltekit(&server, NUMBER_OF_ENDPOINTS);

TrainerSettingsService trainerSettingsService(&server, &esp32sveltekit);
/* Party mode: discovery and events. Reads its own NVS config, so it starts after WiFi. */
party::TrainerParty partyService;
TrainerStateService trainerStateService(&server, &esp32sveltekit);

/* The 433 MHz shock output. Dormant until the settings enable it. */
shock::TrainerShock trainerShock;

TrainerDisplay display;
TrainerTouch touch;
TrainerSensor sensor;

/* ------------------------------------------------------- trainer state ------ */

static trainer::EmaFilter depthFilter;
static trainer::TrainerSession trainerSession;

/* Cached copy of the settings, refreshed by the settings update handler.
 *
 * Two buffers and one pointer: readers (the trainer task, the display task, the
 * HTTP task) get a pointer to a struct nobody writes any more, so a read is
 * consistent and needs no lock, and a settings post on core 0 cannot be seen
 * half applied on core 1. */
static TrainerSettings settingsBuffers[2];
static TrainerSettings *volatile settingsActive = &settingsBuffers[0];
static uint8_t settingsWriteIndex = 1;

static inline const TrainerSettings &cfg()
{
    return *settingsActive;
}

static bool playModeReps()
{
    return cfg().play_mode == 1;
}

/* The session's narrow view of the settings. Built on every command and every tick,
 * so it cannot go stale behind a settings post. */
static trainer::TrainingConfig buildTrainingConfig()
{
    trainer::TrainingConfig config;
    cfg().levels(config.levelLows, config.levelHighs);
    config.levelCount = trainer::levelCountInUse(cfg().level_count);
    config.minBandMm = TRAINER_MIN_BAND_MM;
    config.holdSeconds = cfg().hold_seconds;
    config.playMode = cfg().play_mode;
    config.repTarget = cfg().reps_target;
    config.breakSeconds = cfg().break_seconds;
    config.breakDepthMm = cfg().break_depth_mm;
    config.repReleaseMm = TRAINER_REP_RELEASE_MM;
    config.autoAdvance = cfg().auto_advance;
    config.levelCountDown = cfg().level_count_down;
    config.sessionStopSeconds = cfg().session_stop_s;
    return config;
}

static void publishSettings(const TrainerSettings &value)
{
    settingsBuffers[settingsWriteIndex] = value;
    settingsActive = &settingsBuffers[settingsWriteIndex];
    settingsWriteIndex = (settingsWriteIndex == 0) ? 1 : 0;
}

static uint32_t lastSessionAtEpoch = 0;

static float depthMm = 0.0f;
static float depthRawMm = 0.0f;
static uint32_t lastValidSampleMs = 0;
static uint32_t lastActivityMs = 0;
static uint32_t lastStatePushMs = 0;
static uint32_t lastSnapshotMs = 0;
static char notice[96] = "";
static uint32_t noticeSetMs = 0;

/* Snapshot for the display task: a plain POD written by trainerTask and copied
 * by displayTask under a spinlock. The copy is a few hundred bytes and the lock
 * is held for microseconds, so a spinlock is cheaper than a mutex here. */
static TrainerScreen screenSnapshot;
static portMUX_TYPE snapshotMux = portMUX_INITIALIZER_UNLOCKED;

static TaskHandle_t trainerTaskHandle = nullptr;
static TaskHandle_t displayTaskHandle = nullptr;

/* ------------------------------------------------------------ prototypes ---- */

/* The palette, out of the settings and into the display. A change repaints the whole panel in the
 * new colours, which is what makes a colour picker in the browser land on the trainer. */
static TrainerColours g_appliedColours;
static bool g_coloursApplied = false;

static void applyColours()
{
    /* The compiled-in values are the fallback, so an empty or unparseable string leaves that part
     * of the panel looking the way it did rather than turning it black. */
    const TrainerColours fallback;
    TrainerColours wanted = fallback;
    trainer::parseHexColour(cfg().colour_bg, &wanted.bg, fallback.bg);
    /* The track shipped as #202020, a value chosen against the LCD panel. On the AMOLED
     * that is the same grey as the black background, so a unit that still carries it gets
     * the readable default instead. Any other stored value is the operator's own and is
     * left exactly as it is. */
    const char *trackHex = (strcmp(cfg().colour_track, "#202020") == 0) ? "#383838" : cfg().colour_track;
    trainer::parseHexColour(trackHex, &wanted.track, fallback.track);
    trainer::parseHexColour(cfg().colour_accent, &wanted.accent, fallback.accent);
    trainer::parseHexColour(cfg().colour_zone, &wanted.zone, fallback.zone);
    trainer::parseHexColour(cfg().colour_done, &wanted.done, fallback.done);
    trainer::parseHexColour(cfg().colour_goal, &wanted.goal, fallback.goal);
    trainer::parseHexColour(cfg().colour_peak, &wanted.peak, fallback.peak);
    trainer::parseHexColour(cfg().colour_text, &wanted.text, fallback.text);
    trainer::parseHexColour(cfg().colour_dim, &wanted.dim, fallback.dim);
    trainer::parseHexColour(cfg().colour_warn, &wanted.warn, fallback.warn);

    if (!g_coloursApplied || memcmp(&wanted, &g_appliedColours, sizeof(wanted)) != 0)
    {
        g_appliedColours = wanted;
        g_coloursApplied = true;
        display.setColours(wanted);
    }
}

static void refreshSettings(bool invalidateDisplay);
static void applyTrainerStateToSession(const String &originId);
static void startSession();
static void stopSession();
static void zeroReference();
static void setNotice(const char *text);
static void buildSnapshot();
static void publishState();
static float readBatteryVolts();
static void handleTouch();
/* Reads an integer out of the request's query string. The query arrives without its "?" - "x=12
 * and y=34" - so a key is a match at the start or right after an ampersand. A plain indexOf would
 * find the "x=" inside "max=". A missing or malformed key gives the fallback. */
static int queryInt(const String &query, const char *key, int fallback)
{
    const String head = String(key) + "=";
    int from = -1;
    if (query.startsWith(head))
    {
        from = head.length();
    }
    else
    {
        const String needle = String("&") + head;
        const int at = query.indexOf(needle);
        if (at < 0)
        {
            return fallback;
        }
        from = at + needle.length();
    }
    const int to = query.indexOf('&', from);
    const String value = (to < 0) ? query.substring(from) : query.substring(from, to);
    if (value.length() == 0)
    {
        return fallback;
    }
    return value.toInt();
}

static void openMenu();
static void closeMenu();
static void pressMenuChip();
static void applyMenuPress(int row, float dx);
static void refuseWhilePlaying(const char *what);

/* The panel menu. Its open flag is published in the state, so a client can see what the
 * glass is doing and can drive the same code path a finger uses - which is how the menu is
 * tested without a person standing at the board. The notice is the answer a refused tap
 * gets; the panel shows it for a couple of seconds. */
#define TRAINER_PANEL_ORIGIN "trainerPanel"
static bool menuOpen = false;
static char menuNotice[28] = "";
static uint32_t menuNoticeMs = 0;

/* The calibration guide owns its step, sample window and captures. */
static trainer::TrainerCalibration calibration;
static void startCalibration();
static void cancelCalibration();
static void captureCalibrationPoint();
static void calibrationSample();
static bool applyRadioSettings();
static bool radioSettingsApplied = false;
static void tryPlainJoin();
static void logRadioStatus();
static void printStatusLine();
static void i2cBusScan();
static void bootRadioScan();
void trainerTask(void *pvParameters);
void displayTask(void *pvParameters);

/* -------------------------------------------------------------- helpers ---- */

static int levelCount()
{
    return trainer::levelCountInUse(cfg().level_count);
}

static void setNotice(const char *text)
{
    /* A fixed array, not a String: this is written from the touch handler (trainer
     * task) and from the command handler (network task) and read by both as well. */
    snprintf(notice, sizeof(notice), "%s", (text != nullptr) ? text : "");
    noticeSetMs = millis();
}

static void refreshSettings(bool invalidateDisplay)
{
    TrainerSettings loaded;
    trainerSettingsService.read([&loaded](TrainerSettings &value)
                                { loaded = value; });

    const bool unitsChanged = (loaded.units != cfg().units);
    publishSettings(loaded);

    display.setBrightness(cfg().display_brightness);

    /* The transmitter takes its model, its id and its caps from the settings on every
     * change, so it cannot run with a cap that was lowered after it last looked. */
    shock::Config shockConfig;
    shockConfig.enabled = cfg().shock_enabled;
    shockConfig.model = (shock::Model)cfg().shock_model;
    shockConfig.id = cfg().shock_id;
    shockConfig.channel = cfg().shock_channel;
    shockConfig.max_intensity = cfg().shock_max_intensity;
    shockConfig.max_duration_ms = cfg().shock_max_duration_ms;
    shockConfig.min_gap_ms = cfg().shock_min_gap_ms;
    trainerShock.applyConfig(shockConfig);

    /* The visible round window is not always centred on the panel, so the whole layout is
     * moved to match. setCentre decides for itself whether anything changed. Basti asked for the
     * centre to be baked in (2 Dec 2026), so this reads the compiled constant and not the
     * settings value: the web control of the same name no longer moves the panel. */
    TrainerDisplay::setCentre(TRAINER_PANEL_CENTRE_X, TRAINER_PANEL_CENTRE_Y);

    if (invalidateDisplay || unitsChanged)
    {
        display.invalidate();
    }
}

static float readBatteryVolts()
{
    /* 1:2 divider on the board, so the pin sees half the cell voltage.
     * While USB is connected the reading is the charging voltage and means
     * nothing; the UI says so. */
    const uint32_t millivolts = analogReadMilliVolts(TRAINER_BAT_ADC_PIN);
    return (float)millivolts * TRAINER_BAT_DIVIDER / 1000.0f;
}

/* ------------------------------------------------------------------ radio ---- */

/*
 * How far this device reaches is decided by three PHY settings, and all three
 * can be set in software:
 *
 *   - the country code. An ESP32 that was never given one runs as country "01",
 *     the worldwide safe set, which is the lowest common denominator of every
 *     regulation: less power and fewer channels than a real country allows.
 *   - the transmit power. Set it explicitly to the ceiling of the radio instead
 *     of trusting a default that another component could have lowered.
 *   - the channel width. HT40 doubles the occupied spectrum and the throughput,
 *     and costs link margin. This device sends a small JSON now and then, so HT20
 *     is the better trade at the edge of a network.
 *
 * What these do NOT fix: the T-RGB carries a small printed antenna on a board
 * full of a 480x480 display, and its radio is the weak part of the design. If the
 * scan below shows the home network at -85 dBm, no software will make that a good
 * link; move the device, or put a repeater between it and the router.
 */
/* Applies the PHY settings. Returns true when they took effect, so the caller can
 * tell "the driver is not up yet" from "done".
 *
 * The first attempt in this project's history ran once, right after
 * esp32sveltekit.begin(), and failed with ESP_ERR_WIFI_NOT_INIT: the framework
 * disconnects the station with the radio switched off while it starts, which
 * de-initializes the driver, and every call below needs a started WiFi driver.
 * The settings are therefore applied from a retry loop that runs while the driver
 * is up, once per driver session. */
static bool applyRadioSettings()
{
    if (WiFi.getMode() == WIFI_MODE_NULL)
    {
        return false; /* the driver is not initialized yet */
    }

    const esp_err_t country = esp_wifi_set_country_code(TRAINER_WIFI_COUNTRY, true);
    const esp_err_t power = esp_wifi_set_max_tx_power(TRAINER_WIFI_TX_POWER_QUARTER_DBM);
    const esp_err_t bandwidth = esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);

    /* Modem sleep wakes the radio only on the access point's beacon, which is
     * good for a battery and bad for a round trip. Off here: the trainer is on a
     * desk, and the web UI is used while the session runs. */
    WiFi.setSleep(false);

    const bool ok = (country == ESP_OK) && (power == ESP_OK) && (bandwidth == ESP_OK);
    Serial.printf("[wifi] radio: country %s %s, 19.5 dBm %s, HT20 %s, sleep off\n",
                  TRAINER_WIFI_COUNTRY,
                  country == ESP_OK ? "ok" : esp_err_to_name(country),
                  power == ESP_OK ? "ok" : esp_err_to_name(power),
                  bandwidth == ESP_OK ? "ok" : esp_err_to_name(bandwidth));
    return ok;
}

/* What a disconnect reason means in practice, for the log line below. */
static const char *joinReasonHint(uint8_t reason)
{
    switch (reason)
    {
    case 15:
    case 204:
        return " (handshake timeout: most often a wrong password, or a signal too weak for the handshake)";
    case 201:
        return " (access point not found: check that the network is 2.4 GHz and in range)";
    case 202:
        return " (authentication refused: wrong password)";
    case 203:
        return " (association refused by the access point)";
    case 205:
        return " (the access point dropped the connection)";
    case 2:
        return " (authentication expired)";
    case 200:
        return " (beacon timeout: the access point stopped answering)";
    default:
        return "";
    }
}

/* After a few failed joins the framework keeps pinning the channel and the BSSID
 * from its own scan. A plain join lets the station choose for itself, which is what
 * helps against a weak signal, a mesh or band steering. Tried rarely, and only while
 * the framework has not got the link up either. */
static uint8_t joinFailures = 0;
static uint32_t lastPlainJoinMs = 0;

/* The same last resort, and it alternates between two ways of joining:
 *
 *   - a plain join, which makes the station scan and pick an access point itself,
 *   - a join pinned to the channel and BSSID the framework stored from the last good
 *     scan, which skips the scan completely.
 *
 * On a link as weak as this board's, the scan is the expensive half of the work: it
 * takes the radio away from the join, and a failed scan is what leaves the framework
 * reporting "no suitable network". Trying both means a bad scan cannot block the join
 * for ever. */
static uint8_t plainJoinPinned = 0;

static void tryPlainJoin()
{
    if (WiFi.status() == WL_CONNECTED || joinFailures < 2)
    {
        return;
    }
    if ((millis() - lastPlainJoinMs) < 30000u)
    {
        return;
    }

    WiFiSettings stored;
    esp32sveltekit.getWiFiSettingsService()->read([&stored](WiFiSettings &value)
                                                  { stored = value; });
    if (stored.wifiSettings.empty())
    {
        return;
    }

    lastPlainJoinMs = millis();
    const wifi_settings_t &network = stored.wifiSettings.front();

    /* A stored channel and BSSID are usable when the framework has joined this
     * network at least once since it was saved. */
    uint8_t bssidSum = 0;
    for (size_t i = 0; i < sizeof(network.bssid); i++)
    {
        bssidSum = (uint8_t)(bssidSum | network.bssid[i]);
    }
    const bool pinned = (network.channel > 0) && (bssidSum != 0);

    plainJoinPinned = (uint8_t)((plainJoinPinned + 1) & 1);

    /* disconnect without switching the radio off: this also cancels a scan that is
     * stuck in the running state, which is what keeps the framework from finding a
     * network again after a failed handshake. */
    WiFi.disconnect(false, false);
    delay(50);

    if (pinned && plainJoinPinned == 1)
    {
        Serial.printf("[wifi] %u joins failed, joining \"%s\" directly on channel %d at %02X:%02X:..:%02X, without a scan\n",
                      (unsigned)joinFailures, network.ssid.c_str(), (int)network.channel,
                      network.bssid[0], network.bssid[1], network.bssid[5]);
        WiFi.begin(network.ssid.c_str(), network.password.c_str(), network.channel, network.bssid, true);
        return;
    }

    Serial.printf("[wifi] %u joins failed, trying a plain join to \"%s\" without the pinned access point\n",
                  (unsigned)joinFailures, network.ssid.c_str());
    WiFi.begin(network.ssid.c_str(), network.password.c_str());
}

/* One report, a few seconds after boot: either the joined network with its signal
 * strength, or a scan of what the radio can hear at all. The second case is the
 * one that explains a device which will not join: the ESP32 has no 5 GHz radio, so
 * a 5 GHz-only SSID never appears in this list, and neither does a network that is
 * simply too far away. */
static void logRadioStatus()
{
    radioReportDone = true;

    /* What the user stored, so a wrong password length or a typo in the SSID shows
     * up here. The password itself is never printed. */
    {
        WiFiSettings stored;
        esp32sveltekit.getWiFiSettingsService()->read([&stored](WiFiSettings &value)
                                                      { stored = value; });
        Serial.printf("[wifi] %u stored network(s):", (unsigned)stored.wifiSettings.size());
        for (auto &network : stored.wifiSettings)
        {
            /* A password that was pasted with a trailing space, or with a character
             * outside printable ASCII, fails the handshake and looks exactly like a
             * wrong password. Report the shape, never the password. */
            bool space = false;
            bool control = false;
            for (size_t i = 0; i < network.password.length(); i++)
            {
                const char c = network.password[i];
                if (c == ' ')
                {
                    space = true;
                }
                if ((uint8_t)c < 0x20 || (uint8_t)c > 0x7E)
                {
                    control = true;
                }
            }
            Serial.printf(" \"%s\" (%u character password%s%s)", network.ssid.c_str(),
                          (unsigned)network.password.length(),
                          space ? ", contains a space" : "",
                          control ? ", contains a non-printable character" : "");
        }
        Serial.println();
    }

    if (WiFi.status() == WL_CONNECTED)
    {
        Serial.printf("[wifi] connected to \"%s\", %d dBm, channel %d, IP %s\n",
                      WiFi.SSID().c_str(), WiFi.RSSI(), WiFi.channel(),
                      WiFi.localIP().toString().c_str());
        return;
    }

    /* A negative return is a failed scan, not an empty band. Saying "nothing at
     * all" for a scan that never ran would send the reader after the antenna for
     * no reason. The framework scans every five seconds while it cannot join, so a
     * second scan from here usually loses the race: one attempt, then report the
     * state without the list. */
    const int found = WiFi.scanNetworks(false /* async */, false /* show hidden */, false /* passive */, 300 /* ms per channel */);
    if (found < 0)
    {
        Serial.printf("[wifi] not connected, and this scan returned %d (%s); the framework scans as well, so this is usually just a collision\n",
                      found, (found == -1) ? "still running" : "failed");
        return;
    }

    Serial.printf("[wifi] not connected. %d network(s) in range:\n", found);
    for (int i = 0; i < found && i < 12; i++)
    {
        Serial.printf("[wifi]   %4d dBm  channel %2d  %s%s\n", (int)WiFi.RSSI(i), (int)WiFi.channel(i),
                      WiFi.SSID(i).c_str(), (WiFi.encryptionType(i) == WIFI_AUTH_OPEN) ? "  (open)" : "");
    }
    if (found == 0)
    {
        Serial.println("[wifi] the radio hears nothing. Check that the network is 2.4 GHz and in range: this radio cannot see 5 GHz.");
    }
    WiFi.scanDelete();
}

/* The same look, once, before the framework brings up its own access point: with
 * nothing else running, an empty result means the radio really hears nothing. */
static void bootRadioScan()
{
    WiFi.mode(WIFI_STA);
    delay(150);

    const int found = WiFi.scanNetworks(false, false, false, 300);
    if (found < 0)
    {
        Serial.printf("[wifi] boot scan failed with code %d (-1 running, -2 failed)\n", found);
    }
    else
    {
        Serial.printf("[wifi] boot scan, before any access point of this device: %d network(s)\n", found);
        for (int i = 0; i < found && i < 12; i++)
        {
            Serial.printf("[wifi]   %4d dBm  channel %2d  %s\n",
                          (int)WiFi.RSSI(i), (int)WiFi.channel(i), WiFi.SSID(i).c_str());
        }
        if (found == 0)
        {
            Serial.println("[wifi] nothing at all. The radio does not hear a single access point, before anything of this device is transmitting.");
        }
    }
    WiFi.scanDelete();
}

/* Which devices answer on the one I2C bus. Printed at start-up because that is
 * the first thing to check when the sensor or the touch does nothing: it says
 * whether the part is on the bus at all, instead of leaving a guess. */
static void i2cBusScan()
{
    Serial.printf("[i2c] scan of SDA %d / SCL %d:", TRAINER_I2C_SDA, TRAINER_I2C_SCL);
    uint8_t found = 0;
    for (uint8_t address = 0x08; address < 0x78; address++)
    {
        Wire.beginTransmission(address);
        if (Wire.endTransmission() != 0)
        {
            continue;
        }
        const char *who = "";
        if (address == TRAINER_SENSOR_ADDR)
        {
            who = " VL53L4CD (distance sensor, header)";
        }
        else if (address == TRAINER_TOUCH_ADDR)
        {
            who = " CST820 (touch)";
        }
        else if (address == 0x6A)
        {
            who = " QMI8658 (IMU)";
        }
        else if (address == 0x18)
        {
            who = " ES8311 (audio codec)";
        }
        else if (address == 0x38)
        {
            who = " FT3267 (touch, half circle board)";
        }
        Serial.printf(" 0x%02X%s;", address, who);
        found++;
    }
    if (found == 0)
    {
        Serial.print(" nothing answered");
    }
    Serial.println();
}

/* One line with everything the board knows about itself. Printed at the end of
 * the radio report and then every minute: the USB serial port is opened by hand,
 * so anything printed during the first seconds is usually lost. */
static void printStatusLine()
{
    char wifi[64];
    const wifi_mode_t mode = WiFi.getMode();
    const char *modeName = (mode == WIFI_MODE_APSTA) ? "AP+STA" : ((mode == WIFI_MODE_AP) ? "AP" : "STA");
    if (WiFi.status() == WL_CONNECTED)
    {
        snprintf(wifi, sizeof(wifi), "%s %s %d dBm", modeName, WiFi.localIP().toString().c_str(), WiFi.RSSI());
    }
    else
    {
        snprintf(wifi, sizeof(wifi), "%s %s", modeName, WiFi.softAPIP().toString().c_str());
    }

    char sensorText[80];
    if (sensor.present())
    {
        /* The raw number is what the chip measured even when it rejected the sample
         * (status 4 past 1.3 m, for one), which is the only way to tell a sensor that
         * sees nothing from one that sees too far. */
        snprintf(sensorText, sizeof(sensorText), "%s 0x%04X %s range %d/%d mm depth %d mm",
                 sensor.modelName(), (unsigned)sensor.modelId(), sensor.modeName(),
                 (int)lroundf(trainer::rangeIsUsable(sensor.rangeMm()) ? sensor.rangeMm() : -1.0f),
                 (int)lroundf(sensor.rawRangeMm()), (int)lroundf(depthMm));
    }
    else
    {
        snprintf(sensorText, sizeof(sensorText), "not on the bus");
    }

    const trainer::SessionView &view = trainerSession.view();
    Serial.printf("[status] up %u s | display %s | sensor %s | touch %s | wifi %s | radio %s | peak %d mm | session %s %d s, %u holds\n",
                  (unsigned)(millis() / 1000),
                  display.present() ? "ok" : "not started",
                  sensorText,
                  touch.stateName(),
                  wifi,
                  radioSettingsApplied ? "DE 19.5 dBm HT20" : "pending",
                  (int)lroundf(view.peakMm),
                  view.active ? "on" : "off",
                  (int)lroundf(view.seconds),
                  (unsigned)view.holds);
}

/* ------------------------------------------------------------- sessions ---- */

static void startSessionNow()
{
    /* A play always measures, so the sensor comes back before the first sample is wanted. */
    sensor.resume();
    if (trainerSession.active())
    {
        return;
    }
    depthFilter.reset();
    lastValidSampleMs = millis();
    lastActivityMs = millis();

    trainer::Command command;
    command.kind = trainer::CommandKind::Start;
    command.nowMs = millis();
    trainerSession.apply(command, buildTrainingConfig());
}

static void stopSessionNow()
{
    if (!trainerSession.active())
    {
        return;
    }

    trainer::Command command;
    command.kind = trainer::CommandKind::Stop;
    command.nowMs = millis();
    trainerSession.apply(command, buildTrainingConfig());
}

static void zeroReference()
{
    /* depth = reference - (range + calibration), so making the distance in
     * front of the sensor mean depth 0 means calibration = reference - range. */
    if (!sensor.present() || !trainer::rangeIsUsable(sensor.rangeMm()))
    {
        setNotice("zero needs a valid distance");
        esp32sveltekit.getNotificationService()->pushNotification("No usable distance to zero at", PUSHWARNING);
        return;
    }
    const float calibration = constrain(cfg().reference_mm - sensor.rangeMm(),
                                        -TRAINER_CALIBRATION_LIMIT_MM, TRAINER_CALIBRATION_LIMIT_MM);
    trainerSettingsService.update([calibration](TrainerSettings &value)
                                  {
        value.calibration_mm = calibration;
        return StateUpdateResult::CHANGED; },
                                  TRAINER_DEVICE_ORIGIN);

    depthFilter.reset();
    depthMm = 0.0f;
    depthRawMm = 0.0f;
    trainerSession.clearPeak();

    char buffer[64];
    snprintf(buffer, sizeof(buffer), "zero set at %d mm", (int)lroundf(sensor.rangeMm()));
    setNotice(buffer);
    esp32sveltekit.getNotificationService()->pushNotification(buffer, PUSHINFO);
    Serial.printf("[trainer] %s (calibration %d mm)\n", buffer, (int)lroundf(calibration));
}

/* -------------------------------------------------------------- commands ---- */

/* A client command arrives from the network task, and only its plain flags are read
 * here - never a copy of the whole state. The framework calls this handler AFTER it has
 * released the service lock, and TrainerState carries Arduino Strings that the
 * trainer task writes at the same moment. A String shares its buffer by reference
 * count, and that count is not thread safe, so copying the state here corrupts a
 * buffer and the next free() aborts inside the heap:
 *
 *     free() -> poison_allocated_region -> esp_psram_check_ptr_addr   (assert)
 *
 * which is the crash that killed the httpd task twice. Every flag we copy is a plain
 * value, so reading them under the lock is safe. The decode, clear mask and queue
 * live in TrainerCommands.h. */
static trainer::ActionInbox commandInbox;

static void postTrainerCommand(const trainer::Action &action)
{
    if (!commandInbox.submit(action))
    {
        Serial.println("[trainer] command queue full");
    }
}

static void startSession()
{
    postTrainerCommand(trainer::Action{trainer::ActionKind::StartSession, 0});
}

static void stopSession()
{
    postTrainerCommand(trainer::Action{trainer::ActionKind::StopSession, 0});
}

static void applyTrainerStateToSession(const String &originId)
{
    if (originId == TRAINER_DEVICE_ORIGIN)
    {
        return; /* telemetry push, not a command */
    }

    trainer::ClientIntent intent;
    trainerStateService.read([&intent](TrainerState &state)
                             {
        intent.sessionStart = state.sessionStart;
        intent.sessionStop = state.sessionStop;
        intent.zero = state.zero;
        intent.resetPeak = state.resetPeak;
        intent.goalLevel = state.goalLevel;
        intent.menuOpen = state.menuOpen;
        intent.menuPress = state.menuPress; });

    const trainer::CommandPlan plan = trainer::planClientCommands(intent);

    /* Clear the one-shot flags before posting: a client that sends the same body
     * twice must not queue the same command twice. menu_open and goal_level are
     * state, not one-shots; the trainer task compares them when it runs. */
    if (plan.clearMask != 0)
    {
        const uint8_t mask = plan.clearMask;
        trainerStateService.update([mask](TrainerState &state)
                                   {
            if (mask & trainer::kClearSessionStart) state.sessionStart = false;
            if (mask & trainer::kClearSessionStop) state.sessionStop = false;
            if (mask & trainer::kClearZero) state.zero = false;
            if (mask & trainer::kClearResetPeak) state.resetPeak = false;
            if (mask & trainer::kClearMenuPress) state.menuPress = -1;
            return StateUpdateResult::CHANGED; },
                                   TRAINER_DEVICE_ORIGIN);
    }

    if (!commandInbox.submitBatch(plan.actions, plan.count))
    {
        Serial.println("[trainer] command queue full");
    }

    /* display_on is a state field only: the display task reads it, so nothing to
     * do here. */
}

/* -------------------------------------------------------------- snapshot ---- */

/* Start a panel animation. The trainer task calls this when a rep counts and when the
 * set is finished; a client can call it through the state endpoint too, which is how the
 * animation is checked without doing a rep. Only the kind, the number and the words are
 * passed in: the start time comes from the device clock. */
static void startPanelEffect(uint8_t kind, uint16_t count, const char *text)
{
    trainerStateService.update([&](TrainerState &state)
                               {
        state.fx = kind;
        state.fxStartMs = millis();
        state.fxCount = count;
        snprintf(state.fxText, sizeof(state.fxText), "%s", (text != nullptr) ? text : "");
        return StateUpdateResult::CHANGED; },
                               TRAINER_DEVICE_ORIGIN);
}

static void buildSnapshot()
{
    /* A play that is running owns the glass. The menu closes itself the moment a set
     * starts, whichever way it was started - a tap on the panel, the web interface, or a
     * level that climbed into the next one. */
    if (menuOpen && trainerSession.active())
    {
        closeMenu();
        setNotice("menu closed - a play is running");
    }

    const trainer::SessionView &view = trainerSession.view();
    trainer::ScreenInputs in;
    in.depthMm = depthMm;
    in.maxDepthMm = cfg().max_depth_mm;
    in.unit = cfg().units;
    in.playMode = cfg().play_mode;
    in.levelCount = cfg().level_count;
    in.sensorOk = sensor.present();
    in.batteryKnown = true; /* readBatteryVolts() always returns a value; on USB it is the charging voltage */
    in.batteryV = readBatteryVolts();
    in.menuOpen = menuOpen;
    in.menuNotice = menuNotice;
    in.menuNoticeMs = menuNoticeMs;
    in.calStep = (uint8_t)calibration.step();
    in.calRangeMm = calibration.rangeMm();
    in.calZeroMm = calibration.zeroMm();
    in.calFullMm = calibration.fullMm();
    in.calStable = calibration.stable();

    /* A panel animation in flight. Its start time lives in the state, so it survives
     * this snapshot being rebuilt ten times a second and ends on its own clock. */
    char fxText[24] = "";
    trainerStateService.read([&in, &fxText](TrainerState &state)
                             {
        in.fx = state.fx;
        in.fxStartMs = state.fxStartMs;
        in.fxCount = state.fxCount;
        snprintf(fxText, sizeof(fxText), "%s", state.fxText); });
    in.fxText = fxText;

    /* The footer is one short line; the panel has room for about 28 characters
     * at this size. The signal strength earns its place there: a weak link is the
     * usual reason this device is hard to reach. */
    char footer[40];
    if (!sensor.present())
    {
        snprintf(footer, sizeof(footer), "no sensor on I2C");
    }
    else if (WiFi.status() == WL_CONNECTED)
    {
        snprintf(footer, sizeof(footer), "%s %ddBm", WiFi.localIP().toString().c_str(), WiFi.RSSI());
    }
    else
    {
        snprintf(footer, sizeof(footer), "AP %s", WiFi.softAPIP().toString().c_str());
    }
    in.footer = footer;

    const TrainerScreen screen = trainer::buildScreen(in, view);
    portENTER_CRITICAL(&snapshotMux);
    screenSnapshot = screen;
    portEXIT_CRITICAL(&snapshotMux);
}

/* ---------------------------------------------------------- run events ---- */

/* Everything the session decided, turned into the user-facing actions it used to
 * perform inline: a notice, a phone push, a panel animation, a party reward. The
 * ordering is the session's; this only carries it out. */
static void handleSessionEvents(const trainer::SessionEvent *events, int count)
{
    for (int i = 0; i < count; ++i)
    {
        const trainer::SessionEvent &event = events[i];
        switch (event.kind)
        {
        case trainer::SessionEventKind::Started:
            setNotice("session started");
            esp32sveltekit.getNotificationService()->pushNotification("Session started", PUSHINFO);
            Serial.println("[trainer] session started");
            break;

        case trainer::SessionEventKind::HoldCounted:
            setNotice(event.text);
            esp32sveltekit.getNotificationService()->pushNotification(event.text, PUSHSUCCESS);
            {
                char payload[80];
                snprintf(payload, sizeof(payload), "{\"seconds\":%.1f,\"level\":%d}",
                         (double)event.seconds, (int)event.level);
                partyService.emitReward("hold_complete", payload);
            }
            break;

        case trainer::SessionEventKind::RepCounted:
            setNotice(event.text);
            esp32sveltekit.getNotificationService()->pushNotification(event.text, PUSHSUCCESS);
            /* The big one on the panel: the count, and the reminder to come all the
             * way back out before the next rep. */
            startPanelEffect(1, event.rep, nullptr);
            {
                char payload[64];
                snprintf(payload, sizeof(payload), "{\"count\":%u,\"target\":%u}",
                         (unsigned)event.rep, (unsigned)event.target);
                partyService.emitReward("rep", payload);
            }
            break;

        case trainer::SessionEventKind::SetDone:
            setNotice(event.text);
            esp32sveltekit.getNotificationService()->pushNotification(event.text, PUSHSUCCESS);
            {
                char payload[48];
                snprintf(payload, sizeof(payload), "{\"count\":%u}", (unsigned)event.rep);
                partyService.emitReward("set_done", payload);
            }
            /* With no next level the set was the whole thing: the praise takes the
             * panel after the session has been closed. */
            if (event.level == 0)
            {
                startPanelEffect(2, event.rep, cfg().praise);
            }
            break;

        case trainer::SessionEventKind::Ended:
        {
            const time_t now = time(nullptr);
            lastSessionAtEpoch = (now > 1600000000) ? (uint32_t)now : 0;
            setNotice(event.text);
            esp32sveltekit.getNotificationService()->pushNotification(event.text, PUSHSUCCESS);
            Serial.printf("[trainer] %s\n", event.text);
            break;
        }

        case trainer::SessionEventKind::Notice:
            setNotice(event.text);
            break;
        }
    }
}

/* ----------------------------------------------------------- party ticks ---- */

/* Party mode sends only what changed what the player has to do: a push while it is still
 * undone, a reward when it is done. Rules are in docs/party-mode.md, and both are rate
 * limited so a long miss is a reminder, not a stream. A lone trainer returns at the first
 * line: party mode off must behave exactly as before. */
static void partyTicks(bool atGoal)
{
    if (!partyService.enabled())
        return;

    partyService.setGameMode(playModeReps() ? "reps" : "hold");
    const uint32_t now = millis();

    /* Out of the band for longer than a wobble is a push, at most every 5 s. Hold mode
     * only: in rep mode the rest itself is out of the band, and a push every 5 s through
     * every rest is the stream this design exists to avoid. Reps get break_ending instead. */
    const trainer::SessionView &view = trainerSession.view();
    static uint32_t outSinceMs = 0;
    static uint32_t lastOutPushMs = 0;
    if (!playModeReps() && view.active && !atGoal)
    {
        if (outSinceMs == 0)
            outSinceMs = now == 0 ? 1 : now;
        if ((uint32_t)(now - outSinceMs) > 1500 && (uint32_t)(now - lastOutPushMs) >= 5000)
        {
            lastOutPushMs = now;
            char payload[80];
            snprintf(payload, sizeof(payload), "{\"level\":%d,\"zone\":false}", view.goalLevel);
            partyService.emitPush("out_of_range", payload);
        }
    }
    else
    {
        outSinceMs = 0;
    }

    /* Rep mode: the last 3 s of the rest are the sign to get ready again, once per rest. */
    static bool breakPushDone = false;
    const uint16_t breakLeft = view.breakS;
    if (!playModeReps() || !view.active || breakLeft == 0)
    {
        breakPushDone = false;
    }
    else if (breakLeft <= 3 && !breakPushDone)
    {
        breakPushDone = true;
        char payload[64];
        snprintf(payload, sizeof(payload), "{\"seconds_left\":%u}", (unsigned)breakLeft);
        partyService.emitPush("break_ending", payload);
    }
}

/* --------------------------------------------------------------- publish ---- */

static void publishState()
{
    const trainer::SessionView &view = trainerSession.view();
    const trainer::SessionSummary &summary = trainerSession.lastSession();
    const bool sessionActive = view.active;
    const float range = (sensor.present() && trainer::rangeIsUsable(sensor.rangeMm())) ? sensor.rangeMm() : -1.0f;
    const uint8_t sensorStatus = sensor.present() ? sensor.status() : 0xFF;
    const char *sensorStatusText = sensor.present() ? sensor.statusText() : "no sensor on the I2C bus";
    const char *sensorModel = sensor.present() ? sensor.modelName() : "none";
    const char *sensorMode = sensor.modeName();
    const float battery = readBatteryVolts();

    /* A notice clears itself after a while. */
    if (noticeSetMs != 0 && (millis() - noticeSetMs) > NOTICE_TIMEOUT_MS)
    {
        notice[0] = '\0';
    }

    trainerStateService.update([&](TrainerState &state)
                               {
        bool changed = false;

        /* measured */
        if (state.sensorPresent != sensor.present()) { state.sensorPresent = sensor.present(); changed = true; }
        if (state.sensorModelId != (int)sensor.modelId()) { state.sensorModelId = (int)sensor.modelId(); changed = true; }
        if (strcmp(state.sensorModel, sensorModel) != 0) { snprintf(state.sensorModel, sizeof(state.sensorModel), "%s", sensorModel); changed = true; }
        if (strcmp(state.sensorMode, sensorMode) != 0) { snprintf(state.sensorMode, sizeof(state.sensorMode), "%s", sensorMode); changed = true; }
        if (state.sensorStatus != (int)sensorStatus) { state.sensorStatus = (int)sensorStatus; changed = true; }
        if (strcmp(state.sensorStatusText, sensorStatusText) != 0) { snprintf(state.sensorStatusText, sizeof(state.sensorStatusText), "%s", sensorStatusText); changed = true; }
        if (fabsf(state.rangeMm - range) >= 0.5f) { state.rangeMm = range; changed = true; }
        if (state.sensorGood != sensor.goodSamples()) { state.sensorGood = sensor.goodSamples(); changed = true; }
        if (state.sensorBad != sensor.badSamples()) { state.sensorBad = sensor.badSamples(); changed = true; }

        /* derived */
        if (fabsf(state.depthMm - depthMm) >= DEPTH_PUSH_THRESHOLD_MM) { state.depthMm = depthMm; changed = true; }
        if (fabsf(state.depthRawMm - depthRawMm) >= 1.0f) { state.depthRawMm = depthRawMm; changed = true; }
        if (fabsf(state.peakMm - view.peakMm) >= 0.5f) { state.peakMm = view.peakMm; changed = true; }
        const float gauge = trainer::gaugeFraction(depthMm, cfg().max_depth_mm);
        if (fabsf(state.gauge - gauge) >= 0.005f) { state.gauge = gauge; changed = true; }
        if (state.level != view.level) { state.level = view.level; changed = true; }
        const char *levelName = trainer::levelName(view.level);
        if (strcmp(state.levelName, levelName) != 0) { snprintf(state.levelName, sizeof(state.levelName), "%s", levelName); changed = true; }
        if (state.goalLevel != view.goalLevel) { state.goalLevel = view.goalLevel; changed = true; }
        if (fabsf(state.goalMm - view.goalMm) >= 0.5f) { state.goalMm = view.goalMm; changed = true; }
        if (fabsf(state.goalLimitMm - view.goalLimitMm) >= 0.5f) { state.goalLimitMm = view.goalLimitMm; changed = true; }
        if (state.inZone != view.inZone) { state.inZone = view.inZone; changed = true; }
        if (state.holdComplete != view.holdComplete) { state.holdComplete = view.holdComplete; changed = true; }
        if (fabsf(state.holdProgress - view.holdProgress) >= 0.01f) { state.holdProgress = view.holdProgress; changed = true; }
        if (fabsf(state.holdSecondsHeld - view.holdSecondsHeld) >= 0.05f) { state.holdSecondsHeld = view.holdSecondsHeld; changed = true; }
        if (fabsf(state.holdSecondsNeeded - view.holdSecondsNeeded) >= 0.05f) { state.holdSecondsNeeded = view.holdSecondsNeeded; changed = true; }

        /* session */
        if (state.sessionActive != sessionActive) { state.sessionActive = sessionActive; changed = true; }
        if (fabsf(state.sessionSeconds - view.seconds) >= 0.2f) { state.sessionSeconds = view.seconds; changed = true; }
        if (fabsf(state.sessionAvgMm - view.avgMm) >= 0.5f) { state.sessionAvgMm = view.avgMm; changed = true; }
        if (fabsf(state.sessionDeepSeconds - view.deepSeconds) >= 0.2f) { state.sessionDeepSeconds = view.deepSeconds; changed = true; }
        if (state.sessionHolds != view.holds) { state.sessionHolds = view.holds; changed = true; }
        if (state.playMode != cfg().play_mode) { state.playMode = cfg().play_mode; changed = true; }
        /* The menu's own view: whether it is up, and whether a set is running that makes it
         * refuse. Both are published so the glass can be read from the web interface. */
        if (state.menuOpen != menuOpen) { state.menuOpen = menuOpen; changed = true; }
        const bool menuLocked = !trainer::menuUsable(sessionActive);
        if (state.menuLocked != menuLocked) { state.menuLocked = menuLocked; changed = true; }
        if (state.repTarget != cfg().reps_target) { state.repTarget = cfg().reps_target; changed = true; }
        if (state.repCount != view.repCount) { state.repCount = view.repCount; changed = true; }
        if (state.repArmed != view.repArmed) { state.repArmed = view.repArmed; changed = true; }
        if (state.repBreakS != view.breakS) { state.repBreakS = view.breakS; changed = true; }
        if (fabsf(state.lastSessionPeakMm - summary.peakMm) >= 0.5f) { state.lastSessionPeakMm = summary.peakMm; changed = true; }
        if (fabsf(state.lastSessionAvgMm - summary.averageMm()) >= 0.5f) { state.lastSessionAvgMm = summary.averageMm(); changed = true; }
        if (fabsf(state.lastSessionSeconds - summary.elapsedSeconds) >= 0.2f) { state.lastSessionSeconds = summary.elapsedSeconds; changed = true; }
        if (state.lastSessionHolds != summary.holds) { state.lastSessionHolds = summary.holds; changed = true; }
        if (state.lastSessionAt != lastSessionAtEpoch) { state.lastSessionAt = lastSessionAtEpoch; changed = true; }

        /* board */
        if (state.displayPresent != display.present()) { state.displayPresent = display.present(); changed = true; }
        if (state.displayFrames != display.frames()) { state.displayFrames = display.frames(); changed = true; }
        if (state.displayBrightness != display.brightness()) { state.displayBrightness = display.brightness(); changed = true; }
        if (state.touchPresent != touch.present()) { state.touchPresent = touch.present(); changed = true; }
        if (state.touchPresses != touch.presses()) { state.touchPresses = touch.presses(); changed = true; }

        /* The raw register diagnostics are gone now that the controller is proven to
         * work: four hex strings in every state push is work on the event path for
         * nothing in normal use. What stays is what a fault needs - the chip id,
         * whether it answers, and the two counters that separate a dead interrupt
         * line from a controller that answers but reports no point. */
        state.touchChipId = touch.chipId();
        state.touchIrq = touch.irqLevel();
        state.touchAutoSleep = touch.autoSleepDisabled();
        state.touchX = touch.x();
        state.touchY = touch.y();
        state.touchReads = touch.reads();
        state.touchReadFailures = touch.readFailures();
        state.touchIrqPulses = touch.irqPulses();
        state.touchFrames = touch.touchFrames();
        if (state.sensorSuspended != sensor.suspended()) { state.sensorSuspended = sensor.suspended(); changed = true; }
        if (state.calStep != (uint8_t)calibration.step()) { state.calStep = (uint8_t)calibration.step(); changed = true; }
        if (fabsf(state.calRangeMm - calibration.rangeMm()) >= 0.5f) { state.calRangeMm = calibration.rangeMm(); changed = true; }
        if (fabsf(state.calZeroMm - calibration.zeroMm()) >= 0.5f) { state.calZeroMm = calibration.zeroMm(); changed = true; }
        if (fabsf(state.calFullMm - calibration.fullMm()) >= 0.5f) { state.calFullMm = calibration.fullMm(); changed = true; }
        if (state.calStable != calibration.stable()) { state.calStable = calibration.stable(); changed = true; }
        if (fabsf(state.batteryV - battery) >= 0.05f) { state.batteryV = battery; changed = true; }
        if (!state.batteryKnown) { state.batteryKnown = true; changed = true; }

        /* settings mirror */
        if (state.units != cfg().units) { state.units = cfg().units; changed = true; }
        if (fabsf(state.referenceMm - cfg().reference_mm) >= 0.5f) { state.referenceMm = cfg().reference_mm; changed = true; }
        if (state.autoAdvance != cfg().auto_advance) { state.autoAdvance = cfg().auto_advance; changed = true; }
        if (strcmp(state.notice, notice) != 0) { snprintf(state.notice, sizeof(state.notice), "%s", notice); changed = true; }

        return changed ? StateUpdateResult::CHANGED : StateUpdateResult::UNCHANGED; },
                               TRAINER_DEVICE_ORIGIN);
}

/* ------------------------------------------------------------------- menu ---- */

/* Anything the finger can change lands here while a set runs: the menu rows, the chip that
 * opens them, and the long press that zeros the depth scale. All of it decides what the set
 * counts, so all of it is fixed for the length of a set - changing the goal or the zero under
 * a running play makes the numbers meaningless, and the zero silently moves every reading. */
static void refuseWhilePlaying(const char *what)
{
    snprintf(menuNotice, sizeof(menuNotice), "PLAYING - %s LOCKED", what);
    menuNoticeMs = millis();
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "%s locked while a play is running", what);
    setNotice(buffer);
    Serial.printf("[menu] refused: a session is running (%s)\n", what);
}

static void closeMenu()
{
    /* Nothing to repaint by hand: the display draws the menu only while the snapshot says
     * it is open, and it repaints the whole frame when that flag goes away. */
    menuOpen = false;
}

/* What the menu chip does, for a finger and for a client that drives it: leave the calibration
 * guide if it is up, otherwise toggle the menu. One function, so the two cannot drift. */
static void pressMenuChip()
{
    if (calibration.active())
    {
        cancelCalibration();
        return;
    }
    if (menuOpen)
    {
        closeMenu();
        setNotice("menu closed");
    }
    else
    {
        openMenu();
    }
}

static void openMenu()
{
    if (!trainer::menuUsable(trainerSession.active()))
    {
        refuseWhilePlaying("MENU");
        return;
    }
    if (menuOpen)
    {
        return;
    }
    menuOpen = true;
    setNotice("menu open");
    Serial.println("[menu] open");
}

static void applyMenuPress(int row, float dx)
{
    if (!trainer::menuUsable(trainerSession.active()))
    {
        refuseWhilePlaying("MENU");
        return;
    }

    switch (row)
    {
    case trainer::kMenuRowMode:
    {
        const int mode = trainer::nextPlayMode((int)cfg().play_mode);
        trainerSettingsService.update([mode](TrainerSettings &value)
                                      {
            value.play_mode = (uint8_t)mode;
            return StateUpdateResult::CHANGED; },
                                      TRAINER_PANEL_ORIGIN);
        char buffer[48];
        snprintf(buffer, sizeof(buffer), "play: %s", trainer::playModeName(mode));
        setNotice(buffer);
        Serial.printf("[menu] %s\n", buffer);
        break;
    }
    case trainer::kMenuRowLevel:
    {
        /* The left third of the row steps back, the rest steps forward, so a level can be
         * reached from either side without walking the whole way round. */
        const int next = trainer::menuLevelStep(trainerSession.goalLevel(), levelCount(), trainer::menuStepDirection(dx));
        /* A distinct origin: the panel is a local controller, and the command handler
         * ignores the origin the device publishes its own telemetry under. */
        trainerStateService.update([next](TrainerState &state)
                                   {
            state.goalLevel = next;
            return StateUpdateResult::CHANGED; },
                                   TRAINER_PANEL_ORIGIN);
        char buffer[48];
        if (next == 0)
        {
            snprintf(buffer, sizeof(buffer), "level: free play");
        }
        else
        {
            snprintf(buffer, sizeof(buffer), "level %d of %d", next, levelCount());
        }
        setNotice(buffer);
        Serial.printf("[menu] %s\n", buffer);
        break;
    }
    case trainer::kMenuRowCalibrate:
        /* Two points, and the guide takes the panel from here. */
        startCalibration();
        break;

    case trainer::kMenuRowClose:
        closeMenu();
        setNotice("menu closed");
        Serial.println("[menu] closed");
        break;
    default:
        break;
    }
}

/* --------------------------------------------------------------- calibration ---- */

/* The guide, as Basti asked for it: "put the head at 0, press touch; then put the head to full,
 * press touch". Those two readings are the whole depth scale - the first is the distance that
 * reads 0, the difference between them is the travel that reaches full scale - so the two
 * numbers the trainer uses come out of the two positions rather than out of a slider.
 *
 * The state machine lives in TrainerCalibration.h; this keeps the sensor, notices and
 * settings write around it. */

static void calibrationSample()
{
    calibration.sample(sensor.rangeMm());
}

static void startCalibration()
{
    sensor.resume(); /* the whole point is to read the sensor at each end */
    calibration.start(sensor.rangeMm());
    closeMenu(); /* the guide takes the panel */
    setNotice("calibration: put the head at the 0 position");
    Serial.println("[cal] step 1: capture the 0 position");
}

static void cancelCalibration()
{
    if (!calibration.cancel())
    {
        return;
    }
    setNotice("calibration cancelled");
    Serial.println("[cal] cancelled");
}

static void captureCalibrationPoint()
{
    const trainer::CalibrationOutcome outcome = calibration.capture();
    switch (outcome.kind)
    {
    case trainer::CalibrationOutcomeKind::Idle:
        return;

    case trainer::CalibrationOutcomeKind::NotStable:
        snprintf(menuNotice, sizeof(menuNotice), "HOLD STILL");
        menuNoticeMs = millis();
        setNotice("wait for the reading to stop moving");
        return;

    case trainer::CalibrationOutcomeKind::ZeroCaptured:
        setNotice("calibration: put the head at the full position");
        Serial.printf("[cal] 0 position captured at %d mm\n", (int)lroundf(outcome.zeroMm));
        return;

    case trainer::CalibrationOutcomeKind::TravelRefused:
    {
        char buffer[72];
        snprintf(buffer, sizeof(buffer), "refused: travel %d mm, capture the 0 point again",
                 (int)lroundf(outcome.travelMm));
        setNotice(buffer);
        snprintf(menuNotice, sizeof(menuNotice), "TRAVEL %d mm - RETRY", (int)lroundf(outcome.travelMm));
        menuNoticeMs = millis();
        Serial.printf("[cal] %s\n", buffer);
        return;
    }

    case trainer::CalibrationOutcomeKind::Calibrated:
    {
        /* Write it. The reference IS the captured 0 distance now, the travel is the scale, and the
         * old trim is meaningless against a new reference, so it goes to zero. */
        const float zero = outcome.zeroMm;
        const float travel = outcome.travelMm;
        trainerSettingsService.update([zero, travel](TrainerSettings &value)
                                      {
            value.reference_mm = zero;
            value.max_depth_mm = travel;
            value.calibration_mm = 0.0f;
            return StateUpdateResult::CHANGED; },
                                      TRAINER_PANEL_ORIGIN);

        char buffer[80];
        snprintf(buffer, sizeof(buffer), "calibrated: 0 at %d mm, full at %d mm, travel %d mm",
                 (int)lroundf(outcome.zeroMm), (int)lroundf(outcome.fullMm), (int)lroundf(travel));
        setNotice(buffer);
        Serial.printf("[cal] %s\n", buffer);
        esp32sveltekit.getNotificationService()->pushNotification(buffer, PUSHSUCCESS);
        return;
    }

    case trainer::CalibrationOutcomeKind::Finished:
        Serial.println("[cal] cancelled");
        setNotice("calibration finished");
        return;
    }
}

/* ------------------------------------------------------------------ touch ---- */

static void handleTouch()
{
    const TrainerTouch::Event event = touch.takeEvent();
    if (event == TrainerTouch::Event::none)
    {
        return;
    }

    lastActivityMs = millis();

    /* Any touch wakes the sensor: the panel is being used, so the depth readout should be live
     * again rather than showing --. */
    sensor.resume();

    const float dx = (float)touch.x() - (float)TRAINER_PANEL_CENTRE_X;
    const float dy = (float)touch.y() - (float)TRAINER_PANEL_CENTRE_Y;

    /* The chip answers over its whole target, whatever the press's length. A finger that rests
     * on a button a moment too long used to fall through to the long press, which solves the
     * depth zero - a hidden way to move the whole scale while aiming at a menu. */
    if (trainer::menuButtonHit(dx, dy))
    {
        pressMenuChip();
        return;
    }

    /* The calibration guide: a tap anywhere captures the reading on the glass, and a long press
     * gives up. Both are what the guide's own text says. */
    if (calibration.active())
    {
        if (event == TrainerTouch::Event::longPress)
        {
            cancelCalibration();
            return;
        }
        captureCalibrationPoint();
        return;
    }

    if (event == TrainerTouch::Event::longPress)
    {
        if (!trainer::menuUsable(trainerSession.active()))
        {
            refuseWhilePlaying("ZERO");
            return;
        }
        zeroReference();
        return;
    }

    if (menuOpen)
    {
        const int row = trainer::menuRowAt(dy);
        if (row >= 0)
        {
            applyMenuPress(row, dx);
        }
        return; /* a tap that misses every row leaves the menu up */
    }

    /* A tap starts a session, and a tap during a session ends it. */
    if (trainerSession.active())
    {
        stopSession();
    }
    else
    {
        startSession();
    }
}

/* -------------------------------------------------------------- commands ---- */

/* Runs on the trainer task. Every command that touches the session, the menu, the
 * calibration guide or the sensor lands here, in the order the queue received it. */
static void runTrainerCommand(const trainer::Action &action)
{
    switch (action.kind)
    {
    case trainer::ActionKind::StartSession:
        startSessionNow();
        break;

    case trainer::ActionKind::StopSession:
        stopSessionNow();
        break;

    case trainer::ActionKind::ZeroReference:
        zeroReference();
        break;

    case trainer::ActionKind::ResetPeak:
    {
        trainer::Command reset;
        reset.kind = trainer::CommandKind::ResetPeak;
        reset.nowMs = millis();
        trainerSession.apply(reset, buildTrainingConfig());
        break;
    }

    case trainer::ActionKind::SetGoal:
        if (action.value != trainerSession.goalLevel())
        {
            trainer::Command goal;
            goal.kind = trainer::CommandKind::SetGoal;
            goal.value = action.value;
            goal.nowMs = millis();
            trainerSession.apply(goal, buildTrainingConfig());
        }
        break;

    case trainer::ActionKind::SetMenu:
    {
        /* The panel sets this flag itself; a client may set it too, which is
         * how the menu is exercised without a finger on the glass. Both go through the same
         * open, which refuses while a session runs. */
        const bool wanted = action.value != 0;
        if (wanted != menuOpen)
        {
            if (wanted)
            {
                openMenu();
            }
            else
            {
                closeMenu();
            }
            const bool nowOpen = menuOpen;
            trainerStateService.update([nowOpen](TrainerState &state)
                                       {
                state.menuOpen = nowOpen;
                return StateUpdateResult::CHANGED; },
                                       TRAINER_DEVICE_ORIGIN);
        }
        break;
    }

    case trainer::ActionKind::MenuPress:
        if (action.value < 0)
        {
            break;
        }
        if (action.value == trainer::kMenuPressCapture)
        {
            captureCalibrationPoint();
        }
        else if (action.value == trainer::kMenuPressChip)
        {
            pressMenuChip();
        }
        else if (menuOpen && action.value < trainer::kMenuRowCount)
        {
            applyMenuPress(action.value, 0.0f);
        }
        break;
    }
}

/* ---------------------------------------------------------------- tasks ---- */

void trainerTask(void *pvParameters)
{
    (void)pvParameters;

    const TickType_t period = pdMS_TO_TICKS(1000 / TRAINER_SENSOR_TASK_HZ);
    TickType_t lastWake = xTaskGetTickCount();

    uint32_t lastSampleUs = micros();
    uint32_t lastLoopMs = millis();
    uint32_t tick = 0;

    for (;;)
    {
        const uint32_t nowUs = micros();
        float dt = (float)(nowUs - lastSampleUs) / 1000000.0f;
        if (dt > TRAINER_MAX_STEP_SECONDS)
        {
            dt = TRAINER_MAX_STEP_SECONDS;
        }
        lastSampleUs = nowUs;

        /* A blocked host is not a broken sensor: a WiFi scan or a panel repaint can
         * hold this task for seconds, and the sensor must not conclude from that
         * silence that continuous mode does not work. */
        const uint32_t loopGapMs = millis() - lastLoopMs;
        lastLoopMs = millis();
        if (loopGapMs > 500)
        {
            sensor.accountHostGap(loopGapMs);
        }

        /* The radio: the PHY settings need a started WiFi driver, and the framework
         * switches the radio off while it starts, so this retries until they take
         * effect. The flag is re-armed by every station start and disconnect. */
        if (!radioSettingsApplied && (millis() - lastRadioAttemptMs) >= 1000)
        {
            lastRadioAttemptMs = millis();
            if (WiFi.status() != WL_CONNECTED && applyRadioSettings())
            {
                radioSettingsApplied = true;
            }
        }
        /* A last resort for a network this station cannot join with the channel and
         * access point the framework pinned from its scan. */
        tryPlainJoin();
        /* One report a few seconds after boot, but never while the framework is still
         * trying to join: a scan takes the radio away from the join attempt, and at a
         * weak signal that is the difference between joining and not. A connected
         * device reports at once; a disconnected one waits for the grace period, so
         * the framework gets an uninterrupted run of attempts first. */
        if (!radioReportDone && millis() > TRAINER_WIFI_REPORT_MS &&
            (WiFi.status() == WL_CONNECTED || millis() > TRAINER_WIFI_REPORT_MS + TRAINER_WIFI_REPORT_GRACE_MS))
        {
            logRadioStatus();
            printStatusLine();
        }
        if ((millis() - lastStatusMs) >= TRAINER_STATUS_INTERVAL_MS)
        {
            lastStatusMs = millis();
            printStatusLine();
        }

        /* Commands from the network task, touch and console, carried out here where
         * the session, the menu and the sensor are owned. A command forces a state
         * push below so the UI sees the result without waiting for the interval. */
        bool commandsRan = false;
        trainer::Action queued;
        while (commandInbox.take(queued))
        {
            runTrainerCommand(queued);
            commandsRan = true;
        }

        /* The sensor sleeps while nothing runs: no samples, no I2C traffic, and the panel shows
         * -- instead of a number nobody is measuring. A touch or a session wakes it. The guide
         * needs it awake for as long as it runs. */
        if (calibration.active())
        {
            calibrationSample();
        }
        else if (!trainerSession.active() && !menuOpen && !sensor.suspended() &&
                 (millis() - lastActivityMs) > TRAINER_SENSOR_IDLE_MS)
        {
            sensor.suspend();
        }

        /* The sensor and the touch controller share one bus, so both are polled
         * from this task and from nowhere else. */
        const bool injected = g_consoleDepthOn;
        const bool newSample = sensor.poll() || injected;
        if ((tick % TRAINER_TOUCH_EVERY_N) == 0)
        {
            touch.poll();
        }
        tick++;

        /* One sample for the session, whether the sensor produced one or not.
         * The session counts time and ends the run by itself; this task only
         * turns its events into notices, panel effects and party pushes. */
        bool validSample = false;
        const uint32_t sampleNowMs = millis();

        if (newSample)
        {
            if (injected || (trainer::rangeIsUsable(sensor.rangeMm()) && sensor.status() == 0))
            {
                lastValidSampleMs = sampleNowMs;
                /* A bench depth from the serial console takes the sensor's place here, feeding the
                 * same two variables a real sample feeds, so nothing downstream can tell. */
                depthRawMm = injected ? g_consoleDepthMm
                                      : trainer::depthFromRange(sensor.rangeMm(), cfg().calibration_mm,
                                                                cfg().reference_mm, cfg().max_depth_mm);
                depthMm = depthFilter.push(depthRawMm, dt, cfg().filter_tau_s);
                validSample = true;

                if (fabsf(depthMm - depthRawMm) > DEPTH_PUSH_THRESHOLD_MM || depthMm > 5.0f)
                {
                    lastActivityMs = sampleNowMs;
                }
            }
            else
            {
                /* An unusable sample is not a distance: the raw value is marked as
                 * absent instead of being reported as 0 mm, which would look like a
                 * real reading. */
                depthRawMm = -1.0f;
            }
        }

        trainer::Sample sample;
        sample.depthMm = depthMm;
        sample.dtSeconds = dt;
        sample.nowMs = sampleNowMs;
        sample.valid = validSample;

        trainer::SessionEvent events[trainer::kSessionEventsPerTick];
        const int eventCount = trainerSession.tick(sample, buildTrainingConfig(), events);
        handleSessionEvents(events, eventCount);

        if (newSample)
        {
            const trainer::SessionView &view = trainerSession.view();
            if (validSample)
            {
                partyTicks(view.inZone);
            }

            /* The serial console, polled here because this task already holds the live values and
             * runs often enough to keep up with somebody typing. Costs a look at the port per pass
             * when nothing arrives. */
            TrainerConsoleState consoleState;
            consoleState.levelName = trainer::levelName(view.goalLevel);
            consoleState.depthMm = depthMm;
            consoleState.peakMm = view.peakMm;
            consoleState.sessionActive = view.active;
            consoleState.reps = view.repCount;
            consoleState.repTarget = view.repTarget;
            consoleState.repArmed = view.repArmed;
            consoleState.breakS = view.breakS;
            trainerConsole(display, consoleState);

            /* Bench controls from the console, on the same paths the web UI uses. */
            if (g_consoleGoalLevel >= 0)
            {
                const int level = g_consoleGoalLevel;
                g_consoleGoalLevel = -1;
                trainerStateService.update([level](TrainerState &state)
                                           {
                    state.goalLevel = level;
                    return StateUpdateResult::CHANGED; },
                                           TRAINER_PANEL_ORIGIN);
            }
            if (g_consolePlayMode >= 0)
            {
                const int mode = g_consolePlayMode;
                g_consolePlayMode = -1;
                trainerSettingsService.update([mode](TrainerSettings &value)
                                              {
                    value.play_mode = (uint8_t)mode;
                    return StateUpdateResult::CHANGED; },
                                              TRAINER_PANEL_ORIGIN);
            }
        }

        /* A depth is a measurement, not a state. After a moment without a usable
         * sample the readout falls back to 0, so the ring shows what the sensor
         * really knows instead of freezing on a number from a minute ago. */
        if (lastValidSampleMs != 0 && (millis() - lastValidSampleMs) > TRAINER_DEPTH_HOLD_MS)
        {
            /* Not while a bench depth is injected: that one never goes stale, and wiping it would
             * make the injected value flicker to zero between passes. */
            if (!g_consoleDepthOn)
            {
                lastValidSampleMs = 0;
                depthMm = 0.0f;
                depthRawMm = -1.0f;
                depthFilter.reset();
            }
        }

        handleTouch();

        /* A menu press asked for over the serial console: the console only raises the flag, and
         * the press happens here, in the task that owns the state. */
        if (g_consoleMenuPress)
        {
            g_consoleMenuPress = false;
            pressMenuChip();
        }

        /* A session asked for over the serial console. The console raises the flag and the task
         * does the work, so a bench run takes the same path a finger on the panel would. */
        if (g_consoleSessionToggle)
        {
            g_consoleSessionToggle = false;
            if (trainerSession.active())
            {
                stopSession();
            }
            else
            {
                startSession();
            }
        }

        const uint32_t publishNowMs = millis();
        if (commandsRan || (publishNowMs - lastSnapshotMs) >= SNAPSHOT_INTERVAL_MS)
        {
            lastSnapshotMs = publishNowMs;
            buildSnapshot();
        }
        if (commandsRan || (publishNowMs - lastStatePushMs) >= STATE_PUSH_INTERVAL_MS)
        {
            lastStatePushMs = publishNowMs;
            publishState();
        }

        vTaskDelayUntil(&lastWake, period);
    }
}

void displayTask(void *pvParameters)
{
    (void)pvParameters;

    const TickType_t period = pdMS_TO_TICKS(1000 / TRAINER_DISPLAY_TASK_HZ);
    TickType_t lastWake = xTaskGetTickCount();
    bool dimmed = false;

    for (;;)
    {
        TrainerScreen screen;
        portENTER_CRITICAL(&snapshotMux);
        screen = screenSnapshot;
        portEXIT_CRITICAL(&snapshotMux);

        if (!display.present())
        {
            vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(1000));
            continue;
        }

        /* The screen dims when nothing happens, and it refuses to dim while a
         * session runs: the readout is the point of the device then. */
        const uint32_t idleMs = millis() - lastActivityMs;
        const bool shouldDim = cfg().display_timeout_s > 0 &&
                               idleMs > (uint32_t)cfg().display_timeout_s * 1000u &&
                               !screen.sessionActive;
        if (shouldDim != dimmed)
        {
            dimmed = shouldDim;
            display.setBrightness(shouldDim ? cfg().dim_brightness : cfg().display_brightness);
        }

        display.render(screen);

        vTaskDelayUntil(&lastWake, period);
    }
}

/* ------------------------------------------------------------------ setup ---- */

void setup()
{
    Serial.begin(SERIAL_BAUD_RATE);
    delay(200);

    /* A touch controller that has gone to sleep does not answer, and that NACK is
     * expected traffic, not a fault. The core prints five lines for each one, which
     * would hide everything else on this port; this firmware reports the same
     * facts itself in [i2c], [touch] and [status] lines. */
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    esp_log_level_set("Wire", ESP_LOG_NONE);
    esp_log_level_set("esp32-hal-i2c-ng", ESP_LOG_NONE);

    /* The power latch first: without it the board runs from USB while the panel, the
     * touch controller and every I2C part stay unpowered. The vendor demo's first act
     * in setup() is the same line. */
    pinMode(TRAINER_POWER_LATCH, OUTPUT);
    digitalWrite(TRAINER_POWER_LATCH, HIGH);
    pinMode(TRAINER_POWER_KEY, INPUT_PULLUP);
    delay(50);

    /* One bus carries the sensor, the touch controller and the IMU. */
    Wire.begin(TRAINER_I2C_SDA, TRAINER_I2C_SCL, TRAINER_I2C_SPEED);
    i2cBusScan();

    display.begin();

    Wire.setClock(TRAINER_I2C_SPEED);
    sensor.begin(Wire);

    /* The touch controller is on the same bus now, and its reset is a GPIO the driver
     * pulses before it probes. */
    touch.begin(Wire);

    /* The 433 MHz output owns one header pin. It starts before the settings are loaded,
     * so it is enabled and configured by the first refreshSettings(). */
    trainerShock.begin(TRAINER_SHOCK_TX_PIN);

    Serial.printf("[trainer] display %s, sensor %s (id 0x%04X) %s, touch %s\n",
                  display.present() ? "ok" : "MISSING",
                  sensor.present() ? sensor.modelName() : "MISSING", (unsigned)sensor.modelId(),
                  sensor.present() ? sensor.modeName() : "-",
                  touch.present() ? "ok" : "MISSING");

    /* --- network, web server, settings --- */
    /* One clean look at the band while nothing of this device is transmitting. */
    bootRadioScan();

    esp32sveltekit.setMDNSAppName("DTT Trainer");
    if (!LittleFS.begin(false))
    {
        const esp_partition_t *partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                                   ESP_PARTITION_SUBTYPE_DATA_SPIFFS,
                                                                   "spiffs");
        bool blank = partition != nullptr;
        uint8_t block[256];
        for (size_t offset = 0; blank && offset < partition->size; offset += sizeof block)
        {
            const size_t remaining = static_cast<size_t>(partition->size) - offset;
            const size_t count = remaining < sizeof block ? remaining : sizeof block;
            blank = esp_partition_read(partition, offset, block, count) == ESP_OK &&
                    isErasedFlash(block, count);
        }
        if (!blank || !LittleFS.begin(true))
        {
            Serial.println("[fs] LittleFS mount failed; settings preserved, services stopped");
            return;
        }
    }

    esp32sveltekit.begin();

    /* Needs WiFi up for infra mode. Reads stored config; does nothing when no party is on. */
    partyService.begin(APP_VERSION);


    /* The radio settings need a started station interface, and the framework
     * switches the radio off and on while it starts, so they are not applied here
     * but from the retry loop in trainerTask(). Only a fresh driver session needs
     * them again: re-applying them on every reconnect disturbed a running scan and
     * made the framework report "WiFi scan failed". */
    WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info)
                 {
        (void)event;
        (void)info;
        radioSettingsApplied = false; },
                 ARDUINO_EVENT_WIFI_STA_START);
    WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info)
                 {
        (void)event;
        (void)info;
        radioSettingsApplied = false; },
                 ARDUINO_EVENT_WIFI_AP_START);
    WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info)
                 {
        (void)event;
        (void)info;
        const uint8_t reason = info.wifi_sta_disconnected.reason;
        if (joinFailures < 255)
        {
            joinFailures++;
        }
        Serial.printf("[wifi] join attempt %u failed, reason %u%s\n",
                      (unsigned)joinFailures, (unsigned)reason, joinReasonHint(reason)); },
                 ARDUINO_EVENT_WIFI_STA_DISCONNECTED);

    trainerSettingsService.begin();
    trainerStateService.begin();

    /* ------------------------------------------------------------------ /rest/frame -------
     * A crop of the panel's own pixels as raw RGB565, row major, little endian, with the geometry
     * in headers. It exists so that drawing questions can be settled by looking at the panel
     * instead of by reasoning about a scanline fill: a one pixel seam in an arc is invisible in
     * the source and obvious in a crop.
     *
     * The coordinates come out of the query string by hand, because the handler must not depend on
     * a parameter API that may differ between framework versions. The buffer is copied, not
     * borrowed: the panel is scanning it out while this runs. */
    esp32sveltekit.getServer()->on("/rest/frame", HTTP_GET, esp32sveltekit.getSecurityManager()->wrapRequest([](PsychicRequest *request)
                                   {
        const String url = request->query();
        CropRequest cropRequest;
        cropRequest.x = queryInt(url, "x", 0);
        cropRequest.y = queryInt(url, "y", 0);
        cropRequest.w = queryInt(url, "w", 64);
        cropRequest.h = queryInt(url, "h", 64);
        cropRequest.maxSide = 240;
        const PanelCrop crop = display.crop(cropRequest);
        if (crop.pixels == nullptr)
        {
            return request->reply(crop.status, "text/plain", crop.error != nullptr ? crop.error : "crop failed");
        }

        PsychicResponse response(request);
        response.setCode(200);
        response.setContentType("application/octet-stream");
        response.addHeader("X-Frame-W", String(crop.width).c_str());
        response.addHeader("X-Frame-H", String(crop.height).c_str());
        response.addHeader("X-Frame-X", String(crop.x).c_str());
        response.addHeader("X-Frame-Y", String(crop.y).c_str());
        response.setContent(crop.pixels, (size_t)crop.width * (size_t)crop.height * 2u);
        const esp_err_t sent = response.send();
        free(crop.pixels);
        return sent; }, AuthenticationPredicates::IS_ADMIN));

    esp32sveltekit.getServer()->on("/rest/party", HTTP_GET,
        esp32sveltekit.getSecurityManager()->wrapRequest([](PsychicRequest *request)
        {
            String body = partyService.statusJson();
            return request->reply(200, "application/json", body.c_str());
        }, AuthenticationPredicates::IS_ADMIN));

    esp32sveltekit.getServer()->on("/rest/party/peers", HTTP_GET,
        esp32sveltekit.getSecurityManager()->wrapRequest([](PsychicRequest *request)
        {
            String body = partyService.peersJson();
            return request->reply(200, "application/json", body.c_str());
        }, AuthenticationPredicates::IS_ADMIN));

    /* Storing a config restarts the device: the radio mode changes, and there is no safe way
       to swap WiFi mode under a live socket. The reply is sent first. */
    esp32sveltekit.getServer()->on(
        "/rest/party/config", HTTP_POST,
        esp32sveltekit.getSecurityManager()->wrapRequest(
            [](PsychicRequest *request)
            {
                const String body = request->body();
                const char *error = nullptr;
                if (!partyService.patchConfig(body.c_str(), &error))
                    return request->reply(400, "text/plain", error != nullptr ? error : "rejected");

                const esp_err_t sent = request->reply(200, "application/json", "{\"restart\":true}");
                RestartService::restartNow();
                return sent;
            },
            AuthenticationPredicates::IS_ADMIN));

    /* Event history. A consumer polls ?since=<last> and gets only what came after it: no
       stream to hold open, and a phone that sleeps loses nothing. */
    esp32sveltekit.getServer()->on("/rest/party/events", HTTP_GET,
        esp32sveltekit.getSecurityManager()->wrapRequest([](PsychicRequest *request)
        {
            const String url = request->query();
            const uint32_t since = (uint32_t)queryInt(url, "since", 0);
            String body = partyService.eventsJson(since);
            return request->reply(200, "application/json", body.c_str());
        }, AuthenticationPredicates::IS_ADMIN));

    /* A consumer, a phone or another device hands in an event. It enters the same pipeline
       as a local trigger, so it reaches the peers and the history like a native event. */
    esp32sveltekit.getServer()->on("/rest/party/event", HTTP_POST,
        esp32sveltekit.getSecurityManager()->wrapRequest([](PsychicRequest *request)
        {
            const String body = request->body();
            if (!partyService.inject(body.c_str()))
                return request->reply(400, "text/plain", "need kind and name");
            return request->reply(202, "application/json", "{\"queued\":true}");
        }, AuthenticationPredicates::IS_ADMIN));

    /* ------------------------------------------------------------ /rest/shock -------
     * The 433 MHz output. A game mode calls trainerShock.fire() directly; this is the same
     * door over HTTP, so a script, a phone or the party layer can drive it without a
     * firmware change. The model, the receiver id and the caps live in the settings, so
     * they are not part of a fire request. */
    esp32sveltekit.getServer()->on("/rest/shock", HTTP_GET,
        esp32sveltekit.getSecurityManager()->wrapRequest([](PsychicRequest *request)
        {
            String body = trainerShock.statusJson();
            return request->reply(200, "application/json", body.c_str());
        }, AuthenticationPredicates::IS_ADMIN));

    esp32sveltekit.getServer()->on("/rest/shock/fire", HTTP_POST,
        esp32sveltekit.getSecurityManager()->wrapRequest([](PsychicRequest *request)
        {
            JsonDocument doc;
            if (deserializeJson(doc, request->body()) != DeserializationError::Ok)
            {
                return request->reply(400, "text/plain", "bad json");
            }

            shock::Cmd cmd = shock::Cmd::Shock;
            if (!shock::cmdFromName(doc["type"] | "shock", cmd))
            {
                return request->reply(400, "text/plain", "type is shock, vibrate, sound or stop");
            }

            int intensity = doc["intensity"] | 0;
            intensity = constrain(intensity, 0, 100);
            int durationMs = doc["duration_ms"] | 300;
            durationMs = constrain(durationMs, 0, (int)shock::kHardMaxDurationMs);

            String why;
            const int status = trainerShock.fire(cmd, (uint8_t)intensity, (uint16_t)durationMs, why);
            if (status != 0)
            {
                JsonDocument error;
                error["error"] = why;
                error["status"] = status;
                String body;
                serializeJson(error, body);
                return request->reply(status, "application/json", body.c_str());
            }
            return request->reply(200, "application/json", "{\"queued\":true}");
        }, AuthenticationPredicates::IS_ADMIN));

    esp32sveltekit.getServer()->on("/rest/shock/stop", HTTP_POST,
        esp32sveltekit.getSecurityManager()->wrapRequest([](PsychicRequest *request)
        {
            trainerSettingsService.update([](TrainerSettings &settings)
            {
                if (!settings.shock_enabled) return StateUpdateResult::UNCHANGED;
                settings.shock_enabled = false;
                return StateUpdateResult::CHANGED;
            }, "shock-stop");
            trainerShock.stopAll();
            if (!trainerSettingsService.persist())
                return request->reply(503, "text/plain", "stop requested, but disabled setting was not saved");
            return request->reply(200, "application/json", "{\"stop_requested\":true}");
        }, AuthenticationPredicates::IS_ADMIN));

    /* The cached copy must exist before the tasks start. */
    refreshSettings(true);
    applyColours();

    /* A settings change takes effect at once: brightness, filter and hold target
     * need no restart, and a unit change needs a full repaint. */
    trainerSettingsService.addUpdateHandler([&](const String &originId)
                                            { refreshSettings(false); applyColours(); },
                                            false);

    /* Command applier: runs on every state change a client caused. */
    trainerStateService.addUpdateHandler([&](const String &originId)
                                         { applyTrainerStateToSession(originId); },
                                         false);

    lastValidSampleMs = millis();
    lastActivityMs = millis();

    xTaskCreatePinnedToCore(trainerTask, "trainer", 8192, NULL, 3, &trainerTaskHandle, 1);
    xTaskCreatePinnedToCore(displayTask, "display", 4096, NULL, 2, &displayTaskHandle, 1);

    Serial.printf("DTT-Trainer %s on %s ready\n", APP_VERSION, BUILD_TARGET);
}

void loop()
{
    /* The framework runs its own network task and the trainer has its own tasks.
     * The Arduino loop task stays free. */
    vTaskDelay(1000 / portTICK_PERIOD_MS);
}
