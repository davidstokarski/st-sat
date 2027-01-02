// Whole-plugin smoke / stress tests and editor snapshots.
#include <st_shell/testing/st_cards.h>
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "ui/Strip.h"
#include <st_shell/testing/st_test_app.h>
#include <st_shell/testing/st_gestures.h>
#include <st_shell/testing/st_load.h>

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    if (! ok) { ++failures; std::cout << "FAIL: " << what << "\n"; }
}

/** The first component of type T in root or below it. A plain function on purpose: written as a recursive lambda inside a
    generic one, it crashed the Windows compiler (C1001) now and then. */
template <typename T>
T* findChild (juce::Component& root)
{
    if (auto* t = dynamic_cast<T*> (&root)) return t;
    for (auto* child : root.getChildren())
        if (auto* t = findChild<T> (*child)) return t;
    return nullptr;
}

void setParam (juce::AudioProcessor& p, const juce::String& id, float plain)
{
    auto* sp = dynamic_cast<StSatProcessor*> (&p);
    auto& prm = sp->param (id);
    prm.setValueNotifyingHost (prm.convertTo0to1 (plain));
}

float runNoise (StSatProcessor& p, int blocks, int blockSize, bool& finite, double sr = 48000.0)
{
    juce::AudioBuffer<float> buf (2, blockSize);
    juce::Random rng (1);
    juce::MidiBuffer midi;
    float peak = 0.0f;
    for (int b = 0; b < blocks; ++b)
    {
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < blockSize; ++i)
                buf.setSample (c, i, (rng.nextFloat() * 2.0f - 1.0f) * 0.25f
                                     + 0.3f * std::sin ((float) (b * blockSize + i) * 0.05f));
        p.processBlock (buf, midi);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < blockSize; ++i)
            {
                const float v = buf.getSample (c, i);
                if (! std::isfinite (v)) finite = false;
                peak = juce::jmax (peak, std::abs (v));
            }
    }
    juce::ignoreUnused (sr);
    return peak;
}

/** Renders the editor after letting its timers run for a while (needs a running message loop). */
struct Snapshotter : juce::Timer
{
    struct Job { std::function<void()> setup; juce::String name; float scale = 1.0f;
                 std::function<void (juce::Component&)> afterOpen = {}; int frames = 50;
                 std::function<void (juce::AudioBuffer<float>&, juce::int64 start)> audio = {}; };   // instead of the noise
    StSatProcessor& p;
    juce::File dir;
    std::vector<Job> jobs;
    size_t index = 0;
    int ticks = 0;
    juce::int64 samples = 0;
    bool opened = false;
    std::unique_ptr<juce::AudioProcessorEditor> ed;

    Snapshotter (StSatProcessor& proc, juce::File d) : p (proc), dir (d) {}

    void timerCallback() override
    {
        if (ed == nullptr)
        {
            if (index >= jobs.size()) { stopTimer(); juce::JUCEApplicationBase::quit(); return; }
            if (jobs[index].setup) jobs[index].setup();
            ed.reset (p.createEditor());
            ed->setSize (juce::roundToInt ((float) StSatEditor::designWidth * jobs[index].scale),
                         juce::roundToInt ((float) StSatEditor::designHeight * jobs[index].scale));
            ticks = 0;
            opened = false;
        }

        bool f = true;
        if (auto& audio = jobs[index].audio)
            for (int i = 0; i < 4; ++i, samples += 256)
            {
                juce::AudioBuffer<float> buf (2, 256);
                juce::MidiBuffer midi;
                audio (buf, samples);
                p.processBlock (buf, midi);
            }
        else
            runNoise (p, 4, 256, f);

        if (! opened && ticks > 6 && jobs[index].afterOpen) { jobs[index].afterOpen (*ed); opened = true; }

        if (++ticks > jobs[index].frames)
        {
            auto img = ed->createComponentSnapshot (ed->getLocalBounds(), true, 2.0f);
            auto file = dir.getChildFile (jobs[index].name + ".png");
            file.deleteFile();
            juce::FileOutputStream out (file);
            juce::PNGImageFormat().writeImageToStream (img, out);
            std::cout << "wrote " << file.getFullPathName() << "\n";
            ed.reset();
            ++index;
        }
    }
};
}

int runStateCompat (int& numChecks);   // StateCompat.cpp
int runPictureTests (StSatProcessor&);   // PictureTests.cpp

/** The global mix: bands that change nothing must stay flat at any mix (the dry signal once cancelled the bands around the
    crossovers), and 0 % must be the delayed input itself. */
static void testGlobalMix()
{
    using namespace stsat;
    constexpr int order = 15, size = 1 << order, block = 512;
    constexpr double sr = 48000.0;
    juce::dsp::FFT fft (order);

    auto settings = [] (int bands, int slope, int quality, float mix)
    {
        Engine::GlobalSettings g;
        g.numBands = bands;
        g.crossovers = { 120.0f, 500.0f, 1500.0f, 4000.0f, 9000.0f };
        g.slope = (st::dsp::Crossover::Slope) slope;
        g.qualityIndex = quality;
        g.mix = mix;
        return g;
    };
    auto start = [] (Engine& e, const Engine::GlobalSettings& g)
    {
        BandSettings b;
        b.bypass = true;
        for (int i = 0; i < kMaxBands; ++i) e.setBand (i, b);
        e.setGlobal (g);
        e.prepare (sr, block, 2);
        e.setGlobal (g);
    };

    for (int quality = 0; quality < 4; ++quality)
        for (int slope = 0; slope < 3; ++slope)
            for (int bands : { 1, 2, 4, 6 })
                for (float mix : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f })
                {
                    auto e = std::make_unique<Engine>();
                    start (*e, settings (bands, slope, quality, mix));
                    std::vector<float> data ((size_t) size * 2, 0.0f);
                    juce::AudioBuffer<float> buf (2, block);
                    for (int pos = 0; pos < size; pos += block)
                    {
                        buf.clear();
                        if (pos == 0) for (int c = 0; c < 2; ++c) buf.setSample (c, 0, 1.0f);
                        e->process (buf, block);
                        std::copy_n (buf.getReadPointer (1), block, data.begin() + pos);
                    }
                    const juce::String what = juce::String (bands) + " bands, slope " + juce::String (slope) + ", quality "
                                              + juce::String (quality) + ", mix " + juce::String (mix);
                    if (mix <= 0.0f)
                    {
                        float off = 0.0f;
                        for (int i = 0; i < size; ++i)
                            off = juce::jmax (off, std::abs (data[(size_t) i] - (i == e->getLatencySamples() ? 1.0f : 0.0f)));
                        check (off < 1.0e-6f, "mix at 0 % is the delayed input: " + what);
                        continue;
                    }
                    fft.performFrequencyOnlyForwardTransform (data.data(), true);
                    float worst = 0.0f, worstHz = 0.0f;
                    for (int i = 1; i < size / 2; ++i)
                    {
                        const float hz = (float) (i * sr / size);
                        if (hz < 25.0f || hz > 16000.0f) continue;
                        const float db = juce::Decibels::gainToDecibels (data[(size_t) i], -150.0f);
                        if (std::abs (db) > std::abs (worst)) { worst = db; worstHz = hz; }
                    }
                    check (std::abs (worst) < 0.1f, "global mix is flat: " + what + ": " + juce::String (worst, 2) + " dB at " + juce::String (worstHz, 0) + " Hz");
                }

    // The dry signal has no input gain: +12 dB in, half mix -> (1 + 3.98) / 2 at every frequency, the crossovers included.
    {
        auto g = settings (3, 1, 1, 0.5f);
        g.inputGainDb = 12.0f;
        auto e = std::make_unique<Engine>();
        start (*e, g);
        std::vector<float> data ((size_t) size * 2, 0.0f);
        juce::AudioBuffer<float> buf (2, block);
        for (int pos = 0; pos < size; pos += block)
        {
            buf.clear();
            if (pos == 0) buf.setSample (0, 0, 1.0f);
            e->process (buf, block);
            std::copy_n (buf.getReadPointer (0), block, data.begin() + pos);
        }
        fft.performFrequencyOnlyForwardTransform (data.data(), true);
        const float want = 0.5f + 0.5f * juce::Decibels::decibelsToGain (12.0f);
        float off = 0.0f;
        for (float hz : { 60.0f, 120.0f, 250.0f, 500.0f, 1000.0f, 4000.0f, 12000.0f })
            off = juce::jmax (off, std::abs (juce::Decibels::gainToDecibels (data[(size_t) juce::roundToInt (hz * size / sr)] / want)));
        check (off < 0.1f, "the dry signal has no input gain: off by " + juce::String (off, 2) + " dB");
    }

    // Mix moving to and from 0 % and 100 %, and bands coming and going: a low sine never jumps.
    // (A band-count change itself steps with the wet signal, so it only happens at 0 %.)
    auto e = std::make_unique<Engine>();
    start (*e, settings (4, 1, 1, 1.0f));
    juce::AudioBuffer<float> buf (2, block);
    const float amp = 0.5f, w = juce::MathConstants<float>::twoPi * 100.0f / (float) sr;
    float last = 0.0f, jump = 0.0f;
    int pos = 0;
    for (auto [mix, bands] : { std::pair { 1.0f, 4 }, { 0.5f, 4 }, { 1.0f, 4 }, { 0.0f, 4 }, { 0.0f, 2 }, { 0.5f, 2 }, { 0.0f, 2 }, { 1.0f, 2 }, { 0.3f, 2 } })
    {
        e->setGlobal (settings (bands, 1, 1, mix));
        for (int b = 0; b < 12; ++b)
        {
            for (int i = 0; i < block; ++i, ++pos)
                for (int c = 0; c < 2; ++c) buf.setSample (c, i, amp * (float) std::sin ((double) w * pos));
            e->process (buf, block);
            for (int i = 0; i < block; ++i)
            {
                jump = juce::jmax (jump, std::abs (buf.getSample (0, i) - last));
                last = buf.getSample (0, i);
            }
        }
    }
    check (jump < amp * w * 1.3f, "moving the global mix does not click: " + juce::String (jump / (amp * w), 2) + " x the sine's steepest step");
}

/** LFOs, envelopes and macros on the crossovers: what the engine splits at, how it sounds, and the display's part of it. */
static void testCrossoverModulation()
{
    using namespace stsat;
    using Source = st::mod::SourceId;
    const auto xo = [] (int i) { return ids::crossover (i); };
    auto make = [] (int bands)
    {
        auto q = std::make_unique<StSatProcessor>();
        q->setPlayConfigDetails (2, 2, 48000.0, 256);
        q->prepareToPlay (48000.0, 256);
        setParam (*q, ids::numBands, (float) bands);
        for (int i = 0; i < kMaxCrossovers; ++i) setParam (*q, ids::crossover (i), 200.0f * std::pow (3.0f, (float) i));
        return q;
    };
    auto macroTo = [] (StSatProcessor& q, float v) { q.param (q.modMatrix.getParamId (Source::macro (0))).setValueNotifyingHost (v); };
    bool finite = true;

    // ---- a macro moves the split by its depth (a quarter of 20 Hz .. 20 kHz = x 1000^0.25), and only that one
    {
        auto q = make (3);
        q->modMatrix.addRouting (Source::macro (0), xo (0), 0.25f);
        for (float v : { 0.0f, 0.5f, 1.0f })
        {
            macroTo (*q, v);
            runNoise (*q, 30, 256, finite);
            const float expected = 200.0f * std::pow (1000.0f, 0.25f * v), got = q->getEngine().getCrossover().getCrossoverFrequency (0);
            check (std::abs (got / expected - 1.0f) < 0.01f, "macro at " + juce::String (v) + " puts the crossover at " + juce::String (expected, 1) + " Hz: " + juce::String (got, 1));
        }
        check (std::abs (q->apvts.getRawParameterValue (xo (0))->load() - 200.0f) < 0.1f, "the crossover's own value stays");
        q->modMatrix.clearRoutings();
        runNoise (*q, 30, 256, finite);
        check (std::abs (q->getEngine().getCrossover().getCrossoverFrequency (0) - 200.0f) < 0.1f, "without the routing the crossover is back at its value");
    }

    // ---- it is heard: with the low band muted, a tone passes or not depending on the macro
    {
        auto q = make (2);
        setParam (*q, xo (0), 200.0f);
        setParam (*q, ids::band (0, "mute"), 1.0f);
        setParam (*q, ids::band (1, "bypass"), 1.0f);
        q->modMatrix.addRouting (Source::macro (0), xo (0), 0.5f);   // to 6.3 kHz
        juce::int64 pos = 0;
        auto level = [&]
        {
            juce::AudioBuffer<float> buf (2, 256);
            juce::MidiBuffer midi;
            float peak = 0.0f;
            for (int b = 0; b < 120; ++b)
            {
                for (int i = 0; i < 256; ++i, ++pos)
                    for (int c = 0; c < 2; ++c) buf.setSample (c, i, 0.25f * (float) std::sin (juce::MathConstants<double>::twoPi * 1000.0 * (double) pos / 48000.0));
                q->processBlock (buf, midi);
                if (b > 60) peak = juce::jmax (peak, buf.getMagnitude (0, 256));
            }
            return juce::Decibels::gainToDecibels (peak / 0.25f);
        };
        macroTo (*q, 0.0f);
        const float open = level();
        macroTo (*q, 1.0f);
        const float shut = level();
        check (open > -1.0f && shut < -40.0f, "1 kHz passes above a 200 Hz split and not below a 6.3 kHz one: " + juce::String (open, 1) + " dB, " + juce::String (shut, 1) + " dB");
    }

    // ---- an LFO sweeps it both ways, an envelope follower with the level
    {
        auto q = make (2);
        setParam (*q, xo (0), 1000.0f);
        setParam (*q, q->modMatrix.getParamId (Source::lfo (0), st::mod::ids::sync), 0.0f);
        setParam (*q, q->modMatrix.getParamId (Source::lfo (0), st::mod::ids::rate), 4.0f);
        q->modMatrix.addRouting (Source::lfo (0), xo (0), 0.2f);
        float lo = 1.0e6f, hi = 0.0f;
        for (int b = 0; b < 200; ++b)
        {
            runNoise (*q, 1, 256, finite);
            const float f = q->getEngine().getCrossover().getCrossoverFrequency (0);
            lo = juce::jmin (lo, f);
            hi = juce::jmax (hi, f);
        }
        const float reach = std::pow (1000.0f, 0.2f);
        check (std::abs (hi / (1000.0f * reach) - 1.0f) < 0.05f && std::abs (lo * reach / 1000.0f - 1.0f) < 0.05f,
               "an LFO sweeps the crossover: " + juce::String (lo, 0) + " to " + juce::String (hi, 0) + " Hz");

        q->modMatrix.clearRoutings();
        q->modMatrix.addRouting (Source::envelope (0), xo (0), 0.3f);
        runNoise (*q, 100, 256, finite);
        const float loud = q->getEngine().getCrossover().getCrossoverFrequency (0);
        juce::AudioBuffer<float> silence (2, 256);
        juce::MidiBuffer midi;
        for (int b = 0; b < 800; ++b) { silence.clear(); q->processBlock (silence, midi); }
        const float quiet = q->getEngine().getCrossover().getCrossoverFrequency (0);
        check (loud > 1100.0f && std::abs (quiet - 1000.0f) < 30.0f, "an envelope opens the crossover with the level: " + juce::String (loud, 0) + " Hz, in silence " + juce::String (quiet, 0) + " Hz");
    }

    // ---- fast and far, over each other: in order, bounded, finite, at every quality and slope
    for (int quality = 0; quality < 4; ++quality)
        for (int slope = 0; slope < 3; ++slope)
        {
            auto q = make (6);
            setParam (*q, ids::quality, (float) quality);
            q->applyQualityChange();
            setParam (*q, ids::slope, (float) slope);
            for (int l = 0; l < 2; ++l)
            {
                setParam (*q, q->modMatrix.getParamId (Source::lfo (l), st::mod::ids::sync), 0.0f);
                setParam (*q, q->modMatrix.getParamId (Source::lfo (l), st::mod::ids::rate), l == 0 ? 20.0f : 7.0f);
                setParam (*q, q->modMatrix.getParamId (Source::lfo (l), st::mod::ids::shape), l == 0 ? 4.0f : 0.0f);   // square, sine
            }
            for (int i = 0; i < kMaxCrossovers; ++i) q->modMatrix.addRouting (Source::lfo (i % 2), xo (i), i % 2 ? -1.0f : 1.0f);
            const auto what = " (quality " + juce::String (quality) + ", slope " + juce::String (slope) + ")";
            bool ordered = true;
            float peak = 0.0f;
            for (int b = 0; b < 200; ++b)
            {
                peak = juce::jmax (peak, runNoise (*q, 1, 256, finite));
                for (int i = 1; i < kMaxCrossovers; ++i)
                    ordered &= q->getEngine().getCrossover().getCrossoverFrequency (i) > q->getEngine().getCrossover().getCrossoverFrequency (i - 1);
            }
            check (ordered, "modulated crossovers stay in order" + what);
            check (peak < 8.0f, "extreme crossover modulation stays bounded" + what + ": " + juce::String (peak));
        }
    check (finite, "crossover modulation: output finite");

    // ---- a moving split does not click: nothing above a low sine, compared with the split at rest
    {
        auto roughness = [&] (float depth)
        {
            auto q = make (2);
            setParam (*q, xo (0), 1000.0f);
            for (int b = 0; b < 2; ++b) setParam (*q, ids::band (b, "bypass"), 1.0f);
            setParam (*q, q->modMatrix.getParamId (Source::lfo (0), st::mod::ids::sync), 0.0f);
            setParam (*q, q->modMatrix.getParamId (Source::lfo (0), st::mod::ids::rate), 3.0f);
            setParam (*q, q->modMatrix.getParamId (Source::lfo (0), st::mod::ids::shape), 4.0f);   // square: the hardest jumps
            if (depth > 0.0f) q->modMatrix.addRouting (Source::lfo (0), xo (0), depth);
            juce::AudioBuffer<float> buf (2, 256);
            juce::MidiBuffer midi;
            float last = 0.0f, jump = 0.0f;
            for (int b = 0, pos = 0; b < 400; ++b)
            {
                for (int i = 0; i < 256; ++i, ++pos)
                    for (int c = 0; c < 2; ++c) buf.setSample (c, i, 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * 200.0 * pos / 48000.0));
                q->processBlock (buf, midi);
                for (int i = 0; i < 256; ++i)
                {
                    if (b > 20) jump = juce::jmax (jump, std::abs (buf.getSample (0, i) - last));
                    last = buf.getSample (0, i);
                }
            }
            return jump;
        };
        const float still = roughness (0.0f), moving = roughness (0.3f);
        check (moving < still * 1.5f, "jumping crossovers do not click: " + juce::String (moving / still, 2) + " x the steepest step at rest");
    }

    // ---- in the window: a source dropped on a split is routed to it, its range is drawn, the bar sets the depth, one undo takes it back
    {
        auto q = make (3);
        q->uiState.setProperty ("modulationOpen", true, nullptr);
        std::unique_ptr<juce::AudioProcessorEditor> ed (q->createEditor());
        ed->setSize (StSatEditor::designWidth, StSatEditor::designHeight);
        auto& d = *findChild<MultibandDisplay> (*ed);
        auto& strip = *findChild<st::ModulationStrip> (*ed);
        auto settle = [&d] { for (int i = 0; i < 60; ++i) d.advanceFrame (1.0 / 60.0); };
        settle();

        auto dropAt = [&] (int source, juce::Point<float> pos)
        {
            juce::DragAndDropTarget::SourceDetails s (st::Knob::makeModulationDragDescription (source, juce::Colours::orange), &strip, pos.toInt());
            check (d.isInterestedInDragSource (s), "the display takes modulation sources");
            d.itemDragEnter (s);
            d.itemDragMove (s);
            d.itemDropped (s);
            settle();
        };
        int n = 0;
        for (auto src : { Source::lfo (0), Source::envelope (0), Source::macro (0) })
        {
            dropAt (q->modMatrix.getSourceIndex (src), d.getCrossoverGrip (1));
            check (q->modMatrix.getRouting (src, xo (1)).has_value() && q->modMatrix.getNumRoutings() == ++n, "dropping " + q->modMatrix.getSourceName (src) + " on a crossover routes it");
        }
        dropAt (0, d.getCrossoverGrip (0).withY (80.0f));
        check (q->modMatrix.getRouting (Source::lfo (0), xo (0)).has_value(), "the line above the grip takes a source, too");
        dropAt (0, { d.getBandCentreX (1), 80.0f });
        check (q->modMatrix.getNumRoutings() == n + 1, "a drop between the splits routes nothing");

        q->modMatrix.clearRoutings();
        q->modMatrix.addRouting (Source::macro (0), xo (0), 0.25f);
        settle();
        const auto before = d.getCrossoverModulation (0);
        const float width = (float) d.getWidth();
        check (before.active && ! d.getCrossoverModulation (1).active && std::abs ((before.hi - before.lo) - 0.25f * width) < 1.0f, "the range bar is as wide as the depth");
        macroTo (*q, 1.0f);
        runNoise (*q, 30, 256, finite);
        settle();
        check (std::abs (d.getCrossoverModulation (0).now - before.hi) < 1.5f, "the moving line follows the source");

        const juce::Point<float> end { before.hi, before.y };
        const auto now = juce::Time::getCurrentTime();
        auto ev = [&] (juce::Point<float> pos, bool dragged) { return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), pos, juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &d, &d, now, end, now, 1, dragged); };
        d.mouseDown (ev (end, false));
        d.mouseDrag (ev (end.translated (0.05f * width, 0.0f), true));
        d.mouseDrag (ev (end.translated (0.1f * width, 0.0f), true));
        d.mouseUp (ev (end.translated (0.1f * width, 0.0f), true));
        check (std::abs (q->modMatrix.getRouting (Source::macro (0), xo (0))->depth - 0.35f) < 0.005f, "dragging the bar's end sets the depth");
        check (std::abs (q->apvts.getRawParameterValue (xo (0))->load() - 200.0f) < 0.1f, "... and leaves the crossover where it is");
        q->undoManager.undo();
        check (std::abs (q->modMatrix.getRouting (Source::macro (0), xo (0))->depth - 0.25f) < 0.005f, "one undo takes the depth back");
        ed.reset();

        juce::MemoryBlock state;
        q->getStateInformation (state);
        StSatProcessor r;
        r.setStateInformation (state.getData(), (int) state.getSize());
        const auto back = r.modMatrix.getRouting (Source::macro (0), xo (0));
        check (back.has_value() && std::abs (back->depth - 0.25f) < 0.005f, "the session keeps a crossover's modulation");
    }
}

/** Delta: what the bands add or take away, and nothing else. */
static void testDelta()
{
    using namespace stsat;
    constexpr int block = 256, length = 96;
    constexpr double sr = 48000.0;

    // noise and a low tone; the last half of it counts
    auto render = [] (Engine& e, int from, int blocks, std::vector<float>& out)
    {
        juce::AudioBuffer<float> buf (2, block);
        for (int b = from; b < from + blocks; ++b)
        {
            juce::Random rng (b);
            for (int i = 0; i < block; ++i)
                for (int c = 0; c < 2; ++c)
                    buf.setSample (c, i, 0.2f * (rng.nextFloat() - 0.5f) + (c == 0 ? 0.3f : 0.2f) * (float) std::sin (0.02 * (double) (b * block + i)));
            e.process (buf, block);
            for (int c = 0; c < 2; ++c) out.insert (out.end(), buf.getReadPointer (c), buf.getReadPointer (c) + block);
        }
    };
    struct Setup { Engine::GlobalSettings global; std::array<BandSettings, kMaxBands> bands; };
    auto start = [] (const Setup& s)
    {
        auto e = std::make_unique<Engine>();
        for (int i = 0; i < 2; ++i)
        {
            e->setGlobal (s.global);
            for (int b = 0; b < kMaxBands; ++b) e->setBand (b, s.bands[(size_t) b]);
            if (i == 0) e->prepare (sr, block, 2);
        }
        return e;
    };
    auto run = [&] (const Setup& s)
    {
        std::vector<float> out;
        render (*start (s), 0, length, out);
        out.erase (out.begin(), out.begin() + (std::ptrdiff_t) out.size() / 2);
        return out;
    };
    auto peakOf = [] (const std::vector<float>& x) { float p = 0.0f; for (auto v : x) p = juce::jmax (p, std::abs (v)); return p; };

    // Without the delta the same settings with every band bypassed are left: at any number of bands, quality, slope, mix and gain, with mute and Space.
    juce::Random rng (11);
    for (int quality = 0; quality < 4; ++quality)
        for (int bands = 1; bands <= kMaxBands; ++bands)
        {
            Setup s;
            s.global.numBands = bands;
            s.global.crossovers = { 120.0f, 500.0f, 1500.0f, 4000.0f, 9000.0f };
            s.global.qualityIndex = quality;
            s.global.slope = (st::dsp::Crossover::Slope) rng.nextInt (3);
            s.global.mix = bands % 2 == 0 ? 1.0f : 0.25f + 0.5f * rng.nextFloat();
            s.global.inputGainDb = 12.0f * rng.nextFloat() - 6.0f;
            s.global.outputGainDb = 12.0f * rng.nextFloat() - 6.0f;
            s.global.outputPan = rng.nextFloat() - 0.5f;
            for (auto& b : s.bands)
            {
                b.style = rng.nextInt (getStyleNames().size());
                b.driveDb = 20.0f * rng.nextFloat();
                b.levelDb = 12.0f * rng.nextFloat() - 6.0f;
                b.pan = rng.nextFloat() - 0.5f;
                b.mix = 0.3f + 0.7f * rng.nextFloat();
                b.toneDb[2] = 6.0f * rng.nextFloat();
                b.channels = (ChannelMode) rng.nextInt (5);
                b.space.mix = rng.nextInt (3) == 0 ? 0.3f : 0.0f;
                b.audible = rng.nextInt (4) == 0 ? 0.0f : 1.0f;
            }
            const auto what = juce::String (bands) + " bands, quality " + juce::String (quality);
            auto delta = s, clean = s, silent = s, muted = s;
            delta.global.delta = silent.global.delta = muted.global.delta = true;
            for (auto& b : clean.bands) { b.bypass = true; b.space.mix = 0.0f; }
            silent.bands = clean.bands;
            for (auto& b : muted.bands) b.audible = 0.0f;
            const auto all = run (s), only = run (delta), rest = run (clean);
            float off = 0.0f;
            for (size_t i = 0; i < all.size(); ++i) off = juce::jmax (off, std::abs (all[i] - only[i] - rest[i]));
            check (off < 2.0e-5f, "output - delta = the bands untouched: off by " + juce::String (off, 7) + ", " + what);
            check (peakOf (run (silent)) < 1.0e-6f, "nothing changed, nothing heard: " + what);
            check (peakOf (run (muted)) < 1.0e-6f, "a muted band adds nothing: " + what);
        }

    // Listening leaves no trace: switched on and off again the output is the one that never listened, bit for bit; and it never clicks.
    for (int bands : { 1, 3 })
    {
        Setup s;
        s.global.numBands = bands;
        for (auto& b : s.bands) b.driveDb = 15.0f;
        auto a = start (s), b = start (s);
        auto g = s.global;
        std::vector<float> plain, listened;
        for (int part = 0; part < 6; ++part)
        {
            g.delta = part == 1 || part == 3;
            b->setGlobal (g);
            plain.clear();
            listened.clear();
            render (*a, part * 10, 10, plain);
            render (*b, part * 10, 10, listened);
            check ((plain == listened) == (part == 0 || part == 5), "Delta is heard while it is on and leaves no trace, part " + juce::String (part));
        }

        // a low sine through it: no step is steeper than the signals themselves are
        auto c = start (s);
        juce::AudioBuffer<float> buf (2, block);
        std::array<float, 2> steepest {};   // at rest, while switching
        float last = 0.0f;
        for (int n = 0, pos = 0; n < 160; ++n)
        {
            const bool resting = n < 80;
            g.delta = resting ? n >= 40 : n % 8 < 4;
            c->setGlobal (g);
            for (int i = 0; i < block; ++i, ++pos)
                for (int ch = 0; ch < 2; ++ch) buf.setSample (ch, i, 0.5f * (float) std::sin (0.013 * pos));
            c->process (buf, block);
            for (int i = 0; i < block; ++i)
            {
                if (n > 20 && (n < 40 || n > 50)) steepest[resting ? 0 : 1] = juce::jmax (steepest[resting ? 0 : 1], std::abs (buf.getSample (0, i) - last));
                last = buf.getSample (0, i);
            }
        }
        check (steepest[1] < steepest[0] * 1.3f, "switching Delta does not click: " + juce::String (steepest[1] / steepest[0], 2) + " x the steepest step at rest");
    }

    // In the plug-in: bypass wins, presets and A / B leave it alone, the session keeps it.
    StSatProcessor p;
    p.setPlayConfigDetails (2, 2, sr, block);
    p.prepareToPlay (sr, block);
    setParam (p, ids::delta, 1.0f);
    setParam (p, ids::bypass, 1.0f);
    juce::AudioBuffer<float> buf (2, block);
    juce::MidiBuffer midi;
    std::vector<float> in, out;
    for (int b = 0; b < 40; ++b)
    {
        for (int i = 0; i < block; ++i)
        {
            in.push_back (rng.nextFloat() - 0.5f);
            for (int c = 0; c < 2; ++c) buf.setSample (c, i, in.back());
        }
        p.processBlock (buf, midi);
        out.insert (out.end(), buf.getReadPointer (0), buf.getReadPointer (0) + block);
    }
    float off = 0.0f;
    for (size_t i = out.size() / 2; i < out.size(); ++i) off = juce::jmax (off, std::abs (out[i] - in[i - (size_t) p.getLatencySamples()]));
    check (off < 1.0e-6f, "bypass wins over Delta: off by " + juce::String (off, 7));
    setParam (p, ids::bypass, 0.0f);
    auto listens = [] (StSatProcessor& q) { return q.param (ids::delta).getValue() > 0.5f; };
    for (int i : { 3, 0 })
    {
        p.presets.loadPreset (i);
        st::pumpMessages (0.02);
        check (listens (p), "loading a preset keeps Delta on");
    }
    p.ab.toggle();
    st::pumpMessages (0.02);
    check (listens (p), "A / B keeps Delta on");
    juce::MemoryBlock state;
    p.getStateInformation (state);
    StSatProcessor q;
    check (! listens (q), "Delta is off in a new instance");
    q.setStateInformation (state.getData(), (int) state.getSize());
    check (listens (q), "the session keeps Delta");
}

/** Under the hand: handles and crossovers stay under the pointer, the open area and the wheel move at the shell's speeds. */
static void testDisplayGestures()
{
    using namespace stsat;
    StSatProcessor p;
    setParam (p, ids::numBands, 2.0f);
    setParam (p, ids::crossover (0), 1000.0f);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (StSatEditor::designWidth, StSatEditor::designHeight);
    auto& d = *findChild<MultibandDisplay> (*ed);
    for (int i = 0; i < 60; ++i) d.advanceFrame (1.0 / 60.0);
    auto level = [&p] { return p.apvts.getRawParameterValue (ids::band (0, "level"))->load(); };
    auto split = [&p] { return p.apvts.getRawParameterValue (ids::crossover (0))->load(); };
    auto drag = [&d] (juce::Point<float> from, std::initializer_list<std::pair<juce::Point<float>, bool>> steps)   // where to, and Shift
    {
        d.mouseDown (st::testing::mouseEvent (d, from));
        juce::Point<float> last = from;
        for (auto& [by, shift] : steps) d.mouseDrag (st::testing::mouseEvent (d, last = from + by, 1, shift ? juce::ModifierKeys::shiftModifier : 0));
        d.mouseUp (st::testing::mouseEvent (d, last));
    };
    auto near = [] (float a, float b, float by, const juce::String& what) { check (std::abs (a - b) < by, what + ": " + juce::String (a, 3) + ", expected " + juce::String (b, 3)); };

    const float octave = (float) d.getWidth() / std::log2 (1000.0f);   // 20 Hz to 20 kHz over the whole width
    const auto grip = d.getCrossoverGrip (0);
    drag (grip.translated (4.0f, 0.0f), { { { 0.0f, 3.0f }, false } });
    near (split(), 1000.0f, 0.5f, "a grip taken beside its middle does not jump");
    drag (grip.translated (4.0f, 0.0f), { { { 0.5f * octave, 0.0f }, false }, { { octave, 0.0f }, false } });
    near (split(), 2000.0f, 10.0f, "a crossover follows the pointer");
    setParam (p, ids::crossover (0), 1000.0f);
    drag (grip, { { { 0.5f * octave, 0.0f }, false }, { { 1.0f * octave, 0.0f }, true }, { { 1.5f * octave, 0.0f }, false } });
    near (split(), 1000.0f * std::pow (2.0f, 1.1f), 15.0f, "Shift for a part of the way is fine there and never jumps");
    setParam (p, ids::crossover (0), 1000.0f);

    const juce::Point<float> open { 80.0f, 70.0f };
    drag (open, { { { 0.0f, -30.0f }, false } });
    near (level(), 3.0f, 0.02f, "the open area of a band: 0.1 dB a pixel");
    drag (open, { { { 0.0f, 30.0f }, true } });
    near (level(), 2.4f, 0.02f, "... and a fifth of that with Shift");

    auto wheel = [&d] (juce::Point<float> at, float delta, int mods = 0, bool smooth = false, bool inertial = false)
    {
        juce::MouseWheelDetails w {};
        w.deltaY = delta;
        w.isSmooth = smooth;
        w.isInertial = inertial;
        d.mouseWheelMove (st::testing::mouseEvent (d, at, 1, mods), w);
    };
    setParam (p, ids::band (0, "level"), 0.0f);
    p.undoManager.beginNewTransaction();
    for (int i = 0; i < 3; ++i) wheel (open, 0.234f);
    near (level(), 0.6f, 0.011f, "a notch of the wheel is 0.2 dB");
    wheel (open, 0.234f, juce::ModifierKeys::shiftModifier);
    near (level(), 0.65f, 0.011f, "a quarter with Shift");
    wheel (open, 0.1f, 0, true, true);
    near (level(), 0.65f, 0.011f, "nothing after the fingers have left the trackpad");
    p.undoManager.undo();
    near (level(), 0.0f, 0.011f, "one turn is one undo step");
    wheel (grip.withY (70.0f), 0.234f);
    near (split(), 1000.0f * std::pow (1000.0f, 0.005f), 1.0f, "the wheel over a crossover");
}

/** A crossover and a band's handle answer like a knob: typed, reset, and a menu on a right-click (asked for from the host, never opened). */
static void testHandlesAnswer()
{
    using namespace stsat;
    using M = juce::ModifierKeys;
    StSatProcessor p;
    setParam (p, ids::numBands, 3.0f);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (StSatEditor::designWidth, StSatEditor::designHeight);
    auto& d = *findChild<MultibandDisplay> (*ed);
    auto settle = [&d] { for (int i = 0; i < 90; ++i) d.advanceFrame (1.0 / 60.0); };
    auto split = [&p] (int i) { return p.apvts.getRawParameterValue (ids::crossover (i))->load(); };
    auto put = [&] (float one, float two) { setParam (p, ids::crossover (0), one); setParam (p, ids::crossover (1), two); p.apvts.copyState(); p.undoManager.clearUndoHistory(); settle(); };
    auto is = [&] (int i, float hz, const juce::String& what) { check (std::abs (split (i) / hz - 1.0f) < 0.002f, what + ": " + juce::String (split (i), 1) + " Hz, not " + juce::String (hz, 1)); };
    auto steps = [&p] { return p.undoManager.getUndoDescriptions().size(); };
    const auto plainDefault = [&p] (int i) { auto& q = p.param (ids::crossover (i)); return q.convertFrom0to1 (q.getDefaultValue()); };
    const float first = plainDefault (0), second = plainDefault (1);

    for (const bool line : { false, true })          // the grip, and the line above it
    {
        const juce::String where (line ? " (line)" : " (grip)");
        auto at = [&] (int i) { const auto g = d.getCrossoverGrip (i); return line ? g.withY (70.0f) : g; };
        for (const int mod : { (int) M::commandModifier, (int) M::altModifier })
        {
            put (first * 0.6f, second * 1.5f);
            st::testing::click (d, at (0), mod);
            is (0, first, "Cmd- or Alt-click resets a crossover" + where);
            is (1, second * 1.5f, "and leaves the other" + where);
            check (steps() == 1, "as one step" + where);
            d.mouseDrag (st::testing::mouseEvent (d, at (0).translated (40.0f, 0.0f), 1, mod));
            is (0, first, "which is no drag" + where);
            settle();
            d.mouseDoubleClick (st::testing::mouseEvent (d, at (0), 2, mod));
            check (st::testing::openField (d) == nullptr, "two quick resets open no field" + where);
            p.undoLastStep();
            is (0, first * 0.6f, "undo takes the reset back" + where);
        }

        for (const auto& [text, hz, count] : { std::tuple { "640", 640.0f, 1 }, std::tuple { "1.2k", 1200.0f, 1 }, std::tuple { "", 500.0f, 0 }, std::tuple { "low", 500.0f, 0 },
                                               std::tuple { "9000", 4000.0f / 1.18f, 1 } })       // the last stops at its neighbour
        {
            put (500.0f, 4000.0f);
            const int bands = p.getNumBands();
            st::testing::doubleClick (d, at (0));
            auto* field = st::testing::openField (d);
            check (field != nullptr && p.getNumBands() == bands, "double-click on a crossover opens its field and adds no band" + where);
            if (field == nullptr) continue;
            check (std::abs (field->getBounds().toFloat().getCentreX() - d.getCrossoverGrip (0).x) < 1.0f && field->getBottom() < d.getCrossoverGrip (0).y, "right above the grip" + where);
            field->setText (text, false);
            field->onReturnKey();
            st::pumpMessages (0.02);
            is (0, hz, juce::String ("typed \"") + text + "\"" + where);
            is (1, 4000.0f, "the next crossover stays" + where);
            check (steps() == count, "typing is one step, or none: " + juce::String (steps()) + where);
        }
    }

    // at the edge of the window the field stays inside; a band that goes takes it along; and a drag after a triple click counts
    put (20.0f, 20000.0f);
    st::testing::doubleClick (d, d.getCrossoverGrip (0).withY (70.0f).translated (2.0f, 0.0f));
    if (auto* field = st::testing::openField (d)) check (d.getLocalBounds().contains (field->getBounds()), "the field stays in the window");
    else check (false, "a field at the left edge");
    put (500.0f, 4000.0f);
    st::testing::doubleClick (d, d.getCrossoverGrip (1));
    if (auto* field = st::testing::openField (d)) field->setText ("7000", false);
    setParam (p, ids::numBands, 2.0f);
    settle();
    check (st::testing::openField (d) == nullptr, "the field goes with its crossover");
    setParam (p, ids::numBands, 3.0f);
    settle();
    is (1, 4000.0f, "and changes nothing");
    const auto grip = d.getCrossoverGrip (0);
    st::testing::doubleClick (d, grip);
    d.mouseDown (st::testing::mouseEvent (d, grip, 3));
    d.mouseDrag (st::testing::mouseEvent (d, grip.translated (30.0f, 0.0f), 3));
    check (st::testing::openField (d) == nullptr && split (0) > 520.0f, "a drag that begins with the third press of a triple click moves the crossover");
    d.mouseUp (st::testing::mouseEvent (d, grip.translated (30.0f, 0.0f), 3));

    // what a reset moves away leaves an open area under the pointer: the second of two quick ones adds no band there
    for (const int mod : { (int) M::commandModifier, (int) M::altModifier })
        for (const bool handle : { false, true })
        {
            put (500.0f, 4000.0f);
            for (int b = 0; b < 3; ++b) setParam (p, ids::band (b, "level"), 20.0f);
            settle();
            const auto at = handle ? juce::Point<float> (d.getBandCentreX (1), d.getCrossoverGrip (0).y) : d.getCrossoverGrip (0).withY (70.0f);
            st::testing::click (d, at, mod);
            settle();
            const auto second = st::testing::mouseEvent (d, at, 2, mod);
            d.mouseDown (second);
            d.mouseUp (second);
            d.mouseDoubleClick (second);
            check (p.getNumBands() == 3 && std::abs (handle ? p.apvts.getRawParameterValue (ids::band (1, "level"))->load() : split (0) - first) < 0.5f,
                   juce::String ("two quick resets of a ") + (handle ? "level" : "crossover") + " add no band: " + juce::String (p.getNumBands()));
        }

    // a popover that covers the grip makes way for the field, one beside it stays
    for (const bool covered : { true, false })
    {
        put (500.0f, 4000.0f);
        for (int b = 0; b < 3; ++b) setParam (p, ids::band (b, "level"), -36.0f);
        d.onBandSelected (1);
        findChild<FloatingBandPanel> (*ed)->onDynamicsDetail();
        settle();
        st::testing::doubleClick (d, d.getCrossoverGrip (covered ? 0 : 1).withY (70.0f));
        check (st::testing::openField (d) != nullptr && (findChild<DynamicsPopover> (*ed) == nullptr) == covered, covered ? "a popover makes way for the field" : "a popover beside the field stays");
    }

    // the menu that changes the latency leaves the wheel alone, the one beside it does not
    for (auto* c : findChild<FooterBar> (*ed)->getChildren())
        if (auto* menu = dynamic_cast<st::Dropdown*> (c))
        {
            auto& q = menu->getParameter();
            q.setValueNotifyingHost (0.0f);
            menu->mouseWheelMove (st::testing::mouseEvent (*menu, menu->getLocalBounds().toFloat().getCentre()), { 0.0f, -0.25f, false, false, false });
            check ((q.getValue() > 0.0f) == (q.getParameterID() != ids::quality), q.getName (32) + (q.getParameterID() == ids::quality ? " leaves the wheel alone" : " takes the wheel"));
        }

   #if JUCE_MAC                                       // (elsewhere a menu opens at once)
    struct Host : juce::AudioProcessorEditorHostContext
    {
        std::unique_ptr<juce::HostProvidedContextMenu> getContextMenuForParameter (const juce::AudioProcessorParameter* q) const override { asked = q; return {}; }
        mutable const juce::AudioProcessorParameter* asked = nullptr;
    };
    for (const juce::String what : { "the grip of a crossover", "its line", "a band's handle", "an open area" })
    {
        ed.reset (p.createEditor());
        ed->setSize (StSatEditor::designWidth, StSatEditor::designHeight);
        auto& display = *findChild<MultibandDisplay> (*ed);
        display.onBandSelected (0);
        for (int i = 0; i < 90; ++i) display.advanceFrame (1.0 / 60.0);
        Host context;
        ed->setHostContext (&context);
        const float y = display.getCrossoverGrip (1).y, x = display.getBandCentreX (1);
        const auto at = what == "the grip of a crossover" ? display.getCrossoverGrip (1) : what == "its line" ? display.getCrossoverGrip (1).withY (70.0f)
                      : what == "a band's handle" ? juce::Point<float> (x, y) : juce::Point<float> (x, 70.0f);
        const juce::AudioProcessorParameter* expected = what == "an open area" ? nullptr : what == "a band's handle" ? &p.bandParam (1, "level") : &p.param (ids::crossover (1));
        const auto now = juce::Time::getCurrentTime();
        const juce::MouseEvent right (juce::Desktop::getInstance().getMainMouseSource(), at, M::rightButtonModifier, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, &display, &display, now, at, now, 1, false);
        std::vector<float> before, after;
        for (auto* q : p.getParameters()) before.push_back (q->getValue());
        display.mouseDown (right);
        display.mouseDrag (right.withNewPosition (at.translated (20.0f, 20.0f)));
        display.mouseUp (right);
        for (auto* q : p.getParameters()) after.push_back (q->getValue());
        check (context.asked == expected && before == after, "a right-click on " + what + " opens " + (expected != nullptr ? "the menu of " + expected->getName (32) : juce::String ("nothing")) + " and moves nothing");
        check (display.getSelectedBand() == (what.contains ("band") || what.contains ("area") ? 1 : 0), "and selects the band it is in: " + what);
        ed.reset();                                   // before the message that would open it
        st::pumpMessages (0.02);
    }
   #endif
}

/** The wheel as it comes from the system, through the window. After every event JUCE reports the resting mouse once more, and what
    is turned moves away from under it: all notches still reach what they began on, and nothing else. */
static void testWheelAtRest()
{
    using namespace stsat;
    StSatProcessor p;
    setParam (p, ids::numBands, 3.0f);
    p.uiState.setProperty ("selectedBand", 2, nullptr);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (StSatEditor::designWidth, StSatEditor::designHeight);
    ed->setVisible (true);
    ed->addToDesktop (juce::ComponentPeer::windowIsTemporary);
    auto& d = *findChild<MultibandDisplay> (*ed);
    constexpr auto mouse = juce::MouseInputSource::InputSourceType::mouse;
    auto settle = [&d] (int frames = 90) { for (int i = 0; i < frames; ++i) d.advanceFrame (1.0 / 60.0); };
    auto turn = [&] (juce::Point<float> at, int notches, int mods = 0, bool up = true)
    {
        const juce::ScopedValueSetter<juce::ModifierKeys> keys (juce::ModifierKeys::currentModifiers, juce::ModifierKeys (mods));
        const auto place = ed->getLocalPoint (&d, at);
        for (int i = 0; i < notches; ++i)
        {
            const auto shaken = place.translated ((float) (i % 3) - 1.0f, 0.0f);           // a hand is never quite still
            ed->getPeer()->handleMouseWheel (mouse, shaken, juce::Time::currentTimeMillis(), { 0.0f, up ? 0.25f : -0.25f, false, false, false });
            st::pumpMessages (0.002);
            settle (4);
        }
    };
    auto moveTo = [&] (juce::Point<float> from, juce::Point<float> to)                      // pixel by pixel
    {
        const int steps = (int) std::ceil (from.getDistanceFrom (to));
        for (int i = 1; i <= steps; ++i)
            ed->getPeer()->handleMouseEvent (mouse, ed->getLocalPoint (&d, from + (to - from) * ((float) i / (float) steps)), {}, 0.0f, 0.0f, juce::Time::currentTimeMillis());
    };
    auto value = [&p] (const juce::String& id) { return p.apvts.getRawParameterValue (id)->load(); };
    auto all = [&p] { std::vector<float> v; for (auto* q : p.getParameters()) v.push_back (q->getValue()); return v; };
    auto split = [&] (float one, float two) { setParam (p, ids::crossover (0), one); setParam (p, ids::crossover (1), two); st::WheelTurn::endAny(); settle(); };
    auto only = [&] (const std::vector<float>& before, const juce::String& id, float expected, const juce::String& what)
    {
        juce::String others;
        for (int i = 0; i < p.getParameters().size(); ++i)
            if (auto* q = dynamic_cast<juce::AudioProcessorParameterWithID*> (p.getParameters()[i]); q->getParameterID() != id && ! juce::exactlyEqual (q->getValue(), before[(size_t) i]))
                others << ", also " << q->getParameterID();
        check (std::abs (value (id) - expected) < 0.012f + 0.003f * std::abs (expected) && others.isEmpty(),
               what + ": " + id + " is " + juce::String (value (id), 2) + ", expected " + juce::String (expected, 2) + others);
    };
    const auto up = [] (float hz, float notches) { return hz * std::pow (1000.0f, 0.005f * notches); };

    using M = juce::ModifierKeys;
    for (auto [mods, size, name] : { std::tuple { 0, 1.0f, "" }, { (int) M::shiftModifier, 0.25f, " with Shift" }, { (int) M::commandModifier, 1.0f, " with Cmd" }, { (int) M::altModifier, 1.0f, " with Alt" } })
    {
        // a narrow band's handle reaches over its neighbour: once it has moved away, a crossover and another band are there
        split (300.0f, 420.0f);
        auto before = all();
        turn ({ d.getBandCentreX (1) - 29.0f, d.getCrossoverGrip (0).y }, 60, mods);
        only (before, ids::band (1, "level"), 12.0f * size, juce::String ("60 notches over a handle") + name);
        setParam (p, ids::band (1, "level"), 0.0f);

        // a crossover: by its grip, by its line above and beside the band panel
        for (float y : { 0.0f, 70.0f, 560.0f })
        {
            split (40.0f, 3000.0f);
            before = all();
            const auto grip = d.getCrossoverGrip (0);
            turn (y > 0.0f ? grip.withY (y) : grip, 60, mods);
            only (before, ids::crossover (0), up (40.0f, 60.0f * size), "60 notches over a crossover at " + juce::String (y) + name);
        }
    }

    // the pointer goes to another handle: that one turns at once, however it got there
    split (300.0f, 3000.0f);
    turn (d.getCrossoverGrip (0), 3);
    auto before = all();
    turn (d.getCrossoverGrip (1), 1);
    only (before, ids::crossover (1), up (3000.0f, 1.0f), "the next crossover takes the wheel at once");
    for (float inside : { 2.0f, 15.0f })        // of the 16 px of a grip and its margin
    {
        split (300.0f, 3000.0f);
        const auto first = d.getCrossoverGrip (0), second = d.getCrossoverGrip (1);
        turn (first, 3);
        moveTo (first, second.translated (-16.0f + inside, 0.0f));
        before = all();
        turn (second.translated (-15.0f + inside, 0.0f), 1);
        only (before, ids::crossover (1), up (3000.0f, 1.0f), "and when the pointer comes " + juce::String (inside) + " px far over it");
    }
    split (300.0f, 3000.0f);
    turn (d.getCrossoverGrip (1), 3);
    before = all();
    turn ({ 60.0f, 70.0f }, 1);
    only (before, ids::band (0, "level"), 0.2f, "so does a band");
    setParam (p, ids::band (0, "level"), 0.0f);

    // a modulated crossover: its range lies over the line, and comes under the pointer as the line goes
    p.modMatrix.addRouting (st::mod::SourceId::lfo (0), ids::crossover (0), 0.5f);
    p.modMatrix.dispatchPendingMessages();
    split (300.0f, 3000.0f);
    before = all();
    const auto& m = d.getCrossoverModulation (0);
    check (m.active, "the crossover shows its modulation");
    turn ({ d.getCrossoverGrip (0).x, m.y }, 30);
    only (before, ids::crossover (0), up (300.0f, 30.0f), "30 notches over a modulated crossover, at its range");
    p.modMatrix.removeRouting (st::mod::SourceId::lfo (0), ids::crossover (0));
    p.modMatrix.dispatchPendingMessages();

    // the band panel follows its band, but not under a pointer that turns
    setParam (p, ids::numBands, 2.0f);
    st::pumpMessages (0.05);
    for (float from : { 170.0f, 5000.0f })
    {
        d.onBandSelected (from > 1000.0f ? 0 : 1);
        split (from, 12000.0f);
        auto& panel = *findChild<FloatingBandPanel> (*ed);
        const float x = d.getCrossoverGrip (0).x, y = (float) panel.getBounds().getCentreY();
        check (! panel.getBounds().contains ((int) x, (int) y), "the crossover is free beside the panel at " + juce::String (from));
        before = all();
        turn ({ x, y }, 60, 0, from > 1000.0f);
        only (before, ids::crossover (0), juce::jlimit (20.0f, 20000.0f, up (from, from > 1000.0f ? 60.0f : -60.0f)), "60 notches beside the band panel");
    }

    // the rings of the tone curve
    split (1000.0f, 12000.0f);
    auto& tone = *findChild<st::ToneCurve> (*ed);
    const auto id = dynamic_cast<juce::AudioProcessorParameterWithID&> (tone.getPoint (1).getParameter()).getParameterID();
    before = all();
    const float was = value (id);
    turn (d.getLocalPoint (&tone, tone.getPointPosition (1)), 30);
    only (before, id, was + 6.0f, "30 notches over a ring of the tone curve");
    ed->removeFromDesktop();
}

/** What ends a drag in an odd way: the wheel while the button is down, the window closing. And two drags at once are two steps. */
static void testInterruptedGestures()
{
    using namespace stsat;
    struct Gestures : juce::AudioProcessorParameter::Listener
    {
        explicit Gestures (juce::AudioProcessorParameter& q) : p (q) { p.addListener (this); }
        ~Gestures() override { p.removeListener (this); }
        void parameterValueChanged (int, float) override {}
        void parameterGestureChanged (int, bool starts) override { open += starts ? 1 : -1; most = juce::jmax (most, open); }
        juce::AudioProcessorParameter& p;
        int open = 0, most = 0;
    };
    StSatProcessor p;
    setParam (p, ids::numBands, 2.0f);
    setParam (p, ids::crossover (0), 1000.0f);
    auto& level = p.bandParam (0, "level");
    auto& split = p.param (ids::crossover (0));
    auto plain = [] (juce::RangedAudioParameter& q) { return q.convertFrom0to1 (q.getValue()); };
    std::unique_ptr<juce::AudioProcessorEditor> ed;
    auto open = [&]() -> MultibandDisplay&
    {
        ed.reset (p.createEditor());
        ed->setSize (StSatEditor::designWidth, StSatEditor::designHeight);
        auto& d = *findChild<MultibandDisplay> (*ed);
        for (int i = 0; i < 60; ++i) d.advanceFrame (1.0 / 60.0);
        return d;
    };
    auto event = [&ed] (juce::Point<float> at) { return st::testing::mouseEvent (*findChild<MultibandDisplay> (*ed), at); };
    const juce::Point<float> area { 80.0f, 70.0f };
    auto* d = &open();
    {
        Gestures g (level);
        d->mouseDown (event (area));
        juce::MouseWheelDetails w {};
        w.deltaY = 0.234f;
        d->mouseWheelMove (event (area), w);
        check (g.most == 1 && g.open == 1 && std::abs (plain (level)) < 0.01f, "the wheel does nothing while a band is dragged");
        d->mouseUp (event (area));
        check (g.open == 0, "and the drag ends as ever");
    }

    p.apvts.copyState();
    p.undoManager.clearUndoHistory();
    const auto grip = d->getCrossoverGrip (0);
    d->mouseDown (event (area));
    d->mouseDrag (event (area.translated (0.0f, -30.0f)));
    d->mouseUp (event (area.translated (0.0f, -30.0f)));
    d->mouseDown (event (grip));
    d->mouseDrag (event (grip.translated (60.0f, 0.0f)));
    d->mouseUp (event (grip.translated (60.0f, 0.0f)));
    p.undoLastStep();
    check (std::abs (plain (split) - 1000.0f) < 1.0f && std::abs (plain (level) - 3.0f) < 0.02f, "a crossover moved right after a band's level is a step of its own");
    for (auto* q : { &level, &split })
    {
        d = &open();
        Gestures g (*q);
        const auto at = q == &level ? area : d->getCrossoverGrip (0);
        d->mouseDown (event (at));
        d->mouseDrag (event (at.translated (20.0f, -20.0f)));
        const bool was = g.open == 1;
        ed.reset();
        check (was && g.open == 0, "the window closes in the middle of a drag: the host hears its end, " + q->getName (48));
    }

    open();
    for (auto* c : findChild<FooterBar> (*ed)->getChildren())
        if (auto* chip = dynamic_cast<st::ToggleChip*> (c); chip != nullptr && chip->getParameter().getParameterID() == ids::delta)
            chip->mouseDown (st::testing::mouseEvent (*chip, { 20.0f, 10.0f }));
    const bool heard = p.param (ids::delta).getValue() > 0.5f;
    ed.reset();
    check (heard && p.param (ids::delta).getValue() < 0.5f, "... and Delta that was held is off again");

    // a band is removed a message after the press
    for (bool closes : { true, false })
    {
        open();
        findChild<FloatingBandPanel> (*ed)->onRemoveBand();
        if (closes) ed.reset();
        st::pumpMessages (0.1);
        check (p.getNumBands() == (closes ? 2 : 1), closes ? "the window closes before a band is removed: nothing happens" : "the button removes a band");
    }

    // a level that is still being typed counts before the drag that ends it
    d = &open();
    level.setValueNotifyingHost (level.convertTo0to1 (0.0f));
    for (int i = 0; i < 60; ++i) d->advanceFrame (1.0 / 60.0);
    p.apvts.copyState();
    p.undoManager.clearUndoHistory();
    d->onTypeLevel (0);
    std::function<juce::TextEditor* (juce::Component&)> find = [&find] (juce::Component& c) -> juce::TextEditor*
    {
        if (auto* field = st::testing::openField (c)) return field;
        for (auto* child : c.getChildren()) if (auto* field = find (*child)) return field;
        return nullptr;
    };
    auto* field = find (*findChild<FloatingBandPanel> (*ed));
    check (field != nullptr, "the level's text field opens");
    if (field != nullptr) field->setText ("6", false);
    d->mouseDown (event (area));
    d->mouseDrag (event (area.translated (0.0f, -30.0f)));
    d->mouseUp (event (area.translated (0.0f, -30.0f)));
    check (std::abs (plain (level) - 9.0f) < 0.02f && p.undoManager.getUndoDescriptions().size() == 2, "a typed level, then a drag from there: " + juce::String (plain (level)));
}

/** LFOs, envelopes and macros on In, Mix, Out and Pan, as the footer's numbers take them. */
static void testFooterModulation()
{
    using namespace stsat;
    using Source = st::mod::SourceId;
    StSatProcessor p;
    p.setPlayConfigDetails (2, 2, 48000.0, 256);
    p.prepareToPlay (48000.0, 256);
    for (int b = 0; b < kMaxBands; ++b) setParam (p, ids::band (b, "bypass"), 1.0f);
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    ed->setSize (StSatEditor::designWidth, StSatEditor::designHeight);
    auto& strip = *findChild<st::ModulationStrip> (*ed);
    auto& footer = *findChild<FooterBar> (*ed);
    auto box = [&footer] (const juce::String& id) -> st::NumberBox*
    {
        for (auto* c : footer.getChildren())
            if (auto* b = dynamic_cast<st::NumberBox*> (c); b != nullptr && b->getParameter().getParameterID() == id) return b;
        return nullptr;
    };
    const juce::StringArray targets { ids::inputGain, ids::mix, ids::outputGain, ids::outputPan };
    auto drop = [&] (Source source, const juce::String& id)
    {
        auto* b = box (id);
        const juce::DragAndDropTarget::SourceDetails s (st::Knob::makeModulationDragDescription (p.modMatrix.getSourceIndex (source), juce::Colours::orange), &strip, {});
        check (b != nullptr && b->isInterestedInDragSource (s), id + " takes a modulation source");
        if (b == nullptr) return;
        b->itemDragEnter (s);
        b->itemDropped (s);
        check (p.modMatrix.getRouting (source, id).has_value(), "dropping " + p.modMatrix.getSourceName (source) + " on " + id + " routes it");
    };
    for (auto source : { Source::lfo (0), Source::envelope (0), Source::macro (0) })
        for (auto& id : targets) drop (source, id);
    check (p.modMatrix.getNumRoutings() == 12, "an LFO, an envelope and a macro on each of In, Mix, Out and Pan");
    p.undoManager.undo();
    check (p.modMatrix.getNumRoutings() == 11, "one undo takes a drop back");

    p.addBand (400.0f);
    p.addBand (3000.0f);
    p.removeBand (0);
    check (p.modMatrix.getNumRoutings() == 11, "bands come and go, the footer's modulation stays");
    setParam (p, ids::numBands, 1.0f);

    // what the macro does to a steady tone, left and right
    auto level = [&p]
    {
        juce::AudioBuffer<float> buf (2, 256);
        juce::MidiBuffer midi;
        for (int b = 0; b < 40; ++b)
        {
            for (int i = 0; i < 256; ++i)
                for (int c = 0; c < 2; ++c) buf.setSample (c, i, 0.1f * (float) std::sin (juce::MathConstants<double>::twoPi * 750.0 * i / 48000.0));
            p.processBlock (buf, midi);
        }
        return std::pair { juce::Decibels::gainToDecibels (buf.getMagnitude (0, 0, 256) / 0.1f, -90.0f), juce::Decibels::gainToDecibels (buf.getMagnitude (1, 0, 256) / 0.1f, -90.0f) };
    };
    auto& macro = p.param (p.modMatrix.getParamId (Source::macro (0)));
    for (auto& id : targets)
    {
        p.modMatrix.clearRoutings();
        setParam (p, ids::band (0, "mute"), id == ids::mix ? 1.0f : 0.0f);   // then only the dry share is heard
        setParam (p, ids::mix, id == ids::mix ? 50.0f : 100.0f);
        p.modMatrix.addRouting (Source::macro (0), id, id == ids::outputPan ? 0.5f : -0.25f);
        const float set = p.param (id).getValue();
        macro.setValueNotifyingHost (0.0f);
        const auto rest = level();
        macro.setValueNotifyingHost (1.0f);
        const auto moved = level();
        const float left = moved.first - rest.first, right = moved.second - rest.second;
        const float expected = id == ids::mix ? 3.52f : -12.0f;   // a quarter of the range: 48 dB, or from half to three quarters dry
        check (id == ids::outputPan ? left < -60.0f && std::abs (right) < 0.1f : std::abs (left - expected) < 0.15f && std::abs (right - expected) < 0.15f,
               "the macro moves " + id + ": " + juce::String (left, 2) + " dB left, " + juce::String (right, 2) + " dB right");
        check (juce::exactlyEqual (p.param (id).getValue(), set), id + " itself stays");
        st::pumpMessages (0.15);
        check (! box (id)->getModulationBar().isEmpty(), id + " shows its range");
    }

    // an LFO that takes Mix down to 0 % again and again: bands that change nothing stay flat, also at the crossover
    for (float set : { 0.0f, 20.0f })
    {
        StSatProcessor q;
        setParam (q, ids::numBands, 2.0f);
        setParam (q, ids::crossover (0), 1000.0f);
        setParam (q, ids::mix, set);
        for (int b = 0; b < 2; ++b) setParam (q, ids::band (b, "bypass"), 1.0f);
        q.modMatrix.addRouting (Source::lfo (0), ids::mix, 0.3f);
        q.setPlayConfigDetails (2, 2, 48000.0, 256);
        q.prepareToPlay (48000.0, 256);
        juce::AudioBuffer<float> buf (2, 256);
        juce::MidiBuffer midi;
        float least = 1.0f, most = 0.0f;
        for (int b = 0, pos = 0; b < 1000; ++b)
        {
            for (int i = 0; i < 256; ++i, ++pos)
                for (int c = 0; c < 2; ++c) buf.setSample (c, i, 0.5f * (float) std::sin (juce::MathConstants<double>::twoPi * (pos % 48) / 48.0));
            q.processBlock (buf, midi);
            if (b < 100) continue;
            least = juce::jmin (least, buf.getMagnitude (0, 0, 256));
            most = juce::jmax (most, buf.getMagnitude (0, 0, 256));
        }
        check (least > 0.499f && most < 0.501f, "an LFO on Mix around " + juce::String (set) + " %: a tone at the crossover stays between " + juce::String (least, 4) + " and " + juce::String (most, 4) + ", not 0.5");
    }
}

static int runTests()
{
    juce::ScopedJuceInitialiser_GUI gui;

    testGlobalMix();
    testDelta();

    auto proc = std::make_unique<StSatProcessor>();
    auto& p = *proc;
    p.setPlayConfigDetails (2, 2, 48000.0, 512);
    p.prepareToPlay (48000.0, 512);


    // ---- Stress: every style, every band count, every quality, random params
    bool finite = true;
    const int numStyles = stsat::getNumStyles();
    for (int q = 0; q < 4; ++q)
    {
        setParam (p, stsat::ids::quality, (float) q);
        p.applyQualityChange();   // normally async on the message thread
        for (int nb = 1; nb <= stsat::kMaxBands; ++nb)
        {
            setParam (p, stsat::ids::numBands, (float) nb);
            for (int b = 0; b < stsat::kMaxBands; ++b)
            {
                setParam (p, stsat::ids::band (b, "style"), (float) ((b * 5 + nb * 3 + q) % numStyles));
                setParam (p, stsat::ids::band (b, "drive"), (float) (8 * (b + q) % 48));
                setParam (p, stsat::ids::band (b, "dyn"), (b % 2 ? 80.0f : -50.0f));
                setParam (p, stsat::ids::band (b, "fb"), 70.0f);
                setParam (p, stsat::ids::band (b, "chan"), (float) (b % 5));
                setParam (p, stsat::ids::band (b, "space_mix"), 40.0f);
                setParam (p, stsat::ids::band (b, "space_type"), (float) ((b + q) % 8));
                setParam (p, stsat::ids::band (b, "space_duck"), 50.0f);
                setParam (p, stsat::ids::band (b, "space_duck_src"), (float) (b % 9));
                setParam (p, stsat::ids::band (b, "space_comp"), 40.0f);
            }
            const float peak = runNoise (p, 20, 512, finite);
            check (peak < 16.0f, "peak bounded q=" + juce::String (q) + " nb=" + juce::String (nb) + " peak=" + juce::String (peak));
        }
        check (p.getLatencySamples() == p.getEngine().getLatencySamples(), "latency reported q=" + juce::String (q));
    }
    check (finite, "all output finite");

    // ---- Odd block sizes
    for (int bs : { 1, 7, 63, 64, 65, 333, 2048 })
    {
        p.prepareToPlay (44100.0, bs);
        const float peak = runNoise (p, 8, bs, finite);
        check (finite && peak < 16.0f, "block size " + juce::String (bs));
    }

    // ---- Band add / remove keeps things consistent
    p.presets.loadPreset (0);
    p.addBand (500.0f);
    p.addBand (4000.0f);
    check (p.getNumBands() == 3, "addBand x2 -> 3 bands");
    p.modMatrix.addRouting (st::mod::SourceId::lfo (1), stsat::ids::band (2, "drive"), 0.2f);
    p.removeBand (1);
    check (p.getNumBands() == 2, "removeBand -> 2 bands");
    check (p.modMatrix.getRouting (st::mod::SourceId::lfo (1), stsat::ids::band (1, "drive")).has_value(), "routing follows band on remove");
    p.addBand (100.0f);
    check (p.modMatrix.getRouting (st::mod::SourceId::lfo (1), stsat::ids::band (2, "drive")).has_value(), "routing follows band on add");
    p.modMatrix.clearRoutings();

    // ---- ... and a crossover keeps its modulation; a crossover that goes takes it along
    {
        const auto lfo = st::mod::SourceId::lfo (0), macro = st::mod::SourceId::macro (1);
        auto routed = [&p] (st::mod::SourceId s, int i) { return p.modMatrix.getRouting (s, stsat::ids::crossover (i)).has_value(); };
        p.presets.loadPreset (0);
        p.modMatrix.clearRoutings();
        p.addBand (300.0f);
        p.addBand (3000.0f);
        p.modMatrix.addRouting (lfo, stsat::ids::crossover (0), 0.2f);      // at 300 Hz
        p.modMatrix.addRouting (macro, stsat::ids::crossover (1), -0.1f);   // at 3 kHz
        p.addBand (1000.0f);
        check (routed (lfo, 0) && routed (macro, 2) && p.modMatrix.getNumRoutings() == 2, "crossover routings follow their split when a band is added between");
        p.removeBand (0);
        check (! routed (lfo, 0) && routed (macro, 1) && p.modMatrix.getNumRoutings() == 1, "a removed crossover's routing goes, the others move down");
        p.removeBand (p.getNumBands() - 1);
        check (p.modMatrix.getNumRoutings() == 0, "removing the top band removes the routing of the split below it");
        p.modMatrix.clearRoutings();
    }

    testCrossoverModulation();
    testFooterModulation();
    testDisplayGestures();
    testHandlesAnswer();
    testInterruptedGestures();
    testWheelAtRest();

    // ---- State round trip
    juce::MemoryBlock state;
    setParam (p, stsat::ids::band (0, "drive"), 33.0f);
    p.modMatrix.addRouting (st::mod::SourceId::macro (0), stsat::ids::band (0, "drive"), 0.5f);
    p.getStateInformation (state);
    StSatProcessor p2;
    p2.setStateInformation (state.getData(), (int) state.getSize());
    check (std::abs (p2.apvts.getRawParameterValue (stsat::ids::band (0, "drive"))->load() - 33.0f) < 0.05f, "state round trip drive");
    check (p2.modMatrix.getNumRoutings() == 1, "state round trip routing");

    {
        // also in the texts that only this plug-in reads
        auto typed = [&] (const juce::String& id, const char* text) { auto& prm = p2.param (id); return prm.convertFrom0to1 (prm.getValueForText (text)); };
        check (std::abs (typed (stsat::ids::band (0, "drive_spread"), "-3,5") + 3.5f) < 0.01f
               && std::abs (typed (stsat::ids::band (0, "space_decay"), "2,5 s") - 2.5f) < 0.01f
               && std::abs (typed (stsat::ids::band (0, "space_decay"), "1,200 ms") - 1.2f) < 0.01f
               && std::abs (typed (stsat::ids::band (0, "space_decay"), "350 ms") - 0.35f) < 0.01f, "typed values take a decimal comma");

        // the drive spread is shown with its side, so that is what can be typed, too
        const auto spread = stsat::ids::band (0, "drive_spread");
        bool sides = true;
        for (auto [text, value] : { std::pair { "3.5 dB L", -3.5f }, { "3,5 dB L", -3.5f }, { "3.5l", -3.5f }, { "L 3.5", -3.5f }, { "3.5 left", -3.5f }, { "-3.5 dB L", -3.5f },
                                    { "3.5 dB R", 3.5f }, { "3.5 right", 3.5f }, { "R3.5", 3.5f }, { "3.5", 3.5f }, { "3.5 dB", 3.5f }, { "-3.5", -3.5f }, { "-3.5 dB", -3.5f },
                                    { "Centre", 0.0f }, { "0", 0.0f } })
            if (std::abs (typed (spread, text) - value) > 0.01f) { sides = false; std::cout << "  \"" << text << "\" gives " << typed (spread, text) << "\n"; }
        for (float v = -24.0f; v <= 24.0f; v += 0.5f)
        {
            const auto shown = p2.param (spread).getText (p2.param (spread).convertTo0to1 (v), 64);
            if (std::abs (typed (spread, shown.toRawUTF8()) - v) > 0.06f) { sides = false; std::cout << "  \"" << shown << "\" gives " << typed (spread, shown.toRawUTF8()) << "\n"; }
        }
        check (sides, "the drive spread reads its side, and every text it shows");
    }

    // ---- CPU estimate: 6 bands, 4x, heavy styles
    {
        p.prepareToPlay (48000.0, 512);
        setParam (p, stsat::ids::quality, 2.0f);
        p.applyQualityChange();
        setParam (p, stsat::ids::numBands, 6.0f);
        for (int b = 0; b < 6; ++b) setParam (p, stsat::ids::band (b, "dyn"), 50.0f);
        const int blocks = 400;
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        runNoise (p, blocks, 512, finite);
        const auto ms = juce::Time::getMillisecondCounterHiRes() - t0;
        const double audioMs = blocks * 512 / 48.0;
        std::cout << "CPU (6 bands, 4x, dynamics on): " << juce::String (100.0 * ms / audioMs, 1) << "% of one core\n";
    }

    // ---- double-click types, Cmd-click resets, on every control that holds a number
    {
        p.uiState.setProperty ("modulationOpen", true, nullptr);   // with the tiles' knobs
        std::unique_ptr<juce::AudioProcessorEditor> gestureEditor (p.createEditor());
        gestureEditor->setSize (StSatEditor::designWidth, StSatEditor::designHeight);
        const int tried = st::testing::checkGestures (*gestureEditor, [] (bool ok, const juce::String& what) { if (! ok) check (false, what); });
        check (tried > 9, "gestures: " + juce::String (tried) + " knobs and values type on double-click and reset on Cmd-click");
    }

    // ---- The notch closes and opens the modulation section; the session remembers it; the display always reaches the footer
    {
        struct View { std::unique_ptr<juce::AudioProcessorEditor> ed; StSatEditor* sat; st::ModulationStrip* strip; stsat::FloatingBandPanel* panel;
                      stsat::DrawerNotch* notch; stsat::MultibandDisplay* display; stsat::FooterBar* footer; };
        auto open = [] (StSatProcessor& q)
        {
            View v;
            v.ed.reset (q.createEditor());
            v.ed->setSize (StSatEditor::designWidth, StSatEditor::designHeight);
            v.sat = dynamic_cast<StSatEditor*> (v.ed.get());
            v.strip = findChild<st::ModulationStrip> (*v.ed);
            v.panel = findChild<stsat::FloatingBandPanel> (*v.ed);
            v.notch = findChild<stsat::DrawerNotch> (*v.ed);
            v.display = findChild<stsat::MultibandDisplay> (*v.ed);
            v.footer = findChild<stsat::FooterBar> (*v.ed);
            return v;
        };
        p.uiState.removeProperty ("modulationOpen", nullptr);
        auto v = open (p);
        check (! v.sat->isModulationOpen() && ! v.strip->isVisible() && v.panel->getY() == StSatEditor::panelYClosed, "modulation section closed by default");
        check (! p.uiState.hasProperty ("modulationOpen"), "opening the window does not write the section's state");
        v.notch->onClick();
        st::pumpMessages (1.5);
        check (v.sat->isModulationOpen() && v.strip->isVisible() && v.panel->getY() == StSatEditor::panelYOpen, "the notch opens the section");
        {
            juce::MemoryBlock withOpen;
            p.getStateInformation (withOpen);
            StSatProcessor q;
            q.setStateInformation (withOpen.getData(), (int) withOpen.getSize());
            st::pumpMessages (0.02);
            auto w = open (q);
            check (w.sat->isModulationOpen() && w.strip->isVisible(), "an open section stays open in the session");
        }
        check (v.display->getBottom() == v.footer->getY() && v.display->getBottom() > v.strip->getY() + 100, "the display runs behind the modulation tiles");
        v.strip->showPopover (0);
        v.notch->onClick();
        st::pumpMessages (1.5);
        check (! v.sat->isModulationOpen() && ! v.strip->isVisible() && v.strip->getPopover() == nullptr, "the notch closes the section and its popover");
        check (v.panel->getY() == StSatEditor::panelYClosed && v.panel->getBottom() < v.notch->getY(), "the band panel moves down, clear of the notch");
        juce::MemoryBlock saved;
        p.getStateInformation (saved);
        {
            StSatProcessor q;
            q.setStateInformation (saved.getData(), (int) saved.getSize());
            st::pumpMessages (0.02);
            auto w = open (q);
            check (! w.sat->isModulationOpen() && ! w.strip->isVisible() && w.panel->getY() == StSatEditor::panelYClosed, "a closed section stays closed in the session");
        }
        v.notch->onClick();
        st::pumpMessages (1.5);
        check (v.strip->isVisible() && juce::exactlyEqual (v.strip->getAlpha(), 1.0f) && v.strip->getY() == StSatEditor::modStripY
               && v.panel->getY() == StSatEditor::panelYOpen, "the notch opens the section again");
        v.ed.reset();
        p.uiState.removeProperty ("modulationOpen", nullptr);
    }

    // ---- With nothing routed the sources still move while the window is open, and that changes nothing in the sound
    {
        auto render = [] (bool window, float& phase, float& env)
        {
            StSatProcessor q;
            q.setPlayConfigDetails (2, 2, 48000.0, 256);
            q.prepareToPlay (48000.0, 256);
            setParam (q, stsat::ids::numBands, 3.0f);
            if (window) ++q.openEditors;   // what an editor does; without its analyser, so this alone is compared
            juce::AudioBuffer<float> buf (2, 256), all (2, 256 * 100);
            juce::MidiBuffer midi;
            juce::Random rng (7);
            for (int b = 0; b < 100; ++b)
            {
                for (int c = 0; c < 2; ++c) for (int i = 0; i < 256; ++i) buf.setSample (c, i, rng.nextFloat() * 0.5f - 0.25f);
                q.processBlock (buf, midi);
                for (int c = 0; c < 2; ++c) all.copyFrom (c, b * 256, buf, c, 0, 256);
            }
            phase = q.modMatrix.getLfoPhase (0);
            env = q.modMatrix.getSourceValueNormalised (q.modMatrix.getSourceIndex (st::mod::SourceId::envelope (0)));
            return all;
        };
        float phaseOff = 0.0f, envOff = 0.0f, phaseOn = 0.0f, envOn = 0.0f;
        const auto closed = render (false, phaseOff, envOff), open = render (true, phaseOn, envOn);
        check (std::abs (phaseOn - phaseOff) > 0.01f && envOn > envOff + 0.1f, "unrouted LFOs and envelopes run while the window is open");
        float worst = 0.0f;
        for (int c = 0; c < 2; ++c) for (int i = 0; i < closed.getNumSamples(); ++i) worst = juce::jmax (worst, std::abs (closed.getSample (c, i) - open.getSample (c, i)));
        check (juce::exactlyEqual (worst, 0.0f), "the open window does not change the sound (difference " + juce::String (worst) + ")");
        std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
        check (p.openEditors == 1, "an open editor is counted");
        ed.reset();
        check (p.openEditors == 0, "a closed editor is not");
    }

    // ---- Multiview: ST Sat's own module, editable; a second instance on the same track joins the row
    {
        juce::AudioProcessor::TrackProperties tp;
        tp.name = juce::String ("Drums");
        p.updateTrackProperties (tp);
        auto second = std::make_unique<StSatProcessor>();
        second->updateTrackProperties (tp);
        st::InstanceRegistry::get().flush();
        std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
        ed->setSize (StSatEditor::designWidth, StSatEditor::designHeight);
        auto* e = dynamic_cast<StSatEditor*> (ed.get());
        e->openMultiView();
        auto* mv = e->getMultiView();
        mv->refresh();
        const int n = st::InstanceRegistry::get().getNumInstances();   // other instances may be alive in this test
        check (mv != nullptr && mv->getNumModules() == n && mv->getNumRows() == n - 1,
               "multiview: both Drums instances share one row (" + juce::String (mv->getNumRows()) + " rows, " + juce::String (mv->getNumModules()) + " modules)");
        auto* strip = dynamic_cast<stsat::SatStrip*> (mv->getModuleComponent (second->getInstanceUid()));
        if (strip != nullptr) mv->openCard (second->getInstanceUid(), false);
        check (strip != nullptr && strip->getNumKnobs() == 6, "ST Sat's card opens with six knobs");
        if (strip != nullptr) st::testing::checkCard (*second, [] (bool ok, const juce::String& what) { check (ok, what); });
        if (strip != nullptr)
        {
            auto* k = strip->getKnob (0);
            const float before = second->bandParam (0, "drive").getValue();
            auto src = juce::Desktop::getInstance().getMainMouseSource();
            const auto c = k->getLocalBounds().getCentre().toFloat();
            auto ev = [&] (juce::Point<float> pos, juce::ModifierKeys m, bool dragged)
            {
                const auto now = juce::Time::getCurrentTime();
                return juce::MouseEvent (src, pos, m, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, k, k, now, c, now, 1, dragged);
            };
            const juce::ModifierKeys lb (juce::ModifierKeys::leftButtonModifier);
            k->mouseDown (ev (c, lb, false));
            for (int i = 1; i <= 10; ++i) k->mouseDrag (ev (c.translated (0.0f, -6.0f * (float) i), lb, true));
            k->mouseUp (ev (c.translated (0.0f, -60.0f), {}, true));
            check (second->bandParam (0, "drive").getValue() > before + 0.1f && std::abs (p.bandParam (0, "drive").getValue() - before) < 0.5f,
                   "editing the module edits that instance");
        }
        juce::Image img (juce::Image::ARGB, mv->getWidth(), mv->getHeight(), true);
        { juce::Graphics g (img); mv->paintEntireComponent (g, true); }
        second.reset();
        check (mv->getNumModules() == n - 1, "removed instance leaves the multiview");
        { juce::Graphics g (img); mv->paintEntireComponent (g, true); }
        ed.reset();
        p.updateTrackProperties ({});
    }

    // ---- What the display keeps and what it draws in pieces looks like drawing it all
    failures += runPictureTests (p);

    // ---- Sessions, presets and automation of released versions
    {
        int checks = 0;
        failures += runStateCompat (checks);
    }

    std::cout << (failures == 0 ? "ALL PASSED" : juce::String (failures) + " FAILURES") << "\n";
    return failures == 0 ? 0 : 1;
}

//==============================================================================
static juce::File snapshotDir;

struct SnapshotApp : juce::JUCEApplicationBase
{
    std::unique_ptr<StSatProcessor> proc;
    std::unique_ptr<Snapshotter> snap;

    const juce::String getApplicationName() override { return "StSatSnapshots"; }
    const juce::String getApplicationVersion() override { return "1"; }
    bool moreThanOneInstanceAllowed() override { return true; }
    void anotherInstanceStarted (const juce::String&) override {}
    void suspended() override {}
    void resumed() override {}
    void systemRequestedQuit() override { quit(); }
    void unhandledException (const std::exception*, const juce::String&, int) override {}
    void shutdown() override { snap.reset(); proc.reset(); }

    void initialise (const juce::String&) override
    {
        proc = std::make_unique<StSatProcessor>();
        auto& p = *proc;
        p.setPlayConfigDetails (2, 2, 48000.0, 512);
        p.prepareToPlay (48000.0, 512);
        snapshotDir.createDirectory();

        auto load = [&p] (const juce::String& name)
        {
            for (int i = 0; i < (int) p.presets.getPresets().size(); ++i)
                if (p.presets.getPresets()[(size_t) i].name == name) p.presets.loadPreset (i);
        };

        snap = std::make_unique<Snapshotter> (p, snapshotDir);
        snap->jobs.push_back ({ [&p] { p.presets.loadPreset (0); }, "01_init" });
        snap->jobs.push_back ({ [&p, load] { load ("Drum Smash"); p.uiState.setProperty ("selectedBand", 1, nullptr); }, "02_drum_smash" });
        snap->jobs.push_back ({ [&p, load]
        {
            load ("Up & Down Multiband");
            p.modMatrix.addRouting (st::mod::SourceId::lfo (0), stsat::ids::band (0, "drive"), 0.3f);
            p.modMatrix.addRouting (st::mod::SourceId::lfo (0), stsat::ids::band (0, "tone_high"), -0.4f);
            p.uiState.setProperty ("selectedBand", 0, nullptr);
            p.uiState.setProperty ("dynExpanded", true, nullptr);
            p.uiState.setProperty ("modulationOpen", true, nullptr);
        }, "03_updown_mod" });
        snap->jobs.push_back ({ [&p] { p.uiState.setProperty ("dynExpanded", false, nullptr); }, "04_small_scale", 0.75f });

        snap->jobs.push_back ({ [&p] { p.presets.loadPreset (0); }, "05_dynamics_popover", 1.0f, [] (juce::Component& ed)
        {
            if (auto* panel = findChild<stsat::FloatingBandPanel> (ed))
                if (panel->onDynamicsDetail) panel->onDynamicsDetail();
        } });

        snap->jobs.push_back ({ [&p]
        {
            p.presets.loadPreset (0);
            auto set = [&p] (const char* id, float v) { auto& prm = p.bandParam (0, id); prm.setValueNotifyingHost (prm.convertTo0to1 (v)); };
            set ("space_mix", 35.0f);
            set ("space_type", 2.0f);
            set ("space_decay", 3.2f);
            set ("space_duck", 60.0f);
            set ("space_comp", 30.0f);
        }, "07_space_popover", 1.0f, [] (juce::Component& ed)
        {
            if (auto* panel = findChild<stsat::FloatingBandPanel> (ed))
                if (panel->onSpaceDetail) panel->onSpaceDetail();
        } });

        snap->jobs.push_back ({ [&p]
        {
            auto& s = p.param (p.modMatrix.getParamId (st::mod::SourceId::lfo (0), st::mod::ids::sync));
            s.setValueNotifyingHost (1.0f);
        }, "06_lfo_popover_synced", 1.0f, [] (juce::Component& ed)
        {
            if (auto* strip = findChild<st::ModulationStrip> (ed))
                strip->showPopover (0);
        } });

        // the modulation section: closed, on its way, with every tile and band
        auto modulated = [&p, load]
        {
            load ("Up & Down Multiband");
            p.modMatrix.addRouting (st::mod::SourceId::lfo (0), stsat::ids::band (0, "drive"), 0.3f);
            p.uiState.setProperty ("selectedBand", 0, nullptr);
            p.uiState.setProperty ("modulationOpen", true, nullptr);
        };
        auto toggle = [] (juce::Component& ed) { auto& e = dynamic_cast<StSatEditor&> (ed); e.setModulationOpen (! e.isModulationOpen()); };
        snap->jobs.push_back ({ modulated, "08_modulation_closing", 1.0f, toggle, 11 });
        snap->jobs.push_back ({ modulated, "09_modulation_closed", 1.0f, toggle });
        snap->jobs.push_back ({ {}, "10_modulation_closed_space", 1.0f, [] (juce::Component& ed)
        {
            if (auto* panel = findChild<stsat::FloatingBandPanel> (ed))
                if (panel->onSpaceDetail) panel->onSpaceDetail();
        } });
        snap->jobs.push_back ({ {}, "11_modulation_closed_small", 0.75f });

        // modulated crossovers: open, folded, small, a source over a split, the range bar pointed at
        auto splits = [&p, modulated]
        {
            modulated();
            p.modMatrix.clearRoutings();
            p.modMatrix.addRouting (st::mod::SourceId::lfo (0), stsat::ids::crossover (0), 0.12f);
            p.modMatrix.addRouting (st::mod::SourceId::envelope (0), stsat::ids::crossover (1), 0.15f);
        };
        snap->jobs.push_back ({ splits, "13_crossover_modulation" });
        snap->jobs.push_back ({ {}, "14_crossover_modulation_folded", 1.0f, toggle });
        snap->jobs.push_back ({ {}, "15_crossover_modulation_small", 0.75f });
        snap->jobs.push_back ({ splits, "16_crossover_drop", 1.0f, [&p] (juce::Component& ed)
        {
            auto& d = *findChild<stsat::MultibandDisplay> (ed);
            p.modMatrix.clearRoutings();
            for (auto* c : d.getChildren())
                if (auto* z = dynamic_cast<st::ModulationZones*> (c)) z->setModulationZoneHint (0, true, p.modMatrix.getSourceColour (0));
            d.itemDragMove ({ st::Knob::makeModulationDragDescription (0, p.modMatrix.getSourceColour (0)), &d, d.getCrossoverGrip (0).toInt() });
        } });
        snap->jobs.push_back ({ splits, "17_crossover_depth", 1.0f, [] (juce::Component& ed)
        {
            auto& d = *findChild<stsat::MultibandDisplay> (ed);
            const auto& m = d.getCrossoverModulation (1);
            d.mouseMove (st::testing::mouseEvent (d, { m.hi - 2.0f, m.y }));
        } });
        snap->jobs.push_back ({ splits, "26_crossover_typed", 1.0f, [] (juce::Component& ed)
        {
            auto& d = *findChild<stsat::MultibandDisplay> (ed);
            st::testing::doubleClick (d, d.getCrossoverGrip (1));
        } });
        // the footer: modulated numbers, a source on its way to them, the longest texts with Delta on
        auto numbers = [&p, modulated]
        {
            modulated();
            p.modMatrix.clearRoutings();
            setParam (p, p.modMatrix.getParamId (st::mod::SourceId::macro (0)), 70.0f);
            p.modMatrix.addRouting (st::mod::SourceId::lfo (0), stsat::ids::inputGain, 0.15f);
            p.modMatrix.addRouting (st::mod::SourceId::macro (0), stsat::ids::mix, -0.4f);
            p.modMatrix.addRouting (st::mod::SourceId::envelope (0), stsat::ids::outputGain, -0.2f);
            p.modMatrix.addRouting (st::mod::SourceId::lfo (0), stsat::ids::outputPan, 0.3f);
            p.modMatrix.addRouting (st::mod::SourceId::lfo (0), stsat::ids::band (0, "drive"), 0.3f);
        };
        snap->jobs.push_back ({ numbers, "18_footer_modulation" });
        snap->jobs.push_back ({ {}, "19_footer_modulation_small", 0.75f });
        snap->jobs.push_back ({ numbers, "22_footer_drop", 1.0f, [&p] (juce::Component& ed)
        {
            p.modMatrix.clearRoutings();
            findChild<st::ModulationStrip> (ed)->onSourceDrag (0);
            auto& footer = *findChild<stsat::FooterBar> (ed);
            for (auto* c : footer.getChildren())
                if (auto* b = dynamic_cast<st::NumberBox*> (c); b != nullptr && b->getParameter().getParameterID() == stsat::ids::outputGain)
                    b->itemDragEnter ({ st::Knob::makeModulationDragDescription (0, p.modMatrix.getSourceColour (0)), &footer, {} });
        } });
        snap->jobs.push_back ({ [&p, numbers]
        {
            numbers();
            p.uiState.setProperty ("modulationOpen", false, nullptr);
            p.uiState.setProperty ("analyzer", 2, nullptr);
            for (auto [id, v] : { std::pair { stsat::ids::quality, 3.0f }, { stsat::ids::slope, 2.0f }, { stsat::ids::delta, 1.0f }, { stsat::ids::inputGain, -24.0f }, { stsat::ids::mix, 100.0f },
                                  { stsat::ids::outputGain, -23.9f }, { stsat::ids::outputPan, -100.0f } }) setParam (p, id, v);
            p.applyQualityChange();
        }, "23_delta_longest_texts" });
        snap->jobs.push_back ({ {}, "24_delta_longest_texts_small", 0.75f });
        // the shell's update popup (it comes by itself when the website has a newer version, but never in tests)
        const auto updatePopup = [] (juce::Component& ed) { dynamic_cast<StSatEditor&> (ed).showUpdateNotice ("9.9.9"); };
        snap->jobs.push_back ({ [&p]
        {
            p.presets.loadPreset (0);
            p.uiState.setProperty ("analyzer", 1, nullptr);
            setParam (p, stsat::ids::delta, 0.0f);
        }, "30_update_popup", 1.0f, updatePopup });
        snap->jobs.push_back ({ {}, "31_update_popup_small", 0.75f, updatePopup });
        snap->jobs.push_back ({ [&p, modulated]
        {
            modulated();
            p.presets.loadPreset (0);
            while (p.getNumBands() < stsat::kMaxBands) p.addBand (60.0f * std::pow (3.0f, (float) p.getNumBands()));
            for (int i = 0; i < p.modMatrix.getNumSources(); ++i) p.modMatrix.setSourceShown (p.modMatrix.getSourceId (i), true);
        }, "12_modulation_all_tiles" });

        // the README's and the website's pictures: a chord on a kick, so what each band adds shows in its colour
        auto hero = [&p, load]
        {
            load ("Drum Smash");
            p.modMatrix.clearRoutings();
            for (int i = 0; i < p.modMatrix.getNumSources(); ++i)
            {
                const auto id = p.modMatrix.getSourceId (i);
                p.modMatrix.setSourceShown (id, id == st::mod::SourceId::lfo (0) || id == st::mod::SourceId::envelope (0) || id == st::mod::SourceId::macro (0));
            }
            auto set = [&p] (int b, const char* id, float v) { setParam (p, stsat::ids::band (b, id), v); };
            set (0, "level", -7.0f);
            set (1, "level", 4.5f);
            set (2, "level", -3.0f);
            set (1, "drive", 18.5f);
            set (1, "drive_spread", 7.0f);
            set (1, "fb", 12.0f);
            set (1, "space_mix", 20.0f);
            set (1, "tone_low", 7.0f);
            set (1, "tone_lmid", -4.5f);
            set (1, "tone_hmid", 1.5f);
            set (1, "tone_high", 9.0f);
            setParam (p, p.modMatrix.getParamId (st::mod::SourceId::lfo (0), st::mod::ids::sync), 0.0f);
            auto& macro = p.param (p.modMatrix.getParamId (st::mod::SourceId::macro (0)));
            macro.setValueNotifyingHost (0.5f);
            p.modMatrix.addRouting (st::mod::SourceId::lfo (0), stsat::ids::band (1, "drive"), 0.2f);
            p.uiState.setProperty ("selectedBand", 1, nullptr);
            p.uiState.setProperty ("modulationOpen", true, nullptr);
        };
        auto chord = [] (juce::AudioBuffer<float>& buf, juce::int64 start)
        {
            static constexpr std::pair<double, double> tones[] { { 62.0, 0.20 }, { 125.0, 0.20 }, { 250.0, 0.16 }, { 335.0, 0.11 }, { 700.0, 0.05 }, { 9000.0, 0.004 } };
            for (int i = 0; i < buf.getNumSamples(); ++i)
            {
                double v = 0.0;
                for (auto& [hz, gain] : tones) v += gain * std::sin (juce::MathConstants<double>::twoPi * hz * (double) (start + i) / 48000.0);
                for (int c = 0; c < buf.getNumChannels(); ++c) buf.setSample (c, i, (float) v);
            }
        };
        snap->jobs.push_back ({ hero, "20_hero", 1.0f, {}, 90, chord });
        snap->jobs.push_back ({ {}, "21_hero_folded", 1.0f, toggle, 90, chord });
        snap->jobs.push_back ({ [&p, hero] { hero(); setParam (p, stsat::ids::delta, 1.0f); }, "25_hero_delta", 1.0f, {}, 90, chord });
        snap->startTimerHz (60);
    }
};

static juce::JUCEApplicationBase* createSnapshotApp() { return new SnapshotApp(); }

int runVideoRender (int argc, char** argv);   // VideoRender.cpp

int main (int argc, char** argv)
{
    juce::StringArray args (argv + 1, argc - 1);
    if (args.contains ("--load"))
    {
        // processor time while it plays, as a DAW's meter shows it (options: st_load.h)
        juce::ScopedJuceInitialiser_GUI gui;
        StSatProcessor p;
        // "bands": three bands at rest, "splits": the same with an LFO on both crossovers, "numbers": with an LFO on In, Mix, Out and Pan
        return st::runLoadTool (p, args, { { "bands", [&p] { p.presets.loadPreset (0); p.modMatrix.clearRoutings(); p.addBand (300.0f); p.addBand (3000.0f); } },
                                           { "splits", [&p] { for (int i = 0; i < 2; ++i) p.modMatrix.addRouting (st::mod::SourceId::lfo (0), stsat::ids::crossover (i), 0.15f); } },
                                           { "numbers", [&p] { p.modMatrix.clearRoutings(); for (auto& id : { stsat::ids::inputGain, stsat::ids::mix, stsat::ids::outputGain, stsat::ids::outputPan }) p.modMatrix.addRouting (st::mod::SourceId::lfo (0), id, 0.1f); } } });
    }
    if (args.contains ("--video"))
        return runVideoRender (argc, argv);
    if (args.contains ("--snapshot"))
    {
        snapshotDir = juce::File (args[args.indexOf ("--snapshot") + 1]);
        juce::JUCEApplicationBase::createInstance = &createSnapshotApp;
        return st::runTestApp (argc, argv);
    }
    if (args.contains ("--pictures"))
    {
        juce::ScopedJuceInitialiser_GUI gui;
        StSatProcessor p;
        p.setPlayConfigDetails (2, 2, 48000.0, 512);
        p.prepareToPlay (48000.0, 512);
        const int f = runPictureTests (p);
        std::cout << (f == 0 ? "ALL PASSED" : juce::String (f) + " FAILURES") << "\n";
        return f == 0 ? 0 : 1;
    }
    if (args.contains ("--state-compat"))
    {
        juce::ScopedJuceInitialiser_GUI gui;
        int checks = 0;
        return runStateCompat (checks) == 0 ? 0 : 1;
    }
    return runTests();
}
