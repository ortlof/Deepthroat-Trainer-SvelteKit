/*
 *   TrainerShock -- the 433 MHz shock output.
 *
 *   A raw OOK transmitter module (FS1000A or the like) on one header GPIO. The frame
 *   format is the receiver's, not ours: the builders in TrainerShockFrames.h are a port
 *   of the ones in OpenShock's firmware (github.com/OpenShock/Firmware,
 *   components/protocols), which write the pulse train for each remote family by hand.
 *
 *   Nothing fires unless it is enabled in the settings. Every request is clamped to the
 *   intensity cap and the duration cap from the settings, and a command is never allowed
 *   to run longer than kHardMaxDurationMs even when the caps are wrong.
 *
 *   The transmitter is fed the same way OpenShock feeds it: one RMT TX channel at 1 MHz,
 *   a copy encoder and a queue that a task drains. The RMT peripheral shifts the symbols
 *   out through the GPIO matrix, so any free pin works.
 */

#ifndef TrainerShock_h
#define TrainerShock_h

#include <Arduino.h>
#include <driver/rmt_tx.h>

#include "TrainerShockFrames.h"

namespace shock
{

    /* No single command runs longer than this, whatever a caller or a setting says. */
    constexpr uint16_t kHardMaxDurationMs = 5000;

    struct Config
    {
        bool enabled = false;            /* off until it is switched on by hand */
        Model model = Model::Petrainer;  /* the receiver family */
        uint16_t id = 1;                 /* receiver id, as paired */
        uint8_t channel = 0;             /* CaiXianlin and T330 only */
        uint8_t max_intensity = 30;      /* percent cap, 0..100 */
        uint16_t max_duration_ms = 2000; /* cap on one command */
        uint16_t min_gap_ms = 500;       /* quiet time between two accepted commands */
    };

    class TrainerShock
    {
    public:
        void begin(int pin);
        void applyConfig(const Config &cfg);

        /* Queues a command. Returns 0 when it was accepted, or the HTTP status that says
         * why it was not, with the reason in `why`. It does not block on the radio: the
         * task sends it. */
        int fire(Cmd cmd, uint8_t intensity, uint16_t durationMs, String &why);

        /* Drops everything queued and lets the task send the terminator. */
        void stopAll();

        String statusJson();

    private:
        struct Command
        {
            Cmd cmd = Cmd::Stop;
            uint8_t intensity = 0;
            uint16_t durationMs = 0;
        };

        static void taskEntry(void *arg);
        void taskMain();
        bool transmit(const Symbol *symbols, size_t count);
        void sendTerminator(const Config &config);
        void noteReason(const char *why);

        Config _cfg;
        portMUX_TYPE _configLock = portMUX_INITIALIZER_UNLOCKED;
        bool _ready = false;
        bool _active = false;
        int _pin = -1;

        rmt_channel_handle_t _channel = nullptr;
        rmt_encoder_handle_t _encoder = nullptr;
        rmt_transmit_config_t _txConfig{};

        uint32_t _frames = 0;
        uint32_t _rejects = 0;
        uint32_t _lastAcceptMs = 0;
        char _lastReason[48] = "";

        QueueHandle_t _queue = nullptr;
        TaskHandle_t _task = nullptr;
    };

} // namespace shock

#endif /* TrainerShock_h */
