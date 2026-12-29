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

static int runTests()
{
    juce::ScopedJuceInitialiser_GUI gui;

    testGlobalMix();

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
        // the shell's update popup (it comes by itself when the website has a newer version, but never in tests)
        const auto updatePopup = [] (juce::Component& ed) { dynamic_cast<StSatEditor&> (ed).showUpdateNotice ("9.9.9"); };
        snap->jobs.push_back ({ [&p] { p.presets.loadPreset (0); }, "30_update_popup", 1.0f, updatePopup });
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
        // "bands": three bands at rest, "splits": the same with an LFO on both crossovers
        return st::runLoadTool (p, args, { { "bands", [&p] { p.presets.loadPreset (0); p.modMatrix.clearRoutings(); p.addBand (300.0f); p.addBand (3000.0f); } },
                                           { "splits", [&p] { for (int i = 0; i < 2; ++i) p.modMatrix.addRouting (st::mod::SourceId::lfo (0), stsat::ids::crossover (i), 0.15f); } } });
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
