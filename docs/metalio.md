# Inx Pro on the Metalio E-INK4 Plus

The Metalio E-INK4 Plus is an ESP32-S31 e-paper reader with a 684 x 1216 panel, a speaker, and a
Bluetooth audio chip for headphones. This port is **experimental**: it lives on the `feat/metalio`
branch and comes as preview builds.

- [What works](#what-works)
- [Installing a preview build](#installing-a-preview-build)
- [Buttons and gestures](#buttons-and-gestures)
- [Voice notes](#voice-notes)
- [Audiobooks](#audiobooks)
- [Read-along books](#read-along-books)
- [Games](#games)
- [SD card](#sd-card)
- [Building from source](#building-from-source)
- [Recovery](#recovery)
- [Known issues](#known-issues)
- [Hardware notes](#hardware-notes)

## What works

| Area | Status |
| --- | --- |
| Reading: EPUB, TXT, PDF, comics, images | Works |
| Library, OPDS, KOReader sync, web dashboard | Works |
| Touch, bezel keys, volume keys, front light (cool and warm) | Works |
| Battery, charging, clock | Works |
| USB file transfer (the SD card as a USB drive) | Works |
| Wi-Fi | Works |
| Audiobooks on the speaker or Bluetooth headphones | Works |
| Audiobookshelf: streaming, downloads, progress, stats, bookmarks | Works |
| Read-along EPUBs (narration with the text following it) | Works |
| Games: Sudoku, Pattern, Keen | Works |
| Bluetooth page turners (BLE HID) | Built in, **not tested** on a real remote |
| EPUB voice notes (onboard microphone) | Experimental |
| 4G modem, camera | Not supported |
| Light sleep | Not supported (deep sleep is) |

## Installing a preview build

Preview builds are on the [releases page](https://github.com/bigonionbots/inx-pro/releases)
(the `metalio-…` pre-releases), each with step-by-step instructions. In short:

1. Install **esptool 5.4 or newer** (`pip install --upgrade esptool`). Older versions don't know the ESP32-S31.
2. Put the device in **download mode**: unplug USB, hold the **AI button**, plug USB in (straight to
   the computer, not through a hub), then let go after a second.
3. **Back up the firmware it has now.** This file is your way back to it:
   ```
   esptool --chip esp32s31 --port PORT read-flash 0 0x1000000 metalio-backup.bin
   ```
4. Write the full image from address 0:
   ```
   esptool --chip esp32s31 --port PORT write-flash 0x0 inx-pro-metalio-<version>-full.bin
   ```
5. Press reset or power-cycle.

To update later, write a newer `-app.bin` at `0x10000` the same way: settings, books and paired
headphones stay. **Check for updates > Online update** is greyed out on the Metalio: it reads the
upstream project's releases, which have no Metalio build.

`PORT` is `COM3`-style on Windows (Device Manager, Ports), `/dev/ttyACM0` on Linux, `/dev/cu.usbmodem…` on macOS.

## Buttons and gestures

| Action | Does |
| --- | --- |
| Volume up / down | Volume in the audiobook player; in the reader as set in its button settings |
| Power, short press | As set in Settings (page refresh by default); hold to sleep |
| Hold **volume down + power** for 2 s | Restart |
| Hold the **AI button** for 10 s | Restart, even if the firmware is stuck |
| Hold **volume down + AI button** for 1 s | Unlock listening mode |
| Hold **volume up**, then press the **AI button** | Screenshot to `/screenshots` (also `http://<device>/api/screenshot` from the web dashboard) |
| AI button held while plugging USB in | Download mode, for flashing |

## Voice notes

Stop audiobook playback and select speaker output. Select one word for **Page note** or multiple words for **Add note**. Tap the
microphone to record and tap again to save. A recording stops automatically after 60 seconds.
**Type a note** opens the keyboard instead. The reader writes 16 kHz mono PCM WAV files in the
book cache's `voice` folder. Bluetooth microphone capture is unavailable.

In the web dashboard, open **Settings → Voice transcription** and choose a provider, then
**Save All**. Gemini is the default and uses the existing key. To use Ollama, install a local
audio model such as [gemma4:e2b](https://ollama.com/library/gemma4:e2b) with
`ollama pull gemma4:e2b`. Use an Ollama server with the
[transcription endpoint](https://github.com/ollama/ollama/blob/main/server/transcription.go).
Enter the server's LAN address, for example `http://192.168.1.10:11434`, and the installed model
name. The reader needs Wi-Fi access to that address. Use a trusted network because HTTP sends
unencrypted audio. Keep the server and model local for offline operation.

Open the page note or go to Highlights and tap **Transcribe note**. Only this action sends the
recording. An Ollama error leaves the WAV available for retry and never triggers a Gemini upload.

## Audiobooks

Open **Audiobooks** (in Apps). Books come from the SD card's `/audiobooks` folder or from an
Audiobookshelf server, set up under Audiobookshelf in the Audiobooks menu.

- **Formats:** MP3 and M4B/M4A (AAC), one folder per book; chapters are read from the files.
- **Output:** the speaker, or Bluetooth headphones paired under Device Management > Bluetooth >
  Headphones. The output icon on Now Playing switches between them. Pairing, reconnecting and the
  link itself are handled by the board's audio chip (BH1098); the chip runs at 16 kHz, so audio is
  resampled to that.
- **Now Playing:**
  - Speed 0.8x to 2x without a change of pitch, remembered per book. Headphones only: the speed
    control appears when the book is decoded on the reader.
  - Sleep timer: 5 to 90 minutes, or the end of the chapter.
  - Chapters, and bookmarks (synced with Audiobookshelf for books from a server).
  - The headphones' own play/pause and volume buttons work.
- **Stuck audio chip:** after hours on, the audio chip can garble the sound, and restarting the
  reader does not reset it (it stays powered). **Audio Output > Reset audio chip** switches it off
  and on and reconnects the headphones (about 10 seconds). The reader also resets it by itself when
  it stops sending audio, and at boot when it does not answer.
- **Listening mode:** the lock at the top left of the cover freezes the screen and turns off touch,
  every button and the front light while the book plays. The headphones' buttons still work. Hold
  **volume down + the AI button** for a second to unlock.
- **Audiobookshelf:** progress syncs both ways, listening sessions count in the server's stats, and
  bookmarks follow its model (a title at a time in the book). A book you have on the card can be
  matched to the same book on the server, so its progress syncs too.

## Read-along books

EPUB 3 books with media overlays (narration synced to the text, as
[Storyteller](https://smoores.gitlab.io/storyteller/) makes them) can be read and listened to at once.
Open the book as usual and choose **Read Aloud** from the reader's Quick Actions (listed first for
these books).

- The narration plays through the speaker or Bluetooth headphones, like an audiobook.
- The page follows the narration, across chapters.
- The text being read is underlined: Settings > Device > Read-aloud underline chooses the
  **sentence**, the **word** (estimated, since the books time sentences, not words), or **off**.
  Following the estimated word also turns the page in the middle of a sentence that runs over.
- Large books are fine (tested with a 1 GB book); the audio is read straight from the EPUB.

## Games

**Apps > Games** has three logic puzzles from Simon Tatham's Portable Puzzle Collection (MIT):

- **Sudoku:** tap a cell, then a digit. **Notes** switches the taps to pencil marks.
- **Pattern** (nonograms): shade the picture from the row and column clues. A tap fills a cell, a
  second tap clears it; **Cross** marks cells you know are empty.
- **Keen:** fill the grid so each cage makes its clue with the given operation.

**New** starts a puzzle at a chosen level, or the same one over. **Undo** and **Redo** go through
your moves. The game in progress is saved after every move and comes back when you return, with a
count of puzzles solved at each level.

## SD card

| Path | Holds |
| --- | --- |
| `/audiobooks/<book>/` | Audiobooks (lower case `audiobooks`) |
| `/dictionaries/` | Installed dictionaries |
| `/.system/` | Settings, caches, audiobook data (speeds, bookmarks, recent list) |
| `/.metadata/` | Per-book reading data and caches |

## Building from source

The Metalio needs a newer toolchain than the other boards:

- **PlatformIO Core 6.2 or newer** (the pioarduino 61.04.00-RC1 platform requires it). If your
  everyday `pio` is older, install 6.2 in its own environment and give it its own core directory:
  ```
  python3 -m venv ~/.venvs/pio62 && ~/.venvs/pio62/bin/pip install "platformio>=6.2"
  PLATFORMIO_CORE_DIR=~/.platformio-62 ~/.venvs/pio62/bin/pio run -e metalio
  ```
- The platform is pinned to **61.04.00-RC1**: with 61.04.00 final every panel frame failed
  (`epd_lcd: stream fault`, line buffer underruns).
- The framework libraries are a **rebuild** of the RC1 ones (USB mass storage with less internal
  RAM, a 32 KB TCP window, more static data in PSRAM). `platformio.ini` downloads them from the
  `metalio-s31-libs-inx1` release of this repository; the release notes have the recipe.
- `git submodule update --init --recursive` first: the board support is in `freeink-sdk`.

Flash a source build with `pio run -e metalio -t upload --upload-port PORT`, or write
`.pio/build/metalio/firmware.factory.bin` from address 0. On the S31 the bootloader sits at
**0x2000** (not 0x0 as on the ESP32-S3); the factory image already has it there.

### Serial log

The log is on the USB serial port at 115200. After it sits unread for a while the device may stop
sending until it restarts. **Don't toggle DTR/RTS to wake it:** DTR low while RTS is high resets
the chip, and some serial tools do that when they open the port.

## Recovery

A flash that stops part-way (a loose cable, a USB hub, a network USB link), or a build that crashes
as it starts, can leave the device unable to start. Nothing is broken: the chip's download mode is in
ROM. Unplug USB, hold the AI button, plug USB in, and let go after a second: the port then stays
present (a device that keeps restarting makes it come and go). Flash again, or write your backup back:

```
esptool --chip esp32s31 --port PORT write-flash 0x0 metalio-backup.bin
```

## Known issues

- **Internal RAM is tight.** Wi-Fi, Bluetooth headphones, page-turner Bluetooth, audio decoding
  and TLS all need it. Running KOReader sync while an audiobook is paused once restarted the
  device; page-turner Bluetooth can fail to start when Wi-Fi and audio are both in use.
- If headphones are the chosen output but are off, a book waits about 10 seconds for them, then
  plays on the speaker.
- Page-turner Bluetooth, once started, stays on until a restart (stopping it crashes the controller).
- No light sleep: buffers in PSRAM corrupted across it.

## Hardware notes

- ESP32-S31 (RISC-V, dual core, 320 MHz), 16 MB flash, 8 MB octal PSRAM.
- Panel ED047TC2 (1216 x 684), TPS65185 power, driven by EPDiy; touch FT6336U.
- TCA9555 I/O expander: panel power, speaker amplifier, power and volume keys.
- BH1098 audio chip: UART AT commands for its modes (speaker, Bluetooth to headphones) and I2S audio
  that it clocks at 16 kHz.
- SD card on SDMMC (4-bit), BQ27220 fuel gauge, PCF8563 clock, front light (cool and warm).
