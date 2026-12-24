#include "Strip.h"
#include "Look.h"
#include "../dsp/Saturation.h"

namespace stsat
{

SatStrip::SatStrip (StSatProcessor& p) : CardView (p), proc (p), spectrum (p.postAnalyzer) { advance (0.0); }

SatStrip::State SatStrip::readState() const
{
    State s;
    auto raw = [this] (const juce::String& id) { return proc.apvts.getRawParameterValue (id)->load(); };
    s.bands = juce::jlimit (1, kMaxBands, proc.getNumBands());
    for (int b = 0; b < s.bands; ++b)
    {
        const auto i = (size_t) b;
        s.drive[i] = raw (ids::band (b, "drive"));
        s.style[i] = juce::roundToInt (raw (ids::band (b, "style")));
        s.on[i] = raw (ids::band (b, "bypass")) < 0.5f && raw (ids::band (b, "mute")) < 0.5f;
        if (b < s.bands - 1) s.crossover[i] = raw (ids::crossover (b));
    }
    return s;
}

bool SatStrip::advance (double dt)
{
    const auto now = readState();
    const bool changed = ! (now == state);
    state = now;
    selected = juce::jlimit (0, state.bands - 1, selected);
    return (getMode() != Mode::small && spectrum.update (dt)) || changed;
}

float SatStrip::edge (int i) const { return i <= 0 ? 0.0f : i >= state.bands ? 1.0f : juce::jlimit (0.0f, 1.0f, st::card::positionOf (state.crossover[(size_t) (i - 1)])); }

void SatStrip::paintPicture (juce::Graphics& g, juce::Rectangle<float> r, Mode mode)
{
    const auto& t = st::Theme::get();
    auto colourOf = [this] (int b) { return look::bandColour (b).withMultipliedAlpha (state.on[(size_t) b] ? 1.0f : 0.35f); };

    if (mode == Mode::small)
    {
        const auto a = r.withTrimmedTop (30.0f).reduced (10.0f, 0.0f).withTrimmedBottom (10.0f);
        const float gap = 6.0f, width = (a.getWidth() - gap * (float) (state.bands - 1)) / (float) state.bands, round = juce::jmin (6.0f, 0.5f * width);
        for (int b = 0; b < state.bands; ++b)
        {
            const auto slot = a.withX (a.getX() + (float) b * (width + gap)).withWidth (width);
            const auto bar = slot.withTop (slot.getBottom() - slot.getHeight() * juce::jlimit (0.08f, 1.0f, state.drive[(size_t) b] / 36.0f));
            const auto c = colourOf (b);
            g.setColour (c.withMultipliedAlpha (0.13f));
            g.fillRoundedRectangle (slot, round);
            g.setGradientFill (juce::ColourGradient (c, 0.0f, bar.getY(), c.withMultipliedAlpha (0.45f), 0.0f, bar.getBottom(), false));
            g.fillRoundedRectangle (bar, juce::jmin (round, 0.5f * bar.getHeight()));
        }
        return;
    }

    const bool open = mode == Mode::open;
    // the spectrum, each band's part in its colour
    juce::ColourGradient hues (colourOf (0), r.getX(), 0.0f, colourOf (state.bands - 1), r.getRight(), 0.0f, false);
    for (int b = 1; b < state.bands; ++b)
    {
        const float x = edge (b), soft = juce::jmin (0.05f, 0.4f * (x - edge (b - 1)), 0.4f * (edge (b + 1) - x));
        hues.addColour (juce::jlimit (0.0, 1.0, (double) (x - soft)), colourOf (b - 1));
        hues.addColour (juce::jlimit (0.0, 1.0, (double) (x + soft)), colourOf (b));
    }
    const auto level = spectrum.line (r.withTrimmedTop (r.getHeight() * 0.3f));
    auto soft = hues;
    soft.multiplyOpacity (0.5f);
    g.setGradientFill (soft);
    g.fillPath (st::card::filled (level, r.getBottom() + 2.0f));
    g.setGradientFill (hues);
    g.strokePath (level, juce::PathStrokeType (1.4f));
    g.setGradientFill (juce::ColourGradient (t.bg1.withAlpha (0.0f), 0.0f, r.getY() + r.getHeight() * 0.6f, t.bg1.withAlpha (0.8f), 0.0f, r.getBottom(), false));
    g.fillRect (r.withTrimmedTop (r.getHeight() * 0.6f));

    // the drive over the bands
    juce::Path line;
    auto y = [&] (int b) { return yOf (state.drive[(size_t) b], r); };
    line.startNewSubPath (r.getX(), y (0));
    for (int b = 1; b < state.bands; ++b)
    {
        const float x = r.getX() + edge (b) * r.getWidth();
        const float bend = juce::jmin (20.0f, 0.07f * r.getWidth(), 0.45f * r.getWidth() * juce::jmin (edge (b) - edge (b - 1), edge (b + 1) - edge (b)));
        st::paint::fadedLine (g, { x, r.getY() }, { x, r.getBottom() }, juce::Colours::white.withAlpha (open && activeHandle() == state.bands + b - 1 ? 0.5f : 0.22f), 1.0f, 0.4f);
        line.lineTo (x - bend, y (b - 1));
        line.cubicTo (x, y (b - 1), x, y (b), x + bend, y (b));
    }
    line.lineTo (r.getRight(), y (state.bands - 1));
    g.setColour (t.curve);
    g.strokePath (line, juce::PathStrokeType (1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    for (int b = 0; b < state.bands; ++b)
    {
        const float x = r.getX() + 0.5f * (edge (b) + edge (b + 1)) * r.getWidth(), width = (edge (b + 1) - edge (b)) * r.getWidth();
        if (width > (open ? 20.0f : 30.0f))
            st::card::pill (g, { x, y (b) }, colourOf (b), ! open || b == selected, open, open && activeHandle() == b);
        const juce::String name (getStyleInfo (state.style[(size_t) b]).name);
        const float w = st::fonts::stringWidth (st::fonts::semibold (12.0f), name);
        if (w < width - 8.0f) st::card::text (g, name, x, y (b) + 23.0f, 12.0f, t.text, juce::Justification::horizontallyCentred);
    }
}

std::vector<st::CardView::Handle> SatStrip::getHandles (juce::Rectangle<float> r) const
{
    std::vector<Handle> handles;
    for (int b = 0; b < state.bands; ++b)
    {
        Handle h;
        h.area = juce::Rectangle<float> (42.0f, 22.0f).withCentre ({ r.getX() + 0.5f * (edge (b) + edge (b + 1)) * r.getWidth(), yOf (proc.apvts.getRawParameterValue (ids::band (b, "drive"))->load(), r) });
        h.name = "Band " + juce::String (b + 1) + " Drive";
        h.y = &proc.bandParam (b, "drive");
        h.yValue = [r] (float y) { return ((r.getY() - y) / r.getHeight() + 0.66f) / 0.46f * 48.0f; };
        h.press = [this, b] { const_cast<SatStrip*> (this)->selected = b; };
        handles.push_back (std::move (h));
    }
    for (int i = 0; i < state.bands - 1; ++i)
    {
        Handle h;
        const float x = r.getX() + juce::jlimit (0.0f, 1.0f, st::card::positionOf (proc.apvts.getRawParameterValue (ids::crossover (i))->load())) * r.getWidth();
        h.area = juce::Rectangle<float> (12.0f, r.getHeight() - 36.0f).withCentre ({ x, r.getCentreY() + 8.0f });
        h.name = "Crossover " + juce::String (i + 1);
        h.x = &proc.param (ids::crossover (i));
        // stays between its neighbours
        const float low = i > 0 ? proc.apvts.getRawParameterValue (ids::crossover (i - 1))->load() * 1.2f : 20.0f;
        const float high = i < state.bands - 2 ? proc.apvts.getRawParameterValue (ids::crossover (i + 1))->load() / 1.2f : 20000.0f;
        h.xValue = [r, low, high] (float px) { return juce::jlimit (juce::jmin (low, high), juce::jmax (low, high), st::card::hzAt ((px - r.getX()) / r.getWidth())); };
        handles.push_back (std::move (h));
    }
    return handles;
}

st::CardView::Heading SatStrip::getHeading() const
{
    return { getStyleInfo (state.style[(size_t) selected]).name, state.bands > 1 ? "Band " + juce::String (selected + 1) + " of " + juce::String (state.bands) : juce::String(),
             look::bandColour (selected), [self = const_cast<SatStrip*> (this)] { self->showStyleMenu(); } };
}

std::vector<st::CardView::KnobSpec> SatStrip::getKnobs() const
{
    auto& p = proc;
    const int b = selected;
    auto db = [] (float v) { return st::card::signedText (v); };
    const auto quiet = st::Theme::get().accent;
    return { { &p.bandParam (b, "drive"), "Drive", {}, false, [] (float v) { return juce::String (v, 1); } }, { &p.bandParam (b, "dyn"), "Dynamics", {}, true }, { &p.bandParam (b, "space_mix"), "Space" },
             { &p.param (ids::mix), "Mix", quiet }, { &p.bandParam (b, "drive_spread"), "Spread", {}, true, db }, { &p.param (ids::outputGain), "Output", quiet, true, db } };
}

void SatStrip::showStyleMenu()
{
    const int band = selected;
    auto m = buildStyleMenu (state.style[(size_t) band]);
    st::showMenu (m, this, [safe = juce::Component::SafePointer<SatStrip> (this), band] (int id)
    {
        if (safe == nullptr || id <= 0) return;
        safe->proc.undoManager.beginNewTransaction ("Style");
        safe->setValue (safe->proc.bandParam (band, "style"), (float) (id - 1));
        safe->tick (0.0);
    }, true);
}

} // namespace stsat
