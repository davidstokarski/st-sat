#include "MultibandDisplay.h"
#include "Look.h"

namespace stsat
{

namespace
{
    constexpr float specMinDb = -84.0f;
    constexpr float backdropFade = 80.0f;   // the display's lower edge melts into the window over this height
    constexpr int windowHeight = 690;       // what the backdrop is drawn for

    float ease (float t) noexcept { t = juce::jlimit (0.0f, 1.0f, t); return t * t * (3.0f - 2.0f * t); }
    constexpr float kLevelMin = -36.0f, kLevelMax = 24.0f;
}

//==============================================================================
/** What st::ModulationBinder and st::ModulationTrails see of a crossover. It lies over the grip, draws nothing and lets the
    mouse through: the display does both. Hidden while its crossover isn't in use. */
class MultibandDisplay::CrossoverZone : public st::ParameterControl, public st::ModulationZones
{
public:
    CrossoverZone (MultibandDisplay& d, int i)
        : ParameterControl (d.proc.param (ids::crossover (i)), &d.proc.undoManager), owner (d), index (i)
    {
        setInterceptsMouseClicks (false, false);
        setWantsKeyboardFocus (false);
    }

    MultibandDisplay& owner;
    const int index;
    Binding binding;
    bool hint = false;
    juce::Colour hintColour;

    int getNumModulationZones() const override { return 1; }
    juce::RangedAudioParameter* getModulationZoneParameter (int) const override { return &param; }
    void setModulationZoneBinding (int, Binding b) override { binding = std::move (b); }
    void setModulationZoneHint (int, bool show, juce::Colour c) override
    {
        if (show == hint && (! show || c == hintColour)) return;
        hint = show;
        if (show) hintColour = c;
        ++owner.overlayVersion;
        owner.repaint();
    }
    juce::Point<float> getModulationZoneAnchor (int) const override
    {
        return owner.gripBounds (index).getCentre().translated (0.0f, 12.0f) - getPosition().toFloat();
    }
    juce::Rectangle<float> getModulationZoneBounds (int) const override { return getLocalBounds().toFloat(); }

    void showMenu()
    {
        showContextMenuFor (param, [this] (juce::PopupMenu& m) { m.addItem ("Enter value...", [this] { owner.typeCrossover (index); }); },
                            [this] (juce::PopupMenu& m) { if (binding.addMenuItems) binding.addMenuItems (m); }, [this] { resetToDefault(); });
    }

    /** As one gesture and undo step, between its neighbours. */
    void setHz (float hz) { setNormalisedAsGesture (param.convertTo0to1 (owner.proc.orderCrossover (index, hz))); }
    void resetToDefault() override { setHz (param.convertFrom0to1 (param.getDefaultValue())); }

private:
    void valueChanged() override {}
};

MultibandDisplay::MultibandDisplay (StSatProcessor& p)
    : proc (p), spectrum (p)
{
    setOpaque (false);
    spectrum.setLowestShownDb (specMinDb);
    for (int i = 0; i < kMaxCrossovers; ++i)
        xoverPos[(size_t) i].snap (crossover (i));
    for (int i = 0; i < kMaxCrossovers; ++i)
    {
        zones[(size_t) i] = std::make_unique<CrossoverZone> (*this, i);
        addChildComponent (*zones[(size_t) i]);
    }
    clock = std::make_unique<st::FrameClock> (*this, [this] (double dt) { frame (dt); });
}

MultibandDisplay::~MultibandDisplay() { endDrag(); }

void MultibandDisplay::setAnalyzerMode (AnalyzerMode m)
{
    analyzerMode = m;
    spectrum.setActive (m != AnalyzerMode::off);
    spectrum.setWantsInput (m == AnalyzerMode::preAndPost);
    proc.preAnalyzer.setActive (false);    // the display reads its own taps; nothing else empties these FIFOs
    proc.postAnalyzer.setActive (false);
    raster.update (spectrum, spectrumLook());
    repaint();
}

//==============================================================================
float MultibandDisplay::xForHz (float hz) const noexcept
{
    return plot.getX() + plot.getWidth() * std::log (hz / minHz) / std::log (maxHz / minHz);
}

float MultibandDisplay::hzForX (float x) const noexcept
{
    const float t = juce::jlimit (0.0f, 1.0f, (x - plot.getX()) / plot.getWidth());
    return minHz * std::pow (maxHz / minHz, t);
}

// Band handles show / set the band's output Level: +24 dB at the top of travel, -36 dB at the bottom.
float MultibandDisplay::yForDrive (float db) const noexcept
{
    const float t = juce::jlimit (0.0f, 1.0f, (db - kLevelMin) / (kLevelMax - kLevelMin));
    return handleBottom + (handleTop - handleBottom) * t;
}

void MultibandDisplay::setHandleRange (float topY, float bottomY)
{
    if (juce::exactlyEqual (topY, handleTop) && juce::exactlyEqual (bottomY, handleBottom)) return;
    // the handles move with the range rather than chasing it
    const float k = (bottomY - topY) / juce::jmax (1.0f, handleBottom - handleTop);
    for (auto& y : handleY) y.snap (topY + (y.current - handleTop) * k);
    handleTop = topY;
    handleBottom = bottomY;
    repaint();
}

float MultibandDisplay::driveForY (float y) const noexcept
{
    const float t = juce::jlimit (0.0f, 1.0f, (handleBottom - y) / juce::jmax (1.0f, handleBottom - handleTop));
    return kLevelMin + (kLevelMax - kLevelMin) * t;
}

float MultibandDisplay::crossover (int i) const
{
    return proc.apvts.getRawParameterValue (ids::crossover (i))->load();
}

juce::Range<float> MultibandDisplay::getBandXRange (int b) const
{
    const int nb = numBands();
    const float x0 = b == 0 ? plot.getX() : xForHz (xoverPos[(size_t) b - 1].current);
    const float x1 = b >= nb - 1 ? plot.getRight() : xForHz (xoverPos[(size_t) b].current);
    return { x0, juce::jmax (x0 + 1.0f, x1) };
}

float MultibandDisplay::getBandCentreX (int band) const
{
    return getBandXRange (juce::jlimit (0, juce::jmax (0, numBands() - 1), band)).getStart()
         + getBandXRange (juce::jlimit (0, juce::jmax (0, numBands() - 1), band)).getLength() * 0.5f;
}

int MultibandDisplay::bandAtX (float x) const
{
    const int nb = numBands();
    for (int b = 0; b < nb - 1; ++b)
        if (x < getBandXRange (b).getEnd()) return b;
    return nb - 1;
}

juce::Rectangle<float> MultibandDisplay::handleBounds (int b) const
{
    return juce::Rectangle<float> (60.0f, 24.0f).withCentre ({ getBandCentreX (b), handleY[(size_t) b].current });
}

juce::Rectangle<float> MultibandDisplay::gripBounds (int i) const
{
    const float x = xForHz (xoverPos[(size_t) i].current);
    return juce::Rectangle<float> (26.0f, 30.0f).withCentre ({ x, lineY (x) });
}

/** The crossover's frequency, above its grip. */
juce::Rectangle<float> MultibandDisplay::bubbleBounds (int i, float width) const
{
    const auto c = gripBounds (i).getCentre();
    return juce::Rectangle<float> (width, 20.0f).withCentre ({ juce::jlimit (width * 0.5f + 4.0f, plot.getRight() - width * 0.5f - 4.0f, c.x), c.y - 28.5f });
}

float MultibandDisplay::easeWidth (int i) const
{
    // narrow bands keep a level stretch around their handle
    return juce::jmin (56.0f, 0.4f * getBandXRange (i).getLength(), 0.4f * getBandXRange (i + 1).getLength());
}

float MultibandDisplay::lineY (float x) const
{
    float y = handleY[0].current;
    for (int i = 0; i < numBands() - 1; ++i)
    {
        const float w = juce::jmax (1.0f, easeWidth (i)), from = xForHz (xoverPos[(size_t) i].current) - w;
        if (x <= from) break;
        y += (handleY[(size_t) i + 1].current - y) * ease ((x - from) / (2.0f * w));
    }
    return y;
}

MultibandDisplay::Hit MultibandDisplay::hitTestAt (juce::Point<float> p) const
{
    if (! plot.contains (p)) return {};
    const int nb = numBands();

    for (int i = 0; i < nb - 1; ++i)
    {
        const auto& m = xoverMod[(size_t) i];
        if (m.active && p.x > m.lo - 5.0f && p.x < m.hi + 5.0f && std::abs (p.y - m.y) < 3.5f
            && std::abs (p.x - xForHz (xoverPos[(size_t) i].current)) >= 5.0f)
            return { Target::crossoverDepth, i };
    }

    for (int b = 0; b < nb; ++b)
        if (handleBounds (b).expanded (4.0f).contains (p))
            return { Target::handle, b };

    for (int i = 0; i < nb - 1; ++i)
    {
        const auto g = gripBounds (i);
        if (g.expanded (3.0f).contains (p) || std::abs (g.getCentreX() - p.x) < 5.0f)
            return { Target::crossover, i };
    }

    return { Target::bandBody, bandAtX (p.x) };
}

//==============================================================================
void MultibandDisplay::resized()
{
    plot = getLocalBounds().toFloat();
    raster.setGeometry (plot.withTrimmedTop (48.0f), minHz, maxHz, specMinDb);
    for (int b = 0; b < kMaxBands; ++b)
        handleY[(size_t) b].snap (yForDrive (proc.apvts.getRawParameterValue (ids::band (b, "level"))->load()));
    updateZones();
    updateCrossoverModulation();
}

//==============================================================================
void MultibandDisplay::updateZones()
{
    for (int i = 0; i < kMaxCrossovers; ++i)
    {
        auto& z = *zones[(size_t) i];
        const bool used = i < numBands() - 1;
        if (used) z.setBounds (gripBounds (i).toNearestInt());
        z.setVisible (used);
    }
}

juce::Rectangle<float> MultibandDisplay::modulationBounds (const CrossoverModulation& m) const
{
    if (! m.active) return {};
    const float top = plot.getY() + 43.0f;
    return juce::Rectangle<float>::leftTopRightBottom (m.lo, top, m.hi, m.y + 34.0f).expanded (70.0f, 2.0f)   // the bar and the depth's text
             .getUnion ({ m.now - 5.0f, top, 10.0f, juce::jmax (1.0f, handleBottom + 10.0f - top) });
}

/** Reads where the modulated crossovers are and repaints what moved. */
bool MultibandDisplay::updateCrossoverModulation()
{
    bool changed = false;
    float below = 0.0f;   // the split below, in Hz: the engine keeps them in order (Engine::setGlobal)
    int row = 0;
    for (int i = 0; i < kMaxCrossovers; ++i)
    {
        auto& z = *zones[(size_t) i];
        auto& param = z.getParameter();
        CrossoverModulation m;
        if (i < numBands() - 1 && z.binding.display)
        {
            const auto d = z.binding.display (param.getValue());
            const float now = juce::jmax (d.active ? param.convertFrom0to1 (d.current) : crossover (i), below * st::dsp::Crossover::kMinNeighbourRatio);
            below = now;
            if (d.active)
            {
                m.active = true;
                m.lo = xForHz (param.convertFrom0to1 (d.lo));
                m.hi = xForHz (param.convertFrom0to1 (d.hi));
                m.now = juce::jmin (plot.getRight(), xForHz (now));
                m.y = plot.getY() + 48.5f + 6.0f * (float) (row++ % 2);   // neighbours' bars lie side by side
                m.colour = d.colour.isTransparent() ? st::Theme::get().modulation : d.colour;
                const auto routed = proc.modMatrix.getRoutingsForTarget (param.getParameterID());
                m.depthPercent = routed.empty() ? 0 : juce::roundToInt (routed.front().depth * 100.0f);
            }
        }

        auto& old = xoverMod[(size_t) i];
        auto moved = [] (float a, float b) { return std::abs (a - b) > 0.2f; };
        if (m.active != old.active || m.colour != old.colour || m.depthPercent != old.depthPercent
            || moved (m.lo, old.lo) || moved (m.hi, old.hi) || moved (m.now, old.now) || moved (m.y, old.y))
        {
            for (auto* s : { &old, &m })
                if (s->active) repaint (modulationBounds (*s).getSmallestIntegerContainer());
            old = m;
            changed = true;
        }
    }
    return changed;
}

void MultibandDisplay::drawCrossoverModulation (juce::Graphics& g)
{
    const auto& t = st::Theme::get();
    for (int i = 0; i < numBands() - 1; ++i)
    {
        const auto& m = xoverMod[(size_t) i];
        if (! m.active) continue;

        // where the split is now
        const float top = plot.getY() + 43.0f, bottom = juce::jmax (handleBottom + 10.0f, top + 1.0f);
        for (const auto& [width, alpha] : { std::pair { 5.0f, 0.12f }, std::pair { 1.3f, 0.8f } })
        {
            juce::ColourGradient fade (m.colour.withAlpha (0.0f), 0.0f, top, m.colour.withAlpha (0.0f), 0.0f, bottom, false);
            fade.addColour (0.12, m.colour.withAlpha (alpha));
            fade.addColour (0.70, m.colour.withAlpha (alpha * 0.7f));
            g.setGradientFill (fade);
            g.fillRect (juce::Rectangle<float> (m.now - 0.5f * width, top, width, bottom - top));
        }

        // how far it goes
        const bool on = (hover.target == Target::crossoverDepth && hover.index == i) || (drag.target == Target::crossoverDepth && drag.index == i);
        const auto bar = juce::Rectangle<float>::leftTopRightBottom (m.lo, m.y - 1.1f, juce::jmax (m.lo + 2.2f, m.hi), m.y + 1.1f);
        if (on)
        {
            g.setColour (m.colour.withAlpha (0.28f));
            g.fillRoundedRectangle (bar.expanded (1.3f), 2.4f);
        }
        g.setColour (m.colour.withAlpha (on ? 1.0f : 0.8f));
        g.fillRoundedRectangle (bar, 1.1f);
        g.setColour (t.silkMark);
        g.fillEllipse (juce::Rectangle<float> (4.4f, 4.4f).withCentre ({ juce::jlimit (bar.getX(), bar.getRight(), m.now), m.y }));

        if (on)
        {
            const auto txt = "Depth " + juce::String (m.depthPercent) + "%";
            g.setFont (st::fonts::semibold (11.5f));
            const float w = st::fonts::stringWidth (g.getCurrentFont(), txt) + 16.0f;
            const float x = juce::jlimit (plot.getX() + w * 0.5f + 4.0f, plot.getRight() - w * 0.5f - 4.0f, bar.getCentreX());
            const auto bubble = juce::Rectangle<float> (w, 20.0f).withCentre ({ x, m.y + 20.0f });
            g.setColour (t.bg1.withAlpha (0.92f));
            g.fillRoundedRectangle (bubble, 6.0f);
            g.setColour (juce::Colours::white.withAlpha (0.12f));
            g.drawRoundedRectangle (bubble.reduced (0.4f), 6.0f, 0.8f);
            g.setColour (t.text);
            g.drawText (txt, bubble, juce::Justification::centred, false);
        }
    }
}

//==============================================================================
int MultibandDisplay::crossoverForDrop (juce::Point<float> p) const
{
    // the whole line takes a source, with some room at its sides
    if (p.y < plot.getY() + 43.0f || p.y > handleBottom + 24.0f) return -1;
    int best = -1;
    float nearest = 16.0f;
    for (int i = 0; i < numBands() - 1; ++i)
        if (const float d = std::abs (xForHz (xoverPos[(size_t) i].current) - p.x); d < nearest) { nearest = d; best = i; }
    return best;
}

void MultibandDisplay::setDropTarget (int i)
{
    if (i == dropTarget) return;
    dropTarget = i;
    ++overlayVersion;
    repaint();
}

bool MultibandDisplay::isInterestedInDragSource (const SourceDetails& d)
{
    int source = 0;
    juce::Colour c;
    return numBands() > 1 && zones[0]->binding.dropped != nullptr && st::Knob::parseModulationDrag (d.description, source, c);
}

void MultibandDisplay::itemDragEnter (const SourceDetails& d) { itemDragMove (d); }
void MultibandDisplay::itemDragMove (const SourceDetails& d)  { setDropTarget (crossoverForDrop (d.localPosition.toFloat())); }
void MultibandDisplay::itemDragExit (const SourceDetails&)    { setDropTarget (-1); }

void MultibandDisplay::itemDropped (const SourceDetails& d)
{
    const int i = crossoverForDrop (d.localPosition.toFloat());
    setDropTarget (-1);
    int source = 0;
    juce::Colour c;
    if (i >= 0 && st::Knob::parseModulationDrag (d.description, source, c))
        if (auto fn = zones[(size_t) i]->binding.dropped) fn (source);
}

void MultibandDisplay::frame (double dt)
{
    bool changed = false;

    if (spectrum.update (dt)) repaint (raster.update (spectrum, spectrumLook()));

    for (int b = 0; b < kMaxBands; ++b)
    {
        const auto i = (size_t) b;
        handleY[i].setTarget (yForDrive (proc.apvts.getRawParameterValue (ids::band (b, "level"))->load()));
        changed |= handleY[i].tick (dt, drag.index == b && drag.target == Target::handle ? 60.0f : 18.0f);

        const bool hov = hover.index == b && (hover.target == Target::handle || hover.target == Target::bandBody);
        hoverAmt[i].setTarget (hov ? 1.0f : 0.0f);
        changed |= hoverAmt[i].tick (dt, 16.0f);
        selectAmt[i].setTarget (b == selected ? 1.0f : 0.0f);
        changed |= selectAmt[i].tick (dt, 10.0f);
    }

    for (int i = 0; i < kMaxCrossovers; ++i)
    {
        const bool on = dropTarget == i || (hover.target == Target::crossover && hover.index == i) || (drag.target == Target::crossover && drag.index == i);
        xoverHover[(size_t) i].setTarget (on ? 1.0f : 0.0f);
        changed |= xoverHover[(size_t) i].tick (dt, 18.0f);
        xoverPos[(size_t) i].setTarget (crossover (i));
        changed |= xoverPos[(size_t) i].tick (dt, drag.target == Target::crossover ? 80.0f : 20.0f);
    }

    hintAlpha.setTarget (numBands() == 1 && hover.target == Target::bandBody ? 1.0f : 0.0f);
    changed |= hintAlpha.tick (dt, 8.0f);

    // State that isn't animated (band count, styles, bypass, modulation dots) is looked at four times a second.
    sinceCheck += dt;
    const int nb = numBands();
    if (nb != lastBandCount) { st::WheelTurn::endAny(); valueEntry = {}; }      // its band or crossover may be another one now
    if (entry != nullptr) entry->setBounds (bubbleBounds (typed, 72.0f).toNearestInt());
    if (nb != lastBandCount || drag.target != Target::none) { lastBandCount = nb; changed = true; }

    updateZones();
    updateCrossoverModulation();

    if (onFrame) onFrame (dt);

    if (sinceCheck > 0.25)
    {
        sinceCheck = 0.0;
        const auto now = describeOverlay();
        if (now != overlayState) { overlayState = now; changed = true; }
    }
    if (changed) { ++overlayVersion; repaint(); }
}

void MultibandDisplay::forgetPictures()
{
    overlay.clear();
    backdrop = backdropSmall = {};
    raster.forget();
}

juce::String MultibandDisplay::describeOverlay() const
{
    juce::String s;
    for (int b = 0; b < numBands(); ++b)
        for (const char* id : { "bypass", "mute", "style" })
            s << proc.apvts.getRawParameterValue (ids::band (b, id))->load() << ' ';
    for (int i = 0; i < numBands() - 1; ++i) s << crossover (i) << ' ';
    for (const auto& r : proc.modMatrix.getRoutings())
    {
        const int source = proc.modMatrix.getSourceIndex (r.source);
        s << r.targetId.upToFirstOccurrenceOf ("_", false, false) << ' ' << source << ' ' << proc.modMatrix.getSourceColour (source).toString() << ' ';
    }
    return s;
}

//==============================================================================
void MultibandDisplay::paint (juce::Graphics& g)
{
    drawBackdrop (g, false);
    drawSpectrum (g, false);
    drawCrossoverModulation (g);
    overlay.draw (g, *this, getLocalBounds(), overlayVersion, [this] (juce::Graphics& p) { drawOverlay (p); });
}

void MultibandDisplay::drawOverlay (juce::Graphics& g)
{
    drawCrossoverLines (g);
    drawLevelLine (g);
    drawGrips (g);
    drawHandles (g);
    drawModDots (g);

    if (hintAlpha.current > 0.01f)
    {
        const auto& t = st::Theme::get();
        g.setFont (st::fonts::medium (12.5f));
        g.setColour (t.text.withAlpha (0.55f * hintAlpha.current));
        g.drawText ("Double-click to add a band", juce::Rectangle<float> (plot.getX(), handleTop - 34.0f, plot.getWidth(), 18.0f),
                    juce::Justification::centred, false);
    }
}

void MultibandDisplay::paintBehindGlass (juce::Graphics& g)
{
    drawBackdrop (g, true);
    drawSpectrum (g, true);
    drawCrossoverLines (g);
}

void MultibandDisplay::paintBackdrop (juce::Graphics& g, juce::Rectangle<float> w)
{
    const auto& t = st::Theme::get();
    const float header = w.getHeight() * 0.0626f, end = w.getHeight() * 0.942f;
    juce::ColourGradient grad (t.displayTop, 0.0f, w.getY() + header, t.bg0.darker (0.12f), 0.0f, w.getY() + end, false);
    grad.addColour (0.42, t.bg1);
    grad.addColour (0.75, t.bg0);
    g.setGradientFill (grad);
    g.fillRect (w);
}

void MultibandDisplay::drawBackdrop (juce::Graphics& g, bool small)
{
    const float scale = juce::jmax (1.0f, g.getInternalContext().getPhysicalPixelScaleFactor());
    const int w = juce::roundToInt (plot.getWidth() * scale), h = juce::roundToInt (plot.getHeight() * scale);
    if (backdrop.isNull() || backdrop.getWidth() != w || backdrop.getHeight() != h || std::abs (scale - backdropScale) > 0.01f)
    {
        backdropScale = scale;
        backdropSmall = {};
        backdrop = juce::Image (juce::Image::ARGB, juce::jmax (1, w), juce::jmax (1, h), true);
        {
            juce::Graphics bg (backdrop);
            bg.addTransform (juce::AffineTransform::scale (scale));
            paintBackdrop (bg, plot.withHeight ((float) windowHeight));
        }
        // a trace of noise so the long, dark gradient shows no bands, and the fade at the lower edge
        juce::Random rng (0x5717);
        juce::Image::BitmapData bd (backdrop, juce::Image::BitmapData::readWrite);
        for (int y = 0; y < bd.height; ++y)
        {
            const float a = juce::jlimit (0.0f, 1.0f, ((float) bd.height - ((float) y + 0.5f)) / (backdropFade * scale));
            for (int x = 0; x < bd.width; ++x)
            {
                auto* p = reinterpret_cast<juce::PixelARGB*> (bd.getPixelPointer (x, y));
                const float n = rng.nextFloat() + rng.nextFloat() - 0.5f;
                auto v = [&] (juce::uint8 c) { return (juce::uint8) juce::jlimit (0, 255, (int) std::floor (((float) c + n) * a + 0.5f * (1.0f - a))); };
                p->setARGB ((juce::uint8) juce::roundToInt (255.0f * a), v (p->getRed()), v (p->getGreen()), v (p->getBlue()));
            }
        }
    }
    g.setOpacity (1.0f);
    if (! small) { g.drawImage (backdrop, plot, juce::RectanglePlacement::stretchToFit); return; }

    constexpr int down = 4;   // st::FrostPane's
    if (backdropSmall.isNull())
    {
        backdropSmall = juce::Image (juce::Image::ARGB, getWidth() / down + 1, getHeight() / down + 1, true, juce::SoftwareImageType());
        juce::Graphics sg (backdropSmall);
        sg.addTransform (juce::AffineTransform::scale (1.0f / (float) down));
        sg.drawImage (backdrop, plot, juce::RectanglePlacement::stretchToFit);
    }
    g.drawImageTransformed (backdropSmall, juce::AffineTransform::scale ((float) down));
}

SpectrumRaster::Look MultibandDisplay::spectrumLook() const
{
    const auto& t = st::Theme::get();
    SpectrumRaster::Look look;
    look.line = t.spectrum;
    look.body = t.spectrum.interpolatedWith (t.bg1, 0.4f);
    for (int b = 0; b < kMaxBands; ++b) look.bands[(size_t) b] = look::bandColour (b);
    look.input = analyzerMode == AnalyzerMode::preAndPost;
    return look;
}

void MultibandDisplay::drawSpectrum (juce::Graphics& g, bool small)
{
    if (analyzerMode == AnalyzerMode::off) return;
    if (small) raster.drawSmall (g, spectrum, spectrumLook());
    else       raster.draw (g, spectrum, spectrumLook(), st::paint::onPixelGrid (g, *this, raster.getArea()));
}

void MultibandDisplay::drawCrossoverLines (juce::Graphics& g)
{
    for (int i = 0; i < numBands() - 1; ++i)
    {
        // fades in below the header and away downwards
        const float a = 1.0f + 0.9f * xoverHover[(size_t) i].current;
        const float x = xForHz (xoverPos[(size_t) i].current), top = plot.getY() + 43.0f, bottom = juce::jmax (handleBottom + 10.0f, top + 1.0f);
        const auto white = juce::Colours::white;
        juce::ColourGradient fade (white.withAlpha (0.0f), 0.0f, top, white.withAlpha (0.0f), 0.0f, bottom, false);
        fade.addColour (0.15, white.withAlpha (0.34f * a));
        fade.addColour (0.70, white.withAlpha (0.22f * a));
        g.setGradientFill (fade);
        g.fillRect (juce::Rectangle<float> (x - 0.5f, top, 1.0f, bottom - top));
    }
}

juce::Colour MultibandDisplay::handleColour (int b) const
{
    const bool off = proc.apvts.getRawParameterValue (ids::band (b, "bypass"))->load() > 0.5f
                  || proc.apvts.getRawParameterValue (ids::band (b, "mute"))->load() > 0.5f;
    return off ? st::Theme::get().textFaint.withMultipliedAlpha (0.75f) : look::bandColour (b);
}

void MultibandDisplay::drawLevelLine (juce::Graphics& g)
{
    const auto& t = st::Theme::get();
    const int nb = numBands();
    juce::Path line;
    line.preallocateSpace (1200);
    line.startNewSubPath (plot.getX(), lineY (plot.getX()));
    for (float x = plot.getX() + 3.0f; x < plot.getRight() + 3.0f; x += 3.0f) line.lineTo (x, lineY (x));

    // soft shadow just below
    const auto below = juce::AffineTransform::translation (0.0f, 2.0f);
    for (const auto& [width, alpha] : { std::pair { 8.5f, 0.10f }, std::pair { 6.0f, 0.13f }, std::pair { 3.6f, 0.18f } })
    {
        g.setColour (juce::Colours::black.withAlpha (alpha));
        g.strokePath (line, juce::PathStrokeType (width, juce::PathStrokeType::curved), below);
    }

    // warm white, with a little of each band's colour around its handle
    auto isOff = [this] (int b) { return handleColour (b) != look::bandColour (b); };
    juce::ColourGradient ink (t.curve.withAlpha (isOff (0) ? 0.45f : 1.0f), plot.getX(), 0.0f, t.curve.withAlpha (isOff (nb - 1) ? 0.45f : 1.0f), plot.getRight(), 0.0f, false);
    for (int b = 0; b < nb; ++b)
    {
        const bool off = isOff (b);
        const float tint = 0.36f - 0.14f * selectAmt[(size_t) b].current;
        ink.addColour (juce::jlimit (0.001, 0.999, (double) ((getBandCentreX (b) - plot.getX()) / plot.getWidth())),
                       t.curve.interpolatedWith (handleColour (b).withAlpha (1.0f), tint).withAlpha (off ? 0.45f : 1.0f));
    }
    g.setGradientFill (ink);
    g.strokePath (line, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved));
}

void MultibandDisplay::drawGrips (juce::Graphics& g)
{
    const auto& t = st::Theme::get();
    for (int i = 0; i < numBands() - 1; ++i)
    {
        const float a = xoverHover[(size_t) i].current;
        const auto c = gripBounds (i).getCentre();
        const auto grip = juce::Rectangle<float> (19.5f, 21.0f).withCentre (c);

        // a source is being dragged: this takes it
        const auto& zone = *zones[(size_t) i];
        if (zone.hint)
        {
            g.setColour (zone.hintColour.withAlpha (dropTarget == i ? 0.45f : 0.2f));
            g.fillRoundedRectangle (grip.expanded (5.0f), 11.0f);
        }

        st::paint::softShadow (g, grip.translated (0.0f, 1.5f), 6.4f, 4.0f, 0.4f);
        g.setColour (t.bg2.interpolatedWith (t.bg4, 0.6f * a));
        g.fillRoundedRectangle (grip, 6.4f);
        g.setColour (juce::Colours::white.withAlpha (0.2f + 0.2f * a));
        g.drawRoundedRectangle (grip.reduced (0.4f), 6.0f, 0.8f);

        juce::Path tent;
        tent.startNewSubPath (c.x - 4.8f, c.y - 4.0f);
        tent.lineTo (c.x + 4.8f, c.y - 4.0f);
        for (float s : { -1.0f, 1.0f })
        {
            tent.startNewSubPath (c.x, c.y - 4.0f);
            tent.cubicTo (c.x, c.y + 0.8f, c.x + s * 2.0f, c.y + 3.2f, c.x + s * 4.4f, c.y + 4.8f);
        }
        g.setColour (t.textDim.interpolatedWith (t.text, 0.35f + 0.65f * a));
        g.strokePath (tent, juce::PathStrokeType (1.15f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        if (a > 0.02f)
        {
            const auto txt = st::params::formatHz (crossover (i));
            g.setFont (st::fonts::semibold (11.5f));
            const float w = st::fonts::stringWidth (g.getCurrentFont(), txt) + 16.0f;
            const auto bubble = bubbleBounds (i, w);
            g.setColour (t.bg1.withAlpha (0.92f * a));
            g.fillRoundedRectangle (bubble, 6.0f);
            g.setColour (juce::Colours::white.withAlpha (0.12f * a));
            g.drawRoundedRectangle (bubble.reduced (0.4f), 6.0f, 0.8f);
            g.setColour (t.text.withAlpha (a));
            g.drawText (txt, bubble, juce::Justification::centred, false);
        }
    }
}

void MultibandDisplay::drawHandles (juce::Graphics& g)
{
    const auto& t = st::Theme::get();
    const int nb = numBands();

    for (int b = 0; b < nb; ++b)
    {
        const auto i = (size_t) b;
        const float sel = selectAmt[i].current, hov = hoverAmt[i].current;
        const auto centre = handleBounds (b).getCentre();
        const bool bypassed = proc.apvts.getRawParameterValue (ids::band (b, "bypass"))->load() > 0.5f;
        const bool muted = proc.apvts.getRawParameterValue (ids::band (b, "mute"))->load() > 0.5f;
        const bool dragging = drag.index == b && (drag.target == Target::handle || drag.target == Target::bandBody);
        const auto colour = handleColour (b);

        // the pill: outlined, filled while selected; it slims down when its band gets very narrow
        const float room = getBandXRange (b).getLength();
        const auto pill = juce::Rectangle<float> (juce::jlimit (24.0f, 48.0f, room - 16.0f), 17.6f).withCentre (centre);
        const float r = pill.getHeight() * 0.5f;
        st::paint::softShadow (g, pill.translated (0.0f, 2.0f), r, 5.0f, 0.5f);
        g.setColour (t.bg1.interpolatedWith (t.bg2, 0.6f));
        g.fillRoundedRectangle (pill, r);
        g.setColour (colour.withMultipliedAlpha (juce::jmin (0.5f, 0.28f * sel + 0.10f * hov + (dragging ? 0.10f : 0.0f))));
        g.fillRoundedRectangle (pill, r);
        g.setColour (colour.withMultipliedAlpha (juce::jmin (1.0f, 0.6f + 0.4f * sel + 0.25f * hov)));
        g.drawRoundedRectangle (pill, r, 1.1f + 0.35f * sel);
        const float dash = juce::jmin (8.0f, pill.getWidth() * 0.22f);
        g.setColour (bypassed || muted ? colour : colour.interpolatedWith (t.curve, sel));
        g.fillRoundedRectangle (juce::Rectangle<float> (dash * 2.0f + 1.6f, 1.6f).withCentre (centre), 0.8f);

        // the style's name, or the value while dragging; a name with no room waits until its band is selected or pointed at
        const auto name = juce::String (getStyleInfo ((int) proc.apvts.getRawParameterValue (ids::band (b, "style"))->load()).name);
        const auto txt = dragging ? proc.bandParam (b, "level").getCurrentValueAsText() : name;
        g.setFont (sel > 0.5f || dragging ? st::fonts::semibold (12.0f) : st::fonts::medium (12.0f));
        const bool fits = st::fonts::stringWidth (g.getCurrentFont(), name) < room - 6.0f;
        const float alpha = fits || dragging ? 1.0f : juce::jmax (sel, hov);
        if (alpha > 0.02f)
        {
            const auto ink = t.textFaint.interpolatedWith (t.text.withAlpha (0.92f), juce::jmax (sel, 0.7f * hov, dragging ? 1.0f : 0.0f));
            g.setColour (ink.withMultipliedAlpha (alpha));
            g.drawText (txt, juce::Rectangle<float> (180.0f, 16.0f).withCentre (centre.translated (0.0f, 20.5f)), juce::Justification::centred, false);
        }

        if (bypassed || muted)
        {
            g.setFont (st::fonts::medium (11.0f));
            g.setColour (t.textFaint);
            g.drawText (bypassed ? "Off" : "Muted", juce::Rectangle<float> (80.0f, 14.0f).withCentre (centre.translated (0.0f, -19.0f)), juce::Justification::centred, false);
        }
    }
}

void MultibandDisplay::drawModDots (juce::Graphics& g)
{
    // One dot per routed modulation source, along the top of the band it affects.
    const int nb = numBands();
    const auto routings = proc.modMatrix.getRoutings();

    for (int b = 0; b < nb; ++b)
    {
        const auto prefix = "b" + juce::String (b + 1) + "_";
        juce::Array<int> sources;
        for (auto& r : routings)
            if (r.targetId.startsWith (prefix))
                sources.addIfNotAlreadyThere (proc.modMatrix.getSourceIndex (r.source));

        if (sources.isEmpty()) continue;
        const float x0 = getBandCentreX (b) - (float) (sources.size() - 1) * 5.0f;
        for (int k = 0; k < sources.size(); ++k)
        {
            const auto c = proc.modMatrix.getSourceColour (sources[k]);
            const juce::Point<float> p (x0 + (float) k * 10.0f, plot.getY() + 62.0f);
            g.setColour (c.withAlpha (0.25f));
            g.fillEllipse (juce::Rectangle<float> (13.0f, 13.0f).withCentre (p));
            g.setColour (c);
            g.fillEllipse (juce::Rectangle<float> (8.0f, 8.0f).withCentre (p));
        }
    }
}

//==============================================================================
/** What the wheel is turning, as long as the pointer rests, or else what is under it. */
MultibandDisplay::Hit MultibandDisplay::turnedOrAt (const juce::MouseEvent& e)
{
    if (! wheel.goesOn (e)) { turned = hitTestAt (e.position); turnedAtY = e.position.y; }
    return turned;
}

void MultibandDisplay::mouseMove (const juce::MouseEvent& e)
{
    const auto h = turnedOrAt (e);
    if (h.target != hover.target || h.index != hover.index)
    {
        if (h.target == Target::crossoverDepth || hover.target == Target::crossoverDepth) repaint();
        hover = h;
        setMouseCursor (h.target == Target::crossover || h.target == Target::crossoverDepth ? juce::MouseCursor::LeftRightResizeCursor
                      : h.target == Target::handle ? juce::MouseCursor::UpDownResizeCursor
                      : juce::MouseCursor::NormalCursor);
    }
}

void MultibandDisplay::mouseExit (const juce::MouseEvent&)
{
    if (hover.target == Target::crossoverDepth) repaint();
    hover = {};
}

void MultibandDisplay::mouseDown (const juce::MouseEvent& e)
{
    if (e.getNumberOfClicks() < 3) st::ValueEntry::closeAny();     // a level that is still being typed comes before this
    st::WheelTurn::endAny();
    drag = hitTestAt (e.position);
    trail.begin (e);
    dragParam = nullptr;
    if (drag.target == Target::none) return;

    if (drag.target == Target::crossover || drag.target == Target::crossoverDepth)
    {
        auto& zone = *zones[(size_t) drag.index];
        if (e.mods.isPopupMenu()) { drag = {}; zone.showMenu(); return; }
        if (drag.target == Target::crossoverDepth)
        {
            // away from the grip = more. A range to both sides is taken by either end; one to a single side ends at the depth itself.
            const auto& m = xoverMod[(size_t) drag.index];
            const float centre = xForHz (crossover (drag.index));
            const bool bothSides = m.lo < centre - 1.0f && m.hi > centre + 1.0f;
            depthSign = bothSides && (e.position.x < centre) != (m.depthPercent < 0) ? -1.0f : 1.0f;
            valueDrag.begin (*this, e, 0.5f, plot.getWidth(), st::ValueDrag::Axis::horizontal, false);
            if (zone.binding.depthBegin) zone.binding.depthBegin();
            return;
        }
        if (e.mods.isCommandDown() || e.mods.isAltDown()) { drag = {}; zone.resetToDefault(); return; }      // like the knobs
        proc.undoManager.beginNewTransaction ("Move crossover");
        dragParam = &proc.param (ids::crossover (drag.index));
        dragStartValue = crossover (drag.index);
        dragParam->beginChangeGesture();
        return;
    }

    if (selected != drag.index)
    {
        selected = drag.index;
        if (onBandSelected) onBandSelected (selected);
    }

    if (e.mods.isPopupMenu())
    {
        if (drag.target == Target::handle && onLevelMenu) onLevelMenu (e);
        drag = {};
        return;
    }

    proc.undoManager.beginNewTransaction ("Band level");
    if (drag.target == Target::handle && (e.mods.isCommandDown() || e.mods.isAltDown()))   // like the knobs
    {
        auto& p = proc.bandParam (drag.index, "level");
        p.beginChangeGesture();
        p.setValueNotifyingHost (p.getDefaultValue());
        p.endChangeGesture();
        drag = {};
        return;
    }
    dragParam = &proc.bandParam (drag.index, "level");
    dragStartValue = dragParam->convertFrom0to1 (dragParam->getValue());
    dragParam->beginChangeGesture();
    if (drag.target == Target::bandBody) valueDrag.begin (*this, e, dragParam->getValue(), st::feel::pixelsFor (*dragParam));
}

void MultibandDisplay::mouseDrag (const juce::MouseEvent& e)
{
    if (drag.target == Target::crossoverDepth)
    {
        valueDrag.move (e);
        if (auto& fn = zones[(size_t) drag.index]->binding.depthDrag) fn (depthSign * valueDrag.getLastStep());
        updateCrossoverModulation();
        return;
    }

    if (dragParam == nullptr) return;

    if (drag.target == Target::bandBody)
    {
        dragParam->setValueNotifyingHost (valueDrag.move (e));
        return;
    }

    const auto way = trail.move (e);
    if (! way.isOrigin()) valueEntry = {};       // left open by the third press of a triple click: the drag counts
    if (drag.target == Target::crossover)
        proc.setCrossoverOrdered (drag.index, hzForX (xForHz (dragStartValue) + way.x), false);
    else
        dragParam->setValueNotifyingHost (dragParam->convertTo0to1 (driveForY (yForDrive (dragStartValue) + way.y)));
}

void MultibandDisplay::mouseUp (const juce::MouseEvent& e)
{
    endDrag();
    valueDrag.end (e);
}

/** Also when the window closes in the middle of one. */
void MultibandDisplay::endDrag()
{
    drag = {};
    if (auto* p = std::exchange (dragParam, nullptr))
    {
        p->endChangeGesture();
        st::StateUndoManager::takeValuesOf (&proc.undoManager);      // what comes next is another step
    }
}

void MultibandDisplay::mouseDoubleClick (const juce::MouseEvent& e)
{
    // (the second of two quick resets may find an open area: what was there has moved away)
    if (e.mods.isAnyModifierKeyDown() || e.mods.isPopupMenu()) return;
    const auto h = hitTestAt (e.position);

    if (h.target == Target::handle)
    {
        if (onTypeLevel) onTypeLevel (h.index);
        return;
    }

    if (h.target == Target::crossover)
    {
        typeCrossover (h.index);
        return;
    }

    if (h.target == Target::bandBody && numBands() < kMaxBands)
    {
        const int before = bandAtX (e.position.x);
        proc.addBand (hzForX (e.position.x));
        selected = juce::jmin (before + 1, numBands() - 1);
        for (int i = 0; i < kMaxCrossovers; ++i) xoverPos[(size_t) i].snap (crossover (i));
        if (onBandSelected) onBandSelected (selected);
    }
}

void MultibandDisplay::typeCrossover (int i)
{
    if (i >= numBands() - 1) return;
    auto& param = zones[(size_t) i]->getParameter();
    typed = i;
    const auto area = bubbleBounds (i, 72.0f).toNearestInt();
    if (onFieldOpens) onFieldOpens (area);
    entry = &valueEntry.open (*this, area, param.getText (param.getValue(), 32), [this, i] (const juce::String& text)
    {
        auto& zone = *zones[(size_t) i];
        if (const auto v = st::params::readValue (zone.getParameter(), text)) zone.setHz (zone.getParameter().convertFrom0to1 (*v));
    });
}

void MultibandDisplay::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    if (drag.target != Target::none) return;
    const auto h = turnedOrAt (e);
    if (h.target == Target::bandBody || h.target == Target::handle)
        wheel.turn (proc.bandParam (h.index, "level"), &proc.undoManager, e, w);
    else if (h.target == Target::crossover)
    {
        const float steps = st::feel::wheelSteps (e, w);
        if (juce::exactlyEqual (steps, 0.0f)) return;
        if (wheel.begins (zones[(size_t) h.index].get())) proc.undoManager.beginNewTransaction ("Move crossover");
        proc.setCrossoverOrdered (h.index, crossover (h.index) * std::pow (maxHz / minHz, steps * st::feel::wheelStep), true);
    }
}

} // namespace stsat
