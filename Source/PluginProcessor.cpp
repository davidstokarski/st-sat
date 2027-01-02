#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "ui/Look.h"
#include "ui/Strip.h"
#include "FactoryPresets.h"

using namespace stsat;

namespace
{
    constexpr int kChunk = 64;   // modulation / parameter update granularity (base-rate samples)
}

StSatProcessor::StSatProcessor()
    : ProcessorBase (BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo(), true)
                                      .withOutput ("Output", juce::AudioChannelSet::stereo(), true),
                     createParameterLayout (getModConfig())),
      modMatrix (apvts, getModConfig())
{
    look::applyTheme();
    for (auto& id : getModulatableParameterIds())
        targetIndex[id] = modMatrix.addTarget (id);

    bind (inGain, ids::inputGain);
    bind (outGain, ids::outputGain);
    bind (mix, ids::mix);
    bind (outPan, ids::outputPan);
    bind (numBands, ids::numBands);
    bind (slope, ids::slope);
    bind (quality, ids::quality);
    bind (autoGain, ids::autoGain);
    bind (bypassAll, ids::bypass);
    bind (deltaListen, ids::delta);
    presets.keepParameters = { ids::bypass, ids::delta };
    ab.keepParameters = { ids::bypass, ids::delta };
    for (int i = 0; i < kMaxCrossovers; ++i)
        bind (crossovers[(size_t) i], ids::crossover (i));

    for (int b = 0; b < kMaxBands; ++b)
    {
        auto& r = bandRefs[(size_t) b];
        auto id = [b] (const char* s) { return ids::band (b, s); };
        bind (r.style, id ("style"));             bind (r.drive, id ("drive"));
        bind (r.driveSpread, id ("drive_spread"));
        bind (r.dyn, id ("dyn"));                 bind (r.upT, id ("dyn_up_thresh"));
        bind (r.upR, id ("dyn_up_ratio"));        bind (r.downT, id ("dyn_down_thresh"));
        bind (r.downR, id ("dyn_down_ratio"));    bind (r.attack, id ("dyn_attack"));
        bind (r.release, id ("dyn_release"));     bind (r.dynPos, id ("dyn_pos"));
        bind (r.toneLow, id ("tone_low"));        bind (r.toneLmid, id ("tone_lmid"));
        bind (r.toneHmid, id ("tone_hmid"));      bind (r.toneHigh, id ("tone_high"));
        bind (r.fb, id ("fb"));
        bind (r.fbFreq, id ("fb_freq"));          bind (r.mix, id ("mix"));
        bind (r.level, id ("level"));             bind (r.pan, id ("pan"));
        bind (r.chan, id ("chan"));               bind (r.mute, id ("mute"));
        bind (r.solo, id ("solo"));               bind (r.bypass, id ("bypass"));
        bind (r.spType, id ("space_type"));       bind (r.spMix, id ("space_mix"));
        bind (r.spDecay, id ("space_decay"));     bind (r.spSize, id ("space_size"));
        bind (r.spPre, id ("space_predelay"));    bind (r.spTone, id ("space_tone"));
        bind (r.spWidth, id ("space_width"));     bind (r.spComp, id ("space_comp"));
        bind (r.spDuck, id ("space_duck"));       bind (r.spDuckSrc, id ("space_duck_src"));
        bind (r.spDuckRel, id ("space_duck_release"));
    }

    engine.onBandSplit = [this] (int band, const juce::AudioBuffer<float>& b, int osN)
    {
        // Decimate the band to the base rate for the envelope followers (level detection only).
        const int factor = engine.getOversamplingFactor();
        auto& dest = bandEnvBuffers[(size_t) band];
        const int n = juce::jmin (dest.getNumSamples(), osN / factor);
        for (int c = 0; c < juce::jmin (b.getNumChannels(), dest.getNumChannels()); ++c)
        {
            const float* src = b.getReadPointer (c);
            float* d = dest.getWritePointer (c);
            for (int i = 0; i < n; ++i) d[i] = src[i * factor];
        }
        bandEnvCount[(size_t) band] = n;
    };

    registerFactoryPresets (presets);
    apvts.addParameterListener (ids::quality, this);
}

StSatProcessor::~StSatProcessor()
{
    unregisterInstance();   // first: views of this instance (elsewhere) still use its members
    apvts.removeParameterListener (ids::quality, this);
    cancelPendingUpdate();
}

void StSatProcessor::applyQualityChange()
{
    const int q = juce::jlimit (0, 3, quality.getInt());
    if (! prepared.load (std::memory_order_acquire) || q == engine.getQuality())
        return;

    // Re-preparing allocates, so never do it on the audio thread: pause processing (the wrapper
    // outputs silence for the few blocks this takes), rebuild, resume, then tell the host.
    suspendProcessing (true);
    engine.setQuality (q);
    watcher.mark();
    suspendProcessing (false);
    setLatencySamples (engine.getLatencySamples());
}

void StSatProcessor::bind (MRef& r, const juce::String& id)
{
    r.bind (apvts, id);
    auto it = targetIndex.find (id);
    r.target = it != targetIndex.end() ? it->second : -1;
}

float StSatProcessor::value (const MRef& r) const noexcept
{
    const float plain = r.get();
    if (r.target < 0 || ! modMatrix.isTargetModulated (r.target))
        return plain;

    const float base = r.param->convertTo0to1 (plain);
    return r.param->convertFrom0to1 (modMatrix.getModulatedNormalised (r.target, base));
}

//==============================================================================
void StSatProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    prepareShell (sampleRate);
    for (auto* tap : { &displayTaps.in, &displayTaps.out })
        for (auto& s : *tap)
        {
            s.prepare (sampleRate);
            s.setActive (false);   // the display reads the history, not the FIFO
        }

    const int channels = juce::jmax (1, getTotalNumOutputChannels());
    engine.prepare (sampleRate, kChunk, channels);
    modMatrix.prepare (sampleRate, kChunk);

    for (auto& b : bandEnvBuffers)
        b.setSize (channels, kChunk, false, true, true);
    bandEnvCount.fill (0);

    updateEngineSettings (true, true);
    engine.setQuality (quality.getInt());
    engine.reset();
    watcher.mark();
    prepared.store (true, std::memory_order_release);

    setLatencySamples (engine.getLatencySamples());
    juce::ignoreUnused (samplesPerBlock);
}

void StSatProcessor::updateEngineSettings (bool modActive, bool tapping) noexcept
{
    auto readVal = [this, modActive] (const MRef& r) noexcept -> float
    {
        return modActive ? value (r) : r.get();
    };

    Engine::GlobalSettings g;
    g.numBands = juce::jlimit (1, kMaxBands, numBands.getInt());
    g.slope = (st::dsp::Crossover::Slope) juce::jlimit (0, 2, slope.getInt());
    g.qualityIndex = juce::jlimit (0, 3, quality.getInt());
    g.inputGainDb = readVal (inGain);
    g.outputGainDb = readVal (outGain);
    g.mix = readVal (mix) * 0.01f;
    g.outputPan = readVal (outPan) * 0.01f;
    g.mixMoves = modActive && ! bypassAll.getBool() && mix.target >= 0 && modMatrix.isTargetModulated (mix.target);
    g.delta = deltaListen.getBool() && ! bypassAll.getBool();
    if (bypassAll.getBool()) g.inputGainDb = g.outputGainDb = g.mix = g.outputPan = 0.0f;   // the delayed dry signal alone
    for (int i = 0; i < kMaxCrossovers; ++i)
        g.crossovers[(size_t) i] = readVal (crossovers[(size_t) i]);
    engine.setGlobal (g);

    auto& tap = displayTaps;
    constexpr auto relaxed = std::memory_order_relaxed;
    if (tapping)
    {
        tap.numBands.store (g.numBands, relaxed);
        tap.inGainDb.store (g.inputGainDb, relaxed);
        tap.outGainDb.store (g.outputGainDb, relaxed);
        tap.mix.store (g.mix, relaxed);
        tap.outPan.store (g.outputPan, relaxed);
    }

    bool anySolo = false;
    for (int b = 0; b < g.numBands; ++b)
        anySolo |= bandRefs[(size_t) b].solo.getBool();

    const bool ag = autoGain.getBool();

    for (int b = 0; b < kMaxBands; ++b)
    {
        const auto& r = bandRefs[(size_t) b];
        BandSettings s;
        s.style = r.style.getInt();
        s.driveDb = readVal (r.drive);
        s.driveSpreadDb = readVal (r.driveSpread);
        s.dynamics = readVal (r.dyn) * 0.01f;
        s.upThresholdDb = readVal (r.upT);
        s.upRatio = readVal (r.upR);
        s.downThresholdDb = readVal (r.downT);
        s.downRatio = readVal (r.downR);
        s.attackMs = readVal (r.attack);
        s.releaseMs = readVal (r.release);
        s.dynPosition = r.dynPos.getInt() == 0 ? DynamicsPosition::pre : DynamicsPosition::post;
        s.toneDb = { readVal (r.toneLow), readVal (r.toneLmid), readVal (r.toneHmid), readVal (r.toneHigh) };
        s.feedback = readVal (r.fb) * 0.01f;
        s.feedbackHz = readVal (r.fbFreq);
        s.mix = readVal (r.mix) * 0.01f;
        s.levelDb = readVal (r.level);
        s.pan = readVal (r.pan) * 0.01f;
        s.channels = (ChannelMode) juce::jlimit (0, 4, r.chan.getInt());
        s.bypass = r.bypass.getBool();
        s.audible = (r.mute.getBool() || (anySolo && ! r.solo.getBool())) ? 0.0f : 1.0f;
        s.autoGain = ag;
        s.space.type = r.spType.getInt();
        s.space.mix = readVal (r.spMix) * 0.01f;
        s.space.decaySeconds = readVal (r.spDecay);
        s.space.size = readVal (r.spSize) * 0.01f;
        s.space.predelayMs = readVal (r.spPre);
        s.space.tone = readVal (r.spTone) * 0.01f;
        s.space.width = readVal (r.spWidth) * 0.01f;
        s.space.compression = readVal (r.spComp) * 0.01f;
        s.space.duck = readVal (r.spDuck) * 0.01f;
        s.space.duckSource = r.spDuckSrc.getInt();
        s.space.duckReleaseMs = readVal (r.spDuckRel);
        engine.setBand (b, s);

        if (tapping)
        {
            auto& tb = tap.bands[(size_t) b];
            tb.levelDb.store (s.levelDb, relaxed);
            tb.pan.store (s.pan, relaxed);
            tb.audible.store (s.audible, relaxed);
            tb.mix.store (s.mix, relaxed);
            for (size_t k = 0; k < 4; ++k) tb.toneDb[k].store (s.toneDb[k], relaxed);
            tb.bypass.store (s.bypass, relaxed);
        }
    }
}

void StSatProcessor::pushTap (std::array<st::AnalyzerSource, 2>& tap, const juce::AudioBuffer<float>& b, int channels, int numSamples) noexcept
{
    for (int c = 0; c < 2; ++c)
    {
        const float* x = b.getReadPointer (juce::jmin (c, channels - 1));
        tap[(size_t) c].push (&x, 1, numSamples);
    }
}

void StSatProcessor::runModulation (const juce::AudioBuffer<float>& chunk, int channels, int n) noexcept
{
    // Envelope followers: input is fed for this chunk, bands from the previous chunk.
    for (int e = 0, num = modMatrix.getConfig().numEnvelopes; e < num; ++e)
    {
        const int src = modMatrix.getEnvelopeInputChoice (e);
        if (src == 0)
            modMatrix.feedEnvelopeInput (e, chunk.getArrayOfReadPointers(), channels, n);
        else if (src - 1 < kMaxBands && bandEnvCount[(size_t) (src - 1)] > 0)
        {
            auto& bb = bandEnvBuffers[(size_t) (src - 1)];
            modMatrix.feedEnvelopeInput (e, bb.getArrayOfReadPointers(), channels, bandEnvCount[(size_t) (src - 1)]);
        }
    }
    modMatrix.advance (n);
}

void StSatProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    st::dsp::FastNoDenormals noDenormals;
    if (! prepared.load (std::memory_order_acquire)) return;

    const int numIn = getTotalNumInputChannels();
    const int numOut = getTotalNumOutputChannels();
    const int total = buffer.getNumSamples();
    if (total <= 0) return;

    for (int c = numIn; c < numOut; ++c)
        buffer.clear (c, 0, total);

    const int channels = juce::jmin (2, numOut, buffer.getNumChannels());
    if (channels <= 0) return;

    // Fast SIMD NaN/Inf sanitization once per block
    for (int c = 0; c < channels; ++c)
    {
        float* p = buffer.getWritePointer (c);
        st::dsp::Float4 acc = st::dsp::four (0.0f);
        int i = 0;
        for (; i + 4 <= total; i += 4) acc += st::dsp::load4 (p + i);
        float s = st::dsp::sum (acc);
        for (; i < total; ++i) s += p[i];
        if (! std::isfinite (s))
            for (int k = 0; k < total; ++k)
                if (! std::isfinite (p[k])) p[k] = 0.0f;
    }

    const bool modActive = modMatrix.hasActiveRoutes();
    const bool modRuns = modActive || openEditors.load (std::memory_order_relaxed) > 0;   // for the tiles; the sound only follows modActive
    if (modRuns)
        if (auto* ph = getPlayHead())
            if (auto pos = ph->getPosition())
                modMatrix.setTransport (*pos);

    inputMeter.push (buffer, total);
    preAnalyzer.push (buffer, total);
    const bool tapping = displayTaps.active.load (std::memory_order_relaxed);   // once: both taps get this block or neither
    if (tapping) pushTap (displayTaps.in, buffer, channels, total);

    uint32_t envBandMask = 0;
    if (modRuns)
    {
        for (int e = 0, num = modMatrix.getConfig().numEnvelopes; e < num; ++e)
        {
            const int src = modMatrix.getEnvelopeInputChoice (e);
            if (src >= 1 && src - 1 < kMaxBands)
                envBandMask |= (1u << (src - 1));
        }
    }
    engine.wantBandSplitMask = envBandMask;

    if (! modActive)
    {
        if (watcher.take() || tapping)
            updateEngineSettings (false, tapping);
        for (int start = 0; start < total; start += kChunk)
        {
            const int n = juce::jmin (kChunk, total - start);
            float* ptrs[2] = { buffer.getWritePointer (0, start), channels > 1 ? buffer.getWritePointer (1, start) : nullptr };
            juce::AudioBuffer<float> chunk (ptrs, channels, n);
            if (modRuns) runModulation (chunk, channels, n);
            engine.process (chunk, n);
        }
    }
    else
    {
        for (int start = 0; start < total; start += kChunk)
        {
            const int n = juce::jmin (kChunk, total - start);
            float* ptrs[2] = { buffer.getWritePointer (0, start), channels > 1 ? buffer.getWritePointer (1, start) : nullptr };
            juce::AudioBuffer<float> chunk (ptrs, channels, n);

            runModulation (chunk, channels, n);
            updateEngineSettings (true, tapping);
            engine.process (chunk, n);
        }
    }

    outputMeter.push (buffer, total);
    postAnalyzer.push (buffer, total);
    if (tapping) pushTap (displayTaps.out, buffer, channels, total);
}

//==============================================================================
void StSatProcessor::setParamPlain (const juce::String& id, float plain)
{
    if (auto* p = apvts.getParameter (id))
    {
        p->beginChangeGesture();
        p->setValueNotifyingHost (p->convertTo0to1 (plain));
        p->endChangeGesture();
    }
}

void StSatProcessor::copyBand (int from, int to)
{
    for (auto& suffix : ids::bandSuffixes)
    {
        auto* src = apvts.getParameter (ids::band (from, suffix));
        auto* dst = apvts.getParameter (ids::band (to, suffix));
        dst->beginChangeGesture();
        dst->setValueNotifyingHost (src->getValue());
        dst->endChangeGesture();
    }
}

void StSatProcessor::remapRoutings (const std::function<int (int)>& mapBand, const std::function<int (int)>& mapCrossover)
{
    const auto routings = modMatrix.getRoutings();
    std::vector<st::mod::Routing> moved;
    const juce::String crossoverPrefix = "xover_";   // ids::crossover

    for (const auto& r : routings)
    {
        juce::String target;   // empty = the routing goes
        if (r.targetId.startsWith (crossoverPrefix))
        {
            const int old = r.targetId.fromFirstOccurrenceOf ("_", false, false).getIntValue() - 1;
            if (! juce::isPositiveAndBelow (old, kMaxCrossovers)) continue;
            const int now = mapCrossover (old);
            if (juce::isPositiveAndBelow (now, kMaxCrossovers)) target = ids::crossover (now);
        }
        else
        {
            // Band parameters look like "b<n>_<suffix>"
            if (! r.targetId.startsWithChar ('b') || ! r.targetId.containsChar ('_')) continue;
            const int old = r.targetId.substring (1).getIntValue() - 1;
            if (! juce::isPositiveAndBelow (old, kMaxBands)) continue;
            const int now = mapBand (old);
            if (now >= 0) target = ids::band (now, r.targetId.fromFirstOccurrenceOf ("_", false, false));
        }
        if (target == r.targetId) continue;

        modMatrix.removeRouting (r.source, r.targetId);
        if (target.isNotEmpty())
        {
            auto copy = r;
            copy.targetId = target;
            moved.push_back (copy);
        }
    }

    for (const auto& r : moved)
    {
        modMatrix.addRouting (r.source, r.targetId, r.depth);
        if (! r.enabled) modMatrix.setRoutingEnabled (r.source, r.targetId, false);
    }
}

float StSatProcessor::orderCrossover (int index, float hz) const
{
    constexpr float minRatio = 1.18f;
    const int nb = getNumBands();
    const float lo = index > 0 ? apvts.getRawParameterValue (ids::crossover (index - 1))->load() * minRatio : 20.0f;
    const float hi = index < nb - 2 ? apvts.getRawParameterValue (ids::crossover (index + 1))->load() / minRatio : 20000.0f;
    return juce::jlimit (lo, juce::jmax (lo, hi), hz);
}

void StSatProcessor::setCrossoverOrdered (int index, float hz, bool asGesture)
{
    if (! juce::isPositiveAndBelow (index, getNumBands() - 1)) return;

    hz = orderCrossover (index, hz);
    auto* p = apvts.getParameter (ids::crossover (index));
    if (asGesture) p->beginChangeGesture();
    p->setValueNotifyingHost (p->convertTo0to1 (hz));
    if (asGesture) p->endChangeGesture();
}

void StSatProcessor::addBand (float hz)
{
    const int nb = getNumBands();
    if (nb >= kMaxBands) return;

    undoManager.beginNewTransaction ("Add band");

    std::vector<float> xo;
    for (int i = 0; i < nb - 1; ++i)
        xo.push_back (apvts.getRawParameterValue (ids::crossover (i))->load());

    // Which band does the new split fall into?
    int k = 0;
    while (k < (int) xo.size() && hz > xo[(size_t) k]) ++k;

    // Keep a sensible spacing from neighbours.
    const float lo = k > 0 ? xo[(size_t) k - 1] * 1.2f : 25.0f;
    const float hi = k < (int) xo.size() ? xo[(size_t) k] / 1.2f : 18000.0f;
    if (lo >= hi) return;
    hz = juce::jlimit (lo, hi, hz);

    // Shift bands above k up by one, duplicate band k into k+1.
    for (int b = nb - 1; b > k; --b)
        copyBand (b, b + 1);
    copyBand (k, k + 1);

    xo.insert (xo.begin() + k, hz);
    for (int i = 0; i < (int) xo.size(); ++i)
        setParamPlain (ids::crossover (i), xo[(size_t) i]);

    setParamPlain (ids::numBands, (float) (nb + 1));

    // Bands above k and crossovers from k on moved up by one; the new band k+1 and the new crossover k start without modulation.
    remapRoutings ([k] (int b) { return b > k ? b + 1 : b; }, [k] (int i) { return i >= k ? i + 1 : i; });
}

void StSatProcessor::removeBand (int k)
{
    const int nb = getNumBands();
    if (nb <= 1 || ! juce::isPositiveAndBelow (k, nb)) return;

    undoManager.beginNewTransaction ("Remove band");

    std::vector<float> xo;
    for (int i = 0; i < nb - 1; ++i)
        xo.push_back (apvts.getRawParameterValue (ids::crossover (i))->load());

    for (int b = k; b < nb - 1; ++b)
        copyBand (b + 1, b);

    // Remove the crossover that formed this band's upper edge (or the lower one for the top band).
    const int gone = juce::jmin (k, (int) xo.size() - 1);
    xo.erase (xo.begin() + gone);
    for (int i = 0; i < (int) xo.size(); ++i)
        setParamPlain (ids::crossover (i), xo[(size_t) i]);

    // Reset the now-unused top band so it starts clean if re-added.
    for (auto& suffix : ids::bandSuffixes)
        if (auto* p = apvts.getParameter (ids::band (nb - 1, suffix)))
            p->setValueNotifyingHost (p->getDefaultValue());

    setParamPlain (ids::numBands, (float) (nb - 1));

    remapRoutings ([k] (int b) { return b == k ? -1 : (b > k ? b - 1 : b); }, [gone] (int i) { return i == gone ? -1 : (i > gone ? i - 1 : i); });
}

void StSatProcessor::stateRestored() {}

std::unique_ptr<juce::Component> StSatProcessor::createStripView()
{
    return std::make_unique<stsat::SatStrip> (*this);
}

int StSatProcessor::getStripWidth (int height) const
{
    return st::CardView::widthFor (height, 1.2f, 6);
}

st::InstanceRegistry::Card StSatProcessor::getCard() const
{
    juce::StringArray styles;
    for (int b = 0; b < juce::jlimit (1, kMaxBands, numBands.getInt()); ++b) styles.addIfNotAlreadyThere (getStyleInfo (bandRefs[(size_t) b].style.getInt()).name);
    return { "Sat", "M2 14.5C8 14.5 6.5 3.5 16 3.5M2 9H4M14 9H16", "saturation " + styles.joinIntoString (" ") };
}

juce::AudioProcessorEditor* StSatProcessor::createEditor()
{
    return new StSatEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new StSatProcessor();
}
