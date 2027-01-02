#pragma once
#include "../Params.h"
#include "Saturation.h"

namespace stsat
{

/** Everything a band needs for one processing chunk (plain parameter values, post-modulation). */
struct BandSettings
{
    int style = 0;
    float driveDb = 0.0f;
    float driveSpreadDb = 0.0f;     // + = more drive on the right (or side) channel
    float dynamics = 0.0f;          // -1..+1
    float upThresholdDb = -36.0f, upRatio = 3.0f;
    float downThresholdDb = -18.0f, downRatio = 4.0f;
    float attackMs = 8.0f, releaseMs = 120.0f;
    DynamicsPosition dynPosition = DynamicsPosition::post;
    std::array<float, 4> toneDb {};  // low shelf, low-mid, high-mid, high shelf
    float feedback = 0.0f;          // 0..1
    float feedbackHz = 1000.0f;
    float mix = 1.0f;               // 0..1
    float levelDb = 0.0f;
    float pan = 0.0f;               // -1..+1
    ChannelMode channels = ChannelMode::stereo;
    bool bypass = false;
    float audible = 1.0f;           // 0 = muted (mute / solo logic), 1 = audible
    bool autoGain = true;

    struct Space
    {
        int type = 3;
        float mix = 0.0f;            // 0..1
        float decaySeconds = 2.0f, size = 0.5f, predelayMs = 12.0f, tone = 0.0f, width = 1.0f;
        float compression = 0.0f;    // 0..1
        float duck = 0.0f;           // 0..1
        int duckSource = 0;          // 0 self, 1 all bands, 2 input, 3.. band n
        float duckReleaseMs = 250.0f;

        ST_EQUAL_IF_ALL_MEMBERS_ARE (Space)
    } space;

    ST_EQUAL_IF_ALL_MEMBERS_ARE (BandSettings)
};

/** One band of the multiband engine. Runs at the oversampled rate. */
class BandProcessor
{
public:
    void prepare (double oversampledRate, int maxBlock, int numChannels, int oversamplingFactor);
    void reset();
    void setOversamplingFactor (int factor);

    void setSettings (const BandSettings&) noexcept;
    /** In place. `numSamples` at the oversampled rate. */
    void process (juce::AudioBuffer<float>& band, int numSamples) noexcept;
    /** Adds the band as it comes in to `sum`, muted like the band itself: what Delta subtracts. Call before process(). */
    void addInputTo (juce::AudioBuffer<float>& sum, const juce::AudioBuffer<float>& band, int numSamples) const noexcept;
    /** Adds this band's Space (reverb) to `band`, ducked by `duckSourcePeak` (linear peak of the chosen source this block). */
    void processSpace (juce::AudioBuffer<float>& band, int numSamples, float duckSourcePeak) noexcept;
    bool isSpaceActive() const noexcept { return spaceRunning || settings.space.mix > 0.0005f; }
    const BandSettings& getSettings() const noexcept { return settings; }

    // UI feeds
    std::atomic<float> outputLevelDb { -100.0f };
    std::atomic<float> gainChangeDb { 0.0f };
    std::atomic<float> detectorDb { -100.0f };
    std::atomic<float> spaceDuckDb { 0.0f };       // current ducking gain (<= 0)
    std::atomic<float> spaceLevelDb { -100.0f };   // wet output level

    const Saturator& getSaturator() const noexcept { return saturator; }

private:
    void applySettings (const BandSettings* prev) noexcept;

    BandSettings settings;
    bool settingsApplied = false;
    int numCh = 2, maxBlockSize = 0;
    double fs = 96000.0;

    Saturator saturator;
    std::array<st::dsp::Biquad, 4> toneEq;
    std::array<float, 4> toneApplied { 99.0f, 99.0f, 99.0f, 99.0f };
    uint8_t toneMask = 0;
    void updateTone();
    st::dsp::Svf feedbackFilter;
    st::dsp::UpDownCompressor dynamics;
    juce::AudioBuffer<float> dry;
    juce::AudioBuffer<float> ramps;   // gains that are moving, one value per sample

    st::dsp::LinearSmoother feedbackGain, wet, gainL, gainR, bypassMix, audibleGain, spreadL, spreadR;

    // Space
    st::dsp::Reverb reverb;
    st::dsp::UpDownCompressor spaceComp;
    juce::AudioBuffer<float> spaceWet;
    st::dsp::LinearSmoother spaceMix, duckGain;
    float duckEnv = 0.0f, spaceLevel = 0.0f;
    bool spaceRunning = false;
    std::array<float, 2> feedbackState {};
    ChannelMode lastChannelMode = ChannelMode::stereo;
    float levelFollower = 0.0f, levelCoeff = 0.999f, levelCoeffBlock = 0.9f;
    int levelCoeffBlockN = 0;

    void processActiveChannels (juce::AudioBuffer<float>& band, int numSamples, int firstCh, int numActive) noexcept;
};

//==============================================================================
/** Complete DSP graph (independent of AudioProcessor so it can be tested offline). */
class Engine
{
public:
    struct GlobalSettings
    {
        int numBands = 1;
        std::array<float, kMaxCrossovers> crossovers { defaults::crossovers[0], defaults::crossovers[1], defaults::crossovers[2],
                                                       defaults::crossovers[3], defaults::crossovers[4] };
        st::dsp::Crossover::Slope slope = st::dsp::Crossover::Slope::db24;
        int qualityIndex = 1;   // 0..3 -> 1x..8x
        float inputGainDb = 0.0f, outputGainDb = 0.0f, mix = 1.0f, outputPan = 0.0f;
        bool mixMoves = false;  // modulated: the dry side stays the split's sum at 0 %, too
        bool delta = false;     // only what the bands add or take away: mix x (bands - their input), then output gain and pan

        ST_EQUAL_IF_ALL_MEMBERS_ARE (GlobalSettings)
    };

    void prepare (double sampleRate, int maxBlockSize, int numChannels);
    void reset();

    /** Call before process(); cheap. Settings for all kMaxBands are expected. */
    void setGlobal (const GlobalSettings&) noexcept;
    void setBand (int band, const BandSettings&) noexcept;

    /** Processes `numSamples` (<= maxBlockSize) in place. */
    void process (juce::AudioBuffer<float>& buffer, int numSamples) noexcept;

    int getLatencySamples() const noexcept { return oversampler.getLatencySamples(); }

    /** Switches the oversampling factor (0..3 -> 1x..8x). Re-prepares the crossover and bands, so it
        ALLOCATES: call only while audio processing is stopped/suspended (never from process()). */
    void setQuality (int qualityIndex);
    int getQuality() const noexcept { return currentFactor; }
    int getLatencyForQuality (int q) const noexcept { return oversampler.getLatencySamples (q); }
    int getOversamplingFactor() const noexcept { return oversampler.getFactor(); }

    BandProcessor& getBand (int i) noexcept { return bands[(size_t) i]; }
    const st::dsp::Crossover& getCrossover() const noexcept { return crossover; }

    /** Optional hook: called per band with the band buffer at the oversampled rate,
        after the crossover split and before band processing (used to feed envelope followers). */
    std::function<void (int band, const juce::AudioBuffer<float>&, int numSamples)> onBandSplit;
    /** Bitmask of bands for which `onBandSplit` should be invoked (0 = none needed). */
    uint32_t wantBandSplitMask = 0xffffffffu;

private:
    GlobalSettings global;
    bool globalApplied = false;
    std::array<BandSettings, kMaxBands> bandSettings;
    std::array<BandProcessor, kMaxBands> bands;

    st::dsp::Oversampler oversampler;
    st::dsp::Crossover crossover;
    st::dsp::DelayLine dryDelay;
    std::array<juce::AudioBuffer<float>, st::dsp::Crossover::kMaxBands> bandBuffers;
    juce::AudioBuffer<float> osInput, cleanSum, dryBuffer, ramps;

    st::dsp::LinearSmoother inGain, outGain, mixSmoother, panL, panR;
    st::dsp::LinearSmoother dryMatch;   // the dry signal: 0 = plain delayed input (mix set to 0 %, bypass), 1 = the split's raw sum
    st::dsp::LinearSmoother deltaAmount;
    double baseRate = 48000.0;
    int maxBlock = 0, numCh = 2, currentFactor = -1;


};

} // namespace stsat
