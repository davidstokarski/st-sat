// Captures saved states, parameter tables and reference audio from a released ST Sat binary (hosted VST3 + AU).
//   CFFIXED_USER_HOME=<empty folder> capture <vst3> <au> <version> <outdir>
// The bundles are loaded where they are: nothing is installed or registered with the system (the AU's factory function
// is registered inside this process only).
// Presets, A / B and "Save" are clicks in the 0.1.x editor: a later editor needs other coordinates (look at <version>-editor.png).
#import <AppKit/AppKit.h>
#include <AudioToolbox/AudioToolbox.h>
#include <dlfcn.h>
#include <objc/runtime.h>
#define JUCE_DONT_DECLARE_PROJECTINFO 1
#include <JuceHeader.h>
#pragma clang diagnostic ignored "-Wnullable-to-nonnull-conversion"
using namespace juce;

static void pump (int ms) { MessageManager::getInstance()->runDispatchLoopUntil (ms); }
static void die (const String& s) { std::cout << "ERROR " << s << std::endl; _exit (1); }

//==============================================================================
// Reference audio. StateCompat.cpp repeats exactly these steps: change both or neither.
struct RenderSpec { const char* name; const char* state; double rate; int block; int channels; bool transport; };
static const RenderSpec renderSpecs[] =
{
    { "default",        "default",       48000.0, 512, 2, false },
    { "dense_audible",  "dense_audible", 48000.0, 512, 2, false },
    { "dense_44k_333",  "dense_audible", 44100.0, 333, 2, false },
    { "mod",            "mod",           48000.0, 512, 2, false },
    { "mod_transport",  "mod",           96000.0, 256, 2, true },
    { "mod_mono",       "mod",           48000.0, 512, 1, false },
    { "preset_b",       "preset_b",      48000.0, 512, 2, false },
    { "styles0",        "styles0",       48000.0, 512, 2, false },
    { "styles1",        "styles1",       48000.0, 512, 2, false },
    { "styles2",        "styles2",       48000.0, 512, 2, false },
    { "styles3",        "styles3",       48000.0, 512, 2, false },
    { "styles4",        "styles4",       48000.0, 512, 2, false },
};
static constexpr int kRenderBlocks = 128, kKeptBlocks = 2;

/** A host that plays: 97.5 bpm, 3/4, from quarter note 5.25 on. */
struct Transport : AudioPlayHead
{
    int64 samples = 0; double rate = 48000.0;
    Optional<PositionInfo> getPosition() const override
    {
        PositionInfo i;
        i.setIsPlaying (true); i.setBpm (97.5); i.setTimeSignature (TimeSignature { 3, 4 });
        i.setTimeInSamples (samples); i.setPpqPosition (5.25 + (double) samples / rate * 97.5 / 60.0);
        return i;
    }
};

/** Noise in bursts, 8 blocks loud, 8 quiet: dynamics, envelopes and ducking have something to do. */
static void fillTestSignal (juce::AudioBuffer<float>& buf, Random& r, int blockIndex)
{
    const float gain = ((blockIndex / 8) & 1) != 0 ? 0.0625f : 0.5f;
    for (int i = 0; i < buf.getNumSamples(); ++i)
        for (int c = 0; c < buf.getNumChannels(); ++c) buf.setSample (c, i, gain * (r.nextFloat() - 0.5f));
}

struct Rendered
{
    std::vector<uint32> hashes;   // one per block: FNV-1a of the raw floats, left then right
    std::vector<float> tail;      // the last kKeptBlocks blocks, left then right
    float peak = 0.0f;
    void add (const juce::AudioBuffer<float>& b, int index)
    {
        uint32 h = 2166136261u;
        for (int c = 0; c < b.getNumChannels(); ++c)
        {
            auto* bytes = reinterpret_cast<const uint8*> (b.getReadPointer (c));
            for (size_t i = 0; i < (size_t) b.getNumSamples() * 4; ++i) h = (h ^ bytes[i]) * 16777619u;
            peak = jmax (peak, b.getMagnitude (c, 0, b.getNumSamples()));
        }
        hashes.push_back (h);
        if (index >= kRenderBlocks - kKeptBlocks)
            for (int c = 0; c < b.getNumChannels(); ++c) tail.insert (tail.end(), b.getReadPointer (c), b.getReadPointer (c) + b.getNumSamples());
    }
};

//==============================================================================
struct Host
{
    std::unique_ptr<AudioPluginInstance> p;
    juce::AudioBuffer<float> buf;
    double rate; int block;
    Host (const String& path, double sr = 48000.0, int blockSize = 512, int channels = 2) : rate (sr), block (blockSize)
    {
        static VST3PluginFormat fmt;
        OwnedArray<PluginDescription> d;
        fmt.findAllTypesForFile (d, path);
        if (d.isEmpty()) die ("no VST3 in " + path);
        uid = d[0]->createIdentifierString();
        desc = *d[0];
        String err;
        p = fmt.createInstanceFromDescription (*d[0], sr, block, err);
        if (p == nullptr) die (err);
        if (channels == 1)
        {
            AudioProcessor::BusesLayout mono;
            mono.inputBuses.add (AudioChannelSet::mono()); mono.outputBuses.add (AudioChannelSet::mono());
            if (! p->setBusesLayout (mono)) die ("no mono");
        }
        p->prepareToPlay (sr, block);
        buf.setSize (channels, block);
        run (2);
    }
    ~Host() { p->setPlayHead (nullptr); p->releaseResources(); p = nullptr; pump (30); }
    void run (int blocks) { MidiBuffer m; for (int i = 0; i < blocks; ++i) { buf.clear(); p->processBlock (buf, m); } }
    void settle() { run (2); pump (60); run (4); pump (40); run (2); }
    void set (int i, float v) { p->getParameters()[i]->setValue (v); }
    MemoryBlock component()   // the IComponent chunk: what the DAW stores and hands back
    {
        settle();
        MemoryBlock mb; p->getStateInformation (mb);
        auto xml = AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
        if (xml == nullptr) die ("host state");
        for (auto* e : xml->getChildIterator())
            if (e->hasTagName ("IComponent")) { MemoryBlock r; r.fromBase64Encoding (e->getAllSubText()); return r; }
        die ("no IComponent"); return {};
    }
    void load (const MemoryBlock& comp)
    {
        XmlElement root ("VST3PluginState");
        root.createNewChildElement ("IComponent")->addTextElement (comp.toBase64Encoding());
        MemoryBlock mb; AudioProcessor::copyXmlToBinary (root, mb);
        p->setStateInformation (mb.getData(), (int) mb.getSize());
        settle();
    }
    /** Playback from a cold start. */
    Rendered render (bool transport)
    {
        p->releaseResources(); p->prepareToPlay (rate, block);
        Transport t; t.rate = rate;
        p->setPlayHead (transport ? &t : nullptr);
        Random r (7);
        Rendered out;
        MidiBuffer m;
        for (int b = 0; b < kRenderBlocks; ++b)
        {
            fillTestSignal (buf, r, b);
            p->processBlock (buf, m);
            t.samples += block;
            out.add (buf, b);
        }
        p->setPlayHead (nullptr);
        return out;
    }
    std::vector<float> values() { std::vector<float> v; for (auto* q : p->getParameters()) v.push_back (q->getValue()); return v; }
    String uid; PluginDescription desc;
};

//==============================================================================
static AudioComponent registerAu (const String& path)
{
    auto* h = dlopen ((path + "/Contents/MacOS/ST Sat").toRawUTF8(), RTLD_NOW | RTLD_LOCAL);
    if (h == nullptr) die (dlerror());
    auto f = (AudioComponentFactoryFunction) dlsym (h, "ST_SatAUFactory");
    if (f == nullptr) die ("no AU factory");
    AudioComponentDescription d { kAudioUnitType_Effect, 'Stst', 'StAu', 0, 0 };
    return AudioComponentRegister (&d, CFSTR ("Compat: ST Sat"), 0x7fff0000, f);
}
struct Au
{
    AudioUnit u = nullptr;
    juce::AudioBuffer<float> in { 2, 512 }, out { 2, 512 };
    Float64 time = 0;
    Au (AudioComponent c)
    {
        if (AudioComponentInstanceNew (c, &u) != noErr) die ("AU new");
        Float64 sr = 48000.0;
        for (auto scope : { kAudioUnitScope_Input, kAudioUnitScope_Output }) AudioUnitSetProperty (u, kAudioUnitProperty_SampleRate, scope, 0, &sr, sizeof sr);
        UInt32 frames = 512; AudioUnitSetProperty (u, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &frames, sizeof frames);
        AURenderCallbackStruct cb { pull, this };
        AudioUnitSetProperty (u, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb);
        AudioUnitInitialize (u);
    }
    ~Au() { AudioUnitUninitialize (u); AudioComponentInstanceDispose (u); pump (30); }
    static OSStatus pull (void* self, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, UInt32 n, AudioBufferList* l)
    {
        auto& a = *static_cast<Au*> (self);
        for (UInt32 c = 0; c < l->mNumberBuffers; ++c)
        {
            if (l->mBuffers[c].mData == nullptr) l->mBuffers[c].mData = a.in.getWritePointer ((int) c);
            else memcpy (l->mBuffers[c].mData, a.in.getReadPointer ((int) c), n * 4);
        }
        return noErr;
    }
    void process()
    {
        struct { AudioBufferList l; ::AudioBuffer second; } list;
        list.l.mNumberBuffers = 2;
        for (int c = 0; c < 2; ++c) list.l.mBuffers[c] = { 1, 512 * 4, out.getWritePointer (c) };
        AudioTimeStamp ts {}; ts.mSampleTime = time; ts.mFlags = kAudioTimeStampSampleTimeValid; time += 512;
        AudioUnitRenderActionFlags flags = 0;
        if (AudioUnitRender (u, &flags, &ts, 0, 512, &list.l) != noErr) die ("AU render");
        for (int c = 0; c < 2; ++c) if (list.l.mBuffers[c].mData != out.getWritePointer (c)) out.copyFrom (c, 0, (const float*) list.l.mBuffers[c].mData, 512);
    }
    void silence (int blocks) { in.clear(); for (int i = 0; i < blocks; ++i) process(); }
    Rendered render()
    {
        AudioUnitUninitialize (u); AudioUnitInitialize (u);
        Random r (7); Rendered res;
        for (int b = 0; b < kRenderBlocks; ++b) { fillTestSignal (in, r, b); process(); res.add (out, b); }
        return res;
    }
    NSMutableDictionary* info()
    {
        CFPropertyListRef pl = nullptr; UInt32 sz = sizeof pl;
        if (AudioUnitGetProperty (u, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &pl, &sz) != noErr) die ("ClassInfo");
        return [(__bridge NSDictionary*) pl mutableCopy];
    }
    MemoryBlock state() { NSData* d = info()[@"jucePluginState"]; return { d.bytes, d.length }; }
    void load (const MemoryBlock& mb)
    {
        auto* i = info(); i[@"jucePluginState"] = [NSData dataWithBytes: mb.getData() length: mb.getSize()];
        CFPropertyListRef pl = (__bridge CFPropertyListRef) i;
        if (AudioUnitSetProperty (u, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &pl, sizeof pl) != noErr) die ("set ClassInfo");
    }
    float get (UInt32 id) { float v = -99; AudioUnitGetParameter (u, id, kAudioUnitScope_Global, 0, &v); return v; }
    double latencySeconds() { Float64 l = -1; UInt32 s = sizeof l; AudioUnitGetProperty (u, kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0, &l, &s); return l; }
    std::vector<AudioUnitParameterID> list()
    {
        UInt32 size = 0; AudioUnitGetPropertyInfo (u, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, &size, nullptr);
        std::vector<AudioUnitParameterID> ids (size / 4);
        AudioUnitGetProperty (u, kAudioUnitProperty_ParameterList, kAudioUnitScope_Global, 0, ids.data(), &size);
        return ids;
    }
};

//==============================================================================
static std::unique_ptr<XmlElement> xmlOf (const MemoryBlock& mb) { return AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize()); }
static String innerXml (const MemoryBlock& mb) { auto x = xmlOf (mb); return x != nullptr ? x->toString() : String(); }
static MemoryBlock edited (const MemoryBlock& mb, std::function<void (XmlElement&)> edit)
{
    auto x = xmlOf (mb); if (x == nullptr) die ("state xml");
    edit (*x); MemoryBlock r; AudioProcessor::copyXmlToBinary (*x, r); return r;
}
static std::map<String, String> plainValues (const MemoryBlock& mb)
{
    std::map<String, String> m; auto x = xmlOf (mb);
    for (auto* e : x->getChildByName ("STATE")->getChildWithTagNameIterator ("PARAM")) m[e->getStringAttribute ("id")] = e->getStringAttribute ("value");
    return m;
}
static void write (const File& f, const void* data, size_t size)
{
    f.deleteFile(); FileOutputStream o (f); GZIPCompressorOutputStream z (o, 9, GZIPCompressorOutputStream::windowBitsGZIP); z.write (data, size); z.flush();
}
static void write (const File& f, const MemoryBlock& mb) { write (f, mb.getData(), mb.getSize()); }
static void write (const File& f, const String& s) { write (f, s.toRawUTF8(), s.getNumBytesAsUTF8()); }
static String csv (const String& s) { return "\"" + s.replace ("\"", "\"\"") + "\""; }

//==============================================================================
static NSView* pluginView (NSView* v)   // deepest JUCE view inside the host window
{
    NSView* best = nil;
    for (NSView* s in v.subviews) if (NSView* r = pluginView (s)) best = r;
    if (best != nil) return best;
    return [NSStringFromClass ([v class]) hasPrefix: @"JUCEView"] ? v : nil;
}
// the editor window stays off screen: tell JUCE's hit test that it is the one under the pointer
static NSInteger theWindow = 0;
static NSInteger windowAtPoint (id, SEL, NSPoint, NSInteger) { return theWindow; }
static void click (NSView* v, float x, float y)
{
    NSPoint p = NSMakePoint (x, y);
    if (! v.isFlipped) p.y = v.bounds.size.height - p.y;
    p = [v convertPoint: p toView: nil];
    auto ev = [&] (NSEventType t, int n) { return [NSEvent mouseEventWithType: t location: p modifierFlags: 0 timestamp: [[NSProcessInfo processInfo] systemUptime]
                                                  windowNumber: v.window.windowNumber context: nil eventNumber: 0 clickCount: n pressure: 1.0f]; };
    [v mouseMoved: ev (NSEventTypeMouseMoved, 0)]; pump (60);
    [v mouseDown: ev (NSEventTypeLeftMouseDown, 1)]; pump (60);
    [v mouseUp: ev (NSEventTypeLeftMouseUp, 1)]; pump (250);
}
static void picture (NSView* v, const File& f)
{
    if (auto* rep = [v bitmapImageRepForCachingDisplayInRect: v.bounds])
    {
        [v cacheDisplayInRect: v.bounds toBitmapImageRep: rep];
        [[rep representationUsingType: NSBitmapImageFileTypePNG properties: @{}] writeToFile: [NSString stringWithUTF8String: f.getFullPathName().toRawUTF8()] atomically: YES];
    }
}

//==============================================================================
int main (int argc, char** argv)
{
    if (argc < 5) die ("usage");
    ScopedJuceInitialiser_GUI gui;
    Process::setDockIconVisible (false);
    const String vst3 (argv[1]), au (argv[2]), ver (argv[3]);
    const File out { String (argv[4]) };
    out.createDirectory();
    if (SystemStats::getEnvironmentVariable ("CFFIXED_USER_HOME", {}).isEmpty()) die ("set CFFIXED_USER_HOME to an empty folder (this tool saves a user preset)");

    auto h = std::make_unique<Host> (vst3);
    auto params = h->p->getParameters();
    const int n = params.size();   // the last one is the VST3 wrapper's own Bypass
    const auto defaults = h->values();
    std::cout << h->uid << " v" << h->desc.version << " params " << n << " latency " << h->p->getLatencySamples()
              << " in/out " << h->p->getTotalNumInputChannels() << "/" << h->p->getTotalNumOutputChannels() << std::endl;
    if (h->desc.version != ver) die ("this is version " + h->desc.version);

    StringArray names; for (auto* q : params) names.add (q->getName (200));
    auto idx = [&] (const String& nm) { const int i = names.indexOf (nm); if (i < 0) die ("no param " + nm); return i; };
    if (names[n - 1] != "Bypass") die ("last parameter is " + names[n - 1]);

    const float pts[] = { 0.0f, 0.1f, 0.25f, 0.5f, 0.75f, 0.9f, 1.0f };
    std::vector<std::pair<String, MemoryBlock>> states;
    states.push_back ({ "default", h->component() });
    const auto defaultPlain = plainValues (states[0].second);

    auto steps = [&] (int i) { return params[i]->getNumSteps() < 1000 ? params[i]->getNumSteps() : 0; };
    auto setText = [&] (const String& nm, const String& t) { const int i = idx (nm); h->set (i, params[i]->getValueForText (t)); };
    auto setStep = [&] (const String& nm, int k) { const int i = idx (nm); if (steps (i) < 2 || k >= steps (i)) die ("step of " + nm); h->set (i, (float) k / (float) (steps (i) - 1)); };
    auto band = [] (int b) { return "Band " + String (b) + " "; };

    // ---- every parameter away from its default
    auto dense = [&] (int seed, bool audible)
    {
        Random r (seed);
        for (int i = 0; i < n - 1; ++i)
        {
            const int s = steps (i);
            float v;
            if (s > 1)
            {
                const int def = roundToInt (defaults[(size_t) i] * (float) (s - 1));
                int k = r.nextInt (s - 1); if (k >= def) ++k;      // any step but the default
                v = (float) k / (float) (s - 1);
            }
            else
                do v = r.nextFloat(); while (std::abs (v - defaults[(size_t) i]) < 0.02f);
            h->set (i, v);
        }
        if (audible)   // a sound worth comparing: 6 bands that can all be heard but one, moderate levels
        {
            setText ("Bands", "6"); setStep ("Quality", 2);
            setText ("Input Gain", "2.5"); setText ("Output Gain", "-3.25"); setText ("Mix", "83"); setText ("Output Pan", "-12");
            const char* xo[] = { "135", "520", "1900", "4800", "9300" };
            for (int i = 0; i < 5; ++i) setText ("Crossover " + String (i + 1), xo[i]);
            for (int b = 1; b <= 6; ++b)
            {
                const auto p = band (b);
                setStep (p + "Mute", b == 5); setStep (p + "Solo", 0); setStep (p + "Bypass", b == 3);
                h->set (idx (p + "Level"), 0.5f + 0.2f * r.nextFloat());
                h->set (idx (p + "Drive"), 0.15f + 0.6f * r.nextFloat());
                h->set (idx (p + "Mix"), 0.5f + 0.45f * r.nextFloat());
                h->set (idx (p + "Space Amount"), 0.1f + 0.5f * r.nextFloat());
            }
        }
    };
    dense (20261, false); states.push_back ({ "dense", h->component() });
    dense (20262, true);  states.push_back ({ "dense_audible", h->component() });

    // ---- four bands with modulation, the way a producer would leave them
    h = std::make_unique<Host> (vst3); params = h->p->getParameters();
    {
        setText ("Bands", "4"); setStep ("Crossover Slope", 2); setStep ("Auto Gain", 0); setText ("Output Gain", "-1.5");
        setText ("Crossover 1", "160"); setText ("Crossover 2", "900"); setText ("Crossover 3", "4200");
        const char* styles[] = { "Hot Tape", "Pushed Valve", "Crunch Stack", "Silicon" };
        for (int b = 1; b <= 4; ++b) { setText (band (b) + "Style", styles[b - 1]); setText (band (b) + "Drive", String (6 + 4 * b)); }
        setText (band (1) + "Level", "-2.4"); setText (band (2) + "Pan", "-25"); setText (band (2) + "Stereo Drive Spread", "4.5");
        setText (band (3) + "Tone Low", "-3"); setText (band (3) + "Tone Low-Mid", "1.5"); setText (band (3) + "Tone High-Mid", "2.25"); setText (band (3) + "Tone High", "-4");
        setText (band (3) + "Dynamics", "45"); setText (band (4) + "Space Amount", "22"); setStep (band (4) + "Space Type", 2); setText (band (2) + "Feedback", "30");
        setText ("LFO 1 Rate", "3.7"); setText ("LFO 2 Rate", "11"); setText ("LFO 3 Rate", "6.3");
        setText ("LFO 2 Shape", "Random Step"); setText ("LFO 3 Shape", "Random Smooth"); setText ("LFO 3 Phase", "90");
        setStep ("LFO 4 Sync", 1); setText ("LFO 4 Division", "1/8T"); setText ("LFO 4 Shape", "Triangle"); setStep ("LFO 4 Unipolar", 1);
        setText ("ENV 1 Attack", "3"); setText ("ENV 1 Release", "90"); setText ("ENV 2 Input", "Band 2"); setText ("ENV 2 Gain", "9");
        setText ("Macro 1", "35"); setText ("Macro 2", "80"); setText ("Macro 3", "100"); setText ("Macro 4", "12");
        struct R { const char* source; const char* target; float depth; int enabled; };
        const R routes[] =
        {
            { "lfo1", "b1_level", 0.35f, 1 },        { "lfo1", "b2_pan", -0.6f, 1 },          { "lfo2", "b1_drive_spread", 0.5f, 1 },
            { "lfo2", "b3_tone_low", -0.4f, 1 },     { "lfo3", "b3_tone_lmid", 0.3f, 1 },     { "lfo3", "b3_tone_hmid", 0.25f, 1 },
            { "env1", "b3_tone_high", 0.5f, 1 },     { "env2", "b2_level", -0.4f, 1 },        { "macro1", "b4_drive", 0.3f, 1 },
            { "macro2", "b2_drive_spread", 0.25f, 1 }, { "macro3", "xover_2", 0.1f, 1 },      { "macro4", "mix", -0.2f, 1 },
            { "lfo4", "b4_pan", 0.8f, 1 },           { "lfo4", "out_gain", 0.05f, 1 },        { "macro1", "b1_level", 0.1f, 1 },
            { "env1", "b4_space_mix", -0.3f, 1 },    { "lfo1", "b1_drive", 0.9f, 0 },         { "lfo3", "b4_level", 0.45f, 0 },
            { "macro2", "b5_level", -1.0f, 1 },      { "env2", "b6_pan", 1.0f, 1 },           { "lfo2", "b3_fb_freq", 0.15f, 1 },
        };
        // as ModMatrix::addRouting and the editor write them; the released plug-in loads this and saves it again itself
        const auto withRoutings = edited (h->component(), [&] (XmlElement& x)
        {
            auto* s = x.getChildByName ("STATE");
            s->deleteAllChildElementsWithTagName ("MODULATION");
            s->setAttribute ("stPresetName", "My Mod"); s->setAttribute ("stPresetIndex", 18);   // a user preset this machine doesn't have
            auto* m = s->createNewChildElement ("MODULATION");
            m->setAttribute ("visible", "macro1,lfo1,env2,lfo3");
            for (auto& r : routes)
            {
                auto* e = m->createNewChildElement ("ROUTING");
                e->setAttribute ("source", r.source); e->setAttribute ("target", r.target);
                e->setAttribute ("depth", (double) r.depth); e->setAttribute ("enabled", r.enabled);
            }
            auto* ui = x.getChildByName ("UI"); if (ui == nullptr) ui = x.createNewChildElement ("UI");
            ui->setAttribute ("scale", 1.25); ui->setAttribute ("analyzer", 2); ui->setAttribute ("selectedBand", 2);
        });
        h = std::make_unique<Host> (vst3); params = h->p->getParameters();
        h->load (withRoutings);
        for (auto s : { "Bands", "Band 2 Pan", "Band 3 Tone High-Mid", "Band 4 Drive", "LFO 4 Division", "LFO 2 Shape", "ENV 2 Input", "Macro 2" })
            std::cout << "  " << s << " = " << params[idx (s)]->getText (params[idx (s)]->getValue(), 100) << std::endl;
        states.push_back ({ "mod", h->component() });
        std::cout << xmlOf (states.back().second)->getChildByName ("STATE")->getChildByName ("MODULATION")->toString() << std::endl;
        std::cout << xmlOf (states.back().second)->getChildByName ("UI")->toString() << std::endl;
    }

    // ---- all styles, reverbs, channel modes, qualities, slopes
    for (int k = 0; k < 5; ++k)
    {
        h = std::make_unique<Host> (vst3); params = h->p->getParameters();
        const int numStyles = steps (idx ("Band 1 Style"));
        setText ("Bands", "6"); setStep ("Quality", k % 4); setStep ("Crossover Slope", k % 3); setStep ("Auto Gain", k != 3);
        for (int b = 0; b < 6; ++b)
        {
            const int j = k * 6 + b; const auto p = band (b + 1);
            setStep (p + "Style", j % numStyles); setText (p + "Drive", String (4 + (j * 7) % 30));
            setStep (p + "Channels", j % 4 == 3 ? 1 + (j / 4) % 4 : 0);
            setText (p + "Dynamics", j % 3 == 0 ? "60" : j % 3 == 1 ? "-35" : "0"); setStep (p + "Dynamics Position", (j / 3) % 2);
            setText (p + "Feedback", j % 5 == 2 ? "45" : "0"); setText (p + "Stereo Drive Spread", String ((j * 5) % 17 - 8));
            setText (p + "Tone High", String (j % 7 - 3)); setText (p + "Pan", String ((j * 13) % 80 - 40));
            setStep (p + "Space Type", j % 8); setText (p + "Space Amount", j % 2 == 0 ? "25" : "0"); setText (p + "Space Ducking", "40"); setStep (p + "Space Duck Source", j % 9);
        }
        states.push_back ({ "styles" + String (k), h->component() });
    }

    // ---- factory presets, A / B and "Save" through the real editor (header buttons clicked)
    h = std::make_unique<Host> (vst3); params = h->p->getParameters();
    String presetTable ("index,name,param_id,value\n");
    {
        std::unique_ptr<AudioProcessorEditor> ed (h->p->createEditorIfNeeded());
        ed->setTopLeftPosition (-4000, 100);
        ed->addToDesktop (ComponentPeer::windowIsTemporary);
        ed->setVisible (true);
        pump (800);
        auto* v = pluginView ((__bridge NSView*) ed->getPeer()->getNativeHandle());
        if (v == nil) die ("no editor view");
        std::cout << "editor " << v.bounds.size.width << "x" << v.bounds.size.height << " " << NSStringFromClass ([v class]).UTF8String << std::endl;
        const float y = 22.0f, left = 520.0f - 300.0f;
        const float abX = left + 30 + 6 + 30 + 24 + 19, copyX = left + 90 + 38 + 6 + 22, saveX = left + 600 - 22, nextX = left + 600 - 44 - 10 - 12;
        theWindow = v.window.windowNumber;
        method_setImplementation (class_getClassMethod ([NSWindow class], @selector (windowNumberAtPoint:belowWindowWithWindowNumber:)), (IMP) windowAtPoint);
        auto stateAttr = [&] (const MemoryBlock& mb, const char* name) { return xmlOf (mb)->getChildByName ("STATE")->getStringAttribute (name); };
        auto uiText = [&] (const MemoryBlock& mb) { return xmlOf (mb)->getChildByName ("UI")->toString (XmlElement::TextFormat().singleLine().withoutHeader()); };
        // a synthetic click is sometimes lost (the window is off screen): repeat it until it did something
        auto clickUntil = [&] (float x, float yy, const String& what, std::function<bool (const MemoryBlock&)> done)
        {
            for (int i = 0; i < 6; ++i) { click (v, x, yy); auto s = h->component(); if (done (s)) return s; }
            die ("no reaction to a click: " + what); return MemoryBlock();
        };
        auto next = [&] (int index) { return clickUntil (nextX, y, "next preset", [&] (auto& s) { return stateAttr (s, "stPresetIndex") == String (index); }); };

        // every factory preset, until the list starts again: what differs from the defaults
        if (stateAttr (next (0), "stPresetName") != "Init") die ("first preset");
        int numPresets = 1;
        for (;; ++numPresets)
        {
            const auto before = stateAttr (h->component(), "stPresetIndex");
            const auto state = clickUntil (nextX, y, "next preset", [&] (auto& s) { return stateAttr (s, "stPresetIndex") != before; });
            const auto name = stateAttr (state, "stPresetName");
            if (stateAttr (state, "stPresetIndex") == "0") break;
            if (stateAttr (state, "stPresetIndex") != String (numPresets)) die ("preset index of " + name);
            int changed = 0;
            for (auto& [id, value] : plainValues (state))
                if (value != defaultPlain.at (id)) { presetTable << numPresets << "," << csv (name) << "," << id << "," << value << "\n"; ++changed; }
            std::cout << "   " << numPresets << " " << name << ": " << changed << " values" << std::endl;
        }
        std::cout << "  " << numPresets << " factory presets" << std::endl;

        for (int i = 1; i <= 4; ++i) next (i);
        std::cout << "  now " << stateAttr (h->component(), "stPresetName") << std::endl;
        const int levelIndex = idx ("Band 1 Level"); const float levelA = h->p->getParameters()[levelIndex]->getValue();
        auto levelIs = [&] (float l) { return [&, l] (const MemoryBlock&) { return std::abs (h->p->getParameters()[levelIndex]->getValue() - l) < 1.0e-4f; }; };
        click (v, copyX, y);                      // A -> B
        click (v, abX, y);                        // B
        h->set (levelIndex, 0.61f); h->set (idx ("Band 2 Pan"), 0.37f); h->set (idx ("Output Gain"), 0.47f); h->settle();
        const auto aState = clickUntil (abX, y, "A", levelIs (levelA));
        const auto bState = clickUntil (abX, y, "B", levelIs (0.61f));
        std::cout << "  A/B differ: " << (aState != bState) << std::endl;
        states.push_back ({ "preset_a", aState });
        states.push_back ({ "preset_b", clickUntil (985.0f, 290.0f, "top band in the display", [&] (auto& s) { return uiText (s).contains ("selectedBand=\"2\""); }) });
        std::cout << "  " << uiText (states.back().second) << std::endl;
        // save as user preset: Save button, then the prompt's Save (name prefilled with the preset's)
        click (v, 60.0f, 15.0f); click (v, saveX, y); pump (300);
        picture (v, out.getChildFile (ver + "-editor.png"));
        const float px = 520.0f + 180 - 20 - 48, py = 345.0f - 82 + 20 + 34 + 36 + 18 + 15;
        click (v, px, py); pump (300);
        ed->setSize (1248, 828); pump (300);      // the window a little larger: the size is part of the session
        std::cout << "editor " << v.bounds.size.width << "x" << v.bounds.size.height << std::endl;
        states.push_back ({ "preset_saved", h->component() });
        std::cout << "  " << uiText (states.back().second) << std::endl;
        ed = nullptr;
    }
    auto takePreset = [&] (const String& fileName)   // the one .stpreset it saved
    {
        auto saved = File::getSpecialLocation (File::userHomeDirectory).findChildFiles (File::findFiles, true, "*.stpreset");
        if (saved.size() != 1) die (String (saved.size()) + " saved presets");
        std::cout << "  saved " << saved[0].getFullPathName() << std::endl;
        MemoryBlock mb; saved[0].loadFileAsData (mb); write (out.getChildFile (ver + "-" + fileName + ".stpreset.gz"), mb); saved[0].deleteFile();
    };
    takePreset ("user");

    // a user preset with modulation, saved from the "mod" session (its window is 1.25 x as large)
    h = std::make_unique<Host> (vst3); params = h->p->getParameters();
    {
        for (auto& [name, mb] : states) if (name == "mod") h->load (mb);
        std::unique_ptr<AudioProcessorEditor> ed (h->p->createEditorIfNeeded());
        ed->setTopLeftPosition (-4000, 100);
        ed->addToDesktop (ComponentPeer::windowIsTemporary);
        ed->setVisible (true);
        pump (800);
        auto* v = pluginView ((__bridge NSView*) ed->getPeer()->getNativeHandle());
        theWindow = v.window.windowNumber;
        const float k = (float) v.bounds.size.width / 1040.0f;
        std::cout << "editor " << v.bounds.size.width << "x" << v.bounds.size.height << std::endl;
        click (v, 60.0f * k, 15.0f * k); click (v, 798.0f * k, 22.0f * k); pump (300);
        picture (v, out.getChildFile (ver + "-editor-mod.png"));
        click (v, 632.0f * k, 386.0f * k); pump (300);
        ed = nullptr;
    }
    takePreset ("user_mod");
    write (out.getChildFile (ver + "-presets.csv.gz"), presetTable);

    // ---- the whole range: every parameter at fixed normalised points
    h = std::make_unique<Host> (vst3); params = h->p->getParameters();
    for (float pt : pts)
    {
        for (int i = 0; i < n - 1; ++i) h->set (i, pt);
        states.push_back ({ "sweep" + String (roundToInt (pt * 100.0f)).paddedLeft ('0', 3), h->component() });
    }

    // ---- AU: what the same version exposes to Logic
    auto comp = registerAu (au);
    std::vector<AudioUnitParameterID> auList; { Au a (comp); auList = a.list(); }
    std::map<String, String> idOfHash;
    for (auto& [id, value] : defaultPlain) idOfHash[String ((uint32) (id.hashCode() & 0x7fffffff))] = id;
    std::cout << "AU params " << auList.size() << ", ids in state " << idOfHash.size() << std::endl;
    StringArray hostIds; for (auto* q : params) hostIds.add (dynamic_cast<HostedAudioProcessorParameter*> (q)->getParameterID());

    // ---- what the old plug-in itself reads back from each state, in a fresh instance (VST3 and AU must agree)
    std::vector<std::vector<float>> reload; std::vector<int> latency;
    for (auto& [name, mb] : states)
    {
        Host f (vst3); f.load (mb);
        reload.push_back (f.values()); latency.push_back (f.p->getLatencySamples());
        Au g (comp); g.load (mb); pump (60);
        int bad = 0; double worst = 0;
        for (int i = 0; i < n - 1; ++i)
        {
            const int s = steps (i);
            const float av = g.get ((UInt32) hostIds[i].getLargeIntValue()) / (s > 1 ? (float) (s - 1) : 1.0f);
            const double d = std::abs (av - reload.back()[(size_t) i]); worst = jmax (worst, d); if (d > 1.0e-6) ++bad;
        }
        const auto auState = g.state();
        std::cout << "  " << name << ": " << mb.getSize() << " bytes, latency " << latency.back() << " (AU " << roundToInt (g.latencySeconds() * 48000.0) << "), AU vs VST3 " << bad << " differ (max " << worst
                  << "), re-saved identical " << (innerXml (f.component()) == innerXml (mb)) << ", AU chunk = VST3 chunk " << (innerXml (auState) == innerXml (f.component())) << std::endl;
        write (out.getChildFile (ver + "-" + name + ".vst3.gz"), mb);
        if (StringArray { "default", "dense", "mod", "preset_b" }.contains (name)) write (out.getChildFile (ver + "-" + name + ".au.gz"), auState);
    }

    // ---- table
    String t;
    t << "index,vst3_id,param_id,name,default,steps,label,automatable";
    for (float pt : pts) t << ",text_" << String (roundToInt (pt * 100.0f));
    for (float pt : pts) t << ",typed_" << String (roundToInt (pt * 100.0f));
    for (auto& s : states) t << "," << s.first;
    t << ",choices\n";
    for (int i = 0; i < n; ++i)
    {
        auto* q = params[i];
        t << i << "," << hostIds[i] << "," << (idOfHash.count (hostIds[i]) ? idOfHash[hostIds[i]] : String ("-")) << "," << csv (q->getName (200)) << "," << String (q->getDefaultValue(), 9) << "," << steps (i)
          << "," << csv (q->getLabel()) << "," << (q->isAutomatable() ? 1 : 0);
        for (float pt : pts) t << "," << csv (q->getText (pt, 200));
        for (float pt : pts) t << "," << String (q->getValueForText (q->getText (pt, 200)), 9);   // the text typed back in
        for (auto& v : reload) t << "," << String (v[(size_t) i], 9);
        StringArray choices;
        for (int k = 0; k < steps (i); ++k) choices.add (q->getText ((float) k / (float) (steps (i) - 1), 200));
        t << "," << csv (choices.joinIntoString ("|")) << "\n";
    }
    write (out.getChildFile (ver + "-params.csv.gz"), t);

    // ---- reference audio: each in an instance of its own, twice, and through the AU
    String m;
    m << "uid," << h->uid << "\nname," << csv (h->desc.name) << "\nmanufacturer," << csv (h->desc.manufacturerName) << "\n";
    for (size_t i = 0; i < states.size(); ++i) m << "latency_" << states[i].first << "," << latency[i] << "\n";
    m << "au_parameter_list"; for (auto id : auList) m << "," << String ((uint32) id); m << "\n";
    for (auto& s : renderSpecs)
    {
        const MemoryBlock* mb = nullptr; for (auto& [name, data] : states) if (name == s.state) mb = &data;
        Rendered r[3];
        for (int k = 0; k < 2; ++k) { Host f (vst3, s.rate, s.block, s.channels); f.load (*mb); r[k] = f.render (s.transport); if (k == 1) r[2] = f.render (s.transport); }
        std::cout << "  render " << s.name << ": two instances identical " << (r[0].hashes == r[1].hashes) << ", played again in one instance identical " << (r[1].hashes == r[2].hashes) << ", peak " << r[0].peak;
        if (! s.transport && s.channels == 2 && s.block == 512)
        {
            Au g (comp); g.silence (2); g.load (*mb); g.silence (2); pump (60); g.silence (4); pump (40); g.silence (2);
            std::cout << ", AU identical " << (g.render().hashes == r[0].hashes);
        }
        std::cout << std::endl;
        m << "render," << s.name << "," << s.state << "," << s.rate << "," << s.block << "," << s.channels << "," << (s.transport ? 1 : 0);
        for (auto x : r[0].hashes) m << "," << String::toHexString ((int) x);
        m << "\n";
        write (out.getChildFile (ver + "-" + s.name + ".f32.gz"), r[0].tail.data(), r[0].tail.size() * 4);
    }
    write (out.getChildFile (ver + "-host.csv.gz"), m);
    std::cout << "done" << std::endl;
    h = nullptr;
    _exit (0);
}
