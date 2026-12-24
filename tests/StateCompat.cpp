// Sessions, presets and automation of released versions must come back unchanged: loads what the real 0.1.0 / 0.1.1
// binaries saved (tests/fixtures, see the README there) and compares every parameter, the modulation, the editor's
// state, the latency and the sound.
//   StSatPluginTests --state-compat
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "StateFixtures.h"
#include <st_shell/testing/st_test_app.h>
#if JUCE_MAC
 #include <AudioToolbox/AudioToolbox.h>
 #include <dlfcn.h>
 #pragma clang diagnostic ignored "-Wnullable-to-nonnull-conversion"   // AudioToolbox C API in tests
#endif

int runStateCompat (int& numChecks);

namespace
{
// The references come from the arm64 half of the released binaries. An optimised arm64 Mac build runs the same
// arithmetic, so there everything but the sound is compared exactly. Other CPUs round differently (libm, fused multiply-add, SIMD width).
#if JUCE_MAC && JUCE_ARM && ! JUCE_DEBUG
constexpr bool sameArithmetic = true;
#else
constexpr bool sameArithmetic = false;
#endif

// Normalised values of a session loaded into a new instance. The table has 9 decimals: 6e-10 is its rounding, i.e. the same float.
// Elsewhere log / skew ranges may differ in the last bits: 1e-6 is a few of those, far below any parameter's smallest step.
constexpr double kValueTolerance = sameArithmetic ? 6.0e-10 : 1.0e-6;
// After a second trip (loaded over another session, saved and loaded again, presets): sessions hold plain values, and for
// ranges without steps (LFO rates, envelope times) plain -> normalised -> plain can move the last bit or two (6e-8 each).
// The released versions do exactly the same; testOldBinaries compares that bit for bit.
constexpr double kReloadTolerance = sameArithmetic ? 2.0e-7 : 1.0e-6;
// Plain values after another trip through the normalised float (24 bits), relative to the value (or to the range, around 0).
constexpr double kPlainTolerance = 2.0e-6;
// Sound: the Tube, Tape, Saturation, Amp and transistor / diode styles were rebuilt after 0.2.1 and are meant to sound
// different, so the references can no longer be nulled against. What a released session still keeps is its loudness (over the
// last two blocks, dB; the new tubes have up to 3 dB more headroom when driven without auto gain), and both released versions have to come back as the very same sound (RMS of the difference, dB).
constexpr double kLoudnessToleranceDb = 3.0;
constexpr double kSoundToleranceDb = -70.0;

const char* const versions[] = { "0.1.0", "0.1.1" };
const char* const allStates[] = { "default", "dense", "dense_audible", "mod", "styles0", "styles1", "styles2", "styles3", "styles4",
                                  "preset_a", "preset_b", "preset_saved",
                                  "sweep000", "sweep010", "sweep025", "sweep050", "sweep075", "sweep090", "sweep100" };
const char* const auStates[] = { "default", "dense", "mod", "preset_b" };

int checks = 0, failures = 0, comparisons = 0;
void check (bool ok, const juce::String& what)
{
    ++checks;
    if (! ok) { ++failures; std::cout << "FAIL: " << what << "\n"; }
}

/** Many comparisons of one kind as one check: reports how many failed and the first few. */
struct Tally
{
    juce::String what;
    int count = 0, bad = 0;
    juce::StringArray examples;
    double worst = 0.0;

    explicit Tally (const juce::String& w) : what (w) {}
    ~Tally()
    {
        comparisons += count;
        check (bad == 0 && count > 0, what + ": " + juce::String (bad) + " of " + juce::String (count) + " wrong. " + examples.joinIntoString ("; "));
    }
    void add (bool ok, const juce::String& example)
    {
        ++count;
        if (! ok) { ++bad; if (examples.size() < 6) examples.add (example); }
    }
    void isNear (double got, double expected, double tolerance, const juce::String& name)
    {
        const double d = std::abs (got - expected);
        worst = juce::jmax (worst, d);
        add (d <= tolerance, name + " = " + juce::String (got, 9) + ", was " + juce::String (expected, 9));
    }
};

//==============================================================================
/** A fixture file (embedded, so the tool runs anywhere), unpacked. Empty when missing. */
juce::MemoryBlock fixture (const juce::String& fileName)
{
    juce::MemoryBlock mb;
    for (int i = 0; i < StateFixtures::namedResourceListSize; ++i)
    {
        if (fileName + ".gz" != StateFixtures::originalFilenames[i]) continue;
        int size = 0;
        const char* data = StateFixtures::getNamedResource (StateFixtures::namedResourceList[i], size);
        juce::MemoryInputStream in (data, (size_t) size, false);
        juce::GZIPDecompressorInputStream z (&in, false, juce::GZIPDecompressorInputStream::gzipFormat);
        z.readIntoMemoryBlock (mb);
    }
    check (! mb.isEmpty(), "fixture " + fileName + " is there");
    return mb;
}
juce::MemoryBlock session (const char* version, const juce::String& state) { return fixture (juce::String (version) + "-" + state + ".vst3"); }

juce::StringArray csvRow (const juce::String& line)
{
    juce::StringArray a;
    juce::String cell;
    bool quoted = false;
    for (auto t = line.getCharPointer(); ! t.isEmpty();)
    {
        const auto c = t.getAndAdvance();
        if (c == '"' && quoted && *t == '"') { cell << '"'; ++t; }
        else if (c == '"') quoted = ! quoted;
        else if (c == ',' && ! quoted) { a.add (cell); cell.clear(); }
        else cell << juce::String::charToString (c);
    }
    a.add (cell);
    return a;
}
juce::StringArray csvLines (const juce::String& file)
{
    auto lines = juce::StringArray::fromLines (fixture (file).toString());
    lines.removeEmptyStrings();
    return lines;
}

/** What the released plug-in told its host. */
struct Released
{
    struct Param
    {
        juce::String id, name, label, choices;
        juce::uint32 hostId = 0;
        double def = 0.0;
        int steps = 0;
        bool automatable = true;
        std::map<int, juce::String> text;            // percent of the range -> host text
        std::map<int, double> typed;                 // percent -> value when that text is typed in
        std::map<juce::String, double> values;       // state -> normalised value the old plug-in had after loading it
    };
    struct Preset { juce::String name; std::map<juce::String, double> values; };   // plain values that aren't the default
    struct Render
    {
        juce::String name, state;
        double rate = 0.0;
        int block = 0, channels = 0;
        bool transport = false;
        std::vector<juce::uint32> hashes;            // one per block
    };
    std::vector<Param> params;                       // in host order (without the VST3 wrapper's own bypass)
    std::map<int, Preset> presets;                   // by index, without Init (0)
    std::vector<Render> renders;
    std::map<juce::String, int> latency;
    std::vector<juce::uint32> auList;

    Released()
    {
        const auto lines = csvLines ("released-params.csv");
        const auto head = csvRow (lines[0]);
        for (int l = 1; l < lines.size(); ++l)
        {
            const auto c = csvRow (lines[l]);
            check (c.size() == head.size(), "row " + juce::String (l) + " of the parameter table");
            if (c.size() != head.size()) continue;
            auto at = [&] (const char* column) { return c[head.indexOf (column)]; };
            if (at ("param_id") == "-") continue;
            Param p;
            p.id = at ("param_id");
            p.name = at ("name");
            p.label = at ("label");
            p.choices = at ("choices");
            p.hostId = (juce::uint32) at ("vst3_id").getLargeIntValue();
            p.def = at ("default").getDoubleValue();
            p.steps = at ("steps").getIntValue();
            p.automatable = at ("automatable") == "1";
            for (int i = 0; i < head.size(); ++i)
            {
                if (head[i].startsWith ("text_")) p.text[head[i].substring (5).getIntValue()] = c[i];
                if (head[i].startsWith ("typed_")) p.typed[head[i].substring (6).getIntValue()] = c[i].getDoubleValue();
            }
            for (auto* s : allStates) p.values[s] = at (s).getDoubleValue();
            params.push_back (p);
        }
        for (auto& line : csvLines ("released-host.csv"))
        {
            const auto c = csvRow (line);
            if (c[0].startsWith ("latency_")) latency[c[0].substring (8)] = c[1].getIntValue();
            if (c[0] == "au_parameter_list") for (int i = 1; i < c.size(); ++i) auList.push_back ((juce::uint32) c[i].getLargeIntValue());
            if (c[0] == "render")
            {
                Render r { c[1], c[2], c[3].getDoubleValue(), c[4].getIntValue(), c[5].getIntValue(), c[6] == "1", {} };
                for (int i = 7; i < c.size(); ++i) r.hashes.push_back ((juce::uint32) c[i].getHexValue32());
                renders.push_back (r);
            }
        }
        const auto presetLines = csvLines ("released-presets.csv");
        for (int l = 1; l < presetLines.size(); ++l)
        {
            const auto c = csvRow (presetLines[l]);
            auto& p = presets[c[0].getIntValue()];
            p.name = c[1];
            p.values[c[2]] = c[3].getDoubleValue();
        }
    }
};

juce::RangedAudioParameter* ranged (juce::AudioProcessorParameter* p) { return dynamic_cast<juce::RangedAudioParameter*> (p); }
int stepsOf (const juce::AudioProcessorParameter& p) { return p.isDiscrete() ? p.getNumSteps() : 0; }   // what hosts are told

/** Host-side ID of a parameter, as the JUCE VST3 and AU wrappers make it. */
juce::uint32 hostIdOf (const juce::String& paramId) { return (juce::uint32) paramId.hashCode() & 0x7fffffffu; }

void load (StSatProcessor& p, const juce::MemoryBlock& mb)
{
    p.setStateInformation (mb.getData(), (int) mb.getSize());
}

juce::MemoryBlock save (StSatProcessor& p)
{
    juce::MemoryBlock mb;
    p.getStateInformation (mb);
    return mb;
}

/** What is in a saved state. */
struct Saved
{
    std::map<juce::String, double> plain;                  // parameters
    std::map<juce::String, juce::String> ui;               // editor state
    std::vector<st::mod::Routing> routings;
    juce::String visibleSources, presetName, presetIndex, version;

    explicit Saved (const juce::MemoryBlock& mb)
    {
        const auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
        if (xml == nullptr) return;
        version = xml->getStringAttribute ("version");
        if (auto* s = xml->getChildByName ("STATE"))
        {
            presetName = s->getStringAttribute ("stPresetName");
            presetIndex = s->getStringAttribute ("stPresetIndex");
            for (auto* e : s->getChildWithTagNameIterator ("PARAM")) plain[e->getStringAttribute ("id")] = e->getDoubleAttribute ("value");
            if (auto* m = s->getChildByName ("MODULATION"))
            {
                visibleSources = m->getStringAttribute ("visible");
                for (auto* e : m->getChildWithTagNameIterator ("ROUTING"))
                    if (const auto source = st::mod::SourceId::fromString (e->getStringAttribute ("source")))
                        routings.push_back ({ *source, e->getStringAttribute ("target"), (float) e->getDoubleAttribute ("depth"), e->getBoolAttribute ("enabled", true) });
            }
        }
        if (auto* u = xml->getChildByName ("UI"))
            for (int i = 0; i < u->getNumAttributes(); ++i) ui[u->getAttributeName (i)] = u->getAttributeValue (i);
    }
};

juce::String describe (const st::mod::Routing& r)
{
    return r.source.toString() + " > " + r.targetId + " " + juce::String (r.depth, 6) + (r.enabled ? "" : " (off)");
}

/** Same routings, same order, same depths (exactly). */
void expectRoutings (const std::vector<st::mod::Routing>& got, const std::vector<st::mod::Routing>& expected, const juce::String& what)
{
    Tally t (what + ": modulation");
    t.add (got.size() == expected.size(), juce::String ((int) got.size()) + " routings, were " + juce::String ((int) expected.size()));
    for (size_t i = 0; i < juce::jmin (got.size(), expected.size()); ++i)
        t.add (got[i].source == expected[i].source && got[i].targetId == expected[i].targetId && juce::exactlyEqual (got[i].depth, expected[i].depth)
                   && got[i].enabled == expected[i].enabled, describe (got[i]) + ", was " + describe (expected[i]));
}

/** Everything the old version saved about its window is still there (new versions may add to it). */
void expectUi (const juce::ValueTree& ui, const Saved& old, const juce::String& what)
{
    Tally t (what + ": editor state");
    t.add (true, {});   // "default" has none
    for (auto& [name, value] : old.ui)
    {
        const auto now = ui.getProperty (name).toString();
        // the window snaps to whole points
        const bool same = name == "scale" ? std::abs (now.getDoubleValue() - value.getDoubleValue()) < 1.0e-3 : now == value;
        t.add (ui.hasProperty (name) && same, name + " = " + now + ", was " + value);
    }
}

void expectValues (StSatProcessor& p, const Released& rel, const juce::String& state, const juce::String& what,
                   double tolerance = kReloadTolerance, const juce::StringArray& except = {})
{
    Tally t (what);
    for (auto& r : rel.params)
    {
        if (except.contains (r.id)) continue;
        if (auto* q = p.apvts.getParameter (r.id)) t.isNear (q->getValue(), r.values.at (state), tolerance, r.id);
        else t.add (false, r.id + " is gone");
    }
}

double plainTolerance (double value, const juce::RangedAudioParameter& q)
{
    const auto& range = q.getNormalisableRange();
    const bool aroundZero = range.start <= 0.0f;
    return kPlainTolerance * juce::jmax (std::abs (value), aroundZero ? (double) (range.end - range.start) : 0.0);
}

/** Opens the editor the way a host does (at the session's size), draws it, lets it run, draws it again, closes it. */
void openEditor (StSatProcessor& p)
{
    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    juce::Image img (juce::Image::ARGB, juce::jlimit (1, 4000, ed->getWidth()), juce::jlimit (1, 4000, ed->getHeight()), true);
    for (int i = 0; i < 2; ++i)
    {
        { juce::Graphics g (img); ed->paintEntireComponent (g, true); }
        st::pumpMessages (0.03);
    }
}

void prepare (StSatProcessor& p, double rate = 48000.0, int block = 512, int channels = 2)
{
    p.setPlayConfigDetails (channels, channels, rate, block);
    p.prepareToPlay (rate, block);
}

//==============================================================================
/** What hosts key automation on: IDs, order, names, steps, defaults, texts. New parameters may only follow the old ones. */
void testParameters (const Released& rel)
{
    std::cout << "  parameters\n";
    check (rel.params.size() == 259 && rel.auList.size() == 259, "the released table has all 259 parameters");
    check (JucePlugin_ManufacturerCode == 0x53744175 && JucePlugin_PluginCode == 0x53747374 && JucePlugin_IsSynth == 0,
           "plug-in identity ('Stst' 'StAu', an effect): hosts find the plug-in of an old session by it");
    check (juce::String (JucePlugin_Name) == "ST Sat", "plug-in name (also the preset folder)");

    StSatProcessor p;
    const auto& params = p.getParameters();
    Tally order ("same parameters at the same index"), names ("parameter names"), steps ("number of steps"), defaults ("defaults"),
          text ("text at fixed points of the range"), typed ("text typed in"), choices ("choices"), hostIds ("host IDs (VST3 / AU automation)"),
          labels ("units"), automatable ("automatable");
    for (size_t i = 0; i < rel.params.size(); ++i)
    {
        const auto& r = rel.params[i];
        auto* q = (int) i < params.size() ? ranged (params[(int) i]) : nullptr;
        order.add (q != nullptr && q->paramID == r.id, r.id + " -> " + (q != nullptr ? q->paramID : juce::String ("nothing")));
        q = p.apvts.getParameter (r.id);   // the rest by ID, so that one moved parameter isn't 200 errors
        hostIds.add (q != nullptr && hostIdOf (q->paramID) == r.hostId, r.id);
        if (q == nullptr) continue;
        names.add (q->getName (200) == r.name, r.id + " \"" + q->getName (200) + "\", was \"" + r.name + "\"");
        labels.add (q->getLabel() == r.label, r.id);
        automatable.add (q->isAutomatable() == r.automatable, r.id);
        steps.add (stepsOf (*q) == r.steps, r.id + " has " + juce::String (stepsOf (*q)) + ", had " + juce::String (r.steps));
        defaults.isNear (q->getDefaultValue(), r.def, kValueTolerance, r.id);
        for (auto& [percent, t] : r.text)
        {
            text.add (q->getText ((float) percent * 0.01f, 200) == t, r.id + " at " + juce::String (percent) + "%: " + q->getText ((float) percent * 0.01f, 200) + ", was " + t);
            // the one difference that is meant: the released plug-in ignored the side of the drive spread ("12.0 dB L" went right)
            const bool left = r.id.endsWith ("drive_spread") && t.endsWith (" L");
            typed.isNear (q->getValueForText (t), left ? (double) q->convertTo0to1 (-t.getFloatValue()) : r.typed.at (percent), kValueTolerance, r.id + " \"" + t + "\"");
        }
        if (r.steps > 0)
        {
            juce::StringArray c;
            for (int k = 0; k < stepsOf (*q); ++k) c.add (q->getText ((float) k / (float) juce::jmax (1, stepsOf (*q) - 1), 200));
            choices.add (c.joinIntoString ("|") == r.choices, r.id + ": " + c.joinIntoString ("|"));
        }
    }

    // Logic's parameter list is sorted by version hint, then ID: new parameters need a higher hint to stay behind the old ones
    struct Entry { juce::uint32 id; int hint; };
    std::vector<Entry> au;
    for (auto* q : params) au.push_back ({ hostIdOf (ranged (q)->paramID), q->getVersionHint() });
    std::sort (au.begin(), au.end(), [] (auto a, auto b) { return a.hint != b.hint ? a.hint < b.hint : a.id < b.id; });
    Tally list ("the AU's parameter list starts with the released one");
    for (size_t i = 0; i < rel.auList.size(); ++i)
        list.add (i < au.size() && au[i].id == rel.auList[i], "position " + juce::String ((int) i));
}

/** Normalised -> plain over the whole range: the sweep states hold the plain value of every parameter at each point. */
void testRanges (const Released& rel)
{
    std::cout << "  ranges\n";
    StSatProcessor p;
    for (auto* v : versions)
    {
        Tally t (juce::String ("plain values across the range as in ") + v);
        for (int percent : { 0, 10, 25, 50, 75, 90, 100 })
        {
            const auto old = Saved (session (v, "sweep" + juce::String (percent).paddedLeft ('0', 3))).plain;
            for (auto& r : rel.params)
            {
                auto* q = p.apvts.getParameter (r.id);
                const auto it = old.find (r.id);
                if (q == nullptr || it == old.end()) { t.add (false, r.id + " missing"); continue; }
                t.isNear (q->convertFrom0to1 ((float) percent * 0.01f), it->second, plainTolerance (it->second, *q), r.id + " at " + juce::String (percent) + "%");
            }
        }
        std::cout << "    " << v << ": " << t.count << " points, largest difference " << t.worst << "\n";
    }
}

/** Every saved state, the way hosts restore it: into a running instance or before playback is set up; then the editor opens. */
void testStates (const Released& rel)
{
    std::cout << "  states\n";
    double worstPlain = 0.0;
    auto expectPlain = [&worstPlain] (StSatProcessor& p, const Saved& old, const juce::String& what)
    {
        Tally t (what);
        for (auto& [id, plain] : old.plain)
            if (auto* q = p.apvts.getParameter (id)) t.isNear (q->convertFrom0to1 (q->getValue()), plain, plainTolerance (plain, *q), id);
        worstPlain = juce::jmax (worstPlain, t.worst);
    };

    for (auto* v : versions)
        for (auto* s : allStates)
        {
            const auto name = juce::String (v) + " " + s;
            const auto blob = session (v, s);
            const Saved old (blob);
            check (old.version == v && old.plain.size() == rel.params.size(), name + " is a session of that version");

            StSatProcessor p;
            prepare (p);
            load (p, blob);
            expectValues (p, rel, s, name + " loads with the old values", kValueTolerance);
            expectRoutings (p.modMatrix.getRoutings(), old.routings, name);
            expectUi (p.uiState, old, name);
            st::pumpMessages (0.02);   // stateRestored, the oversampling and latency change
            check (p.getLatencySamples() == rel.latency.at (s), name + " latency " + juce::String (p.getLatencySamples()) + ", was " + juce::String (rel.latency.at (s)));
            expectPlain (p, old, name + " plain values");

            // opening the editor must not touch any of it
            openEditor (p);
            expectValues (p, rel, s, name + " unchanged after the editor was open", kValueTolerance);
            expectRoutings (p.modMatrix.getRoutings(), old.routings, name + " after the editor was open");
            expectUi (p.uiState, old, name + " after the editor was open");

            // save -> load -> save
            const auto again = save (p);
            const Saved a (again);
            StSatProcessor q;
            load (q, again);   // before prepareToPlay this time
            prepare (q);
            st::pumpMessages (0.01);
            expectValues (q, rel, s, name + " after another save and load");
            expectRoutings (q.modMatrix.getRoutings(), old.routings, name + " after another save and load");
            expectUi (q.uiState, old, name + " after another save and load");
            expectPlain (q, old, name + " plain values after another save and load");
            check (q.getLatencySamples() == rel.latency.at (s), name + " latency when loaded before playback");
            check (a.plain.size() >= rel.params.size(), name + " saves every parameter");
            check (a.visibleSources == old.visibleSources, name + " keeps the modulation tiles shown: " + a.visibleSources + ", was " + old.visibleSources);
            check (a.presetName == old.presetName && a.presetIndex == old.presetIndex, name + " keeps its preset");
        }
    std::cout << "    largest plain difference to the session files " << worstPlain << "\n";

    for (auto* v : versions)
        for (auto* s : auStates)
        {
            const auto blob = fixture (juce::String (v) + "-" + s + ".au");
            StSatProcessor p;
            load (p, blob);
            expectValues (p, rel, s, juce::String (v) + " " + s + " (AU) loads with the old values");
            expectRoutings (p.modMatrix.getRoutings(), Saved (session (v, s)).routings, juce::String (v) + " " + s + " (AU)");
            expectUi (p.uiState, Saved (session (v, s)), juce::String (v) + " " + s + " (AU)");
        }

    // one instance, one session after another: nothing of the previous one stays
    {
        StSatProcessor p;
        prepare (p);
        for (auto* s : { "dense", "default", "sweep100", "mod", "dense_audible", "default" })
        {
            const auto blob = session ("0.1.1", s);
            load (p, blob);
            st::pumpMessages (0.02);
            expectValues (p, rel, s, juce::String (s) + " loaded over another session");
            expectRoutings (p.modMatrix.getRoutings(), Saved (blob).routings, juce::String (s) + " loaded over another session");
        }
    }

    // the fixture that stands for modulation has what it should
    {
        const Saved mod (session ("0.1.1", "mod"));
        for (auto* suffix : { "level", "pan", "drive_spread", "drive", "tone_low", "tone_lmid", "tone_hmid", "tone_high" })
            check (std::any_of (mod.routings.begin(), mod.routings.end(), [suffix] (auto& r) { return r.targetId.endsWith (juce::String ("_") + suffix); }),
                   juce::String ("the modulation fixture routes something to ") + suffix);
        check (mod.routings.size() == 21 && mod.ui.at ("selectedBand") == "2" && mod.ui.at ("analyzer") == "2", "the modulation fixture has 21 routings and editor state");
    }
}

/** The preset of a session, user presets saved by the old versions, factory presets. */
void testPresets (const Released& rel)
{
    std::cout << "  presets\n";
    for (auto* v : versions)
    {
        StSatProcessor p;
        load (p, session (v, "preset_b"));
        st::pumpMessages (0.02);
        check (p.presets.getCurrentName() == "Drum Smash", juce::String (v) + " session keeps its preset name");
        const int i = p.presets.getCurrentIndex();
        check (juce::isPositiveAndBelow (i, (int) p.presets.getPresets().size()) && p.presets.getPresets()[(size_t) i].name == "Drum Smash",
               juce::String (v) + " session finds its factory preset again");

        for (auto [file, state, name] : { std::array { "user", "preset_saved", "Drum Smash" }, std::array { "user_mod", "mod", "My Mod" } })
        {
            const auto what = juce::String (v) + " user preset \"" + name + "\"";
            juce::TemporaryFile temp (".stpreset");
            const auto preset = fixture (juce::String (v) + "-" + file + ".stpreset");
            temp.getFile().replaceWithData (preset.getData(), preset.getSize());
            StSatProcessor q;
            const char* before = juce::String (state) == "mod" ? "dense" : "mod";   // what was there before must not shine through
            load (q, session (v, before));
            st::pumpMessages (0.01);
            check (q.presets.loadPresetFile (temp.getFile()), what + " loads");
            expectValues (q, rel, state, what + " has the old values");
            expectRoutings (q.modMatrix.getRoutings(), Saved (session (v, state)).routings, what);
            expectUi (q.uiState, Saved (session (v, before)), what + " leaves the window alone");
            check (q.presets.getCurrentName() == name, what + " name");
        }
        st::pumpMessages (0.01);
    }

    // factory presets: same place, same name, same values, no modulation left over
    check (rel.presets.size() == 17, "the released table has 17 factory presets");
    StSatProcessor p, defaults;
    for (auto& [index, preset] : rel.presets)
    {
        load (p, session ("0.1.1", "mod"));
        st::pumpMessages (0.005);
        const auto& list = p.presets.getPresets();
        const bool there = index < (int) list.size() && list[(size_t) index].isFactory && list[(size_t) index].name == preset.name;
        check (there, "factory preset " + juce::String (index) + " is " + preset.name);
        if (! there || ! p.presets.loadPreset (index)) continue;
        Tally t ("factory preset " + preset.name);
        for (auto& r : rel.params)
        {
            auto* q = p.apvts.getParameter (r.id);
            const auto it = preset.values.find (r.id);
            if (q == nullptr) t.add (false, r.id + " is gone");
            else if (it == preset.values.end()) t.isNear (q->getValue(), r.def, kReloadTolerance, r.id);
            else t.isNear (q->convertFrom0to1 (q->getValue()), it->second, plainTolerance (it->second, *q), r.id);
        }
        expectRoutings (p.modMatrix.getRoutings(), {}, "factory preset " + preset.name);
    }
}

/** 0.1.0 kept user presets in ".../ST Audio/ST Sat": they must turn up in the list. Writes to the home folder, so it only
    runs in a spare one: CFFIXED_USER_HOME=<empty folder>. */
void testPresetFolder (const Released& rel)
{
   #if JUCE_MAC
    const auto presetRoot = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("Audio/Presets");
    if (juce::SystemStats::getEnvironmentVariable ("CFFIXED_USER_HOME", {}).isEmpty() || presetRoot.exists())
    {
        std::cout << "  preset folder of 0.1.0: skipped (set CFFIXED_USER_HOME to an empty folder)\n";
        return;
    }
    std::cout << "  preset folder of 0.1.0\n";
    const auto preset = fixture ("0.1.0-user_mod.stpreset");
    const auto oldFolder = presetRoot.getChildFile ("ST Audio/ST Sat");
    oldFolder.createDirectory();
    oldFolder.getChildFile ("My Mod.stpreset").replaceWithData (preset.getData(), preset.getSize());

    StSatProcessor p;
    load (p, session ("0.1.0", "mod"));   // refers to that preset
    st::pumpMessages (0.02);
    const int i = p.presets.getCurrentIndex();
    const bool found = juce::isPositiveAndBelow (i, (int) p.presets.getPresets().size()) && p.presets.getPresets()[(size_t) i].name == "My Mod";
    check (found, "a session of 0.1.0 finds its user preset from 0.1.0's folder");
    load (p, session ("0.1.0", "dense"));
    check (found && p.presets.loadPreset (i), "it loads from the list");
    expectValues (p, rel, "mod", "user preset from 0.1.0's folder");
   #else
    juce::ignoreUnused (rel);
   #endif
}

/** Missing, unknown and broken parts of a state. */
void testOddStates (const Released& rel)
{
    std::cout << "  incomplete and odd states\n";
    const auto source = session ("0.1.1", "mod");
    const Saved old (source);
    auto edited = [&source] (const std::function<void (juce::XmlElement&)>& edit)
    {
        auto xml = juce::AudioProcessor::getXmlFromBinary (source.getData(), (int) source.getSize());
        if (xml != nullptr) edit (*xml);
        juce::MemoryBlock mb;
        if (xml != nullptr) juce::AudioProcessor::copyXmlToBinary (*xml, mb);
        return mb;
    };
    auto expectIntact = [&] (const juce::String& what, const std::function<void (juce::XmlElement&)>& edit)
    {
        StSatProcessor p;
        load (p, edited (edit));
        st::pumpMessages (0.01);
        openEditor (p);
        expectValues (p, rel, "mod", what, kValueTolerance);
        expectRoutings (p.modMatrix.getRoutings(), old.routings, what);
    };

    expectIntact ("no UI state", [] (juce::XmlElement& x) { x.deleteAllChildElementsWithTagName ("UI"); });
    expectIntact ("empty UI state", [] (juce::XmlElement& x) { x.getChildByName ("UI")->removeAllAttributes(); });
    expectIntact ("no version", [] (juce::XmlElement& x) { x.removeAttribute ("version"); });
    expectIntact ("unknown UI properties, children and parameters", [] (juce::XmlElement& x)
    {
        auto* ui = x.getChildByName ("UI");
        ui->setAttribute ("fromTheFuture", "yes");
        ui->createNewChildElement ("Panel")->setAttribute ("open", 1);
        auto* p = x.getChildByName ("STATE")->createNewChildElement ("PARAM");
        p->setAttribute ("id", "b1_unknown");
        p->setAttribute ("value", 0.5);
        x.getChildByName ("STATE")->createNewChildElement ("SOMETHING");
        x.createNewChildElement ("ELSE");
    });
    // every UI property a released version can have saved, with normal, extreme and nonsense values
    for (auto* value : { "0", "1", "-1", "2", "99", "-99", "0.5", "", "text", "0,1,2", "nan" })
        expectIntact (juce::String ("UI properties all \"") + value + "\"", [&] (juce::XmlElement& x)
        {
            for (auto* k : { "scale", "selectedBand", "analyzer" }) x.getChildByName ("UI")->setAttribute (k, value);
        });

    // no modulation at all, and entries that mean nothing
    {
        StSatProcessor p;
        load (p, edited ([] (juce::XmlElement& x) { x.getChildByName ("STATE")->deleteAllChildElementsWithTagName ("MODULATION"); }));
        st::pumpMessages (0.01);
        openEditor (p);
        expectValues (p, rel, "mod", "no modulation in the state", kValueTolerance);
        expectRoutings (p.modMatrix.getRoutings(), {}, "no modulation in the state");
    }
    expectIntact ("routings from an unknown source, without a target, twice the same", [] (juce::XmlElement& x)
    {
        auto* m = x.getChildByName ("STATE")->getChildByName ("MODULATION");
        auto add = [m] (const char* s, const char* t) { auto* e = m->createNewChildElement ("ROUTING"); e->setAttribute ("source", s); e->setAttribute ("target", t); e->setAttribute ("depth", 0.7); };
        add ("wheel1", "b1_level");
        add ("lfo1", "");
        add ("lfo1", "b1_level");
        m->createNewChildElement ("NONSENSE");
    });

    // a parameter the state doesn't have (as old sessions lack the ones added later) is at its default
    {
        const juce::StringArray missing { stsat::ids::outputGain, stsat::ids::quality, stsat::ids::band (0, "level"), stsat::ids::band (2, "tone_high"), stsat::ids::band (1, "pan") };
        StSatProcessor p;
        load (p, edited ([&] (juce::XmlElement& x)
        {
            auto* s = x.getChildByName ("STATE");
            for (auto& id : missing) s->removeChildElement (s->getChildByAttribute ("id", id), true);
        }));
        expectValues (p, rel, "mod", "state with missing parameters: the others", kValueTolerance, missing);
        Tally t ("missing parameters are at their default in a new instance");
        for (auto& id : missing) t.isNear (p.param (id).getValue(), p.param (id).getDefaultValue(), kValueTolerance, id);
    }

    // parameters added since the release start at their default with an old session
    {
        StSatProcessor p;
        load (p, source);
        for (int i = (int) rel.params.size(); i < p.getParameters().size(); ++i)
        {
            auto* q = p.getParameters()[i];
            check (std::abs (q->getValue() - q->getDefaultValue()) < 1.0e-6f, "new parameter " + q->getName (100) + " is at its default after an old session");
        }
    }

    // garbage changes nothing
    {
        StSatProcessor p;
        load (p, source);
        juce::MemoryBlock half (source.getData(), source.getSize() / 2), zeros (256, true);
        load (p, half);
        load (p, zeros);
        load (p, {});
        expectValues (p, rel, "mod", "a broken state leaves the instance as it was", kValueTolerance);
        expectRoutings (p.modMatrix.getRoutings(), old.routings, "a broken state leaves the instance as it was");
    }
    st::pumpMessages (0.02);
}

//==============================================================================
// Sound. The same steps as fixtures/capture/capture.mm: change both or neither.
constexpr int kRenderBlocks = 128, kKeptBlocks = 2;

/** A host that plays: 97.5 bpm, 3/4, from quarter note 5.25 on. */
struct Transport : juce::AudioPlayHead
{
    juce::int64 samples = 0;
    double rate = 48000.0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo i;
        i.setIsPlaying (true);
        i.setBpm (97.5);
        i.setTimeSignature (TimeSignature { 3, 4 });
        i.setTimeInSamples (samples);
        i.setPpqPosition (5.25 + (double) samples / rate * 97.5 / 60.0);
        return i;
    }
};

struct Rendered
{
    std::vector<juce::uint32> hashes;   // one per block: FNV-1a of the raw floats, left then right
    std::vector<float> tail;            // the last kKeptBlocks blocks, left then right
};

/** Loads a session into a running, new instance (the random LFOs go on from where they are), starts playback again and
    plays 128 blocks of noise in bursts. */
Rendered render (const Released::Render& spec, const juce::MemoryBlock& state, bool editorOpen)
{
    StSatProcessor p;
    juce::AudioBuffer<float> buf (spec.channels, spec.block);
    juce::MidiBuffer midi;
    auto silence = [&] (int blocks) { for (int i = 0; i < blocks; ++i) { buf.clear(); p.processBlock (buf, midi); } };
    prepare (p, spec.rate, spec.block, spec.channels);
    silence (2);
    load (p, state);
    silence (2);
    st::pumpMessages (0.06);
    silence (6);
    std::unique_ptr<juce::AudioProcessorEditor> ed (editorOpen ? p.createEditor() : nullptr);
    p.releaseResources();
    p.prepareToPlay (spec.rate, spec.block);
    Transport transport;
    transport.rate = spec.rate;
    if (spec.transport) p.setPlayHead (&transport);

    juce::Random r (7);
    Rendered out;
    for (int b = 0; b < kRenderBlocks; ++b)
    {
        const float gain = ((b / 8) & 1) != 0 ? 0.0625f : 0.5f;
        for (int i = 0; i < spec.block; ++i)
            for (int c = 0; c < spec.channels; ++c) buf.setSample (c, i, gain * (r.nextFloat() - 0.5f));
        p.processBlock (buf, midi);
        transport.samples += spec.block;
        if (editorOpen && b % 16 == 0) st::pumpMessages (0.005);

        juce::uint32 h = 2166136261u;
        for (int c = 0; c < spec.channels; ++c)
        {
            const auto* bytes = reinterpret_cast<const juce::uint8*> (buf.getReadPointer (c));
            for (size_t i = 0; i < (size_t) spec.block * sizeof (float); ++i) h = (h ^ bytes[i]) * 16777619u;
            if (b >= kRenderBlocks - kKeptBlocks) out.tail.insert (out.tail.end(), buf.getReadPointer (c), buf.getReadPointer (c) + spec.block);
        }
        out.hashes.push_back (h);
    }
    p.setPlayHead (nullptr);
    return out;
}

/** The same samples come out as from the released binary: every block on the same CPU type, else the end of it closely. */
void testSound (const Released& rel)
{
    std::cout << "  sound (loudness of the released renders)\n";
    check (rel.renders.size() == 12, "all reference renders are there");
    auto power = [] (const float* x, size_t n) { double sum = 0.0; for (size_t i = 0; i < n; ++i) sum += (double) x[i] * x[i]; return sum; };
    auto db = [] (double ratio) { return 10.0 * std::log10 (juce::jmax (1.0e-20, ratio)); };
    for (auto& spec : rel.renders)
    {
        const auto ref = fixture ("released-" + spec.name + ".f32");
        const auto* old = static_cast<const float*> (ref.getData());
        std::vector<float> before;
        for (auto* v : versions)
        {
            const bool editorOpen = juce::String (v) == "0.1.1";   // an open window must not change the sound either
            const auto what = spec.name + " from " + v + (editorOpen ? " (editor open)" : "");
            const auto now = render (spec, session (v, spec.state), editorOpen);
            const bool sameLength = now.tail.size() * sizeof (float) == ref.getSize() && now.hashes.size() == spec.hashes.size();
            check (sameLength, what + ": length of the reference");
            if (! sameLength) continue;

            const size_t n = now.tail.size();
            const double level = db (power (now.tail.data(), n) / juce::jmax (1.0e-20, power (old, n)));   // NaN fails the check
            std::cout << "    " << what << ": " << juce::String (level, 2) << " dB\n";
            check (std::abs (level) < kLoudnessToleranceDb, what + " is as loud as before: " + juce::String (level, 2) + " dB");

            if (before.empty()) { before = now.tail; continue; }
            std::vector<float> diff (n);
            for (size_t i = 0; i < n; ++i) diff[i] = now.tail[i] - before[i];
            const double apart = db (power (diff.data(), n) / juce::jmax (1.0e-20, power (before.data(), n)));
            check (apart < kSoundToleranceDb, spec.name + " sounds the same from both versions: " + juce::String (apart, 1) + " dB");
        }
    }
}

//==============================================================================
#if JUCE_MAC
/** A released AU, loaded from its bundle (not the installed one). */
struct OldAu
{
    AudioUnit unit = nullptr;

    explicit OldAu (const juce::File& component)
    {
        auto* lib = dlopen (component.getChildFile ("Contents/MacOS/ST Sat").getFullPathName().toRawUTF8(), RTLD_NOW | RTLD_LOCAL);
        if (lib == nullptr) return;
        const auto factory = (AudioComponentFactoryFunction) dlsym (lib, "ST_SatAUFactory");
        if (factory == nullptr) return;
        const AudioComponentDescription d { kAudioUnitType_Effect, 'Stst', 'StAu', 0, 0 };
        static UInt32 version = 1;   // one registration (in this process only) per name and version
        CFStringRef name = ("Released: ST Sat " + juce::String (version)).toCFString();
        const auto c = AudioComponentRegister (&d, name, version++, factory);
        CFRelease (name);
        if (c != nullptr && AudioComponentInstanceNew (c, &unit) == noErr) AudioUnitInitialize (unit);
    }
    ~OldAu() { if (unit != nullptr) { AudioUnitUninitialize (unit); AudioComponentInstanceDispose (unit); } }

    /** The state it would give Logic to save. */
    juce::MemoryBlock save() const
    {
        juce::MemoryBlock mb;
        CFPropertyListRef info = nullptr;
        UInt32 size = sizeof (info);
        if (AudioUnitGetProperty (unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &info, &size) != noErr) return mb;
        if (const auto own = (CFDataRef) CFDictionaryGetValue ((CFDictionaryRef) info, CFSTR ("jucePluginState")))
            mb.append (CFDataGetBytePtr (own), (size_t) CFDataGetLength (own));
        CFRelease (info);
        return mb;
    }
    bool load (const juce::MemoryBlock& mb) const
    {
        CFPropertyListRef info = nullptr;
        UInt32 size = sizeof (info);
        if (AudioUnitGetProperty (unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &info, &size) != noErr) return false;
        CFMutableDictionaryRef d = CFDictionaryCreateMutableCopy (nullptr, 0, (CFDictionaryRef) info);
        CFDataRef data = CFDataCreate (nullptr, static_cast<const UInt8*> (mb.getData()), (CFIndex) mb.getSize());
        CFDictionarySetValue (d, CFSTR ("jucePluginState"), data);
        CFPropertyListRef edited = d;
        const auto result = AudioUnitSetProperty (unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &edited, sizeof (edited));
        CFRelease (data);
        CFRelease (d);
        CFRelease (info);
        return result == noErr;
    }
    double get (const Released::Param& r) const   // normalised; a choice comes back as step / steps, which rounds to within 1e-7
    {
        AudioUnitParameterValue v = -1.0f;
        AudioUnitGetParameter (unit, r.hostId, kAudioUnitScope_Global, 0, &v);
        return r.steps > 1 ? v / (float) (r.steps - 1) : v;
    }
    int latency() const   // samples at 44.1 kHz, the AU's rate when nobody sets one
    {
        Float64 seconds = -1.0, rate = 0.0;
        UInt32 size = sizeof (seconds);
        AudioUnitGetProperty (unit, kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0, &seconds, &size);
        size = sizeof (rate);
        AudioUnitGetProperty (unit, kAudioUnitProperty_SampleRate, kAudioUnitScope_Output, 0, &rate, &size);
        return juce::roundToInt (seconds * rate);
    }
};

/** Going back: a session saved by this build opens in the released versions as it was. Needs dist/. */
void testOldBinaries (const Released& rel)
{
    for (auto* v : versions)
    {
        juce::File au;
        for (auto dir = juce::File (__FILE__).getParentDirectory(); dir != dir.getParentDirectory() && ! au.exists(); dir = dir.getParentDirectory())
            if (const auto f = dir.getChildFile ("dist/ST Sat " + juce::String (v) + "/ST Sat.component"); f.isDirectory()) au = f;
        if (! au.exists()) { std::cout << "  new sessions in " << v << ": skipped (no dist/ST Sat " << v << ")\n"; continue; }

        std::cout << "  new sessions in " << v << " (" << au.getFullPathName() << ")\n";
        OldAu old (au);
        check (old.unit != nullptr, juce::String (v) + " AU loads");
        if (old.unit == nullptr) continue;
        check (Saved (old.save()).version == v, juce::String (v) + " AU is that version");

        // the same sessions one after another into one old and one new instance: the same file comes out, to the last digit
        {
            StSatProcessor p;
            Tally t (juce::String (v) + " and this build save the same numbers");
            auto both = [&] (const juce::String& step, const juce::MemoryBlock& toOld, const juce::MemoryBlock& toNew)
            {
                check (old.load (toOld), juce::String (v) + " loads " + step);
                load (p, toNew);
                st::pumpMessages (0.02);
                const auto a = old.save(), b = save (p);
                const Saved was (a), now (b);
                for (auto& [id, value] : was.plain)
                {
                    auto* q = p.apvts.getParameter (id);
                    const auto it = now.plain.find (id);
                    if (q == nullptr || it == now.plain.end()) t.add (false, step + " " + id + " is gone");
                    else t.isNear (it->second, value, sameArithmetic ? 0.0 : plainTolerance (value, *q), step + " " + id);
                }
                return std::pair { a, b };
            };
            for (auto* s : allStates)
            {
                const auto blob = session (v, s);
                const auto [a, b] = both (s, blob, blob);
                both ("default", session (v, "default"), session (v, "default"));
                both (juce::String (s) + " saved again", a, b);
            }
        }

        for (auto* s : allStates)
        {
            const auto what = juce::String (v) + " with the new " + s + " session";
            StSatProcessor p;
            load (p, session ("0.1.1", s));
            st::pumpMessages (0.01);
            openEditor (p);   // adds this build's own editor state
            const auto blob = save (p);
            const Saved now (blob);
            check (old.load (blob), what + " takes it");
            st::pumpMessages (0.03);
            {
                Tally t (what + " has the same values");
                for (auto& r : rel.params)
                    if (auto* q = p.apvts.getParameter (r.id)) t.isNear (old.get (r), q->getValue(), kReloadTolerance, r.id);
            }
            const Saved back (old.save());
            expectRoutings (back.routings, now.routings, what);
            check (back.visibleSources == now.visibleSources && back.presetName == now.presetName, what + " shows the same modulation tiles and preset name");
            {
                Tally t (what + " has the same editor state");
                for (auto& [name, value] : now.ui) t.add (back.ui.count (name) > 0 && back.ui.at (name) == value, name);
            }
            check (old.latency() == rel.latency.at (s), what + " latency " + juce::String (old.latency()) + ", was " + juce::String (rel.latency.at (s)));
        }
    }
}
#endif
} // namespace

/** Returns the number of failures; adds the number of checks to `numChecks`. Needs a ScopedJuceInitialiser_GUI. */
int runStateCompat (int& numChecks)
{
    std::cout << std::unitbuf << "State compatibility with released versions\n";   // shown up to the end even if something crashes
    checks = failures = comparisons = 0;
    const Released released;
    testParameters (released);
    testRanges (released);
    testStates (released);
    testPresets (released);
    testPresetFolder (released);
    testOddStates (released);
    testSound (released);
   #if JUCE_MAC
    testOldBinaries (released);
   #endif
    std::cout << "  " << checks << " checks (" << comparisons << " single comparisons), " << failures << " failures\n";
    numChecks += checks;
    return failures;
}
