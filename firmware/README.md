# kombify box - Firmware

Turns the Waveshare **ESP32-S3-Touch-LCD-1.85C** into the USB audio device
**"kombify box"** (UAC: mic 1ch + speaker 2ch @ 48 kHz) with a status UI on
the round display (ready / speaking / mute, mic-level ring).

## Hardware mapping (verified from Waveshare wiki + xiaozhi board support)

| Function | Pins |
|---|---|
| Shared I2S (ES7210 ADC + ES8311 DAC) | MCLK 2, BCLK 48, LRCK 38, DOUT 47, DIN 39; PA 15 |
| LCD ST77916 QSPI | PCLK 40, CS 21, D0-3 46/45/42/41, BL 5 |
| LCD/Touch reset | TCA9554 (I2C 10/11) EXIO0+EXIO1 |
| Keep-alive power | GPIO7 high, PWR button GPIO6, BOOT GPIO0 |

There are two panel revisions; the firmware reads register 0x04 and picks
the init sequence automatically (same as the Waveshare/xiaozhi reference).

## Second board: Waveshare ESP32-S3-RLCD-4.2

One source tree, one image per board: Kconfig `KBX_BOARD` selects a board
profile in `main/Kconfig.projbuild`. The profile sets capability symbols for
the panel driver, input, display shape/colour, audio capture, sensors and
home screen; C and CMake branch on those capabilities. Only `board.h` (`components/kbx_board`)
selects a pin/tuning header by board identity. `CONFIG_KBX_BOARD_ID` supplies
the OTA identity. The profiles and their capabilities are declared in
[`main/Kconfig.projbuild`](main/Kconfig.projbuild).

| Function | RLCD 4.2 |
|---|---|
| Display | ST7305 reflective 400x300, 1 bpp, no backlight; SPI SCLK 11, MOSI 12, CS 40, DC 5, RST 41 (`components/kbx_display/display_rlcd.c`) |
| Audio | ES7210 + ES8311 as on the 1.85C V2; I2S MCLK 16, BCLK 9, WS 45, DOUT 8, DIN 10, PA 46 (high = on); external 8 Ω speaker on the MX1.25 header |
| I2C | SDA 13, SCL 14: ES8311 0x18, ES7210 0x40, PCF85063 0x51, SHTC3 0x70 |
| Buttons (no touch) | KEY GPIO18: tap = talk, hold = mute. BOOT GPIO0: tap = volume, double-tap = next wake phrase (after the last one the first again; a wake word switched off turns on), hold = account pairing QR. PWR is hardware-only (load switch, no GPIO, no keep-alive pin) |

The button map lives in `components/kbx_ui/buttons.c`. A lone BOOT tap steps
the volume once no second press followed within 350 ms; while the volume pill
shows, further taps step at once and never count as a double-tap. A wake
phrase chosen on the device is saved and synced to the account like the choice
in the settings of a touch board, so the Studio voice settings show it too.
Without touch there is no settings sheet. The idle line names both active
wake words below the room display in the classic design and under the mark
in the watch design. When wake detection is off the line disappears. A
double-tap cycles the primary phrase among compatible choices and keeps
the conversation word available. The pill names the new phrase for 2 s.

The display renders the UI 2 theme in RGB565 and converts it to 1 bit:
inverted luminance (dark ground = paper) with a narrow Bayer band, so text
is solid ink. Pins and the ST7305 init sequence come from
`waveshareteam/ESP32-S3-RLCD-4.2` (07_Audio_Test) and its schematic.

```powershell
idf.py -B build-rlcd42 -D SDKCONFIG=sdkconfig.rlcd42 -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.rlcd42" build
# bench build with KBX sync put: append ;sdkconfig.defaults.dev to SDKCONFIG_DEFAULTS
```

Its release assets carry the board id (`box-firmware-waveshare-esp32s3-rlcd-4.2.json`,
`kombify_box-waveshare-esp32s3-rlcd-4.2-<sha>.bin`); the 1.85C keeps its
original names. The CI builder produces both boards in one artifact.

## Build (Windows)

1. Install **ESP-IDF v6.0.3**: https://dl.espressif.com/dl/esp-idf/
   (offline installer; target esp32s3 is enough).
2. Open "ESP-IDF 6.0 PowerShell", then:
   ```powershell
   cd <this directory>
   idf.py set-target esp32s3
   idf.py build
   ```
   Third-party packages (LVGL, TinyUSB/UAC, LCD/Touch, IO expander) are
   pinned exactly in `main/idf_component.yml` and are loaded from the
   Component Manager into `managed_components/` on the first build — that
   needs one-time registry access. `dependencies.lock` pins the resolved
   version including transitives and is committed. The only exception:
   `components/usb_device_uac/` is local because it patches the CDC log
   port (see its KOMBIFY-PATCH.md).
3. **Flash.** App firmware runs as TinyUSB VID `303A` PID `8000` (CDC, often COM5); ROM download is PID `1001` (often COM4); USB-Serial/JTAG PID `0009` is **not** the loader. Update without the BOOT button:
   ```powershell
   powershell -ExecutionPolicy Bypass -File ..\scripts\ota-push.ps1
   ```
   The script streams `kombify_box.bin` over CDC into the inactive OTA slot; image bytes must wait for the log line `kbx_ota: recv`, otherwise the CDC parser overflows and the COM port wedges. `KBX ota http://.../kombify_box.bin` pulls the image over Wi-Fi. SHA verification (`esp-sha`) needs internal heap and can fail with `Failed to allocate buf memory` (heap_int ~2.6-3.5 KB) under Wi-Fi/voice; the firmware pauses voice first, and if it still fails use software download mode, not another CDC OTA.

   Full esptool flash (partition table, rollback image, restore): `KBX bootloader` starts the ROM loader (PID `1001`) **without** USB persist; wait 1-2 s, then `firmware/reflash-com.ps1` or `idf.py -p COMx flash` on the download port. `RTC_CNTL_FORCE_DOWNLOAD_BOOT` (`0x60008128`) survives a watchdog while the RTC battery holds; if the box sticks in PID `1001`, write it to 0 before `esp_restart`.

   Current device image and its accepted evidence: [`docs/device-baseline.md`](../docs/device-baseline.md).

## Voice: never a refusal, barge-in on every board

Two rules bind the firmware: capture is the primitive, and a spoken turn is
always answered.

- **No limit card, no self-throttle.** The limit classes of the voice error model
  (`KBX_VOICE_ERR_LIMIT`, `KBX_VOICE_ERR_BUSY`: quota, budget, rate, all
  conversations running) are never shown and never end a turn
  (`kbx_voice_error_holds_turn`). The words stay in the capture FIFO and
  `net_ws.c` mints again with a growing spacing until the request's own deadline
  ends it; a limit that arrives after the answer started ends that reply, not
  the conversation. The background warm-up backoff and the follow-up stage
  budget (`assist.max_followups`) bound only what the box does by itself, never a
  stage in which the person spoke.
- **Voice barge-in.** While a reply plays, no microphone sound goes to the server; the
  box listens for a voice itself. It takes the samples it played out of the microphone,
  silences the reply for a moment when a voice is left over, and only a person
  who keeps talking interrupts it, with `1.2 s` of the spoken pre-roll carried into the new
  turn. How it decides, the bench check (`KBX barge?`, `KBX barge trace <s>`) and
  the physical acceptance:
  [docs/voice-barge-in.md](../docs/voice-barge-in.md). The RLCD 4.2 also has an echo
  canceller, through which it hears the wake word and "Stop" during a reply. When it
  plays too loud for the filter, only those two (or a tap) interrupt it.

## Voice-state feedback and reply overlay

Both S3 boards (and the C6 AMOLED tree, which includes the same header) take
their values from `components/kbx_ui/ui_theme.h`:

- **Idle vs active.** The kombify mark rests desaturated and dimmed
  (`KBX_IDLE_MARK_SAT_PCT`, `KBX_IDLE_MARK_BRIGHT_PCT`, mixed toward
  `KBX_IDLE_MARK_GREY`) and takes full colour while the box wakes, listens,
  thinks or speaks, eased over `KBX_STATE_FADE_MS` (`aura_orb.c`). On the 1-bit
  RLCD the same values land in the dither band: dithered when idle (also the
  small mark on the home screen), solid when active.
- **Reply overlay.** While the user's recognized sentence or the assistant's
  current sentence is shown (only that sentence, never a log), the orb sits
  behind a ground-coloured scrim (`KBX_REPLY_SCRIM_PCT`) and the sentence is
  drawn in front in the 28 px face for Latin locales
  (`KBX_REPLY_FONT_PX`, stepping down to the 20 and 16 px locale faces when a
  long sentence needs it; `KBX_REPLY_FONT_FALLBACK_PX` is the locale face for
  scripts without a 28 px set). Round: a centred label over the orb; RLCD: the
  existing chat bubble (user solid, agent outlined). A Chinese sentence always uses
  the 20 px face, the only one with free text (see "Display language"); the round
  panel holds about 40 characters of it, a longer sentence ends with an ellipsis.
  A sentence with a letter the face lacks is not shown, because it would say
  something else: the orb stays in front and the answer is heard. These rules are
  `components/kbx_ui/caption.c`, the same on every board.

## Display design (classic or watch)

Two designs live in every image and the account picks one per device
(`display.design` in `speechkit.box_settings.v1`, Homelab > device settings >
Display; `KBX design classic|watch` on the console):

- **classic**, the default of the round 1.85C and the RLCD 4.2: the layouts
  above (round: the orb's ring is the edge of the face; rectangular without a
  room display: the rims of the watch design; RLCD: room display with a small
  mark while idle, solid orb in a turn).
- **watch**, the default of the C6 AMOLED: the Pixel Watch layout. The orb is
  the face. On a round panel the time stands larger above the mark; on a
  rectangular one the secondary information sits in two rims: date, time,
  Wi-Fi and battery (where a gauge exists) on top, the state pill or the room
  climate below. On the RLCD the rims are solid ink except for the paper
  footer during Assist.

On the round colour screen, Kubi replaces the rosette for Assist and stays
large above the transcript. On the reflective screen an 80 × 70 px line
drawing leaves the full text width for a status, request or answer in up to
28 px type. The display turns light pixels into ink, so this drawing uses a
binary alpha mask for the contours and eyes. Voice Agent keeps its rosette.

The screen is built once at start (`kbx_design_init`, `display_design.c`); a
change is stored in NVS and the box restarts into it as soon as it has been out
of a conversation, with the settings closed, for 4 s, so no reflash is needed.

## Layout for any panel

No screen holds the pixel positions of a board. The image says what its panel is
(`components/kbx_ui/panel.c`: round or not, 1-bit, touch, room display), the
display driver reports the size, and `display_profile.c` computes the layout from
both once at start: on a round panel every row is as wide as the face at its
height, on a rectangular one the orb takes the space between two rims. Controls
and text follow the size class of the short edge, so a small panel shows less
instead of everything smaller. The C6 firmware uses the same file.

A new panel therefore needs a display driver and its Kconfig capabilities
(`KBX_DISPLAY_SHAPE_ROUND` or `_RECT`, `KBX_DISPLAY_MONO`, `KBX_MARK_*` for a
larger mark) and no layout work. Add its size to `PANELS` in
`tests/ui_preview/build.sh`: the host preview renders every screen on every panel
in every language and fails when a text or control is cut off, covered or outside
the panel. The supported short edge starts at 240 px; there long labels end in
dots.

The C6 draws its own scene with that layout (`firmware-c6-amoled/main/c6_ui.c`);
the preview builds it as a second program and drives it the same way.
`node firmware/tests/ui_preview/serve.mjs` shows the screens of the three boards
side by side in a browser and needs nothing installed but git, bash and a C
compiler or mise (the workspace's local loop `speechkit-box-screens`).

## Settings on the device

Boards with touch open the settings with a pull from the top edge. It is one flat
list (`ui_settings.c`, rows drawn by `ui_list.c`, which the C6 shares). The
voice rows include the wake switch, Kubi Assist phrase (Hey Kubi), Voice
Agent phrase (kombify or off), sensitivity, voice, keep listening, follow-ups,
action confirmation and listening cues. A stored wake switch takes precedence
over the phrase defaults. The switch starts off on a fresh S3. A setting with
several values opens a page with its choices. The sheet closes with a tap on its
head, a swipe back, a stroke up from the bottom edge, when a voice turn starts and
after 60 s without a touch. The rows exist only while the sheet is open.

Brightness stays on the device (NVS `kbx_ui/bright_v1`); the driver offers it with
`ui_backlight_init()`. Everything else syncs with the account. Setters that write
to flash run in a short task of their own, never in an LVGL event.

## Feed popups

A new Feed item of the account that paired the box pops up on the display
(ai-platform-1vu2): the kind icon (household, homelab, paperwork, agents,
system), the subject and "+N" when several arrived, for 30 s or until a tap,
the key or Close dismisses it, with the soft listening chime unless the box is
muted. The sync client reads `GET /v1/connect/edge-devices/<dev>/feed` on the
connection of a check-in or settings poll (`edge_sync.c`, no extra TLS
session); Gateway returns at most five unread items as subject, kind, icon and
time, never a body or link. The account switches popups per device with
`feed.popup` in `speechkit.box_settings.v1` (default on) and holds them during
`feed.quiet_from`/`feed.quiet_to` (box local time); held items fold into one
popup afterwards. After boot or pairing only items from the last two minutes
pop up; older ones stay in the Feed. `KBX sync?` logs the feed state.

`KBX shot` (round board, `tools/s3-screenshot.py COM4 out.png`) streams the
screen over the CDC; the RLCD frame is read over the LAN console
(`scripts/kbx-remote.ps1 -Screenshot`).

## After flashing

Windows > Sound: recording and playback device **"kombify box"**. The display ring pulses with mic level and turns green during TTS playback. Wakeword work follows the constraints in [`docs/device-baseline.md`](../docs/device-baseline.md), not a TFLM retry on the running box.

## Display language (i18n)

All customer-visible display text is a message ID resolved by `i18n_str()`
(`components/kbx_core/include/i18n.h`). Supported: **en** (default), **de**, **es**, **fr**, **zh-Hans**,
**ar**. Set with `KBX locale <tag>` over the USB CDC channel (`KBX locale?`
reports it), or push an optional `locale` field in the session-create response;
the tag is stored in NVS (`kbx_ui/locale`) and applied live. The C6 firmware uses
the same module, texts and fonts; there the command is `KBX lang <tag>`.

- Source of truth: `i18n/messages.json` (en, de du, es tu, fr vous, zh-Hans, ar MSA, hi).
  Regenerate the C table with `node firmware/i18n/gen.mjs`, and the LVGL font
  subsets with `node firmware/i18n/gen.mjs --fonts` (pins and runs
  `lv_font_conv` with `--symbols` for exactly the glyphs the strings use, and
  for `kbx_zh_20` the characters of a spoken sentence; the commands are printed).
  Commit the generated `components/kbx_core/` i18n files and
  `components/kbx_ui/assets/fonts/kbx_*.c`.
- Fonts: Montserrat plus accented letters (de/es), Noto Sans SC subset (zh),
  Noto Sans Arabic presentation forms (ar). `kbx_zh_20` also draws what the person
  said and what the assistant answers: it has the 6763 characters of GB 2312, some
  newer everyday words and given names, and takes accented Latin letters from
  `kbx_lat_20`. It is stored with 2 bits per pixel, which looks like the 4 bits of
  the other faces and takes half the space. LVGL Arabic shaping and BiDi are
  enabled in `sdkconfig.defaults`; Arabic labels use an RTL base direction.
- **Hindi (hi) limitation:** LVGL's text engine cannot shape Devanagari
  (no conjuncts, no pre-base i-matra reordering). `hi` is accepted and
  stored, but the display renders English. Proper Hindi needs a shaping engine
  (HarfBuzz via FreeType) that does not fit this device's RAM budget.
- Flash cost: about 860 KB, nearly all of it fonts (Chinese 755 KB, of which
  `kbx_zh_20` 685 KB, Arabic 60 KB, accented Latin 28 KB). The image of the 1.85C is
  4.88 MB of its 6 MB slot.

The host UI preview compiles the real LAN-pair overlay (`ui_lan_pair.c`) alongside
the other UI sources; its host fixture supplies the disconnected pairing status.
