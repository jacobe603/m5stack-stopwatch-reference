# Audio — ES8311 codec, speaker, microphone

The StopWatch has a full audio path in both directions: a MEMS microphone in, an ES8311 codec, an
AW8737A class-D amplifier, and an 8 ohm 1 W speaker in a 1318 cavity. M5Unified drives all of it.

**Status: UNVERIFIED on hardware.** Pin assignments and API shapes below are read from the C152
datasheet and M5Unified 0.2.19 source. Nothing in this file has been run on the device yet.

---

## Hardware path

```
MEMS mic  ->  ES8311 (ADC)  ->  I2S_NUM_1  ->  ESP32-S3        [M5.Mic]
ESP32-S3  ->  I2S_NUM_0     ->  ES8311 (DAC) -> AW8737A -> speaker   [M5.Speaker]
```

| Signal | GPIO |
|---|---|
| I2S_MCLK | G18 |
| I2S_BCLK | G17 |
| I2S_LRCK / WS | G15 |
| I2S_ASDOUT (codec -> ESP) | G16 |
| I2S_DSDIN (ESP -> codec) | G21 |
| Codec control | system I2C, ES8311 at `0x18` |

Two power gates on the M5IOE1 expander, both handled by `M5.begin()`:

| Expander pin | Datasheet name | Controls |
|---|---|---|
| IO3 | `PYB_AU_EN` | ES8311 + microphone power |
| IO10 | `PYB_SPK_EN` | AW8737A amplifier enable |

## What M5Unified configures for this board

Read directly from the `board_M5StopWatch` cases in `M5Unified.cpp`:

**Speaker** — `I2S_NUM_0`, mck 18, bck 17, ws 15, data_out 21, `magnification = 4`,
44100 Hz, stereo, `buzzer = false`, `use_dac = false`.

**Microphone** — `I2S_NUM_1`, mck 18, bck 17, ws 15, data_in 16.

### The important structural detail

Speaker and mic **share MCLK, BCLK and WS** but sit on **different I2S peripherals**
(`I2S_NUM_0` vs `I2S_NUM_1`). Sharing the clock lines across two peripherals is unusual.

**UNVERIFIED and worth testing before designing around it:** whether `M5.Speaker` and `M5.Mic` can
be enabled simultaneously, or whether one must be `end()`ed before the other will `begin()`. On
several other M5 boards they are mutually exclusive and M5Unified enforces that internally. Assume
mutually exclusive until proven otherwise — build a test that starts one, then the other, and
reports what `begin()` returns.

## API

Both are off until you enable them. `M5.config()` has `internal_spk` and `internal_mic` flags,
enabled by default, but the class still needs `begin()`.

### Speaker

```cpp
M5.Speaker.begin();
M5.Speaker.setVolume(128);              // 0..255 master

M5.Speaker.tone(2000, 120);             // 2 kHz for 120 ms - non-blocking
M5.Speaker.tone(440, 200, 1);           // channel 1, so it layers with channel 0

M5.Speaker.playWav(wav_data, len);      // WAV in flash/PSRAM
M5.Speaker.playRaw(pcm, count, 16000);  // int8/uint8/int16 PCM at a sample rate

while (M5.Speaker.isPlaying()) { /* ... */ }
M5.Speaker.end();                       // releases I2S_NUM_0
```

`tone()` is the useful one for a counter app: short, non-blocking, no assets to store.

`magnification = 4` is baked into the board config, so this board is already running a 4x software
gain before the amplifier. If output clips, reduce `setVolume()` rather than fighting it.

### Microphone

```cpp
static int16_t buf[1024];
M5.Mic.begin();
if (M5.Mic.record(buf, 1024, 16000)) {  // fills buf at 16 kHz
  // record() is asynchronous - it queues the capture
}
M5.Mic.end();                           // releases I2S_NUM_1
```

`M5.Mic.isEnabled()` reports whether a data pin is configured, which on this board it is.

See `M5Unified/examples/Basic/Microphone` and `.../Advanced/Mic_FFT` for working patterns —
`Mic_FFT` is the closest thing to a reference for live analysis.

## Power

The amplifier and codec sit behind expander gates, so audio has a real idle cost. On a 450 mAh cell:

- Call `M5.Speaker.end()` / `M5.Mic.end()` when a feature is not in use, not just when the app
  closes.
- A 1 W amplifier at volume is a significant draw. Short confirmation tones are cheap; continuous
  playback is not.
- **The vibration motor is the better confirmation channel** for anything used in a rink. Audio is
  useless in that environment and drains the battery to be useless.

**UNVERIFIED:** actual current draw for idle-enabled versus playing.

## Where audio fits in this project

Honest assessment: **mostly it does not.**

- A rink is one of the loudest environments there is. A confirmation beep will not be heard.
- Acoustic shot detection via the microphone is a trap — see the parked ideas in
  `shot-counter.md`. Impulsive noise is constant and indistinguishable from a puck.
- The realistic uses are a **countdown timer alarm** (indoors, quiet) and **UI feedback during
  setup**, where the user is looking at the device anyway.

Build audio because the device has it and the repo should document it, not because the shot counter
needs it.
