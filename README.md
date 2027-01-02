# ST Sat

Multiband saturation with upward + downward dynamics and per-band reverb. VST3 and AU for macOS (Apple Silicon + Intel), VST3 for Windows and Linux.
Built on [st-shell](https://github.com/davidstokarski/st-shell).

![ST Sat](docs/screenshot.png)

## Download

**[⬇ Download ST Sat for macOS (VST3 + AU)](https://github.com/davidstokarski/st-sat/releases/latest/download/ST-Sat-macOS.zip)**
· **[⬇ Download ST Sat for Windows (VST3)](https://github.com/davidstokarski/st-sat/releases/latest/download/ST-Sat-Windows.zip)**
· **[⬇ Download ST Sat for Linux (VST3)](https://github.com/davidstokarski/st-sat/releases/latest/download/ST-Sat-Linux.tar.gz)**
— or pick a version on the [Releases page](https://github.com/davidstokarski/st-sat/releases).

On macOS the zip contains `ST Sat.vst3` and `ST Sat.component`:

1. Copy `ST Sat.vst3` to `~/Library/Audio/Plug-Ins/VST3/`
2. Copy `ST Sat.component` to `~/Library/Audio/Plug-Ins/Components/`.
   The same folders in `/Library`, for every user of the Mac, work too.
3. The builds are ad-hoc signed (not notarised). If macOS blocks them, run once:
   ```bash
   sudo find /Library/Audio/Plug-Ins ~/Library/Audio/Plug-Ins -name "ST Sat.*" -exec xattr -dr com.apple.quarantine {} +
   ```
   It asks for your Mac password, which stays invisible while you type.
4. Restart your DAW.

On Windows (64-bit, VST3), extract the zip and run `Install.cmd`, or copy `ST Sat.vst3` to
`C:\Program Files\Common Files\VST3\`. The builds aren't code-signed yet: if Windows warns you, choose More info, then Run anyway.

On Linux (64-bit Intel / AMD, VST3; Ubuntu 22.04, Debian 12, Fedora 36 or newer), extract the archive and run `./install.sh`,
or copy `ST Sat.vst3` to `~/.vst3/`.

(The repository is private, so the link works when you're signed in to GitHub with access.)

## Features
- **Multiview** (header, left of the gear): every ST plug-in in the session by track — ST EQ and ST Sat side by side
  on each track's row, all editable from here (ST Sat's module: a drive per band, mix and output, over its spectrum)
- Up to 6 bands with phase-coherent Linkwitz–Riley crossovers (12/24/48 dB/oct); drag crossovers and band levels
  right on the spectrum, double-click to add a band
- 27 saturation styles across Tube, Tape, Saturation, Amp, Clip and FX, with loudness-calibrated auto gain. The tubes, tapes,
  transformers and amps are modelled on the hardware: resting points that move with the playing, tape that gives way at loud
  highs first, iron that works on the lows, supplies that sag
- Per band: Drive (rim = stereo drive spread), Dynamics (upward + downward compression / expansion with thresholds,
  ratios, attack, release, pre/post), resonant Feedback + frequency, 4-band Tone EQ, Mix, Level (rim = pan),
  stereo / mid / side / left / right processing, solo / mute / bypass
- **Space**: per-band reverb with 8 sounds (Room, Chamber, Plate, Hall, Cathedral, Spring, Ambience, Bloom), decay,
  size, pre-delay, tone, width, tail compression and ducking from this band, any band, all bands or the input
- Modulation: LFOs (tempo sync), envelope followers (input or any band), macros — drag a connector onto any knob, a crossover,
  or In, Mix, Out and Pan in the footer; drag the coloured arc or bar to change depth
- **Delta** in the footer: hear only what ST Sat adds or takes away; press and hold to listen just for that long
- The notch at the bottom of the window opens the modulation section and folds it away again, for a taller display; the spectrum runs behind it
- Oversampling 1x–8x (switched safely off the audio thread), global input / mix / output / pan
- Presets, A/B compare, undo/redo, resizable UI, native macOS menus

## Build

Expects `../st-shell` next to this repo (otherwise fetched from GitHub) and JUCE 9.0.5 in `../.st-deps/JUCE-9.0.5`
(otherwise fetched). Command Line Tools are enough.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Debug builds copy the plugins to `~/Library/Audio/Plug-Ins/{VST3,Components}`. Validate the AU with
`auval -v aufx Stst StAu`.

Tests and UI snapshots:

```bash
cmake -S . -B build -DSTSAT_BUILD_TESTS=ON && cmake --build build
./build/tests/StSatPluginTests_artefacts/Release/StSatPluginTests                     # stress tests
./build/tests/StSatPluginTests_artefacts/Release/StSatPluginTests --snapshot /tmp/snaps  # PNG renders of the UI
./build/tests/StSatDspTests_artefacts/Release/StSatDspTests --test                     # saturation styles
```

## Releasing

```bash
scripts/release.sh
```

Builds a universal binary, zips `ST Sat.vst3` + `ST Sat.component` and publishes/updates the GitHub release for the
version in `CMakeLists.txt` (bump `project(... VERSION x.y.z)` first for a new release).

## Usage tips
- Drag a band's handle up/down for its level; drag a crossover by its grip or anywhere along its line; double-click an open part
  of the display to add a band; × on the band bar removes it.
- The big knob has three parts: drag the middle for drive, the ring of ticks for the band's gain, the arc outside for the
  modulation depth. Spread / Pan works the same way: spread in the middle, pan on the ring.
- Tone is one curve with four points: drag a point up or down.
- `•••` next to Dynamics or Space opens their detail panels.
- Delta plays the processed bands minus the bands as they came in, at the global mix, output gain and pan. Input gain is on both
  sides and not heard as a difference; a band's level, pan, tone, Dynamics, Space and Auto Gain are changes and are. Presets and
  A/B leave Delta as it is, and Bypass wins over it.
- Double-click a knob, a band's handle, a crossover or a footer value to type it; Cmd-click (Ctrl-click on Windows and Linux)
  or Alt-click resets it; a right-click opens its menu; Shift-drag is fine control. The wheel moves decibels by 0.2 dB per
  notch and everything else by half a percent, with Shift a quarter of that; over the display it turns the level of the band,
  over a crossover its frequency. It leaves Oversampling alone, because that changes the latency.

## Contributing

See the shared [contributor notes](https://github.com/davidstokarski/st-shell/blob/main/CONTRIBUTING.md) in ST Shell. All PRs to `main` need approval from @davidstokarski.

## License

Copyright © 2026 David Stokarski. ST Sat is free software under the
[GNU Affero General Public License, version 3](LICENSE) (`AGPL-3.0-only`), and so is every version published before the
license was added. Use it, change it and share it: whoever gets a copy from you, changed or not, gets the same
license and the source code. There is no warranty.

The license does not cover the names "ST Sat" and "Stokarski Studios" or the ST logo (its section 7e). Pass on unchanged
copies under them, but give a changed version a name and a logo of its own.

Built on [ST Shell](https://github.com/davidstokarski/st-shell) and [JUCE](https://juce.com) (both AGPL-3.0). All licenses of
parts by others:
[THIRD-PARTY-LICENSES.txt](https://github.com/davidstokarski/st-shell/blob/main/resources/licenses/THIRD-PARTY-LICENSES.txt).
