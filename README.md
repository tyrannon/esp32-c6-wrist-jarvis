# A wrist computer on a bare ESP32-C6 board

This is custom firmware for a watch built from scratch on a **bare Waveshare development board**. It is not a hacked or
jailbroken smartwatch. Every screen, gesture, sound and network line below is code in this repository, flashed onto the
board over USB with Espressif's own tools.

You hold the watch face, ask a question out loud and let go. The question goes to a Mac running a personal AI
assistant ("JARVIS"). The answer comes back to the watch as text, and as speech on the watch's own speaker if voice
replies are on. A second face, the Calm glance, shows the day at one look.

**Who built it.** Kaiya Kramer designed the watch, set its rules (privacy, quiet hours, and a feature only counts
once a person can reach and use it on the real device), directed every version and field-tested it on her wrist. AI agents and helper models typed most
of the code under her direction. A lead agent split the work, checked each change and ran the tests, and a model
from a different AI company reviewed the riskiest code before anything was flashed.

## The board

| Part | What it is |
|---|---|
| Board | **Waveshare ESP32-C6-Touch-AMOLED-2.06**: [product page](https://www.waveshare.com/esp32-c6-touch-amoled-2.06.htm), [wiki](http://www.waveshare.com/wiki/ESP32-C6-Touch-AMOLED-2.06), [docs](https://docs.waveshare.com/ESP32-C6-Touch-AMOLED-2.06) |
| Chip | ESP32-C6: one RISC-V core at 160 MHz, Wi-Fi 6, about 512 KB of RAM, **no PSRAM**, 16 MB flash |
| Screen | 2.06" AMOLED, 410 x 502, capacitive touch |
| Audio | one ES8311 codec shared by the microphone and the speaker |
| Power and time | AXP2101 power chip (battery voltage and charging), PCF85063 real-time clock |

The hard part is memory. With no PSRAM, the screen, the graphics library, Wi-Fi and audio all share about 512 KB.
The draw buffer, the audio ring and the Wi-Fi buffers are each sized so they fit together (see `sdkconfig.defaults`,
where each choice is explained).

## What it does

- **Ask JARVIS from the wrist (0.6.8+).** Hold the centre of the home face for 0.6 s and speak. The watch records
  through the ES8311 microphone, then sends the clip to the Mac over the home Wi-Fi (encrypted, see below) or the USB
  cable. The Mac turns the speech into text, asks the assistant, and turns the reply into speech. The reply comes
  back as one text line plus compressed audio (IMA-ADPCM at 11,025 Hz, in records of at most 180 bytes, each with
  its own CRC, so a lost record costs only a moment of silence). The watch shows "Asking JARVIS...", "Thinking...",
  then the answer card, and plays the audio from a 16 KB lock-free ring (one writer, one reader, C11 atomics). Playback
  starts once 0.4 s is buffered and rides out up to 2 s of underrun with silence.
- **Mic and speaker never open together.** They share one codec chip, so a two-flag handshake (sequentially
  consistent atomics) keeps them apart. A host test checks it under every interleaving.
- **Quiet hours.** From 22:00 to 07:00 nothing plays; answers arrive as text only.
- **Privacy.** The spoken question is deleted once it has been answered.
- **The Calm glance (0.7.0).** Swipe up on home to raise the bottom row and tap the left button. The glance shows a
  small sun, the time and date, and up to five short lines the Mac sends: what's next, the weather, the room, how
  many things need her, and a note from JARVIS. Lines older than 3 hours dim.
- **Capture.** The BOOT button records a voice note to on-board storage (SPIFFS), which syncs to the Mac later.
- **Basics mode.** After a field test showed lag, version 0.6.7 parked the animated faces so that touch and drawing
  stay fast; the glance came back in 0.7.0 because it is static.
- **A test mode a script can drive.** Over the USB cable, `WATCH1 TEST STATE`, `TEST PRESS`, `TEST ASK` and
  `TEST PLAY` drive the same gesture and audio paths a finger does. Every version is checked on the real device
  this way before it counts as done. A clip recorded in test mode is always discarded.

## How it is built

```
watch hold ──mic──> clip (ask=1) ──Wi-Fi (vlink) or USB──> Mac
   Mac: speech-to-text -> assistant -> text-to-speech -> ANS + AUD lines
watch <──ANS text + AUD records── Mac
   watch: answer card + ADPCM decode -> ring -> speaker
```

- `main/`: the firmware. `main.c` holds the screen and the tasks; the decisions live in small pure C modules
  (`watch_ask.c`, `watch_audio.c`, `watch_nav.c`, `watch_proto.c` and others), so they can be tested on a laptop.
- `components/waveshare__esp32_c6_touch_amoled_2_06/`: Waveshare's board support package (Apache-2.0, see its
  LICENSE), copied in with one buffer-size change explained in `components/README`.
- `shared/vlink/`: the encrypted Wi-Fi link to the Mac, a Noise KKpsk0 handshake (X25519, AES-256-GCM, SHA-256)
  over TCP. The pairing keys are made on the Mac at pairing time and stored on the device; none are in this source.
- `shared/axp2101/`: the power chip's settings.
- `tests/`: host tests in plain C, built with `-Wall -Wextra -Werror` and AddressSanitizer/UBSan. The test vectors
  were generated from the Mac-side encoders and committed, so the tests need no Python (the `make_*_vectors.py`
  generators need those Mac tools, which are not included).

The Mac side (pairing, sync, speech, the assistant) is part of a private home system and is described here, not
included.

## Build and flash

You need **ESP-IDF v5.5.5** ([install guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32c6/get-started/index.html)).
LVGL 9.5.0 and the Waveshare component are fetched by the IDF Component Manager on the first build.

```sh
idf.py set-target esp32c6
idf.py build
idf.py -p <your serial port> flash monitor
```

`sdkconfig.defaults` holds every setting the firmware relies on (33 ms screen refresh, the 30-line draw buffer, the
small Wi-Fi and lwIP footprint).

Host tests (no board, no ESP-IDF; any C11 compiler with sanitizers):

```sh
sh tests/run.sh
```

## Status

Watch 0.7.0 runs on the author's wrist. Version history, newest first: 0.7.0 (the glance back under basics), 0.6.9
(fixes from code review, plus a boot-order fix found on the device), 0.6.8 (ask from the wrist), 0.6.7 (basics: speed
first), 0.6.0 to 0.6.2 (navigation), 0.5.x (the big sun, the glance, crew and day faces), 0.4.0 (encrypted Wi-Fi sync),
0.3.0 (study cards), 0.2.0 (voice capture), 0.1.0 (first boot).

## License

The watch firmware and the shared modules are MIT licensed (see `LICENSE`). Waveshare's board support package in
`components/waveshare__esp32_c6_touch_amoled_2_06/` keeps its own Apache-2.0 license.
