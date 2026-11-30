# External USB-C audio module (LilyGo T5 S3)

An add-on for the `t5s3` firmware. A small module, an M5Stack ATOM Lite (ESP32-PICO-D4) plus an
optional PCM5102A I2S DAC, plugs into the T5's only USB-C port. One cable carries power and data:
the T5 powers the module from its charger's OTG boost and talks to the module's USB-to-UART
bridge as a USB host. Later stages play AudioBookShelf audiobooks through it, over Bluetooth A2DP
or wired.

Build the `t5s3_audio` env. The plain `t5s3` env does not contain any of this.

**The module firmware is not in this repository.** It lives in
[bigonionbots/atom-lite-audio-module](https://github.com/bigonionbots/atom-lite-audio-module),
which documents its build envs, PC test tools, DAC wiring, memory budget and decoders, and is the
home of the link protocol: `shared/audio_link/` here holds verbatim copies of its `protocol/`
(see the README there for how to update them). Module firmware 0.2 also takes the link on its
Grove port as a plain UART, for other hosts; the T5 uses the USB-C cable, which also powers it.

## Hardware findings

From `hardware/T5 E-paper S3 Pro V1.0 24-12-24.pdf` in Xinyuan-LilyGO/T5S3-4.7-e-paper-PRO. The
Pro Lite uses the same board without LoRa and GPS.

- **VBUS is the charger's BUS pin.** The USB-C connector's VBUS (A4/A9/B4/B9) goes straight to the
  BQ25896's BUS pin with only a TVS (ED10) in between, with no load switch. When the boost runs, it
  drives the port.
- **Only a register controls the boost.** The BQ25896 OTG pin is pulled up to VSYS through R25
  (10k), so boost = REG03 `OTG_CONFIG`. That bit **resets to 1**, and the I2C watchdog (40 s by
  default) restores every register to its default when it expires. Firmware that only clears
  `OTG_CONFIG` gets the boost back 40 s later. `Bq25896::setOtgConfig()` disables the watchdog
  first. To check on hardware: stock `t5s3` firmware never writes the charger, so the boost may
  be running on battery whenever nothing is plugged in. The first line of the module log shows
  REG03 / VBUS_STAT as found at boot.
- **CC pins**: 5.1k pull-downs on CC1 (R6) and CC2 (R71), so the port is sink-only. No PD or
  source controller is involved, so a plain C-to-C cable to the ATOM works once the boost is on.
- **D+/D-** go to GPIO19/20 (native USB) through 10R series resistors (R1/R2) and ULC0511C ESD diodes.
- **Spare console**: UART0 TXD0/RXD0 (GPIO43/44) go to test pads TP3/TP4 and, through 0R
  links (R11/R12), to the GPS header that the Lite leaves unpopulated. A 3.3 V USB-UART adapter on TP3/TP4 gives a
  console while the USB port is in host mode. Optional: the Audio Module screen shows the log anyway.
- **Battery capacity**: not on the schematic (battery connector P2). The Audio Module screen
  shows the BQ27220's design and learned full-charge capacity, plus average current, which also
  gives the module's real draw.

## The ATOM Lite's USB bridge (measured 2026-10-28)

The test unit's USB serial is **not an FTDI chip**. It enumerates as `0403:6001` with manufacturer
"Hades2001", product "M5stack" and bcdDevice 5.00 (it claims to be an FT2232C), so it is an
MCU-based FTDI emulation. Measured from a Linux PC (the module repository's `tools/`, kernel `ftdi_sio`) and from the T5
(Audio Module -> Link test):

| Test | Result |
| --- | --- |
| Line rates | 921600 and 1M come out garbled (the module transmits at the wrong rate as seen by the bridge). 500k, 750k and 1.5M are bit-clean. 115200 works but uses the ESP32's 1 MHz REF_TICK clock; 230400 on REF_TICK is too coarse to work. |
| Host -> module | Reliable at every clean rate: 0 errors, 10-17 KB/s (the bridge, not the line rate, sets the ceiling). |
| Module -> host | Drops whole 8-byte blocks, and reports no overrun. Exact only when trickled: 16-byte bursts every 4 ms, about 3 KB/s. A continuous stream loses 40-70 % at any line rate, even 115200. |
| **From the T5** (ESP-IDF FTDI driver, 500k) | Host -> module 8192/8192, 0 bad, 211 ms (about 39 KB/s). Module -> host 4096/4096 both paced and unpaced, 0 drops, 0 line errors. |

Consequences:
- The link runs at **500000** baud (`INX_AUDIO_MODULE_BAUD`, `AUDIO_MODULE_BAUD`).
- The module -> host losses show up only with the Linux host. The T5's ESP-IDF host polls the
  bridge differently and receives everything. PC tests therefore understate the link, so
  judge the bridge from the T5.
- Even so: there is no hardware flow control, and the bridge reports no overruns, so the
  protocol still needs credits, CRC and retransmission.
- Modules with a real CH9102F / CP2104 / CH340 bridge use the same T5 code.

## What the firmware does now (stages 1–3)

- `src/system/Bq25896.*`: charger status, VBUS ADC, and the `OTG_CONFIG`/watchdog switch.
- `src/system/UsbSerialHost.*`: the ESP-IDF USB Host Library (prebuilt in arduino-esp32 3.3.7)
  plus the class drivers vendored in `third_party/usb_host/` (CDC-ACM 2.4.1, FTDI, CP210x and CH34x
  VCP). The driver is picked by VID: FTDI `0403`, CP210x `10C4`, CH340/341 `1A86:7522/7523/5523`.
  Everything else, including the CH9102F `1A86:55D4`, uses the generic CDC-ACM driver. The link
  runs 8N1 at `INX_AUDIO_MODULE_BAUD` (500000) and keeps DTR and RTS deasserted, so the ATOM's
  auto-reset circuit never resets it or drops it into its bootloader. Unplugging and replugging
  are handled.
- `src/system/AudioModule.*`: power policy and the bench tools.
  - At boot the boost is forced off.
  - The boost is refused while anything else powers VBUS.
  - It switches off after 20 s with no bridge connected, on a boost fault, and before deep sleep.
  - The link works without the boost, for a module that has its own battery.
- `Device Management -> Audio Module` (`AudioModuleActivity`) has these controls:
  - Module power
  - USB link
  - Link test: host -> module 8 KB checked by the module; module -> host 4 KB trickled and 4 KB
    unpaced. Needs the `atom_linkdiag` module firmware.

  It shows charger/VBUS, battery, bridge VID:PID and driver, traffic counters and the log.

**USB console.** The PHY is shared. Until you switch the USB link on, the USB-Serial-JTAG
console and esptool work exactly as in `t5s3`. After that they are gone until reboot. To flash
anyway: hold BOOT, tap RST, release BOOT.

## Bench test (stage 2)

1. Flash the ATOM from the module repository (`pio run -t upload` there; its `atom_linkdiag` env
   for the Link test below). Its LED turns blue. Optional: before unplugging it, note the bridge
   with `lsusb` (VID:PID).
2. Flash the T5: `pio run -e t5s3_audio -t upload`, then unplug the PC.
3. Plug the ATOM into the T5 with a C-to-C cable, then open Device Management -> Audio Module.
4. Tap **Module power**. Expected: VBUS shows `OTG boost` at about 5.1 V and the ATOM's LED
   lights up.
5. Tap **USB link**. Expected: BRIDGE shows `VID:PID driver product`.
6. Tap **Link test**. With a good bridge both rows show every byte with 0 bad and "exact".
   With this ATOM Lite's bridge, expect T5 -> MODULE clean, MODULE -> T5 paced exact, and
   unpaced damaged (see the bridge section).

From a PC instead: the module repository's `tools/link_diag.py` and `tools/echo_test.py`.

Results so far (2026-10-28):
- bridge: emulated FTDI `0403:6001`, see above
- module draw: about 100 mA more from the battery with the boost on and the link up
  (-72 mA -> -170 mA average)
- `OTG_CONFIG` at stock boot: still unknown, because the charger kept the earlier writes. It
  only resets when its power is fully removed.

## Playback (stage 4)

Books play from the T5's SD card, with no Wi-Fi involved. The T5 reads and demuxes the files and streams
the compressed audio over the USB link. The ATOM decodes it and plays it to Bluetooth headphones,
a PCM5102A, or a silent test sink.

**Using it.** Copy books to `/Audiobooks` on the SD card. Each book is one `.m4b` / `.m4a` / `.mp4` /
`.mp3` file, or a folder of them, played in natural name order ("Part 2" before "Part 10").
**Home -> Shortcuts -> Audiobooks** lists them under **On this device** (with covers), below
**Recent**: the last eight audiobooks played, streamed, downloaded or local
(`/.system/audio_recent.json`, kept up to date as they play), with their progress. Tapping one
carries on: a book on the card plays at once (no Wi-Fi); a streamed-only one opens on
Audiobookshelf, which asks for Wi-Fi if needed. The same list feeds the **Audiobook Carousel** Home
widget (theme picker; Left or Centered, swipe to turn), where a tap resumes the book and opens the
player. Pick one and it resumes where you left off;
progress is in `/.system/audio_progress.txt`.
- The **Output** view picks Bluetooth headphones (Scan, tap the headset in pairing mode;
  it is remembered and reconnects), the wired DAC, or the silent test sink.
- Playback continues after closing the screen, so you can listen while reading. The T5 stays awake
  while a book plays. Pause, then sleep, and the module powers off.
- Confirm toggles play/pause and Up/Down change the volume.

**Chapters.** A book with chapters shows "Chapter 3 of 24: title" on Now Playing, with the time and
bar for the chapter, the position in the whole book under it, and |< / >| stepping by chapter
(|< restarts the chapter when it is more than 5 s in). **Chapters** lists them to jump to one.
They come from the server for Audiobookshelf books (`media.chapters`, also saved in a download's
`.abs.json`), or from the file for a single `.m4b`: a QuickTime chapter track, else Nero `chpl`
(`Mp4Source`; `test/gb_host/mp4_chapters_test.cpp` checks both on files ffmpeg makes). Books
without chapters (a folder of MP3s) step by file as before.

**Pieces:**

| Where | What |
| --- | --- |
| `shared/audio_link/AudioLinkProtocol.h` | Wire protocol, a verbatim copy from the module repository: framing with CRC-16, reliable go-back-N host frames, credit flow control on the ACK, STATUS/BT_DEVICE/LOG from the module. |
| `src/audio/` | `Mp3Source` (ID3 skip, Xing/VBRI duration and TOC seek) and `Mp4Source` (first AAC track to ADTS; stsz/stco read from the card on demand, so 20 h books are fine). The ADTS output is byte-identical to `ffmpeg -c:a copy -f adts`. |
| `src/system/AudioLink.*` | T5 end of the protocol: link task, resend window in PSRAM, status cache, Bluetooth scan results. |
| `src/system/AudioPlayer.*` | Books, tracks, progress. SD reads happen only on the main loop, into a 512 KB PSRAM queue, about a minute of audio. A sender task drains it to the link. This avoids racing the reader's own SD access, since SdFat is not thread-safe and most reader I/O does not take SdIoMutex. |
| `src/activity/settings/AudioPlayerActivity.*` | Now playing / Books / Output screens. |
| Module firmware | In its own repository (see the top of this page): it decodes MP3/AAC-LC (libhelix) and µ-law, resamples to 44.1 kHz stereo, and plays to Bluetooth A2DP, a PCM5102A DAC or a null sink; output and volume persist in its NVS. |

**Live streams (game sound, protocol 3).** Besides MP3 and AAC, a stream may be `Codec::MuLaw`:
G.711 µ-law bytes (`shared/audio_link/MuLaw.h`), with the sample rate and channel count in
STREAM_START (fields added in protocol 3; a protocol 2 host's shorter STREAM_START still works).
The module plays a live stream near real time: it starts once `LIVE_PRIME_MS` (60 ms) is waiting,
drops what arrives while more than `LIVE_MAX_BUFFERED_MS` (150 ms) is, and after running dry
waits for 60 ms again. STATUS `decodeErrors` counts those drops for a live stream. Games send 22050 Hz mono (see
`docs/games.md`); when the output runs at exactly twice the stream rate, as Bluetooth and I2S do
at 44.1 kHz, the module upsamples with `Resample2x.h`'s low-pass instead of its linear resampler. Both firmwares must be updated together for it.

**Module side.** Its build envs, PC stand-in (`tools/play.py`), DAC wiring, memory budget and
measurements are in the module repository's README. One limit shows on the T5: with no PSRAM the
module plays HE-AAC books as their AAC-LC core, which sounds duller.

**Licences:** the module firmware's binary is GPL-3.0 (it links libhelix); this firmware links
none of its libraries, and the protocol headers it copies depend on none of them.

## USB headphones instead of the module

A USB audio adapter (USB Audio Class 1.0) in the T5's USB-C port plays books without the ATOM:
the T5 decodes and the adapter is the DAC. Tested with a Sabrent AU-UCMA (C-Media `0D8C:0147`:
full speed, 16/24-bit stereo at 44.1/48/96 kHz). Turn on Module power and USB link as for the
module (the player does it by itself), then plug the adapter in; the player's output reads
"USB headphones" and the Audio Module screen's HEADPHONES line shows the adapter and its formats.

| Piece | Role |
| --- | --- |
| `third_party/usb_host/esp_idf_usb` | The USB Host Library built from source: the prebuilt one refuses configuration descriptors over 256 bytes, and audio adapters' are longer (the AU-UCMA's is 519). See `third_party/usb_host/README.md`. |
| `third_party/usb_host/usb_host_uac` | Espressif's UAC 1.0 class driver, registered beside the serial drivers whenever the USB link is on. UAC 2.0-only adapters are not supported. |
| `src/system/UsbAudioOut.*` | Opens the adapter, logs its formats, picks the rate (`bestRate()`: the source's if the adapter takes it, else 44.1 kHz for the 11.025 kHz family and 48 kHz for the rest), and writes 16-bit stereo PCM. The driver's ~45 ms buffer paces playback. Also the screen's test tone. |
| `src/system/UsbAudioSink.*` | The module's job on the T5: takes the same host frames and answers with the same STATUS, so the player is unchanged. A task decodes (`src/audio/PcmDecoder.*`: minimp3 for MP3, PacketVideo's decoder from Android for AAC-LC, HE-AAC and HE-AAC v2), converts the rate (`src/audio/Resampler.*`, 16-tap windowed sinc), and writes to the adapter. Volume is the adapter's own, saved in `/.system/headphones.txt`. |
| `src/system/AudioOutput.*` | Routes the player's calls to the headphones when an adapter is open, else to the module. A switch counts as a new session, so the stream restarts on the new output where it was. |

Decoders: `third_party/minimp3` (CC0, a single header) and `third_party/opencore_aacdec`
(Apache-2.0, the `pv` decoder of `frameworks/av` at android-4.1.2_r2.1, unmodified; Android
switched to Fraunhofer's after that release). `test/run_audio_decode_host_test.sh` checks both
against ffmpeg (MP3 ~96 dB SNR, AAC 45-77 dB) and the resampler at the rate pairs books need.

A playing stream logs how much of real time decoding takes, once a minute
(`Headphones: decoding takes N% of real time`).

## Read-aloud EPUBs (narration synced with the text)

EPUB 3 books with media overlays, such as Storyteller's "readaloud" EPUBs, carry their narration
inside the book. Each sentence is wrapped in an element with an id (`<span id="id17-s1">`), and a
SMIL file per chapter pairs every id with a stretch of an audio file in the EPUB.

In the EPUB reader, the **Read Aloud** action (assign it to a button or double tap; the quick
actions popup always lists it first for such books) plays the narration from the first sentence on
the page. While it plays, the reader turns to the page each sentence starts on, across chapters.
Turning pages by hand, or jumping through the contents, moves the narration to the first sentence
of the new page. A page with no narration pauses it, and leaving the book stops it. The sentence
being read is underlined. The output is whatever the audiobook player uses: USB headphones or the
module.

- **Audio:** read in place from the EPUB through `AudioFile::openSdRange()`, so it must be stored
  uncompressed in the zip (Storyteller does this). AAC in MP4 and MP3 work, the same as audiobooks.
  Opus does not.
- **Timeline:** `ReadAloudIndex` parses every SMIL file once and caches one table of clips in
  `readaloud.bin` in the book's cache folder. Each clip is (sentence id hash, track, start, spine
  item). A 19,000-sentence novel takes about 220 KB of PSRAM.
- **Pages:** while a chapter of such a book is laid out, the parser records where each element
  id's first word lands (page, line element, word), and `Section` writes that to
  `sections/<n>.anc` next to the section file. Sections cached without it are rebuilt once.
- **Underline:** a sentence runs from its first word to the next sentence's. `EpubReadAloud` saves
  the pixels under each line of the underline and puts them back when it moves, so each sentence
  costs a fast partial refresh, not a page render. The reader's prepared next page is dropped
  when it draws.
- **Not yet:** a sentence that runs onto the next page is followed from the page it starts on.

## Audiobookshelf

Books from an Audiobookshelf server can be streamed through the T5 or downloaded to the SD card.
Either way they play through the module exactly like local books. Open it from
**Audiobooks -> Books -> Audiobookshelf**.

**Wi-Fi.** When the screen needs the server and Wi-Fi is down, it opens the Wi-Fi picker (as
the other network screens do) and carries on once connected; cancelling shows "Audiobookshelf
needs Wi-Fi" with a Connect button, and Back gives up. That connection is handed to `AbsWifi`,
which turns Wi-Fi off once nothing uses it (leaving the screen while a stream plays keeps it).
Signing out works offline. Background work with no screen to ask (streaming, progress sync of
downloaded books) connects quietly with the saved networks instead.

**HTTPS memory.** The prebuilt framework gives mbedTLS internal RAM only, and a handshake needs
~40-50 KB (a 16 KB record buffer plus working memory). With the reader running, the largest
internal block was 30 KB, and every HTTPS request failed with "SSL - Memory allocation failed".
`Abs::begin()` therefore points mbedTLS's allocator at PSRAM first (internal as fallback), as
the framework's `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC` would. A failed connection says why: name
not found (with the DNS server asked), host unreachable, certificate not trusted, or the
mbedTLS error and free internal RAM.

**Home.** Signed in, the screen opens on the library's shelves, as the server's home page has
them (`GET /api/libraries/:id/personalized`): Continue Listening, Continue Series, Recently Added,
Listen Again, a few books each with the listening progress. Under them:
- **A-Z**: every book by title (ignoring a leading The/A/An, as the server sorts), paged, with
  **Jump** to a letter;
- **Authors**: by surname, a book under each of its authors, then that author's books;
- **Search**: books whose title or author contains every word typed;
- **More**: switch library, **Refresh**, sign out.

**Podcasts.** A podcast library (`mediaType` "podcast") opens the same way, with its shelves
(Continue Listening and Newest Episodes are episodes, the others podcasts). A-Z, Authors and
Search list podcasts; opening one fetches it (`GET /api/items/:id?expanded=1`) and lists its
newest 100 episodes with date, length and the user's progress, newest first. An episode is
addressed as `<item id>/<episode id>` everywhere (shelves, the player, the recent list, the local
progress key `abs:<item>/<episode>`), which is also the tail of its progress routes (`GET`/`PATCH
/api/me/progress/:id/:episodeId`), so it streams and syncs like a book of one track. Its cover is
the podcast's. An episode downloads through the same queue as a book, into
`/Audiobooks/<podcast> - <episode>/`, and is listed on the device under that name; the
podcast's page marks episodes on the device, partly downloaded or queued.

**Offline first.** The libraries, the shelves and the whole library index are cached on the card
(`AbsLibrary`: `/.system/cache/abs/`), so the screen appears at once and A-Z, Authors and Search
work with Wi-Fi off; "Offline: showing the saved library" says so, and downloaded books open from
their `.abs.json`. With Wi-Fi up, entering the screen refreshes the shelves in the background
(the index too, at most every 10 minutes, or on Refresh), shown as "Updating..."; the screen
stays usable and swaps the new data in when it arrives. Only a first visit waits on "Loading".
The index (`AbsIndex`) keeps every string in one PSRAM pool, so a large library costs no internal
RAM; its page fetches parse JSON with a PSRAM allocator for the same reason.
`test/gb_host/abs_index_test.cpp` checks its order, authors, search and file format.

**Covers.** Shelf and list rows show each book's cover, its page a larger one. A cover is fetched
once, as a 240 px wide JPEG the server scales (`/api/items/:id/cover?width=240&format=jpeg`), and
kept in `/.system/cache/abs-covers/<item id>.jpg`, so it draws from the card at once and offline.
`AbsCovers` fetches missing ones on a long-lived task over one kept-alive connection (one TLS
handshake for a screenful), only while Wi-Fi is already up; the main loop writes them to the card,
and the screen redraws (at most every 2 s) when one it shows a placeholder for arrives. Until then
a dotted square stands in. Besides what is on screen, the whole library's missing covers are
prefetched in the background, four at a time, while the screen is open and Wi-Fi is up. A book
the server has no cover for (404) keeps the square until the next boot; any other failure (a
dropped connection is retried at once on a new one) is tried again after a minute. Delete the
folder to fetch them all again.

**Now Playing** shows the book's cover at the top left, with the title and chapter beside it. An
Audiobookshelf book uses the cached cover above (fetched when it opens, if online); a local book
uses `cover`/`folder`/`front` `.jpg`/`.png` in its folder, else its first image, else (a single
`.m4b`) the art embedded in the file (`covr`), copied once to `/.system/cache/audio-covers/`.

**Sign-in.** The server URL, username and password are entered once. The client uses the v2.26+
JWT scheme, checked against the v2.37.1 server source:
- `POST /login` with `x-return-tokens: true` returns `user.accessToken` and `user.refreshToken`.
- On a 401, `POST /auth/refresh` with `x-refresh-token` returns a new access token and a rotated
  refresh token, and the request is retried once.
- Older servers fall back to the legacy `user.token`.
- ESP-IDF 5's `esp_http_client_perform()` returns `ESP_ERR_NOT_SUPPORTED`, not `ESP_OK`, for a
  401 whose `WWW-Authenticate` is not Basic/Digest, which is every 401 from Audiobookshelf. The
  client treats that as the 401 reply it is; otherwise an expired access token (about an hour)
  showed as "Network error: ESP_ERR_NOT_SUPPORTED" and was never refreshed.

The password is never stored. The tokens are saved in `/.system/audiobookshelf.json`. A refresh
token unused for 30 days (the server default) means signing in again.

**Streaming.** `HttpAudioFile` reads a track with HTTP Range requests (`GET
/api/items/:id/file/:ino`, served by Express `sendFile`). It keeps three 128 KB blocks in PSRAM:
the audio being played, plus the MP4 sample tables elsewhere in the file. Blocks read one after
another come from a single open-ended request (`Range: bytes=N-`) kept open between them; other
misses (the MP4 tables, the first block after a seek) close that stream and are one `bytes=a-b`
request each; the next block in sequence reopens it. A fresh connection per block paid a TLS
handshake each (about a second through a Cloudflare tunnel), held streaming to ~50 KB/s and made
playback stop to buffer. A progress sync's check, save and read-back share one connection
(`Abs::KeepConnection`), closed when the sync is done.

**Pacing.** After its first 256 KB the stream is read at a steady 48 KB/s (three times a
128 kbit/s audiobook) instead of each 128 KB block at full speed. The full-speed bursts stuttered
Bluetooth output: the module's radio sits a few centimetres from the T5's Wi-Fi, and its PCM ring
holds only ~46 ms, so a stall during a burst was an underrun (a downloaded book with Wi-Fi off
played cleanly). The player logs a `Stream:` line every 20 s while streaming (rate in, both
buffers, module underruns, decode errors and heap, connections and block fetches); Device
Management -> Audio Module -> Save log to SD card writes the log history to `/audio-log.txt`.
The Audio module page is also one tap from the player (Module, next to Books).

**Skips.** The feeder keeps the last track's parsed source and its cached blocks, so a skip or
seek in the same file only seeks and opens one stream. Reading an MP4 header and its tables over
fresh connections took 12-17 s per skip on an 18-hour .m4b. Each stream start logs a `Feed:` line
(Wi-Fi, open/header and seek times).

**Link.** A frame USB will not take (`UsbSerialHost::write` fails) is resent after 20 ms rather
than at the 1 s resend timeout, which is longer than the module's buffers last; the `Stream:`
line counts resends, write errors and bad frames.

**Internal RAM.** Every open HTTP client holds its buffers until it closes, and `malloc()` serves
blocks of 4 KB or less (`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL`) from internal RAM. With 4 KB
buffers, a stream, a sync and a stale stream open together left 4-6 KB of internal RAM, and USB
(`ESP_ERR_NO_MEM`) and TLS failed. Audiobookshelf clients use `Abs::HTTP_RX_BUFFER` /
`HTTP_TX_BUFFER`, both over 4 KB so they come from PSRAM, and keep at most one stream open.

Underneath, the same
`Mp3Source`/`Mp4Source` readers run on a feeder task, so a streamed book needs no SD access.
Network errors are retried. If retries fail, playback restarts from the current position after
5 s. Wi-Fi stays on while streaming, and for 20 s after a stream ends, so a skip or seek reuses
the connection; but a streamed book paused for 3 minutes stops its stream
and lets Wi-Fi go ("Wi-Fi off while paused"); Play reconnects with the saved networks and
restarts it at the same place ("Reconnecting Wi-Fi..." until it plays).

**Manage via WiFi** (the web server, `LocalNetworkActivity`) serves on the current connection
when Wi-Fi is already up, instead of opening the picker, which disconnects to scan. Streaming and
serving at once froze the device, so the screen pauses a playing book
(`AudioPlayer::suspendForScreen()`: a stream stops and lets go of its connection) and plays it
again on leaving (`resumeAfterScreen()`). It holds an `AbsWifi` user while open, so Wi-Fi stays
up, and hands that hold to the player for 20 s on leaving, so a resumed stream does not find
Wi-Fi just turned off.

**Downloads.** A book goes into `/Audiobooks/<title>/`, together with `.abs.json` (item id,
server track order, per-track offsets, chapters, `complete`). An incomplete download is hidden
from the local list.

**The download queue** (`AbsQueue`, saved in `/.system/abs_queue.json`). **Download to device**
adds a book to the queue; it downloads in the background, whatever screen is open, while the T5
is on a charger (the BQ25896 sees external power on VBUS; the boost that powers the audio module
does not count). On the charger the T5 stays awake until the queue is done, then sleeps as usual;
unplugging pauses a charger-only download, which resumes from the card next time. The
**Downloads** page (Audiobooks page, Audiobookshelf -> More, or a queued book's page) lists the
queue with each book's state and progress; select a book to move it **Up** / **Down**, start it
**Now** (also on battery: it then keeps the T5 awake only while the page is open), or **Remove**
it (which deletes what it had downloaded). A book that fails (no Wi-Fi, server down) is tried
again after 10 minutes, or as soon as the charger is plugged in, and does not keep the T5 awake
meanwhile. The queue fetches each book's
details on a task of its own, holding a Wi-Fi share (saved networks) until its download ends.
The queue connects with the saved networks by itself (it cannot open the picker from whatever
screen is showing); when that fails, the Downloads page shows **Connect to Wi-Fi**, and **Now**
opens the picker first when Wi-Fi is down. While the picker is open the queue starts nothing,
so it does not fight the picker for the radio; once connected, failed books try again at once.

How a book downloads:
- each track is one streaming request from where the card's copy ends (`Range: bytes=N-`), so
  a download pays one TLS handshake per track; it reconnects from where it stopped when the
  connection drops (up to 5 times in a row without progress). Fetching it in 128 KB ranges on
  fresh connections cost a handshake per range and ran at ~50 KB/s through a Cloudflare tunnel;
- the network task (one long-lived task, stack in PSRAM) fills 64 KB PSRAM buffers; both are
  created at boot, because the task's control block needs internal RAM, which a long session can
  run out of ("Cannot start the download: out of memory", with the free memory);
- the main loop writes them to the card (`AbsQueue::service()` -> `AbsDownloader::service()`),
  because SD access from other tasks races the reader;
- a paused download continues from the bytes already on the card.

**Listening time.** `ListeningLog` counts the time the module plays the open book (whatever the
source) into `/.system/audio_stats.json`: a total, per day (from the RTC) and per book. For an
Audiobookshelf book it also keeps listening sessions in `/.system/abs_sessions.json`: one per book,
day and stretch of listening (a pause of 30 min or more starts a new one), with a random UUID. Each
progress push uploads up to four sessions with new time through `POST /api/session/local`, the
route the apps use for offline playback: sent again with the same id, a session's time is
replaced, so a failed upload is just sent with a later push, and time listened offline reaches the
server once a push goes out with Wi-Fi on. The server counts these sessions in its listening stats
(device "Inx Pro"). It also applies a session's position unless its progress is newer, so a push
that finds the book moved on by another device skips that book's session. Sessions need a set
clock (UTC from the time zone setting); without one only the local total counts.

**Listening stats.** Audiobooks -> **Stats** (`ListeningStatsActivity`) shows two views: **This
device** (`ListeningLog`'s counts) and **Audiobookshelf** (`GET /api/me/listening-stats`, fetched
when first shown on the shared `AbsWorker` task, Wi-Fi on demand). Each has today, the last 7 days
and the total, a bar per day for the last 14 days and the most listened books; the server view adds
its 10 recent sessions with the device they were played on. The server's reply carries whole
sessions (chapters, metadata), so it is parsed with a filter into a PSRAM-allocated document.

**Progress sync.** Downloaded and streamed copies of a book share one local progress entry
(`abs:<itemId>` in `/.system/audio_progress.txt`). It is reconciled with `GET`/`PATCH
/api/me/progress/:id` without trusting either clock:
- if the server's `lastUpdate` changed since our last sync and we have not listened since, adopt
  the server position;
- if only we listened, push our position;
- if both changed, the further position wins.

Sync happens:
- **fetch:** on opening a book, and on resuming after a pause of a minute or more (it may have
  been listened to on another device meanwhile; the server's position is adopted by the rules
  above, which shows "Position synced from Audiobookshelf");
- **push:** on pause, track change, chapter jump, stop and finish; while playing, every 15 s
  when streaming, and every 60 s for a downloaded book, but only while Wi-Fi is already on.

For a downloaded book with Wi-Fi off, an event push (pause, stop, ...) turns Wi-Fi on briefly
(`AbsWifi`) and off again; the periodic one is skipped instead, so playback alone never turns
the radio on.

Every push first reads the server's position. If another device moved the book further since the
last sync (not counting our own last push), the push is dropped and that position is adopted
instead. A push can be queued before the main loop has seen a fetch result (the first periodic
push used to leave right behind the opening fetch, carrying the T5's stale position), so without
this check it could overwrite the newer position with an older one.

**Code:**
- `src/abs/`: `AbsClient` (API and tokens), `AbsWifi` (on-demand Wi-Fi with a user count),
  `AbsLocal` (downloaded-book metadata), `AbsDownloader`.
- `src/audio/HttpAudioFile.*`.
- `src/activity/settings/AbsActivity.*`.
- The player's feeder and sync tasks, in `AudioPlayer.cpp`.

## Next stages

- A player entry outside Device Management: Home widget, or a library action on audio files.
