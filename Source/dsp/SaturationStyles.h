#pragma once

// The individual saturation styles of ST Sat. Each style is a small struct with
//   prepare (Setup)   - design all filters from the actual (oversampled) rate, reset state
//   reset()           - clear state only (coefficients kept)
//   process (x, ctx)  - one sample of one channel
//   curve (x, ctx)    - static, stateless approximation of the transfer curve (UI)
// Levels are raw here; per-style unity trims and auto-gain live in SaturationCalibration.h.
//
// Tube, Tape, Saturation, Amp and the transistor / diode clippers are chains of the shell's analog parts
// (st_shell/dsp/Analog.h): solved device curves without fold-back, resting points that move, tape and iron with a memory.
// -18 dBFS RMS is their nominal level at drive 0. Soft Clip, Hard Clip and the FX are meant to be exact and stay plain maths.

#include "SaturationDetail.h"

namespace stsat::detail
{

namespace analog = st::dsp::analog;

struct Setup
{
    double fs = 48000.0;      // the rate processFrame() runs at (oversampled)
    double baseFs = 48000.0;  // host rate (fs / oversampling factor)
};

struct FrameCtx
{
    float G = 1.0f;   // drive as linear gain
    float dB = 0.0f;  // drive in dB (smoothed)
    float t = 0.0f;   // drive normalised 0..1 (0..48 dB)
    uint32_t version = 1;   // bumped whenever the drive changes (cheap coefficient-update check)
};

using SvfT = Svf::Type;

//==============================================================================
/** One or two channels of one style on their way through its chain: each call runs one part over the whole piece (at most
    64 samples), filters with their block forms, everything else sample by sample. */
template <typename Style, int channels>
struct Piece
{
    static constexpr int numChannels = channels;
    Style* s[2];
    float* x[2];
    int n;

    void filter (Svf Style::* f) const noexcept
    {
        if constexpr (channels > 1) Svf::processStereo (s[0]->*f, s[1]->*f, x[0], x[1], n);
        else                        (s[0]->*f).processMono (x[0], n);
    }
    void lowPass (OnePole Style::* f) const noexcept
    {
        if constexpr (channels > 1) OnePole::processLpStereo (s[0]->*f, s[1]->*f, x[0], x[1], n);
        else                        (s[0]->*f).processLpMono (x[0], n);
    }
    void highPass (OnePole Style::* f) const noexcept
    {
        if constexpr (channels > 1) OnePole::processHpStereo (s[0]->*f, s[1]->*f, x[0], x[1], n);
        else                        (s[0]->*f).processHpMono (x[0], n);
    }
    /** Any of the shell's analog parts with a Spec. */
    template <typename Part>
    void through (Part Style::* part, typename Part::Spec Style::* spec) const noexcept
    {
        for (int c = 0; c < channels; ++c) (s[c]->*part).run (s[c]->*spec, x[c], n);
    }
    void bend (analog::Bend Style::* b, const analog::Curve& curve) const noexcept
    {
        for (int c = 0; c < channels; ++c) (s[c]->*b).run (curve, x[c], n);
    }
    void gain (float g) const noexcept
    {
        for (int c = 0; c < channels; ++c) for (int i = 0; i < n; ++i) x[c][i] *= g;
    }
    /** fn (style of the channel, sample) -> sample */
    template <typename Fn>
    void each (Fn&& fn) const noexcept
    {
        float* const a = x[0];
        if constexpr (channels > 1)
        {
            float* const b = x[1];
            for (int i = 0; i < n; ++i) { a[i] = fn (*s[0], a[i]); b[i] = fn (*s[1], b[i]); }
        }
        else for (int i = 0; i < n; ++i) a[i] = fn (*s[0], a[i]);
    }
    /** Takes what is below the filter's corner out of the piece and into `low`; the rest stays. */
    void split (OnePole Style::* f, float (&low)[2][64]) const noexcept
    {
        for (int c = 0; c < channels; ++c) std::copy (x[c], x[c] + n, low[c]);
        if constexpr (channels > 1) OnePole::processLpStereo (s[0]->*f, s[1]->*f, low[0], low[1], n);
        else                        (s[0]->*f).processLpMono (low[0], n);
        for (int c = 0; c < channels; ++c) for (int i = 0; i < n; ++i) x[c][i] -= low[c][i];
    }
    /** ...and puts it back, through a bend of its own. */
    void join (float (&low)[2][64], float lowGain, analog::Bend Style::* b, const analog::Curve& curve, float highGain) const noexcept
    {
        for (int c = 0; c < channels; ++c)
        {
            for (int i = 0; i < n; ++i) low[c][i] *= lowGain;
            (s[c]->*b).run (curve, low[c], n);
            for (int i = 0; i < n; ++i) x[c][i] = highGain * x[c][i] + low[c][i];
        }
    }
};

/** A style only writes `template <typename P> static void chain (const P&, const FrameCtx&)`; every way of running it
    (blocks, one sample inside a feedback loop, mono, stereo) is this one chain. */
template <typename Style>
struct Chained
{
    float process (float x, const FrameCtx& c) noexcept
    {
        processBlockMono (&x, 1, c);
        return x;
    }
    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        auto& me = static_cast<Style&> (*this);
        me.sync (c);
        Style::chain (Piece<Style, 1> { { &me, nullptr }, { x, nullptr }, n }, c);
    }
    void processBlockStereo (Style& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        auto& me = static_cast<Style&> (*this);
        me.sync (c);
        r.sync (c);
        Style::chain (Piece<Style, 2> { { &me, &r }, { x0, x1 }, n }, c);
    }
    void sync (const FrameCtx&) noexcept {}
};

/** The stray capacitance behind a tube: its corner comes down as the drive goes up. */
struct Miller
{
    double from = 40000.0, range = 18000.0, fs = 48000.0;
    uint32_t seen = 0;
    void prepare (double hz, double less, double rate) noexcept { from = hz; range = less; fs = rate; seen = 0; }
    void sync (OnePole& f, const FrameCtx& c) noexcept { if (c.version != seen) { seen = c.version; f.setCutoff (from - range * c.t, fs); } }
};

//==============================================================================
// TUBE

struct CleanTriode : Chained<CleanTriode>
{
    static inline const analog::Curve tube = analog::triode();
    static constexpr float in = 0.85f;
    analog::Stage::Spec spec;
    analog::Stage stage;
    OnePole miller;
    Miller stray;

    void prepare (const Setup& s) noexcept
    {
        spec = analog::Stage::Spec::make (s.fs, tube, 0.9, 0.35, 8.0, 45.0, 0.5, 30.0);
        stray.prepare (40000.0, 18000.0, s.fs);
        reset();
    }
    void reset() noexcept { stage.reset (spec); miller.reset(); }
    void sync (const FrameCtx& c) noexcept { stray.sync (miller, c); }

    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.gain (in * c.G);
        p.through (&CleanTriode::stage, &CleanTriode::spec);
        p.lowPass (&CleanTriode::miller);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return tube.at (in * c.G * x); }
};

struct WarmValve : Chained<WarmValve>
{
    static inline const analog::Curve first = analog::triode (0.15f), second = analog::mellowTriode (0.0f, 0.95f);
    static constexpr float in = 1.45f;
    Svf preLow, postLow;
    analog::Stage::Spec spec1, spec2;
    analog::Stage stage1, stage2;
    analog::Iron::Spec ironSpec;
    analog::Iron iron;
    OnePole couple, miller;
    Miller stray;

    void prepare (const Setup& s) noexcept
    {
        preLow.set (SvfT::lowShelf, 220.0, 0.7, 3.5, s.fs);
        postLow.set (SvfT::lowShelf, 220.0, 0.7, -3.5, s.fs);
        spec1 = analog::Stage::Spec::make (s.fs, first, 0.7, 0.4, 10.0, 45.0, 0.8, 30.0);
        spec2 = analog::Stage::Spec::make (s.fs, second, 1.0, 0.25, 12.0, 48.0, 0.4, 35.0);
        ironSpec = analog::Iron::Spec::make (s.fs, 0.55, 45.0);
        couple.setCutoff (12.0, s.fs);
        stray.prepare (26000.0, 13000.0, s.fs);
        reset();
    }
    void reset() noexcept
    {
        preLow.reset(); postLow.reset(); couple.reset(); miller.reset();
        stage1.reset (spec1); stage2.reset (spec2); iron.reset (ironSpec);
    }
    void sync (const FrameCtx& c) noexcept { stray.sync (miller, c); }

    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.filter (&WarmValve::preLow);
        p.gain (in * c.G);
        p.through (&WarmValve::stage1, &WarmValve::spec1);
        p.highPass (&WarmValve::couple);
        p.through (&WarmValve::stage2, &WarmValve::spec2);
        p.through (&WarmValve::iron, &WarmValve::ironSpec);
        p.lowPass (&WarmValve::miller);
        p.filter (&WarmValve::postLow);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return second.at (first.at (in * c.G * x)); }
};

struct PushedValve : Chained<PushedValve>
{
    static inline const analog::Curve first = analog::triode (0.3f), second = analog::triode (0.0f, 1.0f), output = analog::pushPull (1.0f);
    static constexpr float in = 2.7f;
    analog::Stage::Spec spec1, spec2;
    analog::Stage stage1, stage2;
    analog::Power::Spec powerSpec;
    analog::Power power;
    analog::Iron::Spec ironSpec;
    analog::Iron iron;
    OnePole couple, miller;
    Miller stray;

    void prepare (const Setup& s) noexcept
    {
        spec1 = analog::Stage::Spec::make (s.fs, first, 0.35, 0.7, 9.0, 48.0, 0.8, 25.0);
        spec2 = analog::Stage::Spec::make (s.fs, second, 0.7, 0.4, 10.0, 45.0, 0.4, 30.0);
        powerSpec = analog::Power::Spec::make (s.fs, output, 0.9, 25.0, 260.0);
        ironSpec = analog::Iron::Spec::make (s.fs, 0.8, 55.0);
        couple.setCutoff (25.0, s.fs);
        stray.prepare (22000.0, 12000.0, s.fs);
        reset();
    }
    void reset() noexcept
    {
        couple.reset(); miller.reset();
        stage1.reset (spec1); stage2.reset (spec2); power.reset (powerSpec); iron.reset (ironSpec);
    }
    void sync (const FrameCtx& c) noexcept { stray.sync (miller, c); }

    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.gain (in * c.G);
        p.through (&PushedValve::stage1, &PushedValve::spec1);
        p.highPass (&PushedValve::couple);
        p.through (&PushedValve::stage2, &PushedValve::spec2);
        p.gain (0.8f);
        p.through (&PushedValve::power, &PushedValve::powerSpec);
        p.through (&PushedValve::iron, &PushedValve::ironSpec);
        p.lowPass (&PushedValve::miller);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return output.at (0.8f * second.at (first.at (in * c.G * x))); }
};

struct GlassRadio : Chained<GlassRadio>
{
    static inline const analog::Curve first = analog::triode (0.2f), output = analog::pentode (-0.05f, 1.15f);
    static constexpr float in = 2.0f;
    Svf hp, bell, lp;
    OnePole postLp, postHp;
    analog::Stage::Spec spec1, spec2;
    analog::Stage stage1, stage2;

    void prepare (const Setup& s) noexcept
    {
        hp.set (SvfT::highpass, 320.0, 0.65, 0.0, s.fs);
        bell.set (SvfT::bell, 1700.0, 1.0, 7.0, s.fs);
        lp.set (SvfT::lowpass, 4800.0, 0.85, 0.0, s.fs);
        postLp.setCutoff (6500.0, s.fs);
        postHp.setCutoff (180.0, s.fs);
        spec1 = analog::Stage::Spec::make (s.fs, first, 0.6, 0.5, 6.0, 45.0, 0.6, 20.0);
        spec2 = analog::Stage::Spec::make (s.fs, output, 0.5, 0.35, 6.0, 45.0, 0.3, 20.0);
        reset();
    }
    void reset() noexcept
    {
        hp.reset(); bell.reset(); lp.reset(); postLp.reset(); postHp.reset();
        stage1.reset (spec1); stage2.reset (spec2);
    }
    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.filter (&GlassRadio::hp); p.filter (&GlassRadio::bell); p.filter (&GlassRadio::lp);
        p.gain (in * c.G);
        p.through (&GlassRadio::stage1, &GlassRadio::spec1);
        p.through (&GlassRadio::stage2, &GlassRadio::spec2);
        p.lowPass (&GlassRadio::postLp);
        p.highPass (&GlassRadio::postHp);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return output.at (first.at (in * c.G * x)); }
};

struct PentodeEdge : Chained<PentodeEdge>
{
    static inline const analog::Curve tube = analog::pentode (0.12f, 1.2f);
    static constexpr float in = 0.95f;
    Svf preHi, preMid, postHi;
    analog::Stage::Spec spec;
    analog::Stage stage;
    analog::Power::Spec screenSpec;
    analog::Power screen;          // the screen grid's supply gives way like a small power stage's

    void prepare (const Setup& s) noexcept
    {
        preHi.set (SvfT::highShelf, 2400.0, 0.7, 6.0, s.fs);
        preMid.set (SvfT::bell, 1000.0, 0.8, 2.0, s.fs);
        postHi.set (SvfT::highShelf, 2400.0, 0.7, -4.5, s.fs);
        spec = analog::Stage::Spec::make (s.fs, tube, 0.55, 0.3, 6.0, 45.0, 0.5, 20.0);
        screenSpec = analog::Power::Spec::make (s.fs, analog::pushPull (1.7f), 0.7, 6.0, 110.0);
        reset();
    }
    void reset() noexcept { preHi.reset(); preMid.reset(); postHi.reset(); stage.reset (spec); screen.reset (screenSpec); }

    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.filter (&PentodeEdge::preHi); p.filter (&PentodeEdge::preMid);
        p.gain (in * c.G);
        p.through (&PentodeEdge::stage, &PentodeEdge::spec);
        p.through (&PentodeEdge::screen, &PentodeEdge::screenSpec);
        p.filter (&PentodeEdge::postHi);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return tube.at (in * c.G * x); }
};

//==============================================================================
// TAPE
// Record EQ -> four depths of coating (highs only fit on the surface, which saturates first) -> playback EQ, head bump, gap.
// The record EQ makes up for what the deeper layers don't hold, so small signals come back flat and loud highs do not.

struct SoftTape : Chained<SoftTape>
{
    static constexpr float in = 0.5f;
    Svf record, playback, bump, gap;
    analog::Magnetic::Spec spec;
    analog::Magnetic tape;

    static analog::Magnetic::Spec coating (double fs) noexcept
    {
        return analog::Magnetic::Spec::make (fs, { 1.5f, 1.05f, 0.72f, 0.45f }, { 0.42f, 0.27f, 0.19f, 0.12f },
                                             { 0.0, 14000.0, 7000.0, 3500.0 }, 0.3, 14000.0, 0.05);
    }
    void prepare (const Setup& s) noexcept
    {
        spec = coating (s.fs);
        record.set (SvfT::highShelf, 5200.0, 0.55, 9.0, s.fs);
        playback.set (SvfT::highShelf, 4800.0, 0.55, -5.2, s.fs);
        bump.set (SvfT::bell, 62.0, 0.9, 1.4, s.fs);
        gap.set (SvfT::lowpass, 24000.0, 0.62, 0.0, s.fs);
        reset();
    }
    void reset() noexcept { record.reset(); playback.reset(); bump.reset(); gap.reset(); tape.reset (spec); }

    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.gain (in * c.G);
        p.filter (&SoftTape::record);
        p.through (&SoftTape::tape, &SoftTape::spec);
        p.filter (&SoftTape::playback); p.filter (&SoftTape::bump); p.filter (&SoftTape::gap);
    }
    static float curve (float x, const FrameCtx& c) noexcept { static const auto s = coating (96000.0); return s.at (in * c.G * x); }
};

struct HotTape : Chained<HotTape>
{
    static constexpr float in = 1.05f;
    Svf record, playback, bump, dip, gap;
    analog::Magnetic::Spec spec;
    analog::Magnetic tape;
    analog::Iron::Spec ironSpec;
    analog::Iron iron;                  // the machine's output transformer

    static analog::Magnetic::Spec coating (double fs) noexcept
    {
        return analog::Magnetic::Spec::make (fs, { 1.7f, 1.1f, 0.7f, 0.4f }, { 0.4f, 0.28f, 0.2f, 0.12f },
                                             { 0.0, 10000.0, 5000.0, 2500.0 }, 0.45, 9000.0, 0.12);
    }
    void prepare (const Setup& s) noexcept
    {
        spec = coating (s.fs);
        record.set (SvfT::highShelf, 4200.0, 0.55, 11.0, s.fs);
        playback.set (SvfT::highShelf, 4200.0, 0.55, -7.0, s.fs);
        bump.set (SvfT::bell, 55.0, 1.2, 2.5, s.fs);
        dip.set (SvfT::bell, 140.0, 1.0, -1.2, s.fs);
        gap.set (SvfT::lowpass, 19000.0, 0.62, 0.0, s.fs);
        ironSpec = analog::Iron::Spec::make (s.fs, 0.6, 50.0);
        reset();
    }
    void reset() noexcept
    {
        record.reset(); playback.reset(); bump.reset(); dip.reset(); gap.reset();
        tape.reset (spec); iron.reset (ironSpec);
    }
    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.gain (in * c.G);
        p.filter (&HotTape::record);
        p.through (&HotTape::tape, &HotTape::spec);
        p.through (&HotTape::iron, &HotTape::ironSpec);
        p.filter (&HotTape::playback); p.filter (&HotTape::bump); p.filter (&HotTape::dip); p.filter (&HotTape::gap);
    }
    static float curve (float x, const FrameCtx& c) noexcept { static const auto s = coating (96000.0); return s.at (in * c.G * x); }
};

struct WornCassette : Chained<WornCassette>
{
    static constexpr float in = 1.3f;
    OnePole hp;
    Svf record, playback, gap, box;
    analog::Magnetic::Spec spec;
    analog::Magnetic tape;
    // what is left of the oxide: the level flickers a little with it, so there is grit on the sound and none in the pauses
    OnePole grainHp, grainLp;
    uint32_t seed = 1;

    static analog::Magnetic::Spec coating (double fs) noexcept
    {
        return analog::Magnetic::Spec::make (fs, { 1.9f, 1.1f, 0.65f, 0.35f }, { 0.36f, 0.29f, 0.22f, 0.13f },
                                             { 14000.0, 5500.0, 2800.0, 1400.0 }, 0.6, 4500.0, 0.15);
    }
    void prepare (const Setup& s) noexcept
    {
        spec = coating (s.fs);
        hp.setCutoff (45.0, s.fs);
        record.set (SvfT::highShelf, 2600.0, 0.55, 12.0, s.fs);
        playback.set (SvfT::highShelf, 2600.0, 0.55, -9.5, s.fs);
        gap.set (SvfT::lowpass, 9800.0, 0.68, 0.0, s.fs);
        box.set (SvfT::bell, 420.0, 0.8, 1.5, s.fs);
        grainHp.setCutoff (30.0, s.fs);
        grainLp.setCutoff (900.0, s.fs);
        grainGain = 0.015f * (float) std::sqrt (s.fs / 96000.0);
        reset();
    }
    void reset() noexcept
    {
        hp.reset(); record.reset(); playback.reset(); gap.reset(); box.reset(); grainHp.reset(); grainLp.reset();
        tape.reset (spec);
        seed = 0x2545F491u;
    }
    float grain() noexcept
    {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        return 1.0f + grainGain * (float) grainHp.hp (grainLp.lp ((double) (int32_t) seed * (4.0 / 2147483648.0)));
    }
    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.highPass (&WornCassette::hp);
        p.filter (&WornCassette::record);
        p.gain (in * c.G);
        p.through (&WornCassette::tape, &WornCassette::spec);
        p.each ([] (WornCassette& s, float x) { return x * s.grain(); });
        p.filter (&WornCassette::playback); p.filter (&WornCassette::gap); p.filter (&WornCassette::box);
    }
    static float curve (float x, const FrameCtx& c) noexcept { static const auto s = coating (96000.0); return s.at (in * c.G * x); }

    float grainGain = 0.0f;
};

//==============================================================================
// SATURATION

struct GentleGlow : Chained<GentleGlow>
{
    static inline const analog::Curve shape = analog::gentle (0.22f);
    static constexpr float in = 0.5f;
    analog::Bend bend;

    void prepare (const Setup&) noexcept { reset(); }
    void reset() noexcept { bend.reset (shape); }

    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.gain (in * c.G);
        p.bend (&GentleGlow::bend, shape);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return shape.at (in * c.G * x); }
};

struct Dense : Chained<Dense>
{
    static inline const analog::Curve first = analog::soft (-0.08f, 0.75f), second = analog::mellowTriode (0.0f, 0.6f), third = analog::pushPull (0.75f);
    static constexpr float in = 0.85f;
    Svf preLow, postLow;
    analog::Bend one;
    analog::Stage::Spec spec;
    analog::Stage two;
    analog::Power::Spec glueSpec;
    analog::Power glue;
    OnePole couple, smooth;

    void prepare (const Setup& s) noexcept
    {
        preLow.set (SvfT::lowShelf, 300.0, 0.7, 2.5, s.fs);
        postLow.set (SvfT::lowShelf, 300.0, 0.7, -2.5, s.fs);
        spec = analog::Stage::Spec::make (s.fs, second, 0.45, 0.3, 10.0, 45.0, 0.5, 30.0);
        glueSpec = analog::Power::Spec::make (s.fs, third, 1.2, 15.0, 180.0);
        couple.setCutoff (12.0, s.fs);
        smooth.setCutoff (17000.0, s.fs);
        reset();
    }
    void reset() noexcept
    {
        preLow.reset(); postLow.reset(); couple.reset(); smooth.reset();
        one.reset (first); two.reset (spec); glue.reset (glueSpec);
    }
    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.filter (&Dense::preLow);
        p.gain (in * c.G);
        p.bend (&Dense::one, first);
        p.highPass (&Dense::couple);
        p.through (&Dense::two, &Dense::spec);
        p.lowPass (&Dense::smooth);
        p.through (&Dense::glue, &Dense::glueSpec);
        p.filter (&Dense::postLow);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return third.at (second.at (first.at (in * c.G * x))); }
};

struct IronTransformer : Chained<IronTransformer>
{
    static inline const analog::Curve winding = analog::soft (0.05f, 2.1f);
    static constexpr float in = 1.0f;
    analog::Iron::Spec spec;
    analog::Iron iron;
    analog::Bend out;
    Svf ring;                           // the windings' own resonance, far up

    void prepare (const Setup& s) noexcept
    {
        spec = analog::Iron::Spec::make (s.fs, 1.9, 90.0, 0.45, 0.06);
        ring.set (SvfT::highShelf, 13000.0, 0.8, 0.8, s.fs);
        reset();
    }
    void reset() noexcept { iron.reset (spec); out.reset (winding); ring.reset(); }

    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.gain (in * c.G);
        p.through (&IronTransformer::iron, &IronTransformer::spec);
        p.bend (&IronTransformer::out, winding);
        p.filter (&IronTransformer::ring);
    }
    static float curve (float x, const FrameCtx& c) noexcept
    {
        static const auto s = analog::Iron::Spec::make (96000.0, 1.9, 90.0, 0.45, 0.06);
        return winding.at (s.core.at (in * c.G * x));
    }
};

struct ConsoleBus : Chained<ConsoleBus>
{
    static inline const analog::Curve classA = analog::silicon (0.0f, 3.4f), rails = analog::pushPull (1.15f);
    static constexpr float in = 1.05f;
    analog::Iron::Spec ironSpec;
    analog::Iron iron;                  // the input transformer
    analog::Stage::Spec spec;
    analog::Stage stage;
    analog::Bend out;
    float prev = 0.0f, slewStep = 1.0f, invSlewStep = 1.0f;

    void prepare (const Setup& s) noexcept
    {
        ironSpec = analog::Iron::Spec::make (s.fs, 0.9, 60.0);
        spec = analog::Stage::Spec::make (s.fs, classA, 1.2, 0.15, 8.0, 45.0, 0.4, 30.0);
        slewStep = (float) (2.0 * kPi * 20000.0 / s.fs);   // full-scale 20 kHz sine just reaches the slew limit
        invSlewStep = 1.0f / slewStep;
        reset();
    }
    void reset() noexcept { iron.reset (ironSpec); stage.reset (spec); out.reset (rails); prev = 0.0f; }

    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.gain (in * c.G);
        p.through (&ConsoleBus::iron, &ConsoleBus::ironSpec);
        p.through (&ConsoleBus::stage, &ConsoleBus::spec);
        p.each ([] (ConsoleBus& s, float a)
        {
            s.prev += s.slewStep * fastTanh ((a - s.prev) * s.invSlewStep);   // soft slew-rate limiting (rate independent)
            return s.prev;
        });
        p.bend (&ConsoleBus::out, rails);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return rails.at (classA.at (in * c.G * x)); }
};

//==============================================================================
// AMP  (lows below the split bypass the preamp gain chain -> tight low end)

struct CleanCombo : Chained<CleanCombo>
{
    static inline const analog::Curve tube = analog::triode (0.0f, 0.8f), output = analog::pushPull (0.95f), bottom = analog::soft (0.05f, 0.5f);
    static constexpr float in = 0.8f;
    OnePole splitter, couple;
    Svf bright, mid, post;
    analog::Stage::Spec spec;
    analog::Stage pre;
    analog::Power::Spec powerSpec;
    analog::Power power;
    analog::Bend low;

    void prepare (const Setup& s) noexcept
    {
        splitter.setCutoff (110.0, s.fs);
        couple.setCutoff (60.0, s.fs);
        bright.set (SvfT::highShelf, 2500.0, 0.7, 4.0, s.fs);
        mid.set (SvfT::bell, 450.0, 0.8, -3.0, s.fs);
        post.set (SvfT::lowpass, 11000.0, 0.6, 0.0, s.fs);
        spec = analog::Stage::Spec::make (s.fs, tube, 0.7, 0.35, 7.0, 45.0, 0.5, 20.0);
        powerSpec = analog::Power::Spec::make (s.fs, output, 0.4, 20.0, 220.0);
        reset();
    }
    void reset() noexcept
    {
        splitter.reset(); couple.reset(); bright.reset(); mid.reset(); post.reset();
        pre.reset (spec); power.reset (powerSpec); low.reset (bottom);
    }
    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        float lows[2][64];
        p.gain (in * c.G);
        p.split (&CleanCombo::splitter, lows);
        p.filter (&CleanCombo::bright);
        p.through (&CleanCombo::pre, &CleanCombo::spec);
        p.highPass (&CleanCombo::couple);
        p.filter (&CleanCombo::mid);
        p.through (&CleanCombo::power, &CleanCombo::powerSpec);
        p.filter (&CleanCombo::post);
        p.join (lows, 1.0f, &CleanCombo::low, bottom, 1.0f);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return output.at (tube.at (in * c.G * x)); }
};

struct CrunchStack : Chained<CrunchStack>
{
    static inline const analog::Curve first = analog::triode(), second = analog::triode (-0.35f), output = analog::pushPull (0.9f), bottom = analog::soft (0.05f, 0.45f);
    OnePole splitter, cpl1, mil1, cpl2, mil2;
    Svf preMid, toneMid, toneHi, post;
    analog::Stage::Spec spec1, spec2;
    analog::Stage stage1, stage2;
    analog::Power::Spec powerSpec;
    analog::Power power;
    analog::Bend low;

    void prepare (const Setup& s) noexcept
    {
        splitter.setCutoff (160.0, s.fs);
        cpl1.setCutoff (90.0, s.fs);  mil1.setCutoff (12000.0, s.fs);
        cpl2.setCutoff (45.0, s.fs);  mil2.setCutoff (9000.0, s.fs);
        preMid.set (SvfT::bell, 750.0, 0.9, 5.0, s.fs);
        toneMid.set (SvfT::bell, 480.0, 0.7, -4.0, s.fs);
        toneHi.set (SvfT::highShelf, 2800.0, 0.7, 3.0, s.fs);
        post.set (SvfT::lowpass, 7500.0, 0.7, 0.0, s.fs);
        spec1 = analog::Stage::Spec::make (s.fs, first, 0.8, 0.35, 5.0, 40.0, 0.6, 12.0);
        spec2 = analog::Stage::Spec::make (s.fs, second, 0.9, 0.4, 6.0, 45.0, 0.0, 12.0);
        powerSpec = analog::Power::Spec::make (s.fs, output, 0.6, 20.0, 250.0);
        reset();
    }
    void reset() noexcept
    {
        splitter.reset(); cpl1.reset(); mil1.reset(); cpl2.reset(); mil2.reset();
        preMid.reset(); toneMid.reset(); toneHi.reset(); post.reset();
        stage1.reset (spec1); stage2.reset (spec2); power.reset (powerSpec); low.reset (bottom);
    }
    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        float lows[2][64];
        p.gain (c.G);
        p.split (&CrunchStack::splitter, lows);
        p.filter (&CrunchStack::preMid);
        p.gain (2.5f);
        p.through (&CrunchStack::stage1, &CrunchStack::spec1);
        p.highPass (&CrunchStack::cpl1); p.lowPass (&CrunchStack::mil1);
        p.gain (-2.2f);
        p.through (&CrunchStack::stage2, &CrunchStack::spec2);
        p.highPass (&CrunchStack::cpl2); p.lowPass (&CrunchStack::mil2);
        p.filter (&CrunchStack::toneMid); p.filter (&CrunchStack::toneHi);
        p.gain (-1.0f);
        p.through (&CrunchStack::power, &CrunchStack::powerSpec);
        p.filter (&CrunchStack::post);
        p.join (lows, 3.2f, &CrunchStack::low, bottom, 0.55f);
    }
    static float curve (float x, const FrameCtx& c) noexcept
    {
        return 0.55f * output.at (-second.at (-2.2f * first.at (2.5f * c.G * x)));
    }
};

struct LeadStack : Chained<LeadStack>
{
    static inline const analog::Curve first = analog::triode(), second = analog::triode (-0.4f), third = analog::triode (0.1f),
                                      output = analog::pushPull (0.85f), bottom = analog::soft (0.05f, 0.35f);
    OnePole splitter, cpl1, mil1, cpl2, mil2, cpl3, mil3;
    Svf preMid, toneMid, presence, post;
    analog::Stage::Spec spec1, spec2, spec3;
    analog::Stage stage1, stage2, stage3;
    analog::Power::Spec powerSpec;
    analog::Power power;
    analog::Bend low;

    void prepare (const Setup& s) noexcept
    {
        splitter.setCutoff (180.0, s.fs);
        cpl1.setCutoff (120.0, s.fs); mil1.setCutoff (11000.0, s.fs);
        cpl2.setCutoff (60.0, s.fs);  mil2.setCutoff (8000.0, s.fs);
        cpl3.setCutoff (40.0, s.fs);  mil3.setCutoff (7000.0, s.fs);
        preMid.set (SvfT::bell, 850.0, 1.0, 4.0, s.fs);
        toneMid.set (SvfT::bell, 520.0, 0.8, -3.0, s.fs);
        presence.set (SvfT::bell, 1500.0, 0.9, 2.0, s.fs);
        post.set (SvfT::lowpass, 6500.0, 0.7, 0.0, s.fs);
        spec1 = analog::Stage::Spec::make (s.fs, first, 0.8, 0.3, 5.0, 40.0, 0.6, 10.0);
        spec2 = analog::Stage::Spec::make (s.fs, second, 0.9, 0.3, 6.0, 40.0, 0.0, 10.0);
        spec3 = analog::Stage::Spec::make (s.fs, third, 0.9, 0.3, 8.0, 45.0, 0.4, 15.0);
        powerSpec = analog::Power::Spec::make (s.fs, output, 0.9, 15.0, 300.0);
        reset();
    }
    void reset() noexcept
    {
        splitter.reset(); cpl1.reset(); mil1.reset(); cpl2.reset(); mil2.reset(); cpl3.reset(); mil3.reset();
        preMid.reset(); toneMid.reset(); presence.reset(); post.reset();
        stage1.reset (spec1); stage2.reset (spec2); stage3.reset (spec3); power.reset (powerSpec); low.reset (bottom);
    }
    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        float lows[2][64];
        p.gain (c.G);
        p.split (&LeadStack::splitter, lows);
        p.filter (&LeadStack::preMid);
        p.gain (3.0f);
        p.through (&LeadStack::stage1, &LeadStack::spec1);
        p.highPass (&LeadStack::cpl1); p.lowPass (&LeadStack::mil1);
        p.gain (-3.2f);
        p.through (&LeadStack::stage2, &LeadStack::spec2);
        p.highPass (&LeadStack::cpl2); p.lowPass (&LeadStack::mil2);
        p.gain (-2.5f);
        p.through (&LeadStack::stage3, &LeadStack::spec3);
        p.highPass (&LeadStack::cpl3); p.lowPass (&LeadStack::mil3);
        p.filter (&LeadStack::toneMid);
        p.through (&LeadStack::power, &LeadStack::powerSpec);
        p.filter (&LeadStack::presence); p.filter (&LeadStack::post);
        p.join (lows, 5.5f, &LeadStack::low, bottom, 0.5f);
    }
    static float curve (float x, const FrameCtx& c) noexcept
    {
        return 0.5f * output.at (third.at (-2.5f * second.at (-3.2f * first.at (3.0f * c.G * x))));
    }
};

struct BassRig : Chained<BassRig>
{
    static inline const analog::Curve tube = analog::triode (0.0f, 0.65f), grit = analog::diodes (0.55f);
    OnePole splitter;
    Svf growl, post, scoop;
    analog::Power::Spec compSpec;
    analog::Power comp;                 // the big bottles: they give way slowly and stay round
    analog::Stage::Spec spec;
    analog::Stage bottles;
    analog::Bend dirt;

    void prepare (const Setup& s) noexcept
    {
        splitter.setCutoff (250.0, s.fs);
        growl.set (SvfT::bell, 900.0, 1.0, 3.0, s.fs);
        post.set (SvfT::lowpass, 4200.0, 0.7, 0.0, s.fs);
        scoop.set (SvfT::bell, 450.0, 0.7, -2.5, s.fs);
        spec = analog::Stage::Spec::make (s.fs, tube, 0.5, 0.25, 12.0, 45.0, 0.4, 35.0);
        compSpec = analog::Power::Spec::make (s.fs, analog::pushPull (1.2f), 0.7, 15.0, 180.0);
        reset();
    }
    void reset() noexcept
    {
        splitter.reset(); growl.reset(); post.reset(); scoop.reset();
        bottles.reset (spec); comp.reset (compSpec); dirt.reset (grit);
    }
    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        float lows[2][64];
        p.gain (c.G);
        p.split (&BassRig::splitter, lows);
        p.filter (&BassRig::growl);
        p.gain (5.0f);
        p.bend (&BassRig::dirt, grit);
        p.filter (&BassRig::post);
        for (int ch = 0; ch < P::numChannels; ++ch)
        {
            auto& s = *p.s[ch];
            s.bottles.run (s.spec, lows[ch], p.n);
            s.comp.run (s.compSpec, lows[ch], p.n);
            for (int i = 0; i < p.n; ++i) p.x[ch][i] = lows[ch][i] + 0.55f * p.x[ch][i];
        }
        p.filter (&BassRig::scoop);
    }
    static float curve (float x, const FrameCtx& c) noexcept
    {
        const float u = c.G * x;
        return 0.5f * tube.at (u) + 0.28f * grit.at (5.0f * u);
    }
};

struct FuzzPedal : Chained<FuzzPedal>
{
    static inline const analog::Curve q1 = analog::germanium (0.0f, 0.9f), q2 = analog::silicon (0.0f, 1.2f), bottom = analog::soft (0.05f, 0.3f);
    OnePole splitter, couple;
    Svf post, tone;
    analog::Stage::Spec spec1, spec2;
    analog::Stage stage1, stage2;
    analog::Bend low;

    void prepare (const Setup& s) noexcept
    {
        splitter.setCutoff (100.0, s.fs);
        couple.setCutoff (40.0, s.fs);
        post.set (SvfT::lowpass, 5500.0, 0.7, 0.0, s.fs);
        tone.set (SvfT::highShelf, 2500.0, 0.7, -3.0, s.fs);
        // a small cap into a starved base: loud notes shut the first transistor, and it opens again as they let go
        spec1 = analog::Stage::Spec::make (s.fs, q1, 0.5, 0.3, 6.0, 45.0);
        spec2 = analog::Stage::Spec::make (s.fs, q2, 0.8, 0.2, 4.0, 40.0);
        reset();
    }
    void reset() noexcept
    {
        splitter.reset(); couple.reset(); post.reset(); tone.reset();
        stage1.reset (spec1); stage2.reset (spec2); low.reset (bottom);
    }
    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        float lows[2][64];
        p.gain (c.G);
        p.split (&FuzzPedal::splitter, lows);
        p.gain (9.0f);
        p.through (&FuzzPedal::stage1, &FuzzPedal::spec1);
        p.highPass (&FuzzPedal::couple);
        p.gain (5.0f);
        p.through (&FuzzPedal::stage2, &FuzzPedal::spec2);
        p.filter (&FuzzPedal::post); p.filter (&FuzzPedal::tone);
        p.join (lows, 2.0f, &FuzzPedal::low, bottom, 0.7f);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return 0.7f * q2.at (5.0f * q1.at (9.0f * c.G * x)); }
};

//==============================================================================
// CLIP

struct SoftClip
{
    void prepare (const Setup&) noexcept {}
    void reset() noexcept {}
    static float curve (float x, const FrameCtx& c) noexcept { return kneeClipSym (1.2f * c.G * x, 0.65f, 0.45f); }
    float process (float x, const FrameCtx& c) const noexcept { return curve (x, c); }
    void processBlockMono (float* x, int n, const FrameCtx& c) const noexcept
    {
        using namespace st::dsp;
        const Float4 vk = four (1.2f * c.G), vt = four (0.65f), k2 = four (0.45f * 0.45f), z = four (0.0f);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, kneeClip4 (vk * load4 (x + i), vt, vt, k2, z));
        for (; i < n; ++i) x[i] = curve (x[i], c);
    }
    void processBlockStereo (const SoftClip&, float* x0, float* x1, int n, const FrameCtx& c) const noexcept
    {
        processBlockMono (x0, n, c); processBlockMono (x1, n, c);
    }
};

struct HardClip
{
    void prepare (const Setup&) noexcept {}
    void reset() noexcept {}
    static float curve (float x, const FrameCtx& c) noexcept { return kneeClipSym (c.G * x, 1.0f, 0.015f); }
    float process (float x, const FrameCtx& c) const noexcept { return curve (x, c); }
    void processBlockMono (float* x, int n, const FrameCtx& c) const noexcept
    {
        using namespace st::dsp;
        const Float4 vk = four (c.G), vt = four (1.0f), k2 = four (0.015f * 0.015f), z = four (0.0f);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, kneeClip4 (vk * load4 (x + i), vt, vt, k2, z));
        for (; i < n; ++i) x[i] = curve (x[i], c);
    }
    void processBlockStereo (const HardClip&, float* x0, float* x1, int n, const FrameCtx& c) const noexcept
    {
        processBlockMono (x0, n, c); processBlockMono (x1, n, c);
    }
};

struct DiodePair : Chained<DiodePair>
{
    static inline const analog::Curve pair = analog::diodes (0.6f);
    analog::Bend bend;
    OnePole rc;

    void prepare (const Setup& s) noexcept { rc.setCutoff (18000.0, s.fs); reset(); }
    void reset() noexcept { bend.reset (pair); rc.reset(); }

    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.gain (c.G);
        p.bend (&DiodePair::bend, pair);
        p.lowPass (&DiodePair::rc);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return pair.at (c.G * x); }
};

struct Silicon : Chained<Silicon>
{
    static inline const analog::Curve q1 = analog::silicon (0.0f, 1.5f), q2 = analog::silicon (0.0f, 1.6f);
    static constexpr float in = 1.1f;
    OnePole couple, bw;
    analog::Stage::Spec spec1, spec2;
    analog::Stage stage1, stage2;

    void prepare (const Setup& s) noexcept
    {
        couple.setCutoff (20.0, s.fs);
        bw.setCutoff (20000.0, s.fs);
        spec1 = analog::Stage::Spec::make (s.fs, q1, 0.9, 0.15, 2.0, 40.0, 0.3, 15.0);
        spec2 = analog::Stage::Spec::make (s.fs, q2, 0.9, 0.15, 2.0, 40.0, 0.3, 15.0);
        reset();
    }
    void reset() noexcept { couple.reset(); bw.reset(); stage1.reset (spec1); stage2.reset (spec2); }

    template <typename P> static void chain (const P& p, const FrameCtx& c) noexcept
    {
        p.gain (in * c.G);
        p.through (&Silicon::stage1, &Silicon::spec1);
        p.highPass (&Silicon::couple);
        p.gain (-1.1f);
        p.through (&Silicon::stage2, &Silicon::spec2);
        p.gain (-1.0f);
        p.lowPass (&Silicon::bw);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return -q2.at (-1.1f * q1.at (in * c.G * x)); }
};

//==============================================================================
// FX

struct FullWave
{
    OnePole dc;

    void prepare (const Setup& s) noexcept { dc.setCutoff (12.0, s.fs); reset(); }
    void reset() noexcept { dc.reset(); }

    static float core (float x, float G) noexcept
    {
        const float u = G * x;
        return asymAlg (rootSat (std::sqrt (u * u + 1.0e-6f) - 1.0e-3f), 0.2f, 0.2f);
    }

    float process (float x, const FrameCtx& c) noexcept { return (float) dc.hp (core (x, c.G)); }
    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const Float4 vg = four (c.G), v2 = four (0.2f);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            const Float4 u = vg * load4 (x + i);
            store4 (x + i, asymAlg4 (rootSat4 (squareRoot (u * u + four (1.0e-6f)) - four (1.0e-3f)), v2, v2));
        }
        for (; i < n; ++i) x[i] = core (x[i], c.G);
        dc.processHpMono (x, n);
    }
    void processBlockStereo (FullWave& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const Float4 vg = four (c.G), v2 = four (0.2f);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            const Float4 u0 = vg * load4 (x0 + i), u1 = vg * load4 (x1 + i);
            store4 (x0 + i, asymAlg4 (rootSat4 (squareRoot (u0 * u0 + four (1.0e-6f)) - four (1.0e-3f)), v2, v2));
            store4 (x1 + i, asymAlg4 (rootSat4 (squareRoot (u1 * u1 + four (1.0e-6f)) - four (1.0e-3f)), v2, v2));
        }
        for (; i < n; ++i) { x0[i] = core (x0[i], c.G); x1[i] = core (x1[i], c.G); }
        OnePole::processHpStereo (dc, r.dc, x0, x1, n);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return core (x, c.G); }
};

struct HalfWave
{
    OnePole dc;

    void prepare (const Setup& s) noexcept { dc.setCutoff (12.0, s.fs); reset(); }
    void reset() noexcept { dc.reset(); }

    static float core (float x, float G) noexcept
    {
        return asymAlg (smax (G * x, 1.0e-3f) - 5.0e-4f, 0.4f, 0.4f);
    }

    float process (float x, const FrameCtx& c) noexcept { return (float) dc.hp (core (x, c.G)); }
    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const Float4 vg = four (c.G), v4 = four (0.4f), k2 = four (1.0e-6f), vo = four (5.0e-4f);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, asymAlg4 (smax4 (vg * load4 (x + i), k2) - vo, v4, v4));
        for (; i < n; ++i) x[i] = core (x[i], c.G);
        dc.processHpMono (x, n);
    }
    void processBlockStereo (HalfWave& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const Float4 vg = four (c.G), v4 = four (0.4f), k2 = four (1.0e-6f), vo = four (5.0e-4f);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, asymAlg4 (smax4 (vg * load4 (x0 + i), k2) - vo, v4, v4));
            store4 (x1 + i, asymAlg4 (smax4 (vg * load4 (x1 + i), k2) - vo, v4, v4));
        }
        for (; i < n; ++i) { x0[i] = core (x0[i], c.G); x1[i] = core (x1[i], c.G); }
        OnePole::processHpStereo (dc, r.dc, x0, x1, n);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return core (x, c.G); }
};

struct Wavefold
{
    OnePole dc;
    float gTaper = 1.0f, biasPhase = 0.0f, sinBias = 0.0f;
    uint32_t seen = 0;

    void prepare (const Setup& s) noexcept { dc.setCutoff (12.0, s.fs); seen = 0; reset(); }
    void reset() noexcept { dc.reset(); }
    void sync (const FrameCtx& c) noexcept
    {
        if (c.version != seen)
        {
            seen = c.version;
            constexpr float halfPi = 1.57079632679f;
            gTaper = halfPi * 1.1f * std::pow (c.G, 0.7f);
            biasPhase = halfPi * 0.15f * c.t;
            sinBias = fastSin (biasPhase);
        }
    }

    static float core (float x, const FrameCtx& c) noexcept
    {
        constexpr float halfPi = 1.57079632679f;
        const float b = 0.15f * c.t;                       // asymmetric fold grows with drive
        const float u = 1.1f * std::pow (c.G, 0.7f) * x;   // gentler drive taper (folds multiply fast)
        return (fastSin (halfPi * (u + b)) - fastSin (halfPi * b)) * (1.0f / halfPi);
    }

    float process (float x, const FrameCtx& c) noexcept
    {
        sync (c);
        constexpr float invHalfPi = 1.0f / 1.57079632679f;
        const float y = (fastSin (gTaper * x + biasPhase) - sinBias) * invHalfPi;
        return (float) dc.hp (y);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        sync (c);
        constexpr float invHalfPi = 1.0f / 1.57079632679f;
        const Float4 vg = four (gTaper), vb = four (biasPhase), vs = four (sinBias), vi = four (invHalfPi);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, (fastSin4 (vg * load4 (x + i) + vb) - vs) * vi);
        for (; i < n; ++i) x[i] = (fastSin (gTaper * x[i] + biasPhase) - sinBias) * invHalfPi;
        dc.processHpMono (x, n);
    }

    void processBlockStereo (Wavefold& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        sync (c); r.sync (c);
        constexpr float invHalfPi = 1.0f / 1.57079632679f;
        const Float4 vg = four (gTaper), vb = four (biasPhase), vs = four (sinBias), vi = four (invHalfPi);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, (fastSin4 (vg * load4 (x0 + i) + vb) - vs) * vi);
            store4 (x1 + i, (fastSin4 (vg * load4 (x1 + i) + vb) - vs) * vi);
        }
        for (; i < n; ++i)
        {
            x0[i] = (fastSin (gTaper * x0[i] + biasPhase) - sinBias) * invHalfPi;
            x1[i] = (fastSin (gTaper * x1[i] + biasPhase) - sinBias) * invHalfPi;
        }
        OnePole::processHpStereo (dc, r.dc, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept { return core (x, c); }
};

struct Sputter
{
    Env env;
    OnePole dc;
    float kcOff = 0.0f;

    void prepare (const Setup& s) noexcept { env.set (1.0, 300.0, s.fs); dc.setCutoff (12.0, s.fs); kcOff = kneeClipOff (0.6f, 0.75f, 0.08f); reset(); }
    void reset() noexcept { env.reset(); dc.reset(); }

    static float shape (float u, float e, float t, float off) noexcept
    {
        const float dz = (0.06f + 0.22f * t) * e;
        const float k = 0.15f * dz + 1.0e-6f;
        const float d = smax (u - dz, k) - smax (-u - 1.4f * dz, k) - (smax (-dz, k) - smax (-1.4f * dz, k));
        return kneeClip (2.0f * d, 0.6f, 0.75f, 0.08f, off);
    }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float e = env.tick (std::abs (1.5f * x)) * c.G;
        return (float) dc.hp (shape (1.5f * c.G * x, e, c.t, kcOff));
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        const float g = c.G, t = c.t, off = kcOff;
        for (int i = 0; i < n; ++i)
        {
            const float u = 1.5f * x[i];
            const float e = env.tick (std::abs (u)) * g;
            x[i] = shape (u * g, e, t, off);
        }
        dc.processHpMono (x, n);
    }

    void processBlockStereo (Sputter& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        const float g = c.G, t = c.t, off = kcOff;
        for (int i = 0; i < n; ++i)
        {
            const float u0 = 1.5f * x0[i], u1 = 1.5f * x1[i];
            const float e0 = env.tick (std::abs (u0)) * g, e1 = r.env.tick (std::abs (u1)) * g;
            x0[i] = shape (u0 * g, e0, t, off);
            x1[i] = shape (u1 * g, e1, t, off);
        }
        OnePole::processHpStereo (dc, r.dc, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept { return shape (1.5f * c.G * x, 1.5f * c.G * 0.7f, c.t, kneeClipOff (0.6f, 0.75f, 0.08f)); }
};

struct Smear
{
    Env env;
    OnePole slow, smudge, dc;
    double piOverFs = 0.0, fcMax = 9000.0;

    void prepare (const Setup& s) noexcept
    {
        env.set (4.0, 120.0, s.fs);
        slow.setCutoff (35.0, s.fs);
        dc.setCutoff (12.0, s.fs);
        piOverFs = kPi / s.fs;
        fcMax = std::min (9000.0, 0.45 * s.fs);
        reset();
    }

    void reset() noexcept { env.reset(); slow.reset(); smudge.reset(); dc.reset(); }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float u = 1.5f * c.G * x;
        const float e = env.tick (std::abs (u));
        const float b = 0.35f * e + 0.5f * (float) slow.lp (u);
        const float y = algSat (u + b) - algSat (b);
        smudge.setG (fastTan (piOverFs * fcMax / (1.0 + 4.0 * e)));
        const float s = (float) smudge.lp (y);
        return (float) dc.hp (0.55f * y + 0.45f * s);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = 1.5f * c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, four (k) * load4 (x + i));
        for (; i < n; ++i) x[i] *= k;
        float lo[64];
        std::copy (x, x + n, lo);
        slow.processLpMono (lo, n);
        const double pf = piOverFs * fcMax;
        for (i = 0; i < n; ++i)
        {
            const float u = x[i];
            const float e = env.tick (std::abs (u));
            const float b = 0.35f * e + 0.5f * lo[i];
            const float y = algSat (u + b) - algSat (b);
            smudge.setG (fastTan (pf / (1.0 + 4.0 * e)));
            x[i] = 0.55f * y + 0.45f * (float) smudge.lp (y);
        }
        dc.processHpMono (x, n);
    }

    void processBlockStereo (Smear& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = 1.5f * c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, four (k) * load4 (x0 + i)); store4 (x1 + i, four (k) * load4 (x1 + i)); }
        for (; i < n; ++i) { x0[i] *= k; x1[i] *= k; }
        float lo0[64], lo1[64];
        std::copy (x0, x0 + n, lo0); std::copy (x1, x1 + n, lo1);
        OnePole::processLpStereo (slow, r.slow, lo0, lo1, n);
        const double pf = piOverFs * fcMax;
        for (i = 0; i < n; ++i)
        {
            const float u0 = x0[i], u1 = x1[i];
            const float e0 = env.tick (std::abs (u0)), e1 = r.env.tick (std::abs (u1));
            const float b0 = 0.35f * e0 + 0.5f * lo0[i], b1 = 0.35f * e1 + 0.5f * lo1[i];
            const float y0 = algSat (u0 + b0) - algSat (b0), y1 = algSat (u1 + b1) - algSat (b1);
            smudge.setG (fastTan (pf / (1.0 + 4.0 * e0)));
            r.smudge.setG (fastTan (pf / (1.0 + 4.0 * e1)));
            x0[i] = 0.55f * y0 + 0.45f * (float) smudge.lp (y0);
            x1[i] = 0.55f * y1 + 0.45f * (float) r.smudge.lp (y1);
        }
        OnePole::processHpStereo (dc, r.dc, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        const float u = 1.5f * c.G * x;
        const float b = 0.35f * std::abs (u) * 0.5f;
        return algSat (u + b) - algSat (b);
    }
};

struct RateCrush
{
    double fs = 48000.0, baseFs = 48000.0;
    double phase = 1.0, inc = 1.0;
    float held = 0.0f, levels = 2048.0f, invLevels = 1.0f / 2048.0f, inGain = 1.0f;
    uint32_t seen = 0;

    void prepare (const Setup& s) noexcept { fs = s.fs; baseFs = s.baseFs; seen = 0; reset(); }
    void setBaseRate (double b) noexcept { baseFs = b; seen = 0; }
    void reset() noexcept { phase = 1.0; held = 0.0f; }

    void update (const FrameCtx& c) noexcept
    {
        seen = c.version;
        const double ratio = 1.5 * std::exp2 (4.0 * c.t);                 // hold 1.5x .. 24x the base period
        inc = std::min (1.0, baseFs / (ratio * fs));
        levels = (float) std::exp2 (11.0 - 7.5 * c.t);                      // ~12 bit .. ~4.5 bit
        invLevels = 1.0f / levels;
        inGain = 1.0f + 2.0f * c.t;
    }

    static float quant (float v, float levels, float invLevels) noexcept
    {
        return std::floor (v * levels + 0.5f) * invLevels;
    }

    float process (float x, const FrameCtx& c) noexcept
    {
        if (c.version != seen) update (c);
        phase += inc;
        if (phase >= 1.0)
        {
            phase -= 1.0;
            held = quant (algSat (inGain * x), levels, invLevels);
        }
        return held;
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        if (c.version != seen) update (c);
        double ph = phase;
        float h = held;
        const double d = inc;
        const float ig = inGain, lv = levels, ilv = invLevels;
        for (int i = 0; i < n; ++i)
        {
            ph += d;
            if (ph >= 1.0) { ph -= 1.0; h = quant (algSat (ig * x[i]), lv, ilv); }
            x[i] = h;
        }
        phase = ph; held = h;
    }

    void processBlockStereo (RateCrush& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        processBlockMono (x0, n, c);
        r.processBlockMono (x1, n, c);
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        const float levels = std::exp2 (11.0f - 7.5f * c.t);
        return quant (algSat ((1.0f + 2.0f * c.t) * x), levels, 1.0f / levels);
    }
};

//==============================================================================

constexpr int kNumStylesInternal = 27;

/** All style instances for one channel; dispatch by index. */
struct StyleBank
{
    CleanTriode s0; WarmValve s1; PushedValve s2; GlassRadio s3; PentodeEdge s4;
    SoftTape s5; HotTape s6; WornCassette s7;
    GentleGlow s8; Dense s9; IronTransformer s10; ConsoleBus s11;
    CleanCombo s12; CrunchStack s13; LeadStack s14; BassRig s15; FuzzPedal s16;
    SoftClip s17; HardClip s18; DiodePair s19; Silicon s20;
    FullWave s21; HalfWave s22; Wavefold s23; Sputter s24; Smear s25; RateCrush s26;

    template <typename Fn>
    void forAll (Fn&& fn)
    {
        fn (s0); fn (s1); fn (s2); fn (s3); fn (s4); fn (s5); fn (s6); fn (s7); fn (s8); fn (s9);
        fn (s10); fn (s11); fn (s12); fn (s13); fn (s14); fn (s15); fn (s16); fn (s17); fn (s18);
        fn (s19); fn (s20); fn (s21); fn (s22); fn (s23); fn (s24); fn (s25); fn (s26);
    }

    template <typename Fn>
    void with (int i, Fn&& fn)
    {
        switch (i)
        {
            case 0:  fn (s0);  break;  case 1:  fn (s1);  break;  case 2:  fn (s2);  break;
            case 3:  fn (s3);  break;  case 4:  fn (s4);  break;  case 5:  fn (s5);  break;
            case 6:  fn (s6);  break;  case 7:  fn (s7);  break;  case 8:  fn (s8);  break;
            case 9:  fn (s9);  break;  case 10: fn (s10); break;  case 11: fn (s11); break;
            case 12: fn (s12); break;  case 13: fn (s13); break;  case 14: fn (s14); break;
            case 15: fn (s15); break;  case 16: fn (s16); break;  case 17: fn (s17); break;
            case 18: fn (s18); break;  case 19: fn (s19); break;  case 20: fn (s20); break;
            case 21: fn (s21); break;  case 22: fn (s22); break;  case 23: fn (s23); break;
            case 24: fn (s24); break;  case 25: fn (s25); break;  default: fn (s26); break;
        }
    }

    /** fn (style i here, style i of the other channel's bank); returns what it returns. */
    template <typename Fn>
    auto withBoth (int i, StyleBank& o, Fn&& fn)
    {
        switch (i)
        {
            case 0:  return fn (s0, o.s0);    case 1:  return fn (s1, o.s1);    case 2:  return fn (s2, o.s2);
            case 3:  return fn (s3, o.s3);    case 4:  return fn (s4, o.s4);    case 5:  return fn (s5, o.s5);
            case 6:  return fn (s6, o.s6);    case 7:  return fn (s7, o.s7);    case 8:  return fn (s8, o.s8);
            case 9:  return fn (s9, o.s9);    case 10: return fn (s10, o.s10);  case 11: return fn (s11, o.s11);
            case 12: return fn (s12, o.s12);  case 13: return fn (s13, o.s13);  case 14: return fn (s14, o.s14);
            case 15: return fn (s15, o.s15);  case 16: return fn (s16, o.s16);  case 17: return fn (s17, o.s17);
            case 18: return fn (s18, o.s18);  case 19: return fn (s19, o.s19);  case 20: return fn (s20, o.s20);
            case 21: return fn (s21, o.s21);  case 22: return fn (s22, o.s22);  case 23: return fn (s23, o.s23);
            case 24: return fn (s24, o.s24);  case 25: return fn (s25, o.s25);  default: return fn (s26, o.s26);
        }
    }

    void prepare (const Setup& s) noexcept { forAll ([&] (auto& st) { st.prepare (s); }); }
    void reset (int i) noexcept { with (i, [] (auto& st) { st.reset(); }); }
    void resetAll() noexcept { forAll ([] (auto& st) { st.reset(); }); }

    float process (int i, float x, const FrameCtx& c) noexcept
    {
        switch (i)
        {
            case 0:  return s0.process (x, c);   case 1:  return s1.process (x, c);
            case 2:  return s2.process (x, c);   case 3:  return s3.process (x, c);
            case 4:  return s4.process (x, c);   case 5:  return s5.process (x, c);
            case 6:  return s6.process (x, c);   case 7:  return s7.process (x, c);
            case 8:  return s8.process (x, c);   case 9:  return s9.process (x, c);
            case 10: return s10.process (x, c);  case 11: return s11.process (x, c);
            case 12: return s12.process (x, c);  case 13: return s13.process (x, c);
            case 14: return s14.process (x, c);  case 15: return s15.process (x, c);
            case 16: return s16.process (x, c);  case 17: return s17.process (x, c);
            case 18: return s18.process (x, c);  case 19: return s19.process (x, c);
            case 20: return s20.process (x, c);  case 21: return s21.process (x, c);
            case 22: return s22.process (x, c);  case 23: return s23.process (x, c);
            case 24: return s24.process (x, c);  case 25: return s25.process (x, c);
            default: return s26.process (x, c);
        }
    }

    static float curve (int i, float x, const FrameCtx& c) noexcept
    {
        switch (i)
        {
            case 0:  return CleanTriode::curve (x, c);      case 1:  return WarmValve::curve (x, c);
            case 2:  return PushedValve::curve (x, c);      case 3:  return GlassRadio::curve (x, c);
            case 4:  return PentodeEdge::curve (x, c);      case 5:  return SoftTape::curve (x, c);
            case 6:  return HotTape::curve (x, c);          case 7:  return WornCassette::curve (x, c);
            case 8:  return GentleGlow::curve (x, c);       case 9:  return Dense::curve (x, c);
            case 10: return IronTransformer::curve (x, c);  case 11: return ConsoleBus::curve (x, c);
            case 12: return CleanCombo::curve (x, c);       case 13: return CrunchStack::curve (x, c);
            case 14: return LeadStack::curve (x, c);        case 15: return BassRig::curve (x, c);
            case 16: return FuzzPedal::curve (x, c);        case 17: return SoftClip::curve (x, c);
            case 18: return HardClip::curve (x, c);         case 19: return DiodePair::curve (x, c);
            case 20: return Silicon::curve (x, c);          case 21: return FullWave::curve (x, c);
            case 22: return HalfWave::curve (x, c);         case 23: return Wavefold::curve (x, c);
            case 24: return Sputter::curve (x, c);          case 25: return Smear::curve (x, c);
            default: return RateCrush::curve (x, c);
        }
    }
};

} // namespace stsat::detail
