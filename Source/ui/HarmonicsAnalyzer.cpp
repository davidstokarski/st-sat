#include "HarmonicsAnalyzer.h"

namespace stsat
{

namespace
{
    constexpr int kChunk = 64;                      // the step in which the engine follows its parameters
    constexpr int kMaxCatchUp = 1 << 13;            // samples read at once: well inside the taps' history
    constexpr float kTiltDbPerOct = 4.5f;
    constexpr float kAttack = 0.55f;                // share per 1/60 s
    constexpr float kReleaseDbPerSec = 34.0f;
    constexpr double kFitSeconds = 0.16;            // how long the linear fit looks back
    constexpr double kRatioSeconds = 0.09;          // calms the added share
    constexpr double kSpaceSeconds = 0.6;           // Space: how long the spectrum that feeds its tail is remembered
    constexpr float kSpaceMargin = 4.0f;            // a tail is uneven: allow for its peaks
    constexpr float kRatioFloor = 0.003f;           // measuring error of a perfectly clean band
    constexpr float kGainOctaves = 2.0f;            // how far around a frequency its band's gain is looked for
    constexpr float kRiseTolerance = 1.6f;          // +2 dB: a style may tilt the sound a little without adding anything
    constexpr float kDarkDb = -96.0f;               // well below what the display shows
    constexpr float kMaxGapDb = 60.0f;
    constexpr float kSilence = 1.0e-6f;             // -120 dB: far below what is shown, tilt included
    constexpr double kRestAfter = 6.0;              // silence that long: every average above has run out

    float gainOf (float db) noexcept { return juce::Decibels::decibelsToGain (db, -100.0f); }
    float panLeft (float p) noexcept  { return p <= 0.0f ? 1.0f : std::cos (p * juce::MathConstants<float>::halfPi); }
    float panRight (float p) noexcept { return p >= 0.0f ? 1.0f : std::cos (-p * juce::MathConstants<float>::halfPi); }
}

HarmonicsAnalyzer::HarmonicsAnalyzer (StSatProcessor& p) : proc (p)
{
    const float octave = pointForFrequency (200.0f) - pointForFrequency (100.0f);
    for (size_t d = 0; d < nearness.size(); ++d) nearness[d] = juce::jmax (0.0f, 1.0f - (float) d / (kGainOctaves * octave));
    for (int i = 0; i < numPoints; ++i)
    {
        const float hz = frequencyForPoint ((float) i);
        points[(size_t) i] = { hz, kTiltDbPerOct * std::log2 (hz / 1000.0f) };
    }
    fitReach = (int) (kGainOctaves * octave);
    fitWeights.resize ((size_t) (numPoints * (2 * fitReach + 1)));
    regionsFor.fill (-1.0f);
    clear();
}
HarmonicsAnalyzer::~HarmonicsAnalyzer() { setActive (false); }

void HarmonicsAnalyzer::setActive (bool b)
{
    if (b == active) return;
    active = b;
    primed = false;
    proc.displayTaps.active.store (b);
    clear();
}

void HarmonicsAnalyzer::setWantsInput (bool b)
{
    if (b && ! wantsInput) input.fill (floorDb);
    wantsInput = b;
}

void HarmonicsAnalyzer::clear()
{
    output.fill (floorDb);
    clean.fill (floorDb);
    input.fill (floorDb);
    resetAverages();
}

void HarmonicsAnalyzer::resetAverages()
{
    for (auto& s : stats) std::fill (s.begin(), s.end(), 0.0f);
    ratio.fill (0.0f);
    meanOut.fill (0.0f);
    meanAdded.fill (0.0f);
    slowClean.fill (0.0f);
}

void HarmonicsAnalyzer::prepare (double newRate)
{
    sampleRate = newRate;
    // ~170 ms at any sample rate: fine enough to tell the harmonics of a bass note apart
    const int order = newRate < 60000.0 ? 13 : (newRate < 120000.0 ? 14 : 15);
    fftSize = 1 << order;
    fft = std::make_unique<juce::dsp::FFT> (order);
    window.resize ((size_t) fftSize);
    juce::dsp::WindowingFunction<float>::fillWindowingTables (window.data(), (size_t) fftSize, juce::dsp::WindowingFunction<float>::blackmanHarris, false);

    const auto n = (size_t) fftSize, bins = n / 2 + 1;
    for (auto* ring : { &refRing, &outRing, &inRing }) ring->assign (n, {});
    work.assign (n, {});
    spectrum.assign (n, {});
    for (auto& s : stats) s.assign (bins, 0.0f);
    for (auto& s : sums) s.assign (bins + 1, 0.0);
    for (auto* v : { &refL, &refR, &outL, &outR }) v->assign (bins * 2, 0.0f);
    for (auto* v : { &outPower, &addedPower, &inPower, &mask, &refPower }) v->assign (bins, 0.0f);

    // bins averaged on either side: about a tenth of the frequency, at least enough for a fit, never wide enough for phase to turn
    pool.resize (bins);
    for (size_t k = 0; k < bins; ++k) pool[k] = juce::jlimit (3, 12, (int) ((float) k * 0.1f));

    crossover.prepare (sampleRate, kChunk, 2);
    for (auto& b : bandBuffers) b.setSize (2, kChunk);
    for (auto* b : { &chunkIn, &chunkOut, &chunkGained }) b->setSize (2, kChunk);
    for (auto& filters : tone) for (auto& f : filters) f.prepare (2);
    for (auto& t : toneApplied) t.fill (99.0f);
    for (size_t i = 0; i < path.size(); ++i) path[i].prepare (sampleRate, i < (size_t) pathIn ? 25.0 : 30.0);   // the engine's ramps

    ringPos = 0;
    primed = false;
    resetAverages();
}

//==============================================================================
void HarmonicsAnalyzer::readPath()
{
    const auto& tap = proc.displayTaps;
    const auto& live = proc.getEngine().getCrossover();   // its targets are atomics: the frequencies in use, modulation included
    crossover.setNumBands (tap.numBands.load());
    crossover.setSlope (live.getSlope());
    for (int i = 0; i < kMaxCrossovers; ++i) crossover.setCrossoverFrequency (i, live.getCrossoverFrequency (i));

    pathFrom = pathTo;
    for (size_t b = 0; b < (size_t) kMaxBands; ++b)
    {
        const auto& t = tap.bands[b];
        const bool bypass = t.bypass.load();
        const float level = bypass ? 1.0f : gainOf (t.levelDb.load()), pan = bypass ? 0.0f : juce::jlimit (-1.0f, 1.0f, t.pan.load());
        pathTo[b * 2]     = level * panLeft (pan) * t.audible.load();
        pathTo[b * 2 + 1] = level * panRight (pan) * t.audible.load();

        toneMix[b] = bypass ? 0.0f : t.mix.load();
        toneActive[b] = false;
        for (size_t k = 0; k < 4; ++k)
        {
            const float db = t.toneDb[k].load();
            toneActive[b] |= std::abs (db) > 0.01f && toneMix[b] > 0.0005f;
            if (std::abs (db - toneApplied[b][k]) < 0.005f) continue;
            toneApplied[b][k] = db;
            const auto type = k == 0 ? st::dsp::BiquadType::lowShelf : (k == 3 ? st::dsp::BiquadType::highShelf : st::dsp::BiquadType::peak);
            tone[b][k].setParameters (type, sampleRate, juce::jmin ((double) defaults::toneFreq[k], sampleRate * 0.4), defaults::toneQ[k], db);
        }
    }
    const float out = gainOf (tap.outGainDb.load()), pan = juce::jlimit (-1.0f, 1.0f, tap.outPan.load());
    pathTo[pathIn] = gainOf (tap.inGainDb.load());
    pathTo[pathMix] = juce::jlimit (0.0f, 1.0f, tap.mix.load());
    pathTo[pathLeft] = out * panLeft (pan);
    pathTo[pathRight] = out * panRight (pan);
}

bool HarmonicsAnalyzer::readNewSamples (int& numNew)
{
    numNew = 0;
    const auto& tap = proc.displayTaps;
    const uint32_t now = tap.out[1].getHistoryPosition();   // the last one written in a block: everything before it is there

    const int lat = juce::jlimit (0, st::AnalyzerSource::historySize / 4, proc.getLatencySamples());
    bool gap = ! primed || lat != latency;
    if (gap) { lastRead = now; latency = lat; }
    uint32_t fresh = now - lastRead;
    if (fresh > (uint32_t) kMaxCatchUp) { fresh = kMaxCatchUp; lastRead = now - fresh; gap = true; }

    readPath();
    if (gap)
    {
        for (size_t i = 0; i < pathTo.size(); ++i) path[i].setCurrentAndTarget (pathTo[i]);
        pathFrom = pathTo;
        primed = true;
        crossover.reset();
        resetAverages();
        holdOff = fftSize;
    }

    const float total = (float) fresh;
    while (fresh > 0)
    {
        const int n = (int) juce::jmin (fresh, (uint32_t) kChunk);
        for (int c = 0; c < 2; ++c)
        {
            tap.in[(size_t) c].readFrom (lastRead - (uint32_t) latency, chunkIn.getWritePointer (c), n);
            tap.out[(size_t) c].readFrom (lastRead, chunkOut.getWritePointer (c), n);
        }
        // a gain that moved since the last frame did so gradually: follow it in the engine's steps and with its ramps
        const float along = (float) (numNew + n) / total;
        for (size_t i = 0; i < path.size(); ++i) path[i].setTarget (pathFrom[i] + (pathTo[i] - pathFrom[i]) * along);
        processChunk (n);
        lastRead += (uint32_t) n;
        fresh -= (uint32_t) n;
        numNew += n;
    }
    holdOff = juce::jmax (0, holdOff - numNew);
    return numNew > 0;
}

void HarmonicsAnalyzer::processChunk (int n)
{
    // what the engine would do to the input if its saturators were wires
    const float* in[2] = { chunkIn.getReadPointer (0), chunkIn.getReadPointer (1) };
    float* gained[2] = { chunkGained.getWritePointer (0), chunkGained.getWritePointer (1) };
    for (int i = 0; i < n; ++i)
    {
        const float g = path[pathIn].getNext();
        gained[0][i] = in[0][i] * g;
        gained[1][i] = in[1][i] * g;
    }
    crossover.process (chunkGained, bandBuffers.data(), n);

    const int nb = juce::jlimit (1, kMaxBands, crossover.getNumBands());
    chunkGained.clear();
    for (int b = 0; b < nb; ++b)
    {
        auto& gl = path[(size_t) b * 2];
        auto& gr = path[(size_t) b * 2 + 1];
        if (toneActive[(size_t) b])
            for (int c = 0; c < 2; ++c)
            {
                float* x = bandBuffers[(size_t) b].getWritePointer (c);
                std::array<float, kChunk> wet;
                std::copy (x, x + n, wet.begin());
                for (auto& f : tone[(size_t) b]) f.process (wet.data(), n, c);
                for (int i = 0; i < n; ++i) x[i] += toneMix[(size_t) b] * (wet[(size_t) i] - x[i]);
            }
        const float* l = bandBuffers[(size_t) b].getReadPointer (0);
        const float* r = bandBuffers[(size_t) b].getReadPointer (1);
        for (int i = 0; i < n; ++i)
        {
            gained[0][i] += l[i] * gl.getNext();
            gained[1][i] += r[i] * gr.getNext();
        }
    }

    const float* out[2] = { chunkOut.getReadPointer (0), chunkOut.getReadPointer (1) };
    const int wrap = fftSize - 1;
    float peak = 0.0f;
    for (int i = 0; i < n; ++i) peak = juce::jmax (peak, std::abs (in[0][i]), std::abs (in[1][i]), juce::jmax (std::abs (out[0][i]), std::abs (out[1][i])));
    quietSeconds = peak > kSilence ? 0.0 : quietSeconds + (double) n / sampleRate;
    for (int i = 0; i < n; ++i)
    {
        const float m = path[pathMix].getNext(), gl = path[pathLeft].getNext(), gr = path[pathRight].getNext();
        const auto p = (size_t) ringPos;
        refRing[p] = { (in[0][i] + m * (gained[0][i] - in[0][i])) * gl, (in[1][i] + m * (gained[1][i] - in[1][i])) * gr };
        outRing[p] = { out[0][i], out[1][i] };
        inRing[p] = { in[0][i], in[1][i] };
        ringPos = (ringPos + 1) & wrap;
    }
}

//==============================================================================
void HarmonicsAnalyzer::transform (const std::vector<Complex>& ring, std::vector<float>& left, std::vector<float>& right)
{
    // left and right as the real and imaginary part of one complex transform
    const int n = fftSize, first = n - ringPos;
    for (int i = 0; i < first; ++i) work[(size_t) i] = ring[(size_t) (ringPos + i)] * window[(size_t) i];
    for (int i = first; i < n; ++i) work[(size_t) i] = ring[(size_t) (i - first)] * window[(size_t) i];
    fft->perform (work.data(), spectrum.data(), false);

    for (int k = 0; k <= n / 2; ++k)
    {
        const auto z = spectrum[(size_t) k], w = spectrum[(size_t) ((n - k) & (n - 1))];
        left[(size_t) k * 2]      = 0.5f * (z.real() + w.real());
        left[(size_t) k * 2 + 1]  = 0.5f * (z.imag() - w.imag());
        right[(size_t) k * 2]     = 0.5f * (z.imag() + w.imag());
        right[(size_t) k * 2 + 1] = 0.5f * (w.real() - z.real());
    }
}

void HarmonicsAnalyzer::separate (float blend)
{
    const int bins = fftSize / 2 + 1;
    const float* a = refL.data();
    const float* b = refR.data();

    auto power = [&] (int which, const float* x)
    {
        float* s = stats[(size_t) which].data();
        for (int k = 0; k < bins; ++k) s[k] += blend * (x[2 * k] * x[2 * k] + x[2 * k + 1] * x[2 * k + 1] - s[k]);
    };
    auto cross = [&] (int re, const float* x, const float* y)   // x conj(y)
    {
        float* r = stats[(size_t) re].data();
        float* i = stats[(size_t) re + 1].data();
        for (int k = 0; k < bins; ++k)
        {
            r[k] += blend * (x[2 * k] * y[2 * k] + x[2 * k + 1] * y[2 * k + 1] - r[k]);
            i[k] += blend * (x[2 * k + 1] * y[2 * k] - x[2 * k] * y[2 * k + 1] - i[k]);
        }
    };
    power (aa, a);
    power (bb, b);
    cross (abRe, a, b);
    cross (yaRe0, outL.data(), a);
    cross (ybRe0, outL.data(), b);
    cross (yaRe1, outR.data(), a);
    cross (ybRe1, outR.data(), b);

    for (size_t s = 0; s < (size_t) numStats; ++s)
    {
        double run = 0.0;
        for (int k = 0; k < bins; ++k) { run += (double) stats[s][(size_t) k]; sums[s][(size_t) k + 1] = run; }
    }

    const double fullScale = (double) fftSize * 0.35875 * 0.5;
    const double noise = fullScale * fullScale * 1.0e-14;   // -140 dB
    const float norm = (float) (0.5 / (fullScale * fullScale));
    float loudest = 0.0f;
    for (int k = 0; k < bins; ++k)
    {
        const int lo = juce::jmax (0, k - pool[(size_t) k]), hi = juce::jmin (bins, k + pool[(size_t) k] + 1);
        const double scale = 1.0 / (double) (hi - lo);
        auto mean = [&] (int s) { return (sums[(size_t) s][(size_t) hi] - sums[(size_t) s][(size_t) lo]) * scale; };

        double A = mean (aa), B = mean (bb);
        const double ridge = 1.0e-6 * (A + B) + noise;
        A += ridge;
        B += ridge;
        const double cr = mean (abRe), ci = mean (abIm);
        const double inv = 1.0 / (A * B - cr * cr - ci * ci);

        const double ar = a[2 * k], ai = a[2 * k + 1], br = b[2 * k], bi = b[2 * k + 1];
        double total = 0.0, added = 0.0;
        for (int c = 0; c < 2; ++c)
        {
            const double pr = mean (c == 0 ? yaRe0 : yaRe1), pi = mean (c == 0 ? yaIm0 : yaIm1);
            const double qr = mean (c == 0 ? ybRe0 : ybRe1), qi = mean (c == 0 ? ybIm0 : ybIm1);
            // [A C*; C B] [h; g] = [P; Q]
            const double hr = (pr * B - (cr * qr + ci * qi)) * inv, hi2 = (pi * B - (cr * qi - ci * qr)) * inv;
            const double gr = (qr * A - (cr * pr - ci * pi)) * inv, gi = (qi * A - (cr * pi + ci * pr)) * inv;
            const float* y = c == 0 ? outL.data() : outR.data();
            const double yr = y[2 * k], yi = y[2 * k + 1];
            const double er = yr - (hr * ar - hi2 * ai + gr * br - gi * bi);
            const double ei = yi - (hr * ai + hi2 * ar + gr * bi + gi * br);
            total += yr * yr + yi * yi;
            added += er * er + ei * ei;
        }
        outPower[(size_t) k] = (float) total * norm;
        addedPower[(size_t) k] = (float) added * norm;
        refPower[(size_t) k] = (float) (ar * ar + ai * ai + br * br + bi * bi) * norm;
        loudest = juce::jmax (loudest, outPower[(size_t) k]);
    }

    // A gain that moves (an LFO on the level, a fader being dragged) widens every partial a little. That is not a harmonic:
    // close to a strong partial, only what clearly rises above its skirt counts.
    constexpr float skirt = 0.004f, perBin = 0.35f;   // -24 dB, then 4.6 dB per bin
    float run = loudest * 1.0e-8f;                    // nothing is measured further than 80 dB below the loudest partial
    const float least = run;
    for (int k = 0; k < bins; ++k) { run = juce::jmax (least, run * perBin, outPower[(size_t) k] * skirt); mask[(size_t) k] = run; }
    run = least;
    for (int k = bins; --k >= 0;)
    {
        run = juce::jmax (least, run * perBin, outPower[(size_t) k] * skirt);
        mask[(size_t) k] = juce::jmax (mask[(size_t) k], run);
        addedPower[(size_t) k] = juce::jmax (0.0f, addedPower[(size_t) k] - mask[(size_t) k]);
    }
}

//==============================================================================
void HarmonicsAnalyzer::ballistics (Levels& levels, const Levels& targets, double seconds) noexcept
{
    const float fall = (float) (kReleaseDbPerSec * seconds);
    const float rise = 1.0f - std::pow (1.0f - kAttack, (float) juce::jmax (0.25, seconds * 60.0));
    for (size_t i = 0; i < (size_t) numPoints; ++i)
    {
        auto& l = levels[i];
        if (targets[i] > l) l += (targets[i] - l) * rise;
        else                l = juce::jmax (targets[i], l - fall);
    }
}

void HarmonicsAnalyzer::updateRegions()
{
    const int nb = juce::jlimit (1, kMaxBands, proc.displayTaps.numBands.load());
    std::array<float, kMaxBands + 1> now {};
    now[(size_t) kMaxBands] = (float) nb;
    for (int b = 0; b + 1 < nb; ++b) now[(size_t) b] = crossover.getCrossoverFrequency (b);
    if (now == regionsFor) return;
    regionsFor = now;

    const float pointsPerOctave = pointForFrequency (200.0f) - pointForFrequency (100.0f);
    for (int i = 0; i < numPoints; ++i)
    {
        auto& region = regions[(size_t) i];
        float all = 0.0f;
        for (int b = 0; b < kMaxBands; ++b)
        {
            const float lo = b == 0 ? -1.0e3f : (b < nb ? pointForFrequency (now[(size_t) b - 1]) : 0.0f);
            const float hi = b >= nb - 1 ? (b < nb ? 1.0e6f : 0.0f) : pointForFrequency (now[(size_t) b]);
            const float outside = juce::jmax (0.0f, lo - (float) i, (float) i - hi) / pointsPerOctave;
            region[(size_t) b] = b < nb ? std::pow (10.0f, -3.0f * outside) : 0.0f;   // 30 dB per octave
            all += region[(size_t) b];
        }
        for (auto& w : region) w /= all;
    }
    for (int i = 0; i < numPoints; ++i)
        for (int j = juce::jmax (0, i - fitReach); j <= juce::jmin (numPoints - 1, i + fitReach); ++j)
        {
            float same = 0.0f;
            for (size_t b = 0; b < (size_t) kMaxBands; ++b) same += regions[(size_t) i][b] * regions[(size_t) j][b];
            fitWeights[(size_t) (i * (2 * fitReach + 1) + j - i + fitReach)] = same * nearness[(size_t) std::abs (i - j)];
        }
}

void HarmonicsAnalyzer::updateShares()
{
    // Which band is behind what is added at a frequency: the band it lies in, with a soft change-over at the crossovers.
    // A band that can't add anything (bypassed, muted, mix at zero) or that is silent hands over to its neighbours, whose harmonics reach into it.
    const auto& tap = proc.displayTaps;
    const int nb = juce::jlimit (1, kMaxBands, tap.numBands.load());
    std::array<float, kMaxBands> weight {};
    float loudest = -100.0f;
    for (int b = 0; b < nb; ++b) loudest = juce::jmax (loudest, proc.getEngine().getBand (b).outputLevelDb.load());
    for (int b = 0; b < nb; ++b)
    {
        const auto& t = tap.bands[(size_t) b];
        const bool works = ignoreBypass || (! t.bypass.load() && t.mix.load() > 0.0005f && t.audible.load() > 0.0f);
        const float below = loudest - proc.getEngine().getBand (b).outputLevelDb.load();
        weight[(size_t) b] = works ? juce::jmax (1.0e-6f, juce::jlimit (0.0f, 1.0f, (60.0f - below) / 24.0f)) : 0.0f;
    }

    updateRegions();
    for (size_t i = 0; i < (size_t) numPoints; ++i)
    {
        auto& s = shares[i];
        float sum = 0.0f;
        for (size_t b = 0; b < (size_t) kMaxBands; ++b)
        {
            s[b] = regions[i][b] * weight[b];
            sum += s[b];
        }
        if (sum > 0.0f) for (auto& w : s) w /= sum;
    }
}

void HarmonicsAnalyzer::mapToPoints (double seconds)
{
    const int bins = fftSize / 2 + 1;
    const float binHz = (float) (sampleRate / fftSize);
    static const float halfPoint = std::sqrt (frequencyForPoint (1.0f) / frequencyForPoint (0.0f));

    Levels target, inTarget, out, add, ref, skirt;
    const float calm = 1.0f - (float) std::exp (-seconds / kRatioSeconds);
    const float remember = 1.0f - (float) std::exp (-seconds / kSpaceSeconds);
    updateShares();
    std::array<float, kMaxBands> wet;
    for (int b = 0; b < kMaxBands; ++b)
    {
        const auto& band = proc.getEngine().getBand (b);
        const float w = band.spaceLevelDb.load();
        wet[(size_t) b] = w > -90.0f ? std::pow (10.0f, 0.1f * juce::jmin (12.0f, w - band.outputLevelDb.load())) : 0.0f;
    }
    auto toDb = [] (float power) { return power > 1.0e-12f ? 10.0f * std::log10 (power) : floorDb; };

    for (int i = 0; i < numPoints; ++i)
    {
        const float f = points[(size_t) i].hz;
        const float bLo = f / halfPoint / binHz, bHi = f * halfPoint / binHz;
        float o, ad, in = 0.0f, x, m;

        // the same rule as st::SpectrumAnalyzer: average the bins a point covers, interpolate where points are closer than bins
        if (bHi - bLo < 1.0f)
        {
            const float pos = juce::jlimit (0.0f, (float) (bins - 2), f / binHz);
            const auto k = (size_t) pos;
            const float frac = pos - (float) k;
            auto mixDb = [&] (const std::vector<float>& p) { const float db = toDb (p[k]); return db + (toDb (p[k + 1]) - db) * frac; };
            o = std::pow (10.0f, 0.1f * mixDb (outPower));
            const float plain = outPower[k] + (outPower[k + 1] - outPower[k]) * frac;
            const float keep = plain > 0.0f ? o / plain : 0.0f;
            auto between = [&] (const std::vector<float>& p) { return keep * (p[k] + (p[k + 1] - p[k]) * frac); };
            ad = between (addedPower);
            x = between (refPower);
            m = between (mask);
            if (wantsInput) in = std::pow (10.0f, 0.1f * mixDb (inPower));
        }
        else
        {
            const int b0 = juce::jlimit (0, bins - 1, (int) std::ceil (bLo)), b1 = juce::jlimit (b0, bins - 1, (int) std::floor (bHi));
            o = ad = x = m = 0.0f;
            for (int b = b0; b <= b1; ++b)
            {
                const auto k = (size_t) b;
                o += outPower[k]; ad += addedPower[k]; x += refPower[k]; m += mask[k];
                if (wantsInput) in += inPower[k];
            }
            const float s = 1.0f / (float) (b1 - b0 + 1);
            o *= s; ad *= s; in *= s; x *= s; m *= s;
        }
        if (f > sampleRate * 0.5) o = ad = in = x = m = 0.0f;
        out[(size_t) i] = o;
        add[(size_t) i] = ad;
        ref[(size_t) i] = x;
        skirt[(size_t) i] = m;

        const float tilt = points[(size_t) i].tilt;
        target[(size_t) i] = toDb (o) + tilt;
        inTarget[(size_t) i] = toDb (in) + tilt;
    }

    for (int i = 0; i < numPoints; ++i)
    {
        const float o = out[(size_t) i];
        float ad = add[(size_t) i];

        // The band's gain around here, as its loudest partials show it (a fit of output power to reference power).
        // What stands clearly higher than that came on top.
        if (o > 1.0e-13f)
        {
            const auto& here = regions[(size_t) i];
            const int first = juce::jmax (0, i - fitReach), n = juce::jmin (numPoints - 1, i + fitReach) + 1 - first;
            const float* weight = fitWeights.data() + i * (2 * fitReach + 1) + first - i + fitReach;
            std::array<float, 4> xy4 {}, xx4 {};   // four sums side by side, which the processor adds to at once
            auto add = [&] (int k, size_t lane)
            {
                const float w = weight[k] * ref[(size_t) (first + k)];
                xy4[lane] += w * out[(size_t) (first + k)];
                xx4[lane] += w * ref[(size_t) (first + k)];
            };
            int k = 0;
            for (; k + 4 <= n; k += 4) for (int lane = 0; lane < 4; ++lane) add (k + lane, (size_t) lane);
            for (; k < n; ++k) add (k, 0);
            const float xy = xy4[0] + xy4[1] + xy4[2] + xy4[3], xx = xx4[0] + xx4[1] + xx4[2] + xx4[3];
            // Close to half the sample rate this crossover and the engine's oversampled one differ in shape: where two bands
            // of different level meet up there, allow for it.
            float loud = 0.0f, quiet = 1.0e9f;
            for (size_t b = 0; b < (size_t) kMaxBands; ++b)
                if (here[b] > 0.003f)
                {
                    const float g = juce::jmax (1.0e-4f, pathTo[b * 2], pathTo[b * 2 + 1]);
                    loud = juce::jmax (loud, g);
                    quiet = juce::jmin (quiet, g);
                }
            const float high = juce::jlimit (0.0f, 1.0f, (points[(size_t) i].hz / (float) sampleRate - 0.08f) / 0.12f);
            const float tolerance = kRiseTolerance * (1.0f + high * (juce::jmin (6.0f, loud / quiet) - 1.0f));
            if (xx > 0.0f) ad = juce::jlimit (ad, o, o - tolerance * ref[(size_t) i] * xy / xx - skirt[(size_t) i]);
        }

        auto& mo = meanOut[(size_t) i];
        auto& ma = meanAdded[(size_t) i];
        mo += calm * (o - mo);
        ma += calm * (ad - ma);

        // Space: its tail is new in the output too, but it is a reverb, not saturation. Leave out as much as the bands' wet
        // level says there is, spread like the clean sound that went into it. (The tail of a harmonic is a harmonic.)
        auto& so = slowClean[(size_t) i];
        so += remember * (o - ad - so);
        float tail = 0.0f;
        for (int b = 0; b < kMaxBands; ++b) tail += shares[(size_t) i][(size_t) b] * wet[(size_t) b];
        ratio[(size_t) i] = mo > 1.0e-13f ? juce::jlimit (0.0f, 1.0f, (ma - kSpaceMargin * tail * so) / mo) : 0.0f;
    }

    auto smooth = [] (Levels& v)
    {
        for (int pass = 0; pass < 3; ++pass)
        {
            float prev = v[0];
            for (size_t i = 1; i + 1 < (size_t) numPoints; ++i)
            {
                const float cur = v[i];
                v[i] = 0.25f * prev + 0.5f * cur + 0.25f * v[i + 1];
                prev = cur;
            }
        }
    };
    smooth (target);
    ballistics (output, target, seconds);
    if (wantsInput) { smooth (inTarget); ballistics (input, inTarget, seconds); }

    // Clean part: the output's amplitude less the added amplitude.
    Levels gap;
    for (size_t i = 0; i < (size_t) numPoints; ++i)
    {
        bool any = false;
        for (float s : shares[i]) any |= s > 0.0f;
        const float r = any && holdOff == 0 ? juce::jmax (0.0f, ratio[i] - kRatioFloor) / (1.0f - kRatioFloor) : 0.0f;
        // (differences down in the dark between two partials don't count: smoothing would spread them into the visible part)
        const float level = toDb (meanOut[i]) + points[i].tilt;
        gap[i] = juce::jlimit (0.0f, juce::jmin (kMaxGapDb, juce::jmax (0.0f, level - kDarkDb)), -20.0f * std::log10 (juce::jmax (1.0e-4f, 1.0f - std::sqrt (r))));
    }
    smooth (gap);
    for (size_t i = 0; i < (size_t) numPoints; ++i) clean[i] = output[i] - gap[i];
}

bool HarmonicsAnalyzer::movedVisibly() noexcept
{
    constexpr float visible = 0.01f, visibleShare = 0.002f;   // dB: a fraction of a pixel; less than one step of a colour
    const float low = lowestShownDb;
    auto differs = [low, visible] (float a, float b) { return std::abs (juce::jmax (low, a) - juce::jmax (low, b)) > visible; };
    bool moved = false;
    for (size_t i = 0; i < (size_t) numPoints && ! moved; ++i)
    {
        moved = differs (output[i], shownOutput[i]) || differs (clean[i], shownClean[i]) || (wantsInput && differs (input[i], shownInput[i]));
        if (! moved && juce::jmax (low, output[i]) - juce::jmax (low, clean[i]) > visible)   // the colour of what is added
            for (size_t b = 0; b < (size_t) kMaxBands; ++b) moved |= std::abs (shares[i][b] - shownShares[i][b]) > visibleShare;
    }
    if (! moved) return false;
    shownOutput = output;
    shownClean = clean;
    shownInput = input;
    shownShares = shares;
    return true;
}

bool HarmonicsAnalyzer::update (double seconds)
{
    return active && analyse (seconds) && movedVisibly();
}

bool HarmonicsAnalyzer::analyse (double seconds)
{
    const double sr = proc.displayTaps.out[1].getSampleRate();
    if (std::abs (sr - sampleRate) > 0.5) prepare (sr);

    int got = 0;
    readNewSamples (got);
    idleSeconds = got > 0 ? 0.0 : idleSeconds + seconds;
    pendingSeconds += seconds;
    if (got == 0)
    {
        if (idleSeconds < 0.12) return false;   // between two host buffers: hold
        // transport stopped: let everything sink
        bool changed = false;
        const float fall = (float) (kReleaseDbPerSec * pendingSeconds);
        pendingSeconds = 0.0;
        for (auto* v : { &output, &clean, &input })
            for (auto& l : *v) { changed |= l > floorDb; l = juce::jmax (floorDb, l - fall); }
        return changed;
    }

    if (quietSeconds > kRestAfter)
    {
        // nothing but silence for so long that all levels are down: no need to measure it
        if (! resting) { clear(); resting = true; return true; }
        pendingSeconds = 0.0;
        return false;
    }
    resting = false;

    transform (refRing, refL, refR);
    transform (outRing, outL, outR);
    const double elapsed = juce::jlimit (0.001, 0.25, (double) got / sampleRate);
    separate ((float) (1.0 - std::exp (-elapsed / kFitSeconds)));
    if (wantsInput)
    {
        // refL / refR are done with for this frame
        transform (inRing, refL, refR);
        const float norm = 0.5f / juce::square ((float) fftSize * 0.35875f * 0.5f);
        for (size_t k = 0; k < inPower.size(); ++k)
            inPower[k] = norm * (juce::square (refL[2 * k]) + juce::square (refL[2 * k + 1]) + juce::square (refR[2 * k]) + juce::square (refR[2 * k + 1]));
    }
    mapToPoints (juce::jmin (0.25, pendingSeconds));
    pendingSeconds = 0.0;
    return true;
}

} // namespace stsat
