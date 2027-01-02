#pragma once
#include "Params.h"
#include "dsp/Engine.h"

class StSatProcessor : public st::ProcessorBase,
                       private juce::AudioProcessorValueTreeState::Listener,
                       private juce::AsyncUpdater
{
public:
    StSatProcessor();
    ~StSatProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;
    /** ST Sat's module in the multiview (st::MultiView). */
    std::unique_ptr<juce::Component> createStripView() override;
    int getStripWidth (int height) const override;
    st::InstanceRegistry::Card getCard() const override;
    juce::RangedAudioParameter* getCardBypass() const override { return apvts.getParameter (stsat::ids::bypass); }
    double getTailLengthSeconds() const override { return 0.05; }

    //==============================================================================
    st::mod::ModMatrix modMatrix;
    stsat::Engine& getEngine() noexcept { return engine; }
    int getNumBands() const noexcept { return numBands.getInt(); }

    /** Message-thread band editing (undoable). */
    void addBand (float atFrequencyHz);
    void removeBand (int bandIndex);
    /** Move crossover `index` keeping all crossovers ordered with a minimum spacing. */
    void setCrossoverOrdered (int index, float hz, bool asGesture);
    /** Where it may go, as near to `hz` as its neighbours let it. */
    float orderCrossover (int index, float hz) const;

    juce::RangedAudioParameter& param (const juce::String& id) { return *apvts.getParameter (id); }
    juce::RangedAudioParameter& bandParam (int band, const juce::String& suffix) { return *apvts.getParameter (stsat::ids::band (band, suffix)); }

    void stateRestored() override;

    /** What the band display needs to show the harmonics honestly (read by stsat::HarmonicsAnalyzer): input and output
        per channel, sample-aligned with each other (both get every block in full; the output lags by the plug-in's
        latency), and the gains the audio path applies on purpose, as last sent to the engine (modulation, mute and solo
        included). Only fed while `active`, that is while a display with a running analyser exists. */
    struct DisplayTaps
    {
        std::atomic<bool> active { false };
        std::array<st::AnalyzerSource, 2> in, out;   // left, right (only their history is written)

        struct Band
        {
            std::atomic<float> levelDb { 0.0f }, pan { 0.0f }, audible { 1.0f }, mix { 1.0f };
            std::array<std::atomic<float>, 4> toneDb {};
            std::atomic<bool> bypass { false };
        };
        std::array<Band, stsat::kMaxBands> bands;
        std::atomic<float> inGainDb { 0.0f }, outGainDb { 0.0f }, mix { 1.0f }, outPan { 0.0f };
        std::atomic<int> numBands { 1 };
    };
    DisplayTaps displayTaps;

    /** Editors on screen. While there are any, the modulation sources run even if nothing is routed, so their tiles move. */
    std::atomic<int> openEditors { 0 };

    /** Applies a pending oversampling change now (normally done asynchronously on the message thread). */
    void applyQualityChange();

private:
    stsat::Engine engine;

    /** Parameter reference that knows its modulation target index (-1 = not modulatable). */
    struct MRef : st::params::Ref { int target = -1; };

    // Cached parameters
    MRef inGain, outGain, mix, outPan, numBands, slope, quality, autoGain, bypassAll, deltaListen;
    std::array<MRef, stsat::kMaxCrossovers> crossovers;

    struct BandRefs
    {
        MRef style, drive, driveSpread, dyn, upT, upR, downT, downR, attack, release, dynPos,
             toneLow, toneLmid, toneHmid, toneHigh, fb, fbFreq, mix, level, pan, chan, mute, solo, bypass,
             spType, spMix, spDecay, spSize, spPre, spTone, spWidth, spComp, spDuck, spDuckSrc, spDuckRel;
    };
    std::array<BandRefs, stsat::kMaxBands> bandRefs;
    std::unordered_map<juce::String, int> targetIndex;

    // Base-rate band signals for envelope followers
    std::array<juce::AudioBuffer<float>, stsat::kMaxBands> bandEnvBuffers;
    std::array<int, stsat::kMaxBands> bandEnvCount {};
    st::params::ChangeWatcher watcher { apvts };
    std::atomic<bool> prepared { false };

    void parameterChanged (const juce::String&, float) override { triggerAsyncUpdate(); }
    void handleAsyncUpdate() override { applyQualityChange(); }

    float value (const MRef&) const noexcept;
    void bind (MRef&, const juce::String& id);
    void updateEngineSettings (bool modActive, bool tapping) noexcept;
    void runModulation (const juce::AudioBuffer<float>& chunk, int channels, int numSamples) noexcept;
    void pushTap (std::array<st::AnalyzerSource, 2>&, const juce::AudioBuffer<float>&, int channels, int numSamples) noexcept;

    void copyBand (int from, int to);
    /** Re-targets modulation routings after bands were shifted. mapBand(old) returns the new band index or -1 to drop. */
    /** Moves the modulation routings of band parameters and crossovers to other bands / crossovers (-1 = remove). */
    void remapRoutings (const std::function<int (int)>& mapBand, const std::function<int (int)>& mapCrossover);
    void setParamPlain (const juce::String& id, float plain);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StSatProcessor)
};
