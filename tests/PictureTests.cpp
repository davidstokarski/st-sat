// The band display draws only what moves and keeps pictures of the rest: this compares both with drawing everything plainly.
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "ui/MultibandDisplay.h"
#include <iostream>

using namespace stsat;

namespace
{
int failed = 0;
void check (bool ok, const juce::String& what)
{
    if (! ok) { ++failed; std::cout << "FAIL: " << what << "\n"; }
}

void setParam (StSatProcessor& p, const juce::String& id, float plain)
{
    auto& prm = p.param (id);
    prm.setValueNotifyingHost (prm.convertTo0to1 (plain));
}

/** Biggest difference of a colour value, and how many differ by more than `limit`. */
struct Difference { int most = 0, count = 0; juce::Rectangle<int> where; };
Difference compare (const juce::Image& one, const juce::Image& two, int limit)
{
    const juce::Image::BitmapData a (one, juce::Image::BitmapData::readOnly), b (two, juce::Image::BitmapData::readOnly);
    Difference d;
    for (int y = 0; y < a.height; ++y)
        for (int x = 0; x < a.width; ++x)
            for (int c = 0; c < 4; ++c)
            {
                const int diff = std::abs ((int) a.getPixelPointer (x, y)[c] - (int) b.getPixelPointer (x, y)[c]);
                d.most = juce::jmax (d.most, diff);
                if (diff > limit) { ++d.count; d.where = d.where.isEmpty() ? juce::Rectangle<int> (x, y, 1, 1) : d.where.getUnion ({ x, y, 1, 1 }); }
            }
    return d;
}

//==============================================================================
/** The analyser's picture as a plain function of every pixel. */
juce::Image plainPicture (const HarmonicsAnalyzer& an, const SpectrumRaster::Look& look, float width, float height, float scale, float floorDb)
{
    const int w = juce::roundToInt (width * scale), h = juce::roundToInt (height * scale);
    juce::Image image (juce::Image::ARGB, w, h, true, juce::SoftwareImageType());
    juce::Image::BitmapData bd (image, juce::Image::BitmapData::readWrite);
    const float p0 = HarmonicsAnalyzer::pointForFrequency (20.0f), p1 = HarmonicsAnalyzer::pointForFrequency (20000.0f);

    auto at = [&] (int x, auto&& valueAt)
    {
        const float p = juce::jlimit (1.0f, (float) HarmonicsAnalyzer::numPoints - 2.001f, p0 + (p1 - p0) * ((float) x + 0.5f) / (float) w);
        const int c = (int) (p + 0.5f);
        const float t = p - (float) c;
        return 0.5f * juce::square (0.5f - t) * valueAt (c - 1) + (0.75f - t * t) * valueAt (c) + 0.5f * juce::square (0.5f + t) * valueAt (c + 1);
    };
    auto line = [&] (const HarmonicsAnalyzer::Levels& db)
    {
        std::vector<float> y;
        for (int x = 0; x < w; ++x) y.push_back (at (x, [&] (int i) { return juce::jlimit (floorDb - 8.0f, 0.0f, db[(size_t) i]); }) * (float) h / floorDb);
        return y;
    };
    auto rise = [w] (const std::vector<float>& y, int x) { return 0.5f * (y[(size_t) juce::jmin (w - 1, x + 1)] - y[(size_t) juce::jmax (0, x - 1)]); };
    auto fade = [h] (int y) { return juce::jlimit (0.0f, 1.0f, (1.0f - (float) y / (float) h) / 0.275f); };
    auto put = [&] (int x, int y, float r, float g, float b, float a)   // over what is there
    {
        auto* p = reinterpret_cast<juce::PixelARGB*> (bd.getPixelPointer (x, y));
        auto mix = [a] (juce::uint8 old, float add) { return (juce::uint8) juce::jmin (255.0f, (float) old * (1.0f - a) + add * a * 255.0f + 0.5f); };
        p->setARGB (mix (p->getAlpha(), 1.0f), mix (p->getRed(), r), mix (p->getGreen(), g), mix (p->getBlue(), b));
    };

    const auto top = line (an.getOutputDb()), body = line (an.getCleanDb());
    std::vector<std::array<float, 4>> added;   // colour and strength of the outline
    for (int x = 0; x < w; ++x)
    {
        std::array<float, 4> c {};
        for (int k = 0; k < kMaxBands; ++k)
        {
            const float s = at (x, [&] (int i) { return an.getBandShare (i, k); });
            c[0] += s * look.bands[(size_t) k].getFloatRed();
            c[1] += s * look.bands[(size_t) k].getFloatGreen();
            c[2] += s * look.bands[(size_t) k].getFloatBlue();
        }
        const float t = juce::jlimit (0.0f, 1.0f, ((body[(size_t) x] - top[(size_t) x]) / scale - 0.4f) / 2.4f);
        c[3] = t * t * (3.0f - 2.0f * t);
        added.push_back (c);

        const float st = 1.0f / juce::jmax (1.0f, std::abs (rise (top, x))), sb = 1.0f / juce::jmax (1.0f, std::abs (rise (body, x)));
        for (int y = 0; y < h; ++y)
        {
            const float yy = (float) y + 0.5f;
            const float ct = juce::jlimit (0.0f, 1.0f, (yy - top[(size_t) x]) * st + 0.5f), cb = juce::jlimit (0.0f, 1.0f, (yy - body[(size_t) x]) * sb + 0.5f);
            const float ga = juce::jmax (0.0f, ct - cb) * 0.5f * fade (y);
            const float ba = cb * fade (y) * juce::jmap (juce::jlimit (0.0f, 1.0f, ((float) y / (float) h - 0.48f) / 0.52f), 0.40f, 0.14f);
            auto level = [&] (float glow, float grey) { return (juce::uint8) (int) (255.0f * (ga * glow + ba * grey) + 0.5f); };
            reinterpret_cast<juce::PixelARGB*> (bd.getPixelPointer (x, y))->setARGB (level (1.0f, 1.0f), level (c[0], look.body.getFloatRed()),
                                                                                    level (c[1], look.body.getFloatGreen()), level (c[2], look.body.getFloatBlue()));
        }
    }

    auto stroke = [&] (const std::vector<float>& y, float thickness, auto&& colourAt)
    {
        const float half = 0.5f * thickness * scale;
        for (int x = 0; x < w; ++x)
        {
            const std::array<float, 4> c = colourAt (x);
            if (c[3] < 0.004f) continue;
            const float stretch = std::sqrt (1.0f + juce::square (rise (y, x)));
            for (int yy = 0; yy < h; ++yy)
                if (const float cover = juce::jmin (1.0f, 2.0f * half, half + 0.5f - std::abs ((float) yy + 0.5f - y[(size_t) x]) / stretch); cover > 0.0f)
                    put (x, yy, c[0], c[1], c[2], c[3] * cover * fade (yy));
        }
    };
    auto grey = [&look] (float a) { return [&look, a] (int) { return std::array<float, 4> { look.line.getFloatRed(), look.line.getFloatGreen(), look.line.getFloatBlue(), a }; }; };
    for (const auto& [k, a] : { std::pair { 1, 0.22f }, std::pair { 2, 0.16f }, std::pair { 3, 0.11f }, std::pair { 4, 0.07f } })
    {
        auto y = body;
        for (auto& v : y) v = (float) h - ((float) h - v) * (1.0f - 0.045f * (float) k) + 7.2f * scale * (float) k;
        stroke (y, 0.9f, grey (a));
    }
    stroke (body, 1.0f, grey (0.62f));
    if (look.input) stroke (line (an.getInputDb()), 1.0f, grey (0.34f));
    stroke (top, 1.25f, [&added] (int x) { return added[(size_t) x]; });
    return image;
}

void testSpectrumPicture (StSatProcessor& p)
{
    std::cout << "The analyser's picture\n";
    p.presets.loadPreset (0);
    while (p.getNumBands() < 3) p.addBand (p.getNumBands() == 1 ? 200.0f : 2500.0f);
    setParam (p, ids::band (0, "drive"), 24.0f);
    setParam (p, ids::band (1, "drive"), 12.0f);
    setParam (p, ids::band (2, "bypass"), 1.0f);

    constexpr float width = 1040.0f, height = 560.0f, floorDb = -84.0f, above = 48.0f;
    HarmonicsAnalyzer an (p);
    an.setLowestShownDb (floorDb);
    an.setActive (true);
    an.setWantsInput (true);
    SpectrumRaster::Look look;
    look.line = juce::Colours::lightgrey;
    look.body = juce::Colours::grey;
    look.bands = { juce::Colours::orange, juce::Colours::violet, juce::Colours::skyblue, juce::Colours::green, juce::Colours::yellow, juce::Colours::red };
    std::array<SpectrumRaster, 3> rasters;   // one per scale, as each window has its own
    for (auto& r : rasters) r.setGeometry ({ 0.0f, above, width, height }, 20.0f, 20000.0f, floorDb);

    auto draw = [&] (SpectrumRaster& r, float scale, bool aligned)
    {
        juce::Image img (juce::Image::ARGB, juce::roundToInt (width * scale), juce::roundToInt (height * scale), true, juce::SoftwareImageType());
        juce::Graphics g (img);
        g.addTransform (juce::AffineTransform::translation (0.0f, -above).scaled (scale));
        r.draw (g, an, look, aligned);
        return img;
    };

    juce::AudioBuffer<float> buf (2, 480);
    juce::MidiBuffer midi;
    juce::Random rng (7);
    std::array<juce::Image, 3> shown;
    juce::int64 pos = 0;
    int pictures = 0;
    for (int frame = 0; frame < 330; ++frame)
    {
        // two tones, then noise that comes and goes, then silence
        const int part = frame / 110;
        for (int i = 0; i < buf.getNumSamples(); ++i, ++pos)
        {
            const double t = (double) pos / 48000.0 * juce::MathConstants<double>::twoPi;
            const float noise = (rng.nextFloat() - 0.5f) * (frame / 12 % 2 ? 0.5f : 0.02f);
            const float v = part == 0 ? 0.3f * (float) (std::sin (t * 110.0) + 0.5 * std::sin (t * 1870.0)) : part == 1 ? noise : 0.0f;
            buf.setSample (0, i, v);
            buf.setSample (1, i, 0.7f * v);
        }
        p.processBlock (buf, midi);
        look.input = frame % 50 > 25;
        const bool inputChanged = frame % 50 == 0 || frame % 50 == 26;
        const bool moved = an.update (0.01) || inputChanged;
        if (frame % 11 != 0) { if (moved) for (auto& r : rasters) r.update (an, look); if (moved && frame % 11 != 10) continue; }
        if (frame % 11 == 10) { for (size_t s = 0; s < 3; ++s) shown[s] = draw (rasters[s], s == 0 ? 1.0f : s == 1 ? 1.5f : 2.0f, true); continue; }
        if (frame % 11 != 0) continue;

        for (size_t s = 0; s < 3; ++s)
        {
            const float scale = s == 0 ? 1.0f : s == 1 ? 1.5f : 2.0f;
            const auto what = " at scale " + juce::String (scale) + ", frame " + juce::String (frame);
            const auto repainted = moved ? rasters[s].update (an, look) : juce::Rectangle<int>();
            const auto plain = plainPicture (an, look, width, height, scale, floorDb);
            const auto tiles = draw (rasters[s], scale, true), whole = draw (rasters[s], scale, false);
            constexpr int rounding = 5;   // up to eight layers over each other, each rounded to whole steps
            const auto a = compare (tiles, plain, rounding), b = compare (whole, plain, rounding);
            check (a.count == 0, "the picture in tiles is the plain one" + what + ": " + juce::String (a.count) + " values differ, by up to " + juce::String (a.most) + ", in " + a.where.toString());
            check (b.count == 0, "the picture in one piece is the plain one" + what + ": " + juce::String (b.count) + " values differ, by up to " + juce::String (b.most));
            if (shown[s].isValid())
            {
                const auto changed = compare (tiles, shown[s], 0).where;
                const auto area = ((repainted.toFloat().translated (0.0f, -above)) * scale).getSmallestIntegerContainer();
                check (changed.isEmpty() || area.contains (changed), "all that changed is repainted" + what + ": " + changed.toString() + " in " + area.toString());
            }
            ++pictures;
        }
    }
    check (pictures == 90, "pictures were compared (" + juce::String (pictures) + ")");

    // silence: at rest, and awake again with the first sound
    int moves = 0;
    buf.clear();
    for (int i = 0; i < 1200; ++i) { buf.clear(); p.processBlock (buf, midi); if (an.update (0.01) && i > 700) ++moves; }
    check (moves == 0, "with silence the picture comes to rest (" + juce::String (moves) + " changes)");
    bool awake = false;
    for (int i = 0; i < 30; ++i)
    {
        for (int k = 0; k < buf.getNumSamples(); ++k) for (int c = 0; c < 2; ++c) buf.setSample (c, k, 0.2f * std::sin ((float) (i * 480 + k) * 0.05f));
        p.processBlock (buf, midi);
        awake |= an.update (0.01);
    }
    check (awake, "sound after silence is shown again");
    an.setActive (false);
}

//==============================================================================
void testKeptPictures (StSatProcessor& p)
{
    std::cout << "Kept pictures of the display\n";
    p.presets.loadPreset (0);
    p.modMatrix.clearRoutings();
    while (p.getNumBands() < 4) p.addBand (120.0f * std::pow (5.0f, (float) p.getNumBands() - 1.0f));
    juce::AudioBuffer<float> silence (2, 512);
    juce::MidiBuffer midi;
    for (int i = 0; i < 400; ++i) { silence.clear(); p.processBlock (silence, midi); }

    std::unique_ptr<juce::AudioProcessorEditor> ed (p.createEditor());
    MultibandDisplay* display = nullptr;
    std::function<void (juce::Component&)> look = [&] (juce::Component& c)
    {
        if (auto* d = dynamic_cast<MultibandDisplay*> (&c)) display = d;
        for (auto* child : c.getChildren()) look (*child);
    };
    look (*ed);
    check (display != nullptr, "the editor has its display");
    if (display == nullptr) return;
    auto& d = *display;

    auto picture = [&d]
    {
        juce::Image img (juce::Image::ARGB, d.getWidth(), d.getHeight(), true);   // (drawn by the system, like the kept ones)
        juce::Graphics g (img);
        d.paintEntireComponent (g, true);
        return img;
    };
    auto same = [&] (const juce::String& after)
    {
        // as in a window: a picture every few frames while things move, then they stand still
        for (int i = 0; i < 80; ++i)
        {
            d.advanceFrame (1.0 / 30.0);
            if (i % 6 == 0 || i > 77) picture();
        }
        const auto kept = picture();
        d.forgetPictures();
        const auto diff = compare (kept, picture(), 10);
        check (diff.count == 0, "kept pictures are up to date after: " + after + " (" + juce::String (diff.count) + " values differ, by up to " + juce::String (diff.most) + ", in " + diff.where.toString() + ")");
        for (int i = 0; i < 3; ++i) picture();   // kept again before the next change: otherwise one that goes unnoticed would not show
    };
    auto ev = [&d] (juce::Point<float> pos)
    {
        const auto now = juce::Time::getCurrentTime();
        return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), pos, {}, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &d, &d, now, pos, now, 1, false);
    };

    same ("opening");
    d.setSelectedBand (2);                                                 same ("selecting a band");
    setParam (p, ids::band (1, "level"), 6.0f);                            same ("a level");
    setParam (p, ids::band (0, "style"), 5.0f);                            same ("a style");
    setParam (p, ids::band (2, "bypass"), 1.0f);                           same ("a bypassed band");
    setParam (p, ids::band (2, "bypass"), 0.0f);
    setParam (p, ids::band (3, "mute"), 1.0f);                             same ("a muted band");
    setParam (p, ids::crossover (1), 900.0f);                              same ("a crossover");
    d.mouseMove (ev ({ d.getBandCentreX (1), (float) d.getHeight() * 0.3f }));  same ("pointing at a band");
    d.mouseExit (ev ({}));                                                 same ("pointing nowhere");
    p.modMatrix.addRouting (st::mod::SourceId::lfo (0), ids::band (1, "drive"), 0.3f);      same ("a modulation");
    p.modMatrix.addRouting (st::mod::SourceId::macro (0), ids::band (1, "mix"), 0.3f);      same ("a second one");
    p.modMatrix.addRouting (st::mod::SourceId::macro (0), ids::crossover (1), 0.2f);        same ("a modulated crossover");
    p.modMatrix.setRoutingDepth (st::mod::SourceId::macro (0), ids::crossover (1), 0.3f);   same ("its depth");
    p.modMatrix.clearRoutings();                                           same ("no modulation");
    p.addBand (8000.0f);                                                   same ("one band more");
    p.removeBand (0);                                                      same ("one band less");
    p.presets.loadPreset (3);                                              same ("a preset");
    d.setAnalyzerMode (MultibandDisplay::AnalyzerMode::off);               same ("no analyser");
    d.setAnalyzerMode (MultibandDisplay::AnalyzerMode::post);              same ("the analyser again");
    ed.reset();
    p.presets.loadPreset (0);
}
} // namespace

int runPictureTests (StSatProcessor& p)
{
    failed = 0;
    testSpectrumPicture (p);
    testKeptPictures (p);
    return failed;
}
