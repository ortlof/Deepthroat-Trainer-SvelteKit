# DTT-Trainer — start prompt for a new chat

Copy everything between the rules into the new chat.

---

Continue the **DTT-Trainer** project.

Repo `/root/dtt-trainer`, GitHub `ortlof/Deepthroat-Trainer-SvelteKit` (push with `/usr/local/bin/dtt-gh`,
which shares its token cache with `ossm-gh` and needs a fresh 6-digit code from Basti before a push).
Target: **Waveshare ESP32-S3-Touch-AMOLED-1.32** — 466x466 CO5300 over QSPI at 80 MHz, CST820 touch,
ES8311 codec, GPIO18 power latch, 8 MB flash, no expander, no card slot, no reset button.
The LilyGo T-RGB board is retired and frozen on branch `t-rgb-legacy` (tag `t-rgb-0.41.0`); the
LCD-1.85 board was a dead end (panel init never settled) and is gone from the tree.

**Load the skill first: `skill_view(name='t-rgb-round-display-firmware')`** (the T-RGB half of it is now
history). It carries the hard-won procedure — flashing, the serial console, the PSRAM canvas, the
"draw once" guard trap, the fx/palette coupling, the crop-verification recipe, and the traps below.

Running firmware is **0.58.1**, flashed over serial.

The run's ordering lives in `src/TrainerSession.h`; the browser and firmware share
one contract in `schema/trainer.json`, checked by `test/host/run.sh` and
`npm run check:contract`; commands from the network are queued to the trainer task.
CI runs host tests, the interface check and the firmware build on every PR and push.

**Temporary bring-up code still in the tree:** none as of 0.58.1. The `[x29]` register dump and the
`sensor` diagnostic print are removed; the status line carries the diagnostic numbers instead.

**The panel has no readable memory: the frame lives in PSRAM.** CO5300 GRAM cannot be read back, so
`TrainerDisplay` composes every frame into an `Arduino_Canvas` (466x466, 434 kB of PSRAM, allocated
with `GFX_SKIP_OUTPUT_BEGIN` so the panel is not initialised twice) and blits it once. `frameBuffer()`
returns that canvas, and `/rest/frame` copies out of it under the same semaphore `render()` holds
(`lockFrame()` / `unlockFrame()`); without the lock a crop lands between the `fillScreen` and the
redraw and comes back as a half-erased frame that looks like a clipped glyph.

**Flashing — Basti's standing rule: always over serial, and reset over serial. Never OTA.**

```
scp build/merged/DTT-Trainer_amoled-132_<version>_webflash.bin daoloth:/tmp/fw.bin
ssh daoloth '~/esptool-venv/bin/esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 \
  write_flash 0x0 /tmp/fw.bin'
```

The serial box is **daoloth** (`hastur@10.101.10.10`), port **`/dev/ttyACM0`** — check with
`ls /dev/ttyACM*`, it has been ACM1 on other cables. Builds run on **glaaki** with
`/usr/local/bin/esp-build.sh /root/dtt-trainer --env amoled-132 --keep`; the merged image lands at
`glaaki:/opt/projects/dtt-trainer/build/merged/`. A stale reader holding the port fails the flash
with "multiple access on port?".

**Debug instruments — a serial console inside the firmware, and its host ends.**

| command | what it does |
|---|---|
| `s` | one line of live state |
| `m` | press the menu chip |
| `n` | start/stop a session |
| `g <level>` / `g 0` | set the goal level, 0 = free play |
| `p <0\|1>` | set the play mode, 0 = hold, 1 = reps |
| `d <mm>` / `d off` | inject a bench depth, so the whole sample chain runs with nothing in front of the sensor |
| `f x y w h` | crop of the panel as base64 RGB565 |

```
scripts/serial-console.py schedule "2:d 12" --hold 300    # one open port, commands on a clock
scripts/serial-console.py --crop 140 150 200 125 > crop.b64
scripts/crop-decode.py crop.bin 200 125 crop.png 3        # PNG + colour census
```

`GET /rest/frame?x=&y=&w=&h=` is the same crop as raw RGB565 (240x240 max) and is faster than the
serial for a crop. REST needs a **bearer token**: `POST /rest/signIn` with `admin` and the admin
password, then `Authorization: Bearer <access_token>`; cookies alone answer `Unauthorized`.

**Hardware facts that are proven, not guessed**

- Panel: CO5300, QSPI CS 10 / PCLK 11 / D0-D3 12-15 / RST 8 / TE 9, `BK_LIGHT_PIN -1`, brightness
  through the panel. Touch: CST820 at 0x15, RST 7, INT 6, chip id **0xB7** on this board.
  The single bus is SDA 47 / SCL 48 and carries 0x15, 0x18 (ES8311) and 0x29.
- **The power latch on GPIO18 must go high first in `setup()`.** Without it the ESP32 runs from USB
  while the panel, the touch controller and every I2C part stay unpowered.
- **No reset button.** A reset is a power cycle; download mode is BOOT held while the cable is
  plugged back in. Never hand the operator a "tap RST" step.
- **The sensor is a VL53L4CD**, not a VL6180X: `0x010F` reads `0xEBAA`. Never probe `0x000` — on this
  part it is `SOFT_RESET` and returns the device-info block `01 29 02 10 ...`, which every
  VL6180X-style check reads as a bogus id. Range 1-1300 mm; past that the sample comes back with
  `range status 4`. Driver: `pololu/VL53L4CD` (it runs ST's ULD configuration, without which the part
  never ranges) wrapped by `src/TrainerSensor.cpp` (retry detect every 5 s, stall restart, suspend).
- The status line shows both range numbers: `range -1/1739 mm` means *no usable range, 1739 mm
  measured* — a sensor pointed past its limit, not a dead sensor.

**Traps that have cost real time here:**

- **Opening `/dev/ttyACM*` resets the board.** The USB-serial-JTAG reads the host's line handling at
  open as a reset, and holding DTR/RTS low does not prevent it: measured, uptime fell to 11-14 s on
  every connect. So one port open = one reset: a bench state that must outlive a test needs **one
  connection that stays open** — that is what `serial-console.py schedule` is for.
- **Wait for the console to answer before you send anything.** The console is polled by the trainer
  task, which starts well after the bootloader; a command sent inside the boot gap is lost. The helper
  polls `s` until the reply contains `state level=`.
- **A camera cannot resolve this panel's artifacts.** A 6-second 1080p phone clip gave 2797 distinct
  colours in a patch that holds three. Crop the panel's own pixels instead.
- **Do not trust a `vision_analyze` description of a small screen.** Read the crop as pixels: an ink
  bitmap at half resolution (one `#` per 2x2 px) is ~40 lines and settles what a glyph is.
- **`fillArc` past 180° is broken in GFX** — it folds with `fmodf` and paints the wrong wedge. Use
  `fillArcSafe()` (splits into <=170° chunks with 0.1° overlap).
- **Every `_last*` cache guard must be cleared in `drawStatic()`**, or the PEAK caption and the menu
  notice are drawn once and then wiped by `fillScreen`.
- **`#202020` is invisible on an AMOLED** — the track colour defaults to `#383838`, and stored
  `#202020` is migrated on load.
- **A crop read without the compose lock tears.** `render()` repaints from scratch every frame, so a
  `memcpy` of the canvas without the semaphore catches a frame mid-erase: the first capture of the
  readout came back as half a "0" and read exactly like a font bug. Take the lock, or re-capture.
- **The board is often off the network** — weak radio, around -67 to -82 dBm. An offline board looks
  exactly like a brick and is not one.
- **A bench depth needs a goal level.** `lastGoalLevel` is only auto-set in rep mode:
  `POST /rest/trainerState {"goal_level": N}` first.
- **Restore every setting a test touches.** They are the operator's values, and so are the palette,
  the panel centre and the mode. Read them from `/rest/trainerSettings` rather than trusting a note.

**Open items:**

1. **Closed on 10 Dec 2026: the display renders correctly on the glass.** Verdict from Basti on
   0.56.2, with a photograph: "Display rendes fine. Depth test works." The photo shows an 80 mm
   readout, `PEAK 110`, `free play - Level 2`, `79 mm` on the session line, a green battery, the MENU
   chip and `192.168.2.208 -77dBm`, all legible and uncrowded at arm's length. The canvas blit at
   10 fps does not show a tear in use, so the earlier verdict for 0.54.6 ("it shows the umber battery
   and nothign") was the direct-to-panel build, not this one. Buffer references:
   `/root/dtt-frame-0.56.2.png` (88 mm, free play) and `/root/dtt-frame-hold.png` (mid-hold).
2. **Closed on 10 Dec 2026: the depth chain works with a real target.** The sensor had measured no
   depth only because the target was at 1739 mm, past the 1300 mm limit of the VL53L4CD (`status 4`).
   On 0.56.2 a depth inside the range gives a live readout, gauge and peak. A serial injection
   (`d 88` in the console) still runs the whole chain with nothing in front of the sensor, which is
   how the 88 mm and mid-hold frames were captured.
3. **ES8311 audio is not implemented.** Audio must come from LittleFS or the network — there is no
   card slot. WAV 16-bit PCM is the default format.
4. **Party mode is committed but not bench-tested** (two units needed). It is off by default.
5. **Stale documentation**: `docs/hardware-waveshare-185.md` describes the retired board; it is kept
   as history only.

---
