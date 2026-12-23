#include "Saturation.h"
#include "SaturationStyles.h"
#include "SaturationCalibration.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <vector>

namespace stsat
{

//==============================================================================
// Style catalogue (index order is the parameter order - append only!)

static const StyleInfo kStyles[] = {
    { "Clean Triode",     "Tube",       "One triode stage: transparent, mostly 2nd harmonic that grows into held notes." },
    { "Warm Valve",       "Tube",       "Two triodes into an output transformer: thick 2nd harmonic, full lows, softened top." },
    { "Pushed Valve",     "Tube",       "Hot triode pair and power stage on a sagging supply: blooms, leans and compresses." },
    { "Glass Radio",      "Tube",       "Band-limited, nasal midrange through a small tube output stage." },
    { "Pentode Edge",     "Tube",       "Pentode-style sharper knee with screen compression: forward, biting upper mids." },
    { "Soft Tape",        "Tape",       "Fast, well-biased tape: clean when quiet, rounded peaks, loud highs give way first." },
    { "Hot Tape",         "Tape",       "Tape hit hard: head bump, magnetic memory, loud highs melt into the surface." },
    { "Worn Cassette",    "Tape",       "Slow, narrow tape with heavy HF squash and grit on the sound - no wow, no hiss." },
    { "Gentle Glow",      "Saturation", "Gives way from the start and never flattens: subtle density and sheen." },
    { "Dense",            "Saturation", "Three soft stages with slow glue compression: thick, dense and forward." },
    { "Iron Transformer", "Saturation", "Core saturation that only the lows can cause: weighty, tight, open on top." },
    { "Console Bus",      "Saturation", "Input transformer, class-A line amp, soft slew limit and rails: punchy, sticky." },
    { "Clean Combo",      "Amp",        "Bright clean amp channel with push-pull power stage; breaks up only when pushed." },
    { "Crunch Stack",     "Amp",        "Mid-pushed two-stage preamp into a sagging power amp: classic crunch." },
    { "Lead Stack",       "Amp",        "Three-stage high-gain preamp, smooth top and sustaining compression." },
    { "Bass Rig",         "Amp",        "Split bass amp: round tube lows, growling driven mids." },
    { "Fuzz Pedal",       "Amp",        "Two-transistor fuzz with starved bias: square, spitty, gated tails." },
    { "Soft Clip",        "Clip",       "Wide-knee symmetric clipper: rounds peaks, odd harmonics." },
    { "Hard Clip",        "Clip",       "Transparent until the ceiling, then brick-wall clipping." },
    { "Diode Pair",       "Clip",       "Asymmetric diode clipper: logarithmic, never quite flat, even + odd." },
    { "Silicon",          "Clip",       "Two transistor stages with exponential knees and hard rails: crisp and bright." },
    { "Full Wave",        "FX",         "Full-wave rectifier: octave-up, hollow, aggressive." },
    { "Half Wave",        "FX",         "Half-wave rectifier: strong even harmonics, buzzy and lopsided." },
    { "Wavefold",         "FX",         "Sine wavefolder: folds peaks back on themselves into rich metallic overtones." },
    { "Sputter",          "FX",         "Envelope-tracking dead zone: crackles, sputters and gates as notes decay." },
    { "Smear",            "FX",         "Envelope and LF-driven bias with dynamic smudge filter: blurred, intermodulated." },
    { "Rate Crush",       "FX",         "Sample-and-hold relative to the host rate plus bit reduction." },
};

static_assert (std::size (kStyles) == (size_t) detail::kNumStylesInternal);
static_assert (calib::kNumStyles == detail::kNumStylesInternal);

int getNumStyles() noexcept { return (int) std::size (kStyles); }

const StyleInfo& getStyleInfo (int index) noexcept
{
    return kStyles[(size_t) juce::jlimit (0, getNumStyles() - 1, index)];
}

juce::StringArray getStyleNames()
{
    juce::StringArray names;
    for (auto& s : kStyles)
        names.add (s.name);
    return names;
}

juce::StringArray getStyleCategories()
{
    juce::StringArray cats;
    for (auto& s : kStyles)
        cats.addIfNotAlreadyThere (s.category);
    return cats;
}

//==============================================================================
namespace
{
    inline float dbToGain (float db) noexcept { return std::exp (db * 0.1151292546f); }

    /** Auto-gain compensation in dB for style s at drive dB (linear interpolation of the table). */
    inline float autoGainDb (int s, float driveDb) noexcept
    {
        const float pos = juce::jlimit (0.0f, (float) (calib::kNumDrivePoints - 1), driveDb / calib::kDriveStepDb);
        const int i0 = juce::jmin ((int) pos, calib::kNumDrivePoints - 2);
        const float f = pos - (float) i0;
        return calib::kAutoGainDb[s][i0] + f * (calib::kAutoGainDb[s][i0 + 1] - calib::kAutoGainDb[s][i0]);
    }

    inline detail::FrameCtx makeCtx (float dB) noexcept
    {
        detail::FrameCtx c;
        c.dB = dB;
        c.G = dbToGain (dB);
        c.t = juce::jlimit (0.0f, 1.0f, dB / Saturator::maxDriveDb);
        return c;
    }
}

struct Saturator::Impl
{
    detail::Setup setup;
    int numChannels = 0;
    std::vector<detail::StyleBank> banks;   // one bank of all styles per channel
    std::vector<detail::OnePole> dcBlock;   // final DC removal per channel
    st::dsp::BlockPolePlan dcPlan;
    st::dsp::BlockSectionPlan fbPlan;
    double fbA1 = -1.0e9, fbA2 = -1.0e9, fbA3 = -1.0e9, fbM0 = -1.0e9, fbM1 = -1.0e9, fbM2 = -1.0e9;

    const st::dsp::BlockSectionPlan& getFbPlan (const st::dsp::Svf& f) noexcept
    {
        const auto& c = f.getCoefficients();
        if (! juce::exactlyEqual (c.a1, fbA1) || ! juce::exactlyEqual (c.a2, fbA2) || ! juce::exactlyEqual (c.a3, fbA3)
            || ! juce::exactlyEqual (c.m0, fbM0) || ! juce::exactlyEqual (c.m1, fbM1) || ! juce::exactlyEqual (c.m2, fbM2))
        {
            fbA1 = c.a1; fbA2 = c.a2; fbA3 = c.a3; fbM0 = c.m0; fbM1 = c.m1; fbM2 = c.m2;
            fbPlan = st::dsp::BlockSectionPlan::fromSvf (c.a1, c.a2, c.a3, c.m0, c.m1, c.m2);
        }
        return fbPlan;
    }

    int current = 0, previous = 0;
    bool fading = false;
    float fadePos = 0.0f, fadeInc = 1.0f;

    double driveDb = 0.0, driveCoef = 1.0;
    detail::FrameCtx ctx = makeCtx (0.0f);
    float autoMix = 0.0f, autoCoef = 1.0f;
    int osFactor = 1;
    float antiDenormal = 1.0e-20f;   // -400 dB, sign alternates every frame: keeps filter states out of denormals

    float styleGain (int s, float dB, bool bypass) const noexcept
    {
        if (bypass)
            return 1.0f;
        return dbToGain (calib::kUnityTrimDb[s] + autoMix * autoGainDb (s, dB));
    }

    /** styleGain() while nothing moves: worked out once. */
    float settledGain (int s, float dB, bool bypass) noexcept
    {
        if (s != gainStyle || ! juce::exactlyEqual (dB, gainDrive) || ! juce::exactlyEqual (autoMix, gainMix) || bypass != gainBypass)
        {
            gainStyle = s; gainDrive = dB; gainMix = autoMix; gainBypass = bypass;
            gainValue = styleGain (s, dB, bypass);
        }
        return gainValue;
    }
    int gainStyle = -1;
    float gainDrive = 0.0f, gainMix = 0.0f, gainValue = 1.0f;
    bool gainBypass = false;
};

Saturator::Saturator() : impl (std::make_unique<Impl>()) {}
Saturator::~Saturator() = default;

Saturator::Saturator (Saturator&& o) noexcept
    : impl (std::move (o.impl)),
      requestedStyle (o.requestedStyle.load()),
      targetDriveDb (o.targetDriveDb.load()),
      autoGain (o.autoGain.load()),
      oversamplingFactor (o.oversamplingFactor.load()),
      calibrationBypass (o.calibrationBypass.load())
{
}

Saturator& Saturator::operator= (Saturator&& o) noexcept
{
    impl = std::move (o.impl);
    requestedStyle.store (o.requestedStyle.load());
    targetDriveDb.store (o.targetDriveDb.load());
    autoGain.store (o.autoGain.load());
    oversamplingFactor.store (o.oversamplingFactor.load());
    calibrationBypass.store (o.calibrationBypass.load());
    return *this;
}

void Saturator::prepare (double sampleRate, int, int numChannels)
{
    auto& d = *impl;
    d.osFactor = juce::jmax (1, oversamplingFactor.load());
    d.setup.fs = sampleRate;
    d.setup.baseFs = sampleRate / (double) d.osFactor;
    d.numChannels = juce::jmax (1, numChannels);

    d.banks.clear();
    d.banks.resize ((size_t) d.numChannels);   // value-initialised in place (a bank is ~10 kB)
    d.dcBlock.assign ((size_t) d.numChannels, detail::OnePole {});

    for (auto& b : d.banks)
        b.prepare (d.setup);
    for (auto& f : d.dcBlock)
        f.setCutoff (5.0, sampleRate);
    {
        const double g = d.dcBlock[0].G;
        d.dcPlan.set (1.0 - 2.0 * g, 2.0 * g, g - 1.0, 1.0 - g);
    }

    d.fadeInc = (float) (1.0 / (crossfadeSeconds * sampleRate));
    d.driveCoef = 1.0 - std::exp (-1.0 / (0.25 * driveSmoothingSeconds * sampleRate));   // ~98% settled in 20 ms
    d.autoCoef = (float) (1.0 - std::exp (-1.0 / (0.25 * driveSmoothingSeconds * sampleRate)));

    reset();
}

void Saturator::reset()
{
    auto& d = *impl;
    for (auto& b : d.banks)
        b.resetAll();
    for (auto& f : d.dcBlock)
        f.reset();

    d.current = d.previous = juce::jlimit (0, getNumStyles() - 1, requestedStyle.load());
    d.fading = false;
    d.fadePos = 0.0f;
    d.driveDb = targetDriveDb.load();
    const auto v = d.ctx.version;
    d.ctx = makeCtx ((float) d.driveDb);
    d.ctx.version = v + 1;
    d.autoMix = autoGain.load() ? 1.0f : 0.0f;
}

void Saturator::setStyle (int index)         { requestedStyle.store (juce::jlimit (0, getNumStyles() - 1, index)); }
void Saturator::setDrive (float driveDb)     { targetDriveDb.store (juce::jlimit (0.0f, maxDriveDb, driveDb)); }
void Saturator::setAutoGain (bool on)        { autoGain.store (on); }
void Saturator::setLatencyAlignedOversampling (int factor) { oversamplingFactor.store (juce::jmax (1, factor)); }
bool Saturator::isCrossfading() const noexcept { return impl->fading; }

void Saturator::processFrame (float* frame, int numChannels) noexcept
{
    auto& d = *impl;
    const int n = juce::jmin (numChannels, d.numChannels);
    if (n <= 0)
        return;

    // --- oversampling hint (rate-based styles) ---
    if (const int os = oversamplingFactor.load (std::memory_order_relaxed); os != d.osFactor)
    {
        d.osFactor = os;
        d.setup.baseFs = d.setup.fs / (double) os;
        for (auto& b : d.banks)
            b.s26.setBaseRate (d.setup.baseFs);
    }

    // --- style switching: start a crossfade once the previous one finished ---
    if (! d.fading)
    {
        const int req = requestedStyle.load (std::memory_order_relaxed);
        if (req != d.current)
        {
            d.previous = d.current;
            d.current = req;
            for (int ch = 0; ch < d.numChannels; ++ch)
                d.banks[(size_t) ch].reset (req);
            d.fading = true;
            d.fadePos = 0.0f;
        }
    }

    // --- drive & auto-gain smoothing (once per frame) ---
    const double target = targetDriveDb.load (std::memory_order_relaxed);
    if (const double diff = target - d.driveDb; std::abs (diff) > 0.0)
    {
        d.driveDb = std::abs (diff) < 1.0e-4 ? target : d.driveDb + diff * d.driveCoef;
        const auto v = d.ctx.version;
        d.ctx = makeCtx ((float) d.driveDb);
        d.ctx.version = v + 1;
    }

    const float autoTarget = autoGain.load (std::memory_order_relaxed) ? 1.0f : 0.0f;
    if (const float diff = autoTarget - d.autoMix; std::abs (diff) > 0.0f)
        d.autoMix = std::abs (diff) < 1.0e-5f ? autoTarget : d.autoMix + diff * d.autoCoef;

    const bool bypass = calibrationBypass.load (std::memory_order_relaxed);
    const auto& c = d.ctx;
    float gNew = d.styleGain (d.current, c.dB, bypass);
    float gOld = 0.0f;

    if (d.fading)
    {
        // compromise law between equal-power and linear: +1.5 dB worst case for fully
        // correlated styles, -1.5 dB for uncorrelated ones (styles are mostly correlated)
        const float p = d.fadePos;
        const float a = p * juce::MathConstants<float>::halfPi;
        gOld = d.styleGain (d.previous, c.dB, bypass) * std::sqrt ((1.0f - p) * std::cos (a));
        gNew *= std::sqrt (p * std::sin (a));
    }

    for (int ch = 0; ch < n; ++ch)
    {
        auto& bank = d.banks[(size_t) ch];
        const float x = frame[ch] + d.antiDenormal;
        float y = bank.process (d.current, x, c) * gNew;
        if (d.fading)
            y += bank.process (d.previous, x, c) * gOld;

        y = (float) d.dcBlock[(size_t) ch].hp (y);

        if (! (std::abs (y) < 1.0e3f))   // also catches NaN: recover rather than latch garbage
        {
            bank.resetAll();
            d.dcBlock[(size_t) ch].reset();
            y = 0.0f;
        }

        frame[ch] = y;
    }

    d.antiDenormal = -d.antiDenormal;

    if (d.fading)
    {
        d.fadePos += d.fadeInc;
        if (d.fadePos >= 1.0f)
        {
            d.fading = false;
            d.fadePos = 0.0f;
        }
    }
}

//==============================================================================
/** One frame at a time: while a style fades in, and after garbage came out of a piece. */
void Saturator::processFrames (float* const* ch, int numActive, int start, int n, const Loop& loop) noexcept
{
    float frame[2];
    for (int i = start; i < start + n; ++i)
    {
        for (int c = 0; c < numActive; ++c)
        {
            const float back = loop.gain != nullptr ? loop.gain[i] : 0.0f, pre = loop.preGain[c] != nullptr ? loop.preGain[c][i] : 1.0f;
            frame[c] = (ch[c][i] + back * loop.state[c]) * pre;
        }

        processFrame (frame, numActive);

        for (int c = 0; c < numActive; ++c)
        {
            if (loop.undoPreGain && loop.preGain[c] != nullptr) frame[c] /= loop.preGain[c][i];
            loop.state[c] = st::dsp::flushDenormal (loop.filter->processSample (c, frame[c]));
            ch[c][i] = frame[c];
        }
    }
}

namespace
{
    /** What one piece reads; the states go in and out by value, so that the sample loop keeps them in registers. */
    struct PieceInput
    {
        const float* in[2];
        const float* back;              // feedback per sample (closed loop only)
        const float* pre[2];            // gain into the saturator, or nullptr
        bool undoPre;
        const detail::FrameCtx* ctx;    // one per sample (ctxStep 1) or one for all of them (0)
        const float* gain;              // the same for the gain after the style
        int step, n;
        float antiDenormal;
    };
    struct PieceState
    {
        st::dsp::Double2 dcG, dcS;      // final DC removal
        st::dsp::SvfPair filter;
        const st::dsp::BlockPolePlan* dcPlan = nullptr;
        const st::dsp::BlockSectionPlan* fbPlan = nullptr;
        float fed[2];
    };

    template <typename Style, bool closed, int chans, bool preGain>
    bool runPiece (Style& left, Style& right, const PieceInput& p, PieceState& state, float* const* out) noexcept
    {
        using namespace st::dsp;

        // Open-loop steady fast path (95%+ of all bands!): run style block-wise (4-sample BlockFilter + Float4 SIMD),
        // then 4-sample BlockPolePlan DC blocker, then 4-sample state-only advanceDouble2 for the idle feedback SVF!
        if constexpr (! closed)
        {
            if (p.step == 0)
            {
                const int n = p.n;
                alignas (16) const float adArr[4] = { p.antiDenormal, -p.antiDenormal, p.antiDenormal, -p.antiDenormal };
                const Float4 vAd = load4 (adArr);

                // 1. Pre-gain + anti-denormal into out[]
                if constexpr (preGain)
                {
                    int i = 0;
                    for (; i + 4 <= n; i += 4)
                    {
                        store4 (out[0] + i, load4 (p.in[0] + i) * load4 (p.pre[0] + i) + vAd);
                        store4 (out[1] + i, load4 (p.in[1] + i) * load4 (p.pre[1] + i) + vAd);
                    }
                    float ad = (i & 1) ? -p.antiDenormal : p.antiDenormal;
                    for (; i < n; ++i, ad = -ad)
                    {
                        out[0][i] = p.in[0][i] * p.pre[0][i] + ad;
                        out[1][i] = p.in[1][i] * p.pre[1][i] + ad;
                    }
                }
                else if constexpr (chans > 1)
                {
                    int i = 0;
                    for (; i + 4 <= n; i += 4)
                    {
                        store4 (out[0] + i, load4 (p.in[0] + i) + vAd);
                        store4 (out[1] + i, load4 (p.in[1] + i) + vAd);
                    }
                    float ad = (i & 1) ? -p.antiDenormal : p.antiDenormal;
                    for (; i < n; ++i, ad = -ad) { out[0][i] = p.in[0][i] + ad; out[1][i] = p.in[1][i] + ad; }
                }
                else
                {
                    int i = 0;
                    for (; i + 4 <= n; i += 4) store4 (out[0] + i, load4 (p.in[0] + i) + vAd);
                    float ad = (i & 1) ? -p.antiDenormal : p.antiDenormal;
                    for (; i < n; ++i, ad = -ad) out[0][i] = p.in[0][i] + ad;
                }

                // 2. Style block processing (in place on out[], working on copies so blowup leaves state untouched)
                Style a = left, b = right;
                if constexpr (chans > 1) a.processBlockStereo (b, out[0], out[1], n, p.ctx[0]);
                else                     a.processBlockMono (out[0], n, p.ctx[0]);

                // 3. Post-style gain + widen -> 4-sample DC blocker -> narrow & finite/ceiling check + undoPre
                const float g = p.gain[0];
                const Float4 vg = four (g);
                alignas (16) Double2 buf[64];
                if constexpr (chans > 1)
                {
                    int i = 0;
                    for (; i + 4 <= n; i += 4)
                    {
                        Double2 l01, l23, r01, r23;
                        widen (load4 (out[0] + i) * vg, l01, l23);
                        widen (load4 (out[1] + i) * vg, r01, r23);
                        buf[i]     = zipLow  (l01, r01);
                        buf[i + 1] = zipHigh (l01, r01);
                        buf[i + 2] = zipLow  (l23, r23);
                        buf[i + 3] = zipHigh (l23, r23);
                    }
                    for (; i < n; ++i) buf[i] = pair ((double) (out[0][i] * g), (double) (out[1][i] * g));
                }
                else
                {
                    const Double2 z = pair (0.0);
                    int i = 0;
                    for (; i + 4 <= n; i += 4)
                    {
                        Double2 l01, l23;
                        widen (load4 (out[0] + i) * vg, l01, l23);
                        buf[i]     = zipLow  (l01, z);
                        buf[i + 1] = zipHigh (l01, z);
                        buf[i + 2] = zipLow  (l23, z);
                        buf[i + 3] = zipHigh (l23, z);
                    }
                    for (; i < n; ++i) buf[i] = pair ((double) (out[0][i] * g), 0.0);
                }

                Double2 dcS = state.dcS;
                state.dcPlan->processDouble2 (dcS, buf, n);

                Float4 maxAbs = four (0.0f), sumChk = four (0.0f);
                if constexpr (chans > 1)
                {
                    int i = 0;
                    for (; i + 4 <= n; i += 4)
                    {
                        Float4 w0 = narrow (zipLow  (buf[i], buf[i + 1]), zipLow  (buf[i + 2], buf[i + 3]));
                        Float4 w1 = narrow (zipHigh (buf[i], buf[i + 1]), zipHigh (buf[i + 2], buf[i + 3]));
                        maxAbs = larger (maxAbs, larger (magnitude (w0), magnitude (w1)));
                        sumChk += w0 + w1;
                        if constexpr (preGain)
                            if (p.undoPre) { w0 = w0 / load4 (p.pre[0] + i); w1 = w1 / load4 (p.pre[1] + i); }
                        store4 (out[0] + i, w0);
                        store4 (out[1] + i, w1);
                        Double2 l01, l23, r01, r23;
                        widen (w0, l01, l23); widen (w1, r01, r23);
                        buf[i]     = zipLow  (l01, r01);
                        buf[i + 1] = zipHigh (l01, r01);
                        buf[i + 2] = zipLow  (l23, r23);
                        buf[i + 3] = zipHigh (l23, r23);
                    }
                    for (; i < n; ++i)
                    {
                        float c0 = (float) first (buf[i]), c1 = (float) second (buf[i]);
                        if (! (std::abs (c0) < 1.0e3f) || ! (std::abs (c1) < 1.0e3f))
                            return false;
                        if constexpr (preGain) if (p.undoPre) { c0 /= p.pre[0][i]; c1 /= p.pre[1][i]; }
                        out[0][i] = c0; out[1][i] = c1;
                        buf[i] = pair ((double) c0, (double) c1);
                    }
                }
                else
                {
                    const Double2 z = pair (0.0);
                    int i = 0;
                    for (; i + 4 <= n; i += 4)
                    {
                        const Float4 w0 = narrow (zipLow (buf[i], buf[i + 1]), zipLow (buf[i + 2], buf[i + 3]));
                        maxAbs = larger (maxAbs, magnitude (w0));
                        sumChk += w0;
                        store4 (out[0] + i, w0);
                        Double2 l01, l23;
                        widen (w0, l01, l23);
                        buf[i]     = zipLow  (l01, z);
                        buf[i + 1] = zipHigh (l01, z);
                        buf[i + 2] = zipLow  (l23, z);
                        buf[i + 3] = zipHigh (l23, z);
                    }
                    for (; i < n; ++i)
                    {
                        const float c0 = (float) first (buf[i]);
                        if (! (std::abs (c0) < 1.0e3f))
                            return false;
                        out[0][i] = c0;
                        buf[i] = pair ((double) c0, 0.0);
                    }
                }
                if (! (largest (maxAbs) < 1.0e3f) || ! std::isfinite (sum (sumChk)))
                    return false;

                // 4. Keep idle feedback filter warm via 4-sample state-only advanceDouble2!
                const Double2 last = state.fbPlan->advanceDouble2 (state.filter.s1, state.filter.s2, buf, n);
                state.dcS = dcS;
                state.fed[0] = flushDenormal ((float) first (last));
                state.fed[1] = flushDenormal ((float) second (last));
                left = a;
                if constexpr (chans > 1) right = b;
                return true;
            }
        }

        Style a = left, b = right;
        auto s = state;
        float ad = p.antiDenormal, fed0 = s.fed[0], fed1 = s.fed[1];
        bool ok = true;
        Double2 last = pair (0.0);

        for (int i = 0; i < p.n; ++i, ad = -ad)
        {
            const auto& c = p.ctx[i * p.step];
            const float g = p.gain[i * p.step];

            float x0 = p.in[0][i], x1 = chans > 1 ? p.in[1][i] : 0.0f;
            if constexpr (closed)
            {
                x0 = x0 + p.back[i] * fed0;
                if constexpr (chans > 1) x1 = x1 + p.back[i] * fed1;
            }
            if constexpr (preGain) { x0 *= p.pre[0][i]; x1 *= p.pre[1][i]; }

            const float y0 = a.process (x0 + ad, c) * g;
            float y1 = 0.0f;
            if constexpr (chans > 1) y1 = b.process (x1 + ad, c) * g;

            const Double2 y = pair ((double) y0, (double) y1);
            const Double2 v = (y - s.dcS) * s.dcG;
            const Double2 low = v + s.dcS;
            s.dcS = low + v;
            Double2 clean = roundToFloat (y - low);

            const float c0 = (float) first (clean), c1 = (float) second (clean);
            ok = ok & (std::abs (c0) < 1.0e3f) & (std::abs (c1) < 1.0e3f);   // also false for NaN
            if constexpr (preGain)
                if (p.undoPre) clean = pair ((double) ((float) first (clean) / p.pre[0][i]), (double) ((float) second (clean) / p.pre[1][i]));

            last = s.filter.tick (clean);
            if constexpr (closed)
            {
                fed0 = flushDenormal ((float) first (last));
                fed1 = flushDenormal ((float) second (last));
            }
            out[0][i] = (float) first (clean);
            if constexpr (chans > 1) out[1][i] = (float) second (clean);
        }
        if (! ok) return false;

        s.fed[0] = flushDenormal ((float) first (last));
        s.fed[1] = flushDenormal ((float) second (last));
        state = s;
        left = a;
        if constexpr (chans > 1) right = b;
        return true;
    }
}

/** Up to kPiece samples of one settled style. False (and nothing has changed) if garbage came out. */
bool Saturator::processPiece (float* const* ch, int numActive, int start, int n, const Loop& loop) noexcept
{
    auto& d = *impl;
    detail::FrameCtx ctx[kPiece];
    float gain[kPiece];

    // --- drive & auto-gain smoothing
    const bool bypass = calibrationBypass.load (std::memory_order_relaxed);
    const double target = targetDriveDb.load (std::memory_order_relaxed);
    const float autoTarget = autoGain.load (std::memory_order_relaxed) ? 1.0f : 0.0f;
    const bool driveMoves = std::abs (target - d.driveDb) > 0.0, autoMoves = std::abs (autoTarget - d.autoMix) > 0.0f;
    const bool moves = driveMoves || autoMoves;
    double driveDb = d.driveDb;
    float autoMix = d.autoMix;
    if (moves)
    {
        float mix[kPiece];
        uint32_t version = d.ctx.version;
        for (int i = 0; i < n; ++i)
        {
            if (const double diff = target - driveDb; std::abs (diff) > 0.0)
            {
                driveDb = std::abs (diff) < 1.0e-4 ? target : driveDb + diff * d.driveCoef;
                ++version;
            }
            if (const float diff = autoTarget - autoMix; std::abs (diff) > 0.0f)
                autoMix = std::abs (diff) < 1.0e-5f ? autoTarget : autoMix + diff * d.autoCoef;
            ctx[i].dB = (float) driveDb;
            ctx[i].version = version;
            mix[i] = autoMix;
        }
        for (int i = 0; i < n; ++i)
        {
            ctx[i].G = st::dsp::quickDbToGain (ctx[i].dB);
            ctx[i].t = juce::jlimit (0.0f, 1.0f, ctx[i].dB / Saturator::maxDriveDb);
            gain[i] = bypass ? 0.0f : calib::kUnityTrimDb[d.current] + mix[i] * autoGainDb (d.current, ctx[i].dB);
        }
        for (int i = 0; i < n; ++i) gain[i] = st::dsp::quickDbToGain (gain[i]);
    }
    else
    {
        ctx[0] = d.ctx;
        gain[0] = d.settledGain (d.current, d.ctx.dB, bypass);
    }

    auto& f0 = d.dcBlock[0];
    auto& f1 = d.dcBlock[numActive > 1 ? 1 : 0];
    PieceState state { st::dsp::pair (f0.G), st::dsp::pair (f0.s, numActive > 1 ? f1.s : 0.0), st::dsp::SvfPair (*loop.filter),
                       &d.dcPlan, &d.getFbPlan (*loop.filter),
                       { loop.state[0], numActive > 1 ? loop.state[1] : 0.0f } };
    const bool pre = numActive > 1 && loop.preGain[0] != nullptr;
    PieceInput in { { ch[0] + start, numActive > 1 ? ch[1] + start : nullptr },
                    loop.gain != nullptr ? loop.gain + start : nullptr,
                    { pre ? loop.preGain[0] + start : nullptr, pre ? loop.preGain[1] + start : nullptr }, loop.undoPreGain,
                    ctx, gain, moves ? 1 : 0, n, d.antiDenormal };
    float wet[2][kPiece];
    float* out[2] = { wet[0], wet[1] };

    auto run = [&] (auto& left, auto& right)
    {
        using Style = std::remove_reference_t<decltype (left)>;
        if (numActive == 1) return in.back != nullptr ? runPiece<Style, true, 1, false> (left, right, in, state, out)
                                                      : runPiece<Style, false, 1, false> (left, right, in, state, out);
        if (pre)            return in.back != nullptr ? runPiece<Style, true, 2, true> (left, right, in, state, out)
                                                      : runPiece<Style, false, 2, true> (left, right, in, state, out);
        return in.back != nullptr ? runPiece<Style, true, 2, false> (left, right, in, state, out)
                                  : runPiece<Style, false, 2, false> (left, right, in, state, out);
    };
    if (! d.banks[0].withBoth (d.current, d.banks[numActive > 1 ? 1 : 0], run)) return false;

    f0.s = st::dsp::first (state.dcS);
    if (numActive > 1) f1.s = st::dsp::second (state.dcS);
    state.filter.store (*loop.filter, numActive);
    for (int c = 0; c < numActive; ++c)
    {
        loop.state[c] = state.fed[c];
        std::copy (wet[c], wet[c] + n, ch[c] + start);
    }
    if (moves)
    {
        d.driveDb = driveDb;
        d.autoMix = autoMix;
        if (driveMoves) d.ctx = ctx[n - 1];
    }
    if (n & 1) d.antiDenormal = -d.antiDenormal;
    return true;
}

void Saturator::process (float* const* channels, int numChannels, int numSamples, const Loop& loop) noexcept
{
    auto& d = *impl;
    const int n = juce::jmin (numChannels, d.numChannels, 2);
    if (n <= 0) return;
    for (int start = 0; start < numSamples;)
    {
        // a new style, or one that is fading in: frame by frame until it has arrived
        const bool settled = ! d.fading && requestedStyle.load (std::memory_order_relaxed) == d.current
                             && oversamplingFactor.load (std::memory_order_relaxed) == d.osFactor;
        const int len = settled ? juce::jmin ((int) kPiece, numSamples - start) : 1;
        if (! settled || ! processPiece (channels, n, start, len, loop)) processFrames (channels, n, start, len, loop);
        start += len;
    }
}

void Saturator::processBlock (float* const* channels, int numChannels, int numSamples) noexcept
{
    st::dsp::FastNoDenormals noDenormals;
    constexpr int maxCh = 16;
    float frame[maxCh];
    const int n = juce::jmin (numChannels, maxCh);

    for (int i = 0; i < numSamples; ++i)
    {
        for (int ch = 0; ch < n; ++ch)
            frame[ch] = channels[ch][i];
        processFrame (frame, n);
        for (int ch = 0; ch < n; ++ch)
            channels[ch][i] = frame[ch];
    }
}

float Saturator::getTransferCurveSample (float input) const noexcept
{
    const int s = requestedStyle.load (std::memory_order_relaxed);
    const float dB = targetDriveDb.load (std::memory_order_relaxed);
    const auto c = makeCtx (dB);
    const float y = detail::StyleBank::curve (s, input, c);

    if (calibrationBypass.load (std::memory_order_relaxed))
        return y;

    const float trim = calib::kUnityTrimDb[s] + (autoGain.load (std::memory_order_relaxed) ? autoGainDb (s, dB) : 0.0f);
    return y * dbToGain (trim);
}

} // namespace stsat
