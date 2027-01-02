#include "Engine.h"

namespace stsat
{

using st::dsp::LinearSmoother;

//==============================================================================
void BandProcessor::prepare (double rate, int maxBlock, int channels, int factor)
{
    fs = rate;
    numCh = juce::jlimit (1, 2, channels);
    maxBlockSize = maxBlock;

    saturator.prepare (fs, maxBlock, numCh);
    saturator.setLatencyAlignedOversampling (factor);
    for (auto& f : toneEq) f.prepare (numCh);
    toneApplied.fill (99.0f);
    updateTone();
    feedbackFilter.prepare (fs, numCh);
    feedbackFilter.setParameters (st::dsp::SvfMode::bandPass, settings.feedbackHz, 2.2);
    dynamics.prepare (fs, maxBlock, numCh);
    dry.setSize (numCh, maxBlock, false, false, true);
    ramps.setSize (4, maxBlock, false, false, true);
    settingsApplied = false;

    for (auto* s : { &feedbackGain, &wet, &gainL, &gainR, &bypassMix, &audibleGain, &spreadL, &spreadR })
        s->prepare (fs, 25.0);
    spreadL.setCurrentAndTarget (1.0f);
    spreadR.setCurrentAndTarget (1.0f);

    feedbackGain.setCurrentAndTarget (0.0f);
    wet.setCurrentAndTarget (settings.mix);
    gainL.setCurrentAndTarget (1.0f);
    gainR.setCurrentAndTarget (1.0f);
    bypassMix.setCurrentAndTarget (settings.bypass ? 0.0f : 1.0f);
    audibleGain.setCurrentAndTarget (settings.audible);

    levelCoeff = (float) std::exp (-1.0 / (fs * 0.08));
    levelCoeffBlockN = maxBlock;
    levelCoeffBlock = (float) std::exp (-(double) maxBlock / (fs * 0.08));

    reverb.prepare (fs, juce::jmax (1, factor), maxBlock);
    spaceComp.prepare (fs, maxBlock, 2);
    spaceWet.setSize (2, maxBlock, false, false, true);
    spaceMix.prepare (fs, 30.0);
    duckGain.prepare (fs, 8.0);
    spaceMix.setCurrentAndTarget (0.0f);
    duckGain.setCurrentAndTarget (1.0f);
    reset();
}

void BandProcessor::setOversamplingFactor (int factor)
{
    saturator.setLatencyAlignedOversampling (factor);
}

void BandProcessor::reset()
{
    saturator.reset();
    for (auto& f : toneEq) f.reset();
    feedbackFilter.reset();
    dynamics.reset();
    feedbackState.fill (0.0f);
    levelFollower = 0.0f;
    reverb.reset();
    spaceComp.reset();
    duckEnv = 0.0f;
    spaceRunning = false;
}

void BandProcessor::setSettings (const BandSettings& s) noexcept
{
    if (settingsApplied && s == settings) return;   // called for every chunk: nothing below needs doing while nothing moves
    const BandSettings prev = settings;
    const bool hadPrev = settingsApplied;
    settings = s;
    settingsApplied = true;
    applySettings (hadPrev ? &prev : nullptr);
}

void BandProcessor::applySettings (const BandSettings* prev) noexcept
{
    const auto& s = settings;
    using juce::exactlyEqual;

    if (prev == nullptr || s.style != prev->style)            saturator.setStyle (s.style);
    if (prev == nullptr || ! exactlyEqual (s.driveDb, prev->driveDb)) saturator.setDrive (s.driveDb);
    if (prev == nullptr || s.autoGain != prev->autoGain)      saturator.setAutoGain (s.autoGain);
    if (prev == nullptr || s.toneDb != prev->toneDb)          updateTone();
    if (prev == nullptr || ! exactlyEqual (s.feedbackHz, prev->feedbackHz))
        feedbackFilter.setParameters (st::dsp::SvfMode::bandPass, juce::jlimit (20.0, fs * 0.45, (double) s.feedbackHz), 2.2);

    // Feedback: perceptually scaled, stays below self-oscillation runaway (the saturator bounds it anyway).
    if (prev == nullptr || ! exactlyEqual (s.feedback, prev->feedback))
        feedbackGain.setTarget (s.feedback > 0.0f ? 0.92f * std::pow (s.feedback, 0.7f) : 0.0f);
    if (prev == nullptr || ! exactlyEqual (s.driveSpreadDb, prev->driveSpreadDb))
    {
        spreadL.setTarget (juce::Decibels::decibelsToGain (-0.5f * s.driveSpreadDb));
        spreadR.setTarget (juce::Decibels::decibelsToGain (0.5f * s.driveSpreadDb));
    }
    if (prev == nullptr || ! exactlyEqual (s.mix, prev->mix))         wet.setTarget (s.mix);
    if (prev == nullptr || s.bypass != prev->bypass)                  bypassMix.setTarget (s.bypass ? 0.0f : 1.0f);
    if (prev == nullptr || ! exactlyEqual (s.audible, prev->audible)) audibleGain.setTarget (s.audible);

    if (prev == nullptr || ! exactlyEqual (s.levelDb, prev->levelDb) || ! exactlyEqual (s.pan, prev->pan))
    {
        const float level = juce::Decibels::decibelsToGain (s.levelDb, -100.0f);
        const float p = juce::jlimit (-1.0f, 1.0f, s.pan);
        gainL.setTarget (level * (p <= 0.0f ? 1.0f : std::cos (p * juce::MathConstants<float>::halfPi)));
        gainR.setTarget (level * (p >= 0.0f ? 1.0f : std::cos (-p * juce::MathConstants<float>::halfPi)));
    }

    if (prev == nullptr || ! exactlyEqual (s.dynamics, prev->dynamics)
        || ! exactlyEqual (s.upThresholdDb, prev->upThresholdDb) || ! exactlyEqual (s.upRatio, prev->upRatio)
        || ! exactlyEqual (s.downThresholdDb, prev->downThresholdDb) || ! exactlyEqual (s.downRatio, prev->downRatio)
        || ! exactlyEqual (s.attackMs, prev->attackMs) || ! exactlyEqual (s.releaseMs, prev->releaseMs))
    {
        st::dsp::UpDownCompressor::Params dp;
        dp.depth = s.dynamics;
        dp.upThresholdDb = s.upThresholdDb;
        dp.upRatio = s.upRatio;
        dp.downThresholdDb = s.downThresholdDb;
        dp.downRatio = s.downRatio;
        dp.attackMs = s.attackMs;
        dp.releaseMs = s.releaseMs;
        dp.kneeDb = 6.0f;
        dp.stereoLink = 1.0f;
        dp.rmsBlend = 0.5f;
        dynamics.setParams (dp);
    }

    if (prev == nullptr || ! (s.space == prev->space))
    {
        st::dsp::Reverb::Params rp;
        rp.type = (st::dsp::Reverb::Type) juce::jlimit (0, 7, s.space.type);
        rp.decaySeconds = s.space.decaySeconds;
        rp.size = s.space.size;
        rp.predelayMs = s.space.predelayMs;
        rp.tone = s.space.tone;
        rp.width = s.space.width;
        rp.modulation = 0.35f;
        reverb.setParams (rp);

        st::dsp::UpDownCompressor::Params cp;
        const float k = s.space.compression;
        cp.depth = k > 0.0005f ? 1.0f : 0.0f;
        cp.downThresholdDb = -10.0f - 26.0f * k;
        cp.downRatio = 1.0f + 9.0f * k;
        cp.upThresholdDb = -120.0f;
        cp.upRatio = 1.0f;
        cp.attackMs = 6.0f;
        cp.releaseMs = 140.0f;
        cp.kneeDb = 8.0f;
        spaceComp.setParams (cp);
    }

    if (s.channels != lastChannelMode)
    {
        // Avoid stale state from another channel assignment ringing through.
        saturator.reset();
        feedbackState.fill (0.0f);
        feedbackFilter.reset();
        lastChannelMode = s.channels;
    }
}

void BandProcessor::updateTone()
{
    bool anyActive = false;
    for (int k = 0; k < 4; ++k)
    {
        const float db = settings.toneDb[(size_t) k];
        if (std::abs (db) > 0.01f)
        {
            anyActive = true;
            toneMask |= (uint8_t) (1u << k);
        }
        if (std::abs (db - toneApplied[(size_t) k]) < 0.005f) continue;
        toneApplied[(size_t) k] = db;
        const auto type = k == 0 ? st::dsp::BiquadType::lowShelf : (k == 3 ? st::dsp::BiquadType::highShelf : st::dsp::BiquadType::peak);
        const double f = juce::jmin ((double) defaults::toneFreq[k], fs * 0.4);
        toneEq[(size_t) k].setParameters (type, fs, f, defaults::toneQ[k], db);
    }
    if (! anyActive) toneMask = 0;
}

void BandProcessor::processActiveChannels (juce::AudioBuffer<float>& band, int n, int firstCh, int numActive) noexcept
{
    float* ch[2] = { band.getWritePointer (firstCh), numActive > 1 ? band.getWritePointer (firstCh + 1) : nullptr };

    // A light-weight view over only the active channels (no allocation for <= 32 channels).
    juce::AudioBuffer<float> view (ch, numActive, n);

    const bool dynActive = std::abs (settings.dynamics) > 0.0005f;

    if (dynActive && settings.dynPosition == DynamicsPosition::pre)
        dynamics.process (view, n);

    // Saturation with resonant feedback loop (per frame).
    // Stereo drive spread: extra pre-gain per channel (only when both channels are processed);
    // undone after the saturator when auto gain is on, so it reads as "more/less drive", not level.
    const bool spread = numActive == 2;
    const bool undoSpread = settings.autoGain;

    Saturator::Loop loop;
    loop.filter = &feedbackFilter;
    loop.state = feedbackState.data();
    loop.undoPreGain = undoSpread;
    if (feedbackGain.isSmoothing() || ! juce::exactlyEqual (feedbackGain.getCurrent(), 0.0f))
    {
        feedbackGain.fillRamp (ramps.getWritePointer (0), n);
        loop.gain = ramps.getReadPointer (0);
    }
    const bool spreads = spreadL.isSmoothing() || spreadR.isSmoothing() || ! juce::exactlyEqual (spreadL.getCurrent(), 1.0f)
                         || ! juce::exactlyEqual (spreadR.getCurrent(), 1.0f);
    if (spread && spreads)
    {
        spreadL.fillRamp (ramps.getWritePointer (1), n);
        spreadR.fillRamp (ramps.getWritePointer (2), n);
        loop.preGain[0] = ramps.getReadPointer (1);
        loop.preGain[1] = ramps.getReadPointer (2);
    }
    else
    {
        spreadL.skip (n);
        spreadR.skip (n);
    }
    saturator.process (ch, numActive, n, loop);

    // Tone tilt after the saturator (outside the feedback loop): only run non-zero bands.
    if (toneMask != 0)
        for (int k = 0; k < 4; ++k)
            if (toneMask & (1u << k))
            {
                if (numActive > 1) toneEq[(size_t) k].process (ch[0], ch[1], n);
                else               toneEq[(size_t) k].process (ch[0], n, 0);
            }

    if (dynActive && settings.dynPosition == DynamicsPosition::post)
        dynamics.process (view, n);

    if (dynActive)
    {
        gainChangeDb.store (dynamics.getGainChangeDb(), std::memory_order_relaxed);
        detectorDb.store (dynamics.getDetectorLevelDb(), std::memory_order_relaxed);
    }
    else
    {
        gainChangeDb.store (0.0f, std::memory_order_relaxed);
    }
}

void BandProcessor::process (juce::AudioBuffer<float>& band, int n) noexcept
{
    using namespace st::dsp;
    const int channels = juce::jmin (numCh, band.getNumChannels());
    if (channels <= 0 || n <= 0) return;

    const bool fullyBypassed = ! bypassMix.isSmoothing() && bypassMix.getCurrent() <= 0.0f;
    const bool wetMoves = wet.isSmoothing();
    const float wetNow = wet.getCurrent();
    const bool wetUnity = ! wetMoves && juce::exactlyEqual (wetNow, 1.0f);
    const bool bpMoves = bypassMix.isSmoothing();
    const float bpNow = bypassMix.getCurrent();
    const bool bpUnity = ! bpMoves && juce::exactlyEqual (bpNow, 1.0f);
    const bool gainsMove = audibleGain.isSmoothing() || gainL.isSmoothing() || gainR.isSmoothing();
    // The crossfade at the end reads the dry band while level, pan or mute move, even with mix and bypass at rest.
    const bool dryReadAfter = ! bpUnity || gainsMove;
    const bool needDry = ! wetUnity || dryReadAfter;

    // Keep the unprocessed band only when the band mix or the crossfade at the end reads it.
    if (needDry)
        for (int c = 0; c < channels; ++c)
            dry.copyFrom (c, 0, band, c, 0, n);

    if (! fullyBypassed)
    {
        const bool stereo = channels == 2;
        const auto mode = stereo ? settings.channels : ChannelMode::stereo;
        const bool isMS = mode == ChannelMode::mid || mode == ChannelMode::side;

        if (isMS)
        {
            encodeMidSide (band.getWritePointer (0), band.getWritePointer (1), n);
            if (needDry) encodeMidSide (dry.getWritePointer (0), dry.getWritePointer (1), n);
        }

        switch (mode)
        {
            case ChannelMode::stereo: processActiveChannels (band, n, 0, channels); break;
            case ChannelMode::mid:
            case ChannelMode::left:   processActiveChannels (band, n, 0, 1); break;
            case ChannelMode::side:
            case ChannelMode::right:  processActiveChannels (band, n, 1, 1); break;
        }

        // Band mix (in the processing domain), then back to L/R.
        if (! wetUnity)
        {
            const float* ws = ramps.getReadPointer (0);
            if (wetMoves) wet.fillRamp (ramps.getWritePointer (0), n);
            for (int c = 0; c < channels; ++c)
            {
                float* x = band.getWritePointer (c);
                const float* d = dry.getReadPointer (c);
                if (wetMoves)
                {
                    int i = 0;
                    for (; i + 4 <= n; i += 4)
                    {
                        const Float4 dv = load4 (d + i);
                        store4 (x + i, dv + load4 (ws + i) * (load4 (x + i) - dv));
                    }
                    for (; i < n; ++i) x[i] = d[i] + ws[i] * (x[i] - d[i]);
                }
                else
                {
                    const Float4 vw = four (wetNow);
                    int i = 0;
                    for (; i + 4 <= n; i += 4)
                    {
                        const Float4 dv = load4 (d + i);
                        store4 (x + i, dv + vw * (load4 (x + i) - dv));
                    }
                    for (; i < n; ++i) x[i] = d[i] + wetNow * (x[i] - d[i]);
                }
            }
        }

        if (isMS)
        {
            decodeMidSide (band.getWritePointer (0), band.getWritePointer (1), n);
            if (needDry && dryReadAfter) decodeMidSide (dry.getWritePointer (0), dry.getWritePointer (1), n);
        }
    }
    else
    {
        wet.skip (n);
        feedbackGain.skip (n);
    }

    // Bypass crossfade, level/pan, mute/solo.
    float* l = band.getWritePointer (0);
    float* r = channels > 1 ? band.getWritePointer (1) : nullptr;
    const float* dl = dry.getReadPointer (0);
    const float* dr = channels > 1 ? dry.getReadPointer (1) : nullptr;

    const bool moves = bpMoves || audibleGain.isSmoothing() || gainL.isSmoothing() || gainR.isSmoothing();
    if (moves)
    {
        bypassMix.fillRamp (ramps.getWritePointer (0), n);
        audibleGain.fillRamp (ramps.getWritePointer (1), n);
        gainL.fillRamp (ramps.getWritePointer (2), n);
        gainR.fillRamp (ramps.getWritePointer (3), n);
        const float* bp = ramps.getReadPointer (0);
        const float* a = ramps.getReadPointer (1);
        auto finishMoving = [&] (float* x, const float* d, const float* gains)
        {
            int i = 0;
            for (; i + 4 <= n; i += 4)
            {
                const Float4 dv = load4 (d + i);
                store4 (x + i, (dv + load4 (bp + i) * (load4 (gains + i) * load4 (x + i) - dv)) * load4 (a + i));
            }
            for (; i < n; ++i) x[i] = (d[i] + bp[i] * (gains[i] * x[i] - d[i])) * a[i];
        };
        finishMoving (l, dl, ramps.getReadPointer (2));
        if (r != nullptr) finishMoving (r, dr, ramps.getReadPointer (3));
    }
    else
    {
        const float aNow = audibleGain.getCurrent();
        auto finishSteady = [&] (float* x, const float* d, float gain)
        {
            if (bpUnity)
            {
                const float tot = gain * aNow;
                if (juce::exactlyEqual (tot, 1.0f)) return;
                if (juce::exactlyEqual (tot, 0.0f)) { std::fill (x, x + n, 0.0f); return; }
                const Float4 vt = four (tot);
                int i = 0;
                for (; i + 4 <= n; i += 4) store4 (x + i, load4 (x + i) * vt);
                for (; i < n; ++i) x[i] *= tot;
            }
            else if (bpNow <= 0.0f)
            {
                if (juce::exactlyEqual (aNow, 1.0f)) std::copy (d, d + n, x);
                else if (juce::exactlyEqual (aNow, 0.0f)) std::fill (x, x + n, 0.0f);
                else
                {
                    const Float4 va = four (aNow);
                    int i = 0;
                    for (; i + 4 <= n; i += 4) store4 (x + i, load4 (d + i) * va);
                    for (; i < n; ++i) x[i] = d[i] * aNow;
                }
            }
            else
            {
                const float gWet = bpNow * gain * aNow;
                const float gDry = (1.0f - bpNow) * aNow;
                const Float4 vw = four (gWet), vd = four (gDry);
                int i = 0;
                for (; i + 4 <= n; i += 4) store4 (x + i, vd * load4 (d + i) + vw * load4 (x + i));
                for (; i < n; ++i) x[i] = gDry * d[i] + gWet * x[i];
            }
        };
        finishSteady (l, dl, gainL.getCurrent());
        if (r != nullptr) finishSteady (r, dr, gainR.getCurrent());
    }

    // UI-only level meter: chunk peak + single block exponential decay (eliminates per-sample loop + log10 at 8x OS!)
    float pk = peakOf (l, n);
    if (r != nullptr) pk = juce::jmax (pk, peakOf (r, n));
    const float dec = n == levelCoeffBlockN ? levelCoeffBlock : std::pow (levelCoeff, (float) n);
    const float lvl = juce::jmax (pk, levelFollower * dec);
    levelFollower = flushDenormal (lvl);
    outputLevelDb.store (quickGainToDb (levelFollower, -100.0f), std::memory_order_relaxed);
}

void BandProcessor::addInputTo (juce::AudioBuffer<float>& sum, const juce::AudioBuffer<float>& band, int n) const noexcept
{
    for (int c = 0; c < juce::jmin (sum.getNumChannels(), band.getNumChannels()); ++c)
    {
        auto gain = audibleGain;   // a copy: process() moves the real one along
        const float* x = band.getReadPointer (c);
        if (! gain.isSmoothing())
            juce::FloatVectorOperations::addWithMultiply (sum.getWritePointer (c), x, gain.getCurrent(), n);
        else
            for (int i = 0; i < n; ++i) sum.getWritePointer (c)[i] += x[i] * gain.getNext();
    }
}

void BandProcessor::processSpace (juce::AudioBuffer<float>& band, int n, float duckSourcePeak) noexcept
{
    const auto& sp = settings.space;
    const bool wanted = sp.mix > 0.0005f;

    if (! wanted && ! spaceRunning)
    {
        spaceLevelDb.store (-100.0f, std::memory_order_relaxed);
        spaceDuckDb.store (0.0f, std::memory_order_relaxed);
        return;
    }

    if (wanted && ! spaceRunning)
    {
        reverb.reset();
        spaceComp.reset();
        spaceMix.setCurrentAndTarget (0.0f);
    }
    spaceRunning = true;
    spaceMix.setTarget (wanted ? sp.mix : 0.0f);

    const int channels = juce::jmin (2, band.getNumChannels());
    const float* inL = band.getReadPointer (0);
    const float* inR = channels > 1 ? band.getReadPointer (1) : inL;
    float* wl = spaceWet.getWritePointer (0);
    float* wr = spaceWet.getWritePointer (1);
    reverb.process (inL, inR, wl, wr, n);

    if (sp.compression > 0.0005f)
    {
        juce::AudioBuffer<float> view (spaceWet.getArrayOfWritePointers(), 2, n);
        spaceComp.process (view, n);
    }

    // Ducking: follow the chosen source (instant attack, adjustable release) and pull the wet down.
    const float blockSeconds = (float) ((double) n / fs);
    const float rel = std::exp (-blockSeconds / juce::jmax (0.01f, sp.duckReleaseMs * 0.001f));
    duckEnv = duckSourcePeak > duckEnv ? duckSourcePeak : duckEnv * rel;
    duckEnv = st::dsp::flushDenormal (duckEnv);
    const float envDb = juce::Decibels::gainToDecibels (duckEnv, -100.0f);
    const float reductionDb = sp.duck * 30.0f * juce::jlimit (0.0f, 1.0f, (envDb + 48.0f) / 42.0f);
    duckGain.setTarget (juce::Decibels::decibelsToGain (-reductionDb));

    // The wet follows the band's mute / solo / bypass state.
    const float audible = audibleGain.getCurrent() * bypassMix.getCurrent();
    float* outL = band.getWritePointer (0);
    float* outR = channels > 1 ? band.getWritePointer (1) : nullptr;
    float peak = 0.0f;

    if (! spaceMix.isSmoothing() && ! duckGain.isSmoothing())
    {
        using namespace st::dsp;
        const float gn = spaceMix.getCurrent() * duckGain.getCurrent() * audible;
        const Float4 vgn = four (gn);
        Float4 vPk = four (0.0f);
        int i = 0;
        if (outR != nullptr)
        {
            for (; i + 4 <= n; i += 4)
            {
                const Float4 lv = load4 (wl + i) * vgn, rv = load4 (wr + i) * vgn;
                store4 (outL + i, load4 (outL + i) + lv);
                store4 (outR + i, load4 (outR + i) + rv);
                vPk = larger (vPk, larger (magnitude (lv), magnitude (rv)));
            }
            peak = largest (vPk);
            for (; i < n; ++i)
            {
                const float l = wl[i] * gn, r = wr[i] * gn;
                outL[i] += l; outR[i] += r;
                peak = juce::jmax (peak, std::abs (l), std::abs (r));
            }
        }
        else
        {
            const Float4 vHalf = four (0.5f);
            for (; i + 4 <= n; i += 4)
            {
                const Float4 lv = load4 (wl + i) * vgn, rv = load4 (wr + i) * vgn;
                store4 (outL + i, load4 (outL + i) + (lv + rv) * vHalf);
                vPk = larger (vPk, larger (magnitude (lv), magnitude (rv)));
            }
            peak = largest (vPk);
            for (; i < n; ++i)
            {
                const float l = wl[i] * gn, r = wr[i] * gn;
                outL[i] += 0.5f * (l + r);
                peak = juce::jmax (peak, std::abs (l), std::abs (r));
            }
        }
    }
    else
    {
        for (int i = 0; i < n; ++i)
        {
            const float gn = spaceMix.getNext() * duckGain.getNext() * audible;
            const float l = wl[i] * gn, r = wr[i] * gn;
            if (outR != nullptr) { outL[i] += l; outR[i] += r; }
            else outL[i] += 0.5f * (l + r);
            peak = juce::jmax (peak, std::abs (l), std::abs (r));
        }
    }

    spaceLevel = juce::jmax (peak, spaceLevel * 0.97f);
    spaceLevelDb.store (st::dsp::quickGainToDb (spaceLevel, -100.0f), std::memory_order_relaxed);
    spaceDuckDb.store (-reductionDb, std::memory_order_relaxed);

    if (! wanted && ! spaceMix.isSmoothing() && spaceMix.getCurrent() <= 0.0f)
        spaceRunning = false;
}

//==============================================================================
void Engine::prepare (double sampleRate, int maxBlockSize, int channels)
{
    baseRate = sampleRate;
    maxBlock = maxBlockSize;
    numCh = juce::jlimit (1, 2, channels);

    oversampler.prepare (sampleRate, maxBlockSize, numCh, 3);
    dryDelay.prepare (numCh, oversampler.getLatencySamples (3) + 64);
    dryBuffer.setSize (numCh, maxBlockSize, false, false, true);

    const int maxOs = oversampler.getMaxOversampledBlockSize();
    for (auto& b : bandBuffers)
        b.setSize (numCh, maxOs, false, false, true);
    osInput.setSize (numCh, maxOs, false, false, true);
    cleanSum.setSize (numCh, maxOs, false, false, true);
    ramps.setSize (5, maxBlockSize, false, false, true);

    for (auto* s : { &inGain, &outGain, &mixSmoother, &panL, &panR, &dryMatch })
        s->prepare (sampleRate, 30.0);
    deltaAmount.prepare (sampleRate, 20.0);
    inGain.setCurrentAndTarget (juce::Decibels::decibelsToGain (global.inputGainDb));
    outGain.setCurrentAndTarget (juce::Decibels::decibelsToGain (global.outputGainDb));
    mixSmoother.setCurrentAndTarget (global.mix);
    dryMatch.setCurrentAndTarget (global.mix > 0.0f || global.mixMoves ? 1.0f : 0.0f);
    deltaAmount.setCurrentAndTarget (global.delta ? 1.0f : 0.0f);
    panL.setCurrentAndTarget (1.0f);
    panR.setCurrentAndTarget (1.0f);

    currentFactor = -1;
    globalApplied = false;
    setQuality (global.qualityIndex);
    reset();
}

void Engine::setQuality (int qualityIndex)
{
    const int q = juce::jlimit (0, 3, qualityIndex);
    if (q == currentFactor) return;
    global.qualityIndex = q;

    currentFactor = q;
    globalApplied = false;   // the crossover starts over
    oversampler.setFactorIndex (q);
    dryDelay.setDelay (oversampler.getLatencySamples (q));

    const double osRate = baseRate * (1 << q);
    crossover.prepare (osRate, maxBlock * (1 << q), numCh);
    crossover.setNumBands (global.numBands);
    crossover.setSlope (global.slope);
    for (int i = 0; i < kMaxCrossovers; ++i)
        crossover.setCrossoverFrequency (i, global.crossovers[(size_t) i]);

    for (int b = 0; b < kMaxBands; ++b)
    {
        bands[(size_t) b].prepare (osRate, oversampler.getMaxOversampledBlockSize(), numCh, 1 << q);
        bands[(size_t) b].setSettings (bandSettings[(size_t) b]);
    }
}

void Engine::reset()
{
    oversampler.reset();
    crossover.reset();
    dryDelay.reset();
    for (auto& b : bands) b.reset();
}

void Engine::setGlobal (const GlobalSettings& g) noexcept
{
    if (globalApplied && g == global) return;   // called for every chunk
    global = g;
    globalApplied = true;

    crossover.setNumBands (juce::jlimit (1, kMaxBands, g.numBands));
    crossover.setSlope (g.slope);

    // Keep crossovers ascending (the UI does too; this guards automation).
    float last = 10.0f;
    for (int i = 0; i < kMaxCrossovers; ++i)
    {
        const float f = juce::jmax (g.crossovers[(size_t) i], last * 1.12f);
        crossover.setCrossoverFrequency (i, f);
        last = f;
    }

    inGain.setTarget (juce::Decibels::decibelsToGain (g.inputGainDb));
    outGain.setTarget (juce::Decibels::decibelsToGain (g.outputGainDb));
    mixSmoother.setTarget (juce::jlimit (0.0f, 1.0f, g.mix));
    dryMatch.setTarget (g.mix > 0.0f || g.mixMoves ? 1.0f : 0.0f);
    deltaAmount.setTarget (g.delta ? 1.0f : 0.0f);
    const float p = juce::jlimit (-1.0f, 1.0f, g.outputPan);
    panL.setTarget (p <= 0.0f ? 1.0f : std::cos (p * juce::MathConstants<float>::halfPi));
    panR.setTarget (p >= 0.0f ? 1.0f : std::cos (-p * juce::MathConstants<float>::halfPi));
}

void Engine::setBand (int band, const BandSettings& s) noexcept
{
    bandSettings[(size_t) band] = s;
    bands[(size_t) band].setSettings (s);
}

void Engine::process (juce::AudioBuffer<float>& buffer, int n) noexcept
{
    using namespace st::dsp;
    n = juce::jmin (n, maxBlock);
    const int channels = juce::jmin (numCh, buffer.getNumChannels());
    if (channels <= 0 || n <= 0) return;

    const bool mixUnity = ! mixSmoother.isSmoothing() && juce::exactlyEqual (mixSmoother.getCurrent(), 1.0f);
    const bool bypassOs = currentFactor == 0;
    const bool needDry = ! bypassOs || ! mixUnity;

    // The summed bands carry the crossover's phase shift, and a plain dry signal would cancel them around the crossovers.
    // So the dry side of the mix is the raw sum of the same split, kept in `osInput` before the bands are processed
    // (it also shares the oversampler's own phase). At 0 % (and bypass) it is the plain delayed input; `dryMatch` fades between the two.
    // An LFO that touches 0 % doesn't get there: each of those fades would be a notch at the crossovers.
    const bool matchMoves = dryMatch.isSmoothing();
    const bool needSplitSum = ! mixUnity && (matchMoves || dryMatch.getCurrent() > 0.0f);

    // Delta subtracts the bands as they come in, before they are processed, for the same reason.
    const bool listening = deltaAmount.isSmoothing() || deltaAmount.getCurrent() > 0.0f;

    // Dry path (latency compensated) for the global mix; at 1x with mix=100% there is no latency state to keep warm.
    if (needDry)
    {
        for (int c = 0; c < channels; ++c)
            dryBuffer.copyFrom (c, 0, buffer, c, 0, n);
        if (! bypassOs)
        {
            juce::AudioBuffer<float> dryView (dryBuffer.getArrayOfWritePointers(), channels, n);
            dryDelay.process (dryView, n);
        }
    }

    // Input gain (while it moves, its ramp stays in row 0 until the mix below)
    const bool inMoves = inGain.isSmoothing();
    {
        const float now = inGain.getCurrent();
        if (inMoves)
        {
            inGain.fillRamp (ramps.getWritePointer (0), n);
            const float* ramp = ramps.getReadPointer (0);
            for (int c = 0; c < channels; ++c)
            {
                float* x = buffer.getWritePointer (c);
                int i = 0;
                for (; i + 4 <= n; i += 4) store4 (x + i, load4 (x + i) * load4 (ramp + i));
                for (; i < n; ++i) x[i] *= ramp[i];
            }
        }
        else if (! juce::exactlyEqual (now, 1.0f))
        {
            const Float4 vn = four (now);
            for (int c = 0; c < channels; ++c)
            {
                float* x = buffer.getWritePointer (c);
                int i = 0;
                for (; i + 4 <= n; i += 4) store4 (x + i, load4 (x + i) * vn);
                for (; i < n; ++i) x[i] *= now;
            }
        }
    }

    const int active = juce::jlimit (1, kMaxBands, global.numBands);
    bool anySpace = false, needInputPeak = false;
    for (int b = 0; b < active; ++b)
        if (bands[(size_t) b].isSpaceActive())
        {
            anySpace = true;
            if (bands[(size_t) b].getSettings().space.duckSource == 2) needInputPeak = true;
        }

    // Up-sample (bypass oversampler completely at 1x)
    juce::dsp::AudioBlock<float> block (buffer.getArrayOfWritePointers(), (size_t) channels, (size_t) n);
    juce::dsp::AudioBlock<float> up = bypassOs ? block : oversampler.processUp (block);
    const int osN = (int) up.getNumSamples();

    float inputPeak = 0.0f;
    if (needInputPeak)
        for (int c = 0; c < channels; ++c)
            inputPeak = juce::jmax (inputPeak, peakOf (up.getChannelPointer ((size_t) c), osN));

    if (active == 1)
    {
        // Single-band fast path: process directly in-place on `up` (skips osInput, crossover copy, up.clear & sum!)
        // Still notify crossover so activeBands/slope state transitions stay identical if numBands later increases.
        float* upPtrs[2] = { up.getChannelPointer (0), channels > 1 ? up.getChannelPointer (1) : nullptr };
        juce::AudioBuffer<float> bandView (upPtrs, channels, osN);
        crossover.process (bandView, &bandView, osN);
        if (needSplitSum)
            for (int c = 0; c < channels; ++c)
                osInput.copyFrom (c, 0, upPtrs[c], osN);
        if (onBandSplit && (wantBandSplitMask & 1u)) onBandSplit (0, bandView, osN);
        if (listening)
        {
            cleanSum.clear (0, osN);
            bands[0].addInputTo (cleanSum, bandView, osN);
        }
        bands[0].process (bandView, osN);
        if (anySpace)
        {
            const int src = bands[0].getSettings().space.duckSource;
            float duckLevel = 0.0f;
            if (src == 2) duckLevel = inputPeak;
            else if (src <= 1 || src == 3)
            {
                for (int c = 0; c < channels; ++c)
                    duckLevel = juce::jmax (duckLevel, peakOf (upPtrs[c], osN));
            }
            bands[0].processSpace (bandView, osN, duckLevel);
        }
    }
    else
    {
        for (int c = 0; c < channels; ++c)
            osInput.copyFrom (c, 0, up.getChannelPointer ((size_t) c), osN);
        juce::AudioBuffer<float> osView (osInput.getArrayOfWritePointers(), channels, osN);
        crossover.process (osView, bandBuffers.data(), osN);
        if (needSplitSum)
            for (int c = 0; c < channels; ++c)
            {
                osInput.copyFrom (c, 0, bandBuffers[0], c, 0, osN);
                for (int b = 1; b < active; ++b)
                    osInput.addFrom (c, 0, bandBuffers[(size_t) b], c, 0, osN);
            }

        if (listening) cleanSum.clear (0, osN);

        std::array<float, kMaxBands> bandPeak {};
        float allPeak = 0.0f;
        for (int b = 0; b < active; ++b)
        {
            juce::AudioBuffer<float> bandView (bandBuffers[(size_t) b].getArrayOfWritePointers(), channels, osN);
            if (onBandSplit && (wantBandSplitMask & (1u << b))) onBandSplit (b, bandView, osN);
            if (listening) bands[(size_t) b].addInputTo (cleanSum, bandView, osN);
            bands[(size_t) b].process (bandView, osN);

            if (anySpace)
            {
                float bp = 0.0f;
                for (int c = 0; c < channels; ++c)
                    bp = juce::jmax (bp, peakOf (bandView.getReadPointer (c), osN));
                bandPeak[(size_t) b] = bp;
                allPeak = juce::jmax (allPeak, bp);
            }
        }

        // Space (per-band reverb) + ducking, then sum (copy band 0 instead of clearing up first!).
        for (int b = 0; b < active; ++b)
        {
            juce::AudioBuffer<float> bandView (bandBuffers[(size_t) b].getArrayOfWritePointers(), channels, osN);
            if (anySpace && bands[(size_t) b].isSpaceActive())
            {
                const int src = bands[(size_t) b].getSettings().space.duckSource;
                float duckLevel = bandPeak[(size_t) b];
                if (src == 1) duckLevel = allPeak;
                else if (src == 2) duckLevel = inputPeak;
                else if (src >= 3) duckLevel = (src - 3) < active ? bandPeak[(size_t) (src - 3)] : 0.0f;
                bands[(size_t) b].processSpace (bandView, osN, duckLevel);
            }

            if (b == 0)
                for (int c = 0; c < channels; ++c)
                    std::copy (bandView.getReadPointer (c), bandView.getReadPointer (c) + osN, up.getChannelPointer ((size_t) c));
            else
                for (int c = 0; c < channels; ++c)
                {
                    float* dst = up.getChannelPointer ((size_t) c);
                    const float* s = bandView.getReadPointer (c);
                    int i = 0;
                    for (; i + 4 <= osN; i += 4) store4 (dst + i, load4 (dst + i) + load4 (s + i));
                    for (; i < osN; ++i) dst[i] += s[i];
                }
        }
    }

    // Global mix, before down-sampling so that the split's raw sum shares the bands' way down. out = m * bands + (1 - m) * dry
    const bool dryMoves = mixSmoother.isSmoothing() || matchMoves || listening;
    float plainDry = 0.0f;                             // gain of the plain delayed dry signal, added after down-sampling
    float* plainDryRamp = ramps.getWritePointer (4);   // ... while it moves
    if (mixUnity && ! listening)
    {
        dryMatch.skip (n);
    }
    else if (! dryMoves && ! inMoves)
    {
        const float m = mixSmoother.getCurrent(), match = dryMatch.getCurrent();
        const float splitGain = (1.0f - m) * match / inGain.getCurrent();   // the dry signal has no input gain
        plainDry = (1.0f - m) * (1.0f - match);
        for (int c = 0; c < channels; ++c)
        {
            float* x = up.getChannelPointer ((size_t) c);
            juce::FloatVectorOperations::multiply (x, m, osN);
            if (needSplitSum) juce::FloatVectorOperations::addWithMultiply (x, osInput.getReadPointer (c), splitGain, osN);
        }
    }
    else
    {
        float* wetRamp = ramps.getWritePointer (1);
        float* splitRamp = ramps.getWritePointer (2);
        const float* inRamp = ramps.getReadPointer (0);
        const float inNow = inGain.getCurrent();
        mixSmoother.fillRamp (wetRamp, n);
        dryMatch.fillRamp (splitRamp, n);
        for (int i = 0; i < n; ++i)
        {
            const float dryGain = 1.0f - wetRamp[i], match = splitRamp[i];
            plainDryRamp[i] = dryGain * (1.0f - match);
            splitRamp[i] = dryGain * match / (inMoves ? inRamp[i] : inNow);
        }
        float* cleanRamp = ramps.getWritePointer (3);
        if (listening)   // the dry signal goes, and out = m * (bands - their input)
        {
            deltaAmount.fillRamp (cleanRamp, n);
            for (int i = 0; i < n; ++i)
            {
                plainDryRamp[i] *= 1.0f - cleanRamp[i];
                splitRamp[i] *= 1.0f - cleanRamp[i];
                cleanRamp[i] *= wetRamp[i];
            }
        }
        const int factor = osN / n;
        for (int c = 0; c < channels; ++c)
        {
            float* x = up.getChannelPointer ((size_t) c);
            const float* raw = osInput.getReadPointer (c);
            for (int i = 0; i < n; ++i)
                for (int k = i * factor; k < (i + 1) * factor; ++k)
                    x[k] = wetRamp[i] * x[k] + (needSplitSum ? splitRamp[i] * raw[k] : 0.0f);
            if (listening)
                for (int i = 0; i < n; ++i)
                    for (int k = i * factor; k < (i + 1) * factor; ++k)
                        x[k] -= cleanRamp[i] * cleanSum.getReadPointer (c)[k];
        }
    }

    // Down-sample back into `buffer`
    if (! bypassOs)
        oversampler.processDown (block);

    if (! mixUnity)
        for (int c = 0; c < channels; ++c)
        {
            if (dryMoves || inMoves)
                juce::FloatVectorOperations::addWithMultiply (buffer.getWritePointer (c), dryBuffer.getReadPointer (c), plainDryRamp, n);
            else if (plainDry > 0.0f)
                juce::FloatVectorOperations::addWithMultiply (buffer.getWritePointer (c), dryBuffer.getReadPointer (c), plainDry, n);
        }

    // Output gain & pan
    if (outGain.isSmoothing() || panL.isSmoothing() || panR.isSmoothing())
    {
        outGain.fillRamp (ramps.getWritePointer (1), n);
        panL.fillRamp (ramps.getWritePointer (2), n);
        panR.fillRamp (ramps.getWritePointer (3), n);
        for (int c = 0; c < channels; ++c)
        {
            juce::FloatVectorOperations::multiply (buffer.getWritePointer (c), ramps.getReadPointer (1), n);
            if (channels == 2) juce::FloatVectorOperations::multiply (buffer.getWritePointer (c), ramps.getReadPointer (2 + c), n);
        }
    }
    else
    {
        for (int c = 0; c < channels; ++c)
        {
            const float gp = outGain.getCurrent() * (channels == 2 ? (c == 0 ? panL : panR).getCurrent() : 1.0f);
            if (! juce::exactlyEqual (gp, 1.0f)) juce::FloatVectorOperations::multiply (buffer.getWritePointer (c), gp, n);
        }
    }

    // Fast SIMD NaN/Inf check (only zeroes individual samples if sum is non-finite)
    for (int c = 0; c < channels; ++c)
    {
        float* x = buffer.getWritePointer (c);
        Float4 acc = four (0.0f);
        int i = 0;
        for (; i + 4 <= n; i += 4) acc += load4 (x + i);
        float s = sum (acc);
        for (; i < n; ++i) s += x[i];
        if (! std::isfinite (s))
            for (int k = 0; k < n; ++k)
                if (! std::isfinite (x[k])) x[k] = 0.0f;
    }
}

} // namespace stsat
