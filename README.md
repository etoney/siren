# Siren: Vocal Polish That Lures Them In

A Castle Danger Music Company insert effect (VST3 / AU, built with JUCE). Put it **first on a vocal track**: it polishes the recorded voice for the mix, and **The Oracle** tells you what to fix at the mic next time you record. The vocal sibling of [Kraken](https://github.com/etoney/kraken).

![Siren](https://raw.githubusercontent.com/etoney/siren/screenshots/gui.png)

## The chain (in signal order)
| Stage | What it does |
|---|---|
| **Cleanup** | Low cut (24 dB/oct, 20-300 Hz) and **Pops**: a plosive tamer that ducks only the band under 200 Hz while a P / B blast pushes the lows far above the voice's own low/mid balance. Each with its own switch |
| **De-Mud** | STFT suppressor (linked L/R). **Depth**: ducks narrow peaks that stand out of a fine (+-160 Hz minimum, so harmonics are never mistaken for bumps) vs broad spectral envelope, 120 Hz-12 kHz. **Mud**: dynamic cut of 180-550 Hz when it sits too far over the 1-4 kHz band (~0.5 s average). **Sharp** sets the fine envelope's width |
| **De-Ess** | Dynamic high shelf (no split-band phase smear) driven by the S band vs the whole voice; **Freq** 3-10 kHz; **Hear Esses** plays the detector band |
| **Leveler** | **Peaks**: RMS compressor riding over the 2 s level. **Ride**: slow phrase-level gain toward the 4 s average, held still between lines. Automatic make-up keeps the long-term loudness |
| **Sculpt** | Chest (160 Hz bell), Box (420 Hz cut), Presence (4 kHz bell), Air (11 kHz shelf) |
| **Polish** | **Heat**: unity-gain soft saturation with a little asymmetry. **Scream** mode: de-esser threshold rides above the scream's steady sizzle, De-Mud eases off above 1.5 kHz, Heat pre-emphasises 2.5 kHz |
| **In / Out** | Input, Mix, Output, meters, and **Hear Removed** (only what Pops + De-Mud + De-Ess take out) |

Latency: 2048 samples at 44.1/48 kHz, 4096 at 88.2/96 kHz, 8192 above (reported to the host). With every stage off Siren is a clean delay (nulls at -130 dB).

## The Oracle
It measures the raw input (the recording) and lights eight lamps, each with what it heard and the usual fix at the mic:

| Lamp | Measured from |
|---|---|
| **Level** | Clipping (3+ samples at full scale) and the average singing level |
| **Room** | The tail 150 ms after each line ends (decaying, not a steady floor), plus boxiness (250-500 Hz vs 1-2 kHz) |
| **Noise** | The steady floor 300-450 ms after a line ends |
| **Hum** | How much of that floor sits in narrow bands at 50/60/100/120/150/180 Hz |
| **Distance** | 125-250 Hz vs 500 Hz-1 kHz (proximity boom), with pops for "too close" and room tails for "too far"; also shown as a gauge |
| **Esses** | 10 ms frames where the band above 4.5 kHz carries the frame, and how loud they are vs the voice |
| **Pops** | Frames where the band under 120 Hz suddenly carries the frame |
| **Printed** | Long decaying tails 450 ms after lines (reverb), echoes, stereo side energy, and a YIN pitch track: hard tuning holds notes dead still on a semitone grid |

**Auto-Set** listens for 8 s of singing, then sets Low Cut, Pops, De-Mud depth and mud, De-Ess amount and frequency (under the loudest 1/3-octave band of the S sounds), and Sculpt.

The thresholds were set on simulated vocals (`test/voice_sim.h`: a glottal pulse through vowel formants with vibrato, S / T / P consonants and phrase gaps, with switchable proximity, distance, boxiness, ringing, room, reverb, delay, stereo effects, hiss, hum, clipping, hard tuning and screaming) and should be checked on real recordings. A naturally deep voice reads a bit "close" on the gauge; the lamp only goes red with pops too.

## Building
```
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --target Siren_VST3   # Siren_AU on macOS
cmake --build build --target siren_dsp_test && ./build/siren_dsp_test      # DSP + Oracle checks (no JUCE)
cmake --build build --target SirenSnapshot                                 # plugin checks + gui.png
```
CI (`.github/workflows/build.yml`) builds universal macOS VST3 + AU and Windows VST3, runs the tests, builds the signed + notarized `.pkg` (when the Apple secrets are set) and the Windows `.exe` installer, test-installs both, and on `main` publishes them to the `downloads-macos` / `downloads-windows` branches. No standalone app.

Castle Danger Music Company. We make music.
