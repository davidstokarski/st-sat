#pragma once
#include "../PluginProcessor.h"

namespace stsat
{

/** The band display's analyser: the output spectrum, split into the part the input explains and the part the
    saturation adds.

    "Explains" means: volume and tone changes turn the input into it. So input and output gain, band level, pan, mix, auto
    gain, the tone controls and slow compression all belong to the clean part. What counts as added are new harmonics and
    intermodulation:

      1. The input tap is delayed by the plug-in's latency and run through the same crossover, tone filters and gains as the
         audio (`reference`): what the plug-in would put out if its saturators were wires.
      2. For each frequency, the best linear gain from the reference (left and right) to the output is fitted over a short time and
         a few neighbouring FFT bins. It takes up what is left to explain, above all the saturator's own gain. Whatever of the
         output it does not reach is added.
      3. A steady tone's overtones are locked to it, so step 2 can mistake a boosted overtone for a gain at just that
         frequency. But the gain of a band is the same across it: where the output rises above the reference by clearly more than
         the louder partials around it did, the excess is added too.
      4. Left out again: the skirts of strong partials and Space (a reverb's tail is new, but not saturation).

    Everything runs on the message thread. Levels are in dB, tilted 4.5 dB/oct like every ST analyser. */
class HarmonicsAnalyzer
{
public:
    explicit HarmonicsAnalyzer (StSatProcessor&);
    ~HarmonicsAnalyzer();

    static constexpr int numPoints = 400;
    static constexpr float minHz = 15.0f, maxHz = 24000.0f, floorDb = -120.0f;
    static float frequencyForPoint (float i) noexcept { return minHz * std::pow (maxHz / minHz, i / (float) (numPoints - 1)); }
    static float pointForFrequency (float hz) noexcept { return (float) (numPoints - 1) * std::log (hz / minHz) / std::log (maxHz / minHz); }

    /** Starts / stops the processor's taps. */
    void setActive (bool);
    /** Also measure the plain input (for the Pre + Post view). */
    void setWantsInput (bool b);

    /** Once per display frame. Returns true if the picture changed: with silence, or with something that lies below what is
        shown, it does not. */
    bool update (double elapsedSeconds);
    /** The lowest level that is drawn; whatever happens below it is no change. */
    void setLowestShownDb (float db) noexcept { lowestShownDb = db; }
    void clear();

    using Levels = std::array<float, numPoints>;
    /** The output as it is. */
    const Levels& getOutputDb() const noexcept { return output; }
    /** The output without what the saturation added; equal to the output where nothing was added. */
    const Levels& getCleanDb() const noexcept { return clean; }
    const Levels& getInputDb() const noexcept { return input; }
    /** Share of band b in what is heard as added around a point (all bands add up to 1). */
    float getBandShare (int point, int band) const noexcept { return shares[(size_t) point][(size_t) band]; }

    /** Added power / output power per point, 0..1, before the display scaling (for tests). */
    const Levels& getAddedRatio() const noexcept { return ratio; }
    /** Tests only: measure even where every band is bypassed (normally known to add nothing). */
    bool ignoreBypass = false;

private:
    StSatProcessor& proc;
    bool active = false, wantsInput = false;

    double sampleRate = 0.0;
    int fftSize = 0, latency = -1;
    std::unique_ptr<juce::dsp::FFT> fft;
    std::vector<float> window;

    // Rings of the last fftSize samples, interleaved left / right
    using Complex = juce::dsp::Complex<float>;
    std::vector<Complex> refRing, outRing, inRing, work, spectrum;
    int ringPos = 0;
    uint32_t lastRead = 0;
    bool primed = false;
    int holdOff = 0;             // samples until the windows hold matching audio again after a gap
    double idleSeconds = 0.0, pendingSeconds = 0.0;

    // The reference path
    st::dsp::Crossover crossover;
    std::array<juce::AudioBuffer<float>, st::dsp::Crossover::kMaxBands> bandBuffers;
    juce::AudioBuffer<float> chunkIn, chunkOut, chunkGained;
    enum { pathIn = kMaxBands * 2, pathMix, pathLeft, pathRight, numPath };   // before these: left and right per band
    std::array<st::dsp::LinearSmoother, numPath> path;
    std::array<float, numPath> pathFrom {}, pathTo {};   // the gains at the last frame and now

    // Averaged (cross) spectra: |A|^2, |B|^2, A conj(B) and, per output channel, Y conj(A), Y conj(B)
    enum { aa, bb, abRe, abIm, yaRe0, yaIm0, ybRe0, ybIm0, yaRe1, yaIm1, ybRe1, ybIm1, numStats };
    std::array<std::vector<float>, numStats> stats;
    std::array<std::vector<double>, numStats> sums;   // running sums of the above, for the average over neighbouring bins
    std::vector<float> refL, refR, outL, outR;        // current spectra, re / im interleaved
    std::vector<float> outPower, addedPower, inPower, mask;
    std::vector<int> pool;

    std::vector<float> refPower;
    std::array<std::array<st::dsp::Biquad, 4>, kMaxBands> tone;
    std::array<std::array<float, 4>, kMaxBands> toneApplied {};
    std::array<float, kMaxBands> toneMix {};
    std::array<bool, kMaxBands> toneActive {};
    std::array<float, 2 * numPoints> nearness {};     // weight of a point this far away in the gain of a band around a frequency

    Levels output {}, clean {}, input {}, ratio {};
    Levels meanOut {}, meanAdded {}, slowClean {};
    std::array<std::array<float, kMaxBands>, numPoints> shares {}, regions {};
    struct Point { float hz, tilt; };
    std::array<Point, numPoints> points {};
    std::vector<float> fitWeights;                        // per point: how much each neighbour within fitReach counts for its band's gain
    std::array<float, kMaxBands + 1> regionsFor {};       // the crossovers and number of bands `regions` and `fitWeights` were made for
    int fitReach = 0;

    void prepare (double newRate);
    void resetAverages();
    void readPath();
    bool readNewSamples (int& numNew);
    void processChunk (int numSamples);
    void transform (const std::vector<Complex>& ring, std::vector<float>& left, std::vector<float>& right);
    void separate (float blend);
    void mapToPoints (double seconds);
    void updateRegions();
    void updateShares();
    void ballistics (Levels& levels, const Levels& targets, double seconds) noexcept;

    // What the display shows now, and whether there is anything to measure
    float lowestShownDb = floorDb;
    Levels shownOutput {}, shownClean {}, shownInput {};
    std::array<std::array<float, kMaxBands>, numPoints> shownShares {};
    double quietSeconds = 0.0;   // since the last sample that was not silence
    bool resting = false;
    bool analyse (double seconds);
    bool movedVisibly() noexcept;
};

} // namespace stsat
