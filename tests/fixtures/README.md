# State fixtures

Saved by the **released** ST Sat binaries (`dist/ST Sat 0.1.0`, `0.1.1`), hosted as VST3 and AU. Never regenerate them
with new code: they stand for the sessions people already have. `../StateCompat.cpp` loads them
(`StSatPluginTests --state-compat`, also part of the normal run).

| File (all gzip) | What |
|---|---|
| `<version>-<state>.vst3` | the component chunk a VST3 host stores |
| `<version>-<state>.au` | the `jucePluginState` data of the AU's ClassInfo |
| `<version>-user.stpreset`, `-user_mod.stpreset` | user presets saved with the header's Save button, without / with modulation |
| `released-params.csv` | every parameter: host ID, param ID, name, default, steps, unit, texts, the texts typed back in, choices, and its value after the old plug-in loaded each state |
| `released-presets.csv` | factory presets: index, name and every value that isn't the default |
| `released-host.csv` | latency per state, the AU's parameter list, the reference renders (settings, then a hash per block) |
| `released-<render>.f32` | the last 2 of a render's 128 blocks: raw floats, left then right |

The `released-*` files are from 0.1.1. 0.1.0 gave the same ones, bit for bit (only the company name differed).

States: `default`; `dense` (every parameter away from its default); `dense_audible` (the same idea, 6 bands worth hearing);
`mod` (4 bands, 21 routings from every kind of source, among them level, pan, stereo drive spread and the four tone parameters, two switched off,
random and synced LFOs, analyser, window size and selected band set); `styles0..4` (all 27 styles and 8 reverbs, channel
modes, dynamics, feedback, qualities, slopes); `preset_a` / `preset_b` (factory preset, A / B, top band selected);
`preset_saved` (after Save, larger window); `sweep000..100` (every parameter at that percentage of its range).

## What is deterministic

Everything, from a new instance: two instances, VST3 and AU, 0.1.0 and 0.1.1 give the same bits. The one thing that
differs is playing again **in the same instance** with a random LFO: its random sequence goes on instead of starting over.
So every render uses a new instance and the same number of blocks before playback.

## Exact or with a tolerance

- Optimised arm64 Mac builds (the references' own arithmetic): loaded values and every block of sound must be identical.
  Values that went through a second save or preset may be off by 2e-7, because the released versions are too (ranges without
  steps: LFO rates, envelope times). There the test compares the numbers both write to the session file, exactly.
- Other builds (Intel, Windows, Debug): values 1e-6, sound -70 dB RMS at the end of the render. The same code built for arm64
  without fused multiply-add, which is how those round, is -81 dB (`dense_44k_333`) to -129 dB off.

If a new compiler breaks "identical" in *every* render, `default` included, by less than about -80 dB, build the tag
`v0.1.1` with that compiler: if it differs in the same way, the sound engine hasn't changed.

## A new release

Build `capture/`, run it on the released bundles (they are loaded where they are, nothing gets installed or registered), add
the new `<version>-*.vst3 / .au / .stpreset` files and the version to `versions` in `StateCompat.cpp`.

    cmake -S tests/fixtures/capture -B <dir> -G Ninja -DCMAKE_BUILD_TYPE=Release -DJUCE_DIR=<JUCE>
    CFFIXED_USER_HOME=<empty folder> <dir>/capture_artefacts/Release/capture "<ST Sat.vst3>" "<ST Sat.component>" <version> <outdir>

Its clicks fit the 0.1.x editor: for a later one, check the coordinates with `<version>-editor.png`. If the parameter table
changed (parameters added at the end), keep the old one: it lists what older sessions rely on.
