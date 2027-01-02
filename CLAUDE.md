# ST Sat — guide for agents

ST Sat is the **reference plugin** for the ST family and is built on the shared module in `../st-shell`
(https://github.com/davidstokarski/st-shell). Before changing anything, read the shell docs:

- `../st-shell/CLAUDE.md` — non-negotiables (design, real-time safety, native menus, verification)
- `../st-shell/docs/DESIGN.md` — the visual language this plugin defines
- `../st-shell/docs/ARCHITECTURE.md` — processor / editor / threading patterns
- `../st-shell/docs/EXAMPLES.md` — map of where each pattern lives in this repo

Plugin-specific notes:

- Parameters: `Source/Params.*` (IDs are permanent — never rename them). Per-band IDs are `b<n>_<suffix>`.
- DSP: `Source/dsp/Engine.*` (oversampling → crossover → bands → Space → sum). Saturation styles in
  `Source/dsp/Saturation*`, built from the shell's analog parts (`st_shell/dsp/Analog.h`: Stage, Power, Magnetic, Iron, Bend; ST DC,
  ST Comp, ST AG and ST Vox use its `Colour`); `StSatDspTests --analog` measures how they move; if a style's processing changes, regenerate `SaturationCalibration.h`
  (`StSatDspTests --calibrate --write`).
- UI: `Source/ui/MultibandDisplay.*` (display), `Source/ui/Panels.*` (band bar, popovers, footer), `Source/PluginEditor.*`.
  The display fills the window down to the footer; the modulation tiles float over it and fold away with the footer's
  notch (`DrawerNotch`, `StSatEditor::setModulationOpen`, kept in `uiState` as `modulationOpen`; closed by default).
- Modulated crossovers: each is a modulation zone (`MultibandDisplay::CrossoverZone`, over its grip) that the shell's binder and trails
  find; the display itself takes the drops. The grip stays at the parameter, the coloured line shows the split now, the bar its range.
  Adding or removing a band moves the routings along (`StSatProcessor::remapRoutings`).
- In, Mix, Out and Pan in the footer are `st::NumberBox`es, which take modulation by themselves (bar and dot below the number, trails
  down from the tiles).
  While Mix is modulated (`GlobalSettings::mixMoves`) its dry side stays the split's sum at 0 %; only Mix set to 0 % and Bypass play the plain input.
- Delta (`delta`, kept by presets and A / B): `Engine` subtracts `cleanSum`, the bands before they are processed (`BandProcessor::addInputTo`),
  at the global mix stage. With Delta off nothing of it runs and the sound is bit for bit what it was; keep it that way.
- Mouse: handles and crossovers follow the pointer (`st::PointerTrail`), a band's open area, a depth bar and the wheel use the shell's speeds
  (`st_shell/ui/Gestures.h`). No numbers of its own here. The wheel stays with the band or crossover it began on while the pointer
  rests (`MultibandDisplay::turnedOrAt`), and the band panel does not slide under it then. Handles and crossovers are typed, reset and
  right-clicked like knobs; a handle hands its field and its menu to the ring of the band panel's big knob (`typeLevel`, `showLevelMenu`).
- Verify: `StSatPluginTests` (stress), `StSatPluginTests --snapshot <dir>` (look at the PNGs), `auval -v aufx Stst StAu`.
  Website videos: `StSatPluginTests --video <dir> [scene ...]` (`tests/VideoRender.cpp`, on the shell's
  `st_shell/testing/st_video.h`): scenes drum-bus, vocal-space.
- Release: `scripts/release.sh` (universal build → GitHub release zip with the .vst3 and .component).
- Anything reusable belongs in st-shell, not here.
- Multiview: `Source/ui/Strip.*` (`SatStrip`, ST Sat's module in the shell's `st::MultiView`, returned by
  `StSatProcessor::createStripView`). Other ST plug-ins (ST EQ) render it off screen and forward the mouse, so it
  uses knobs only. The editor opens the multiview from the header button.
