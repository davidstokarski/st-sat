#include "Panels.h"
#include "Look.h"

namespace stsat
{

//==============================================================================
FloatingBandPanel::DotsButton::DotsButton (const juce::String& tip) : juce::Button (tip)
{
    setTooltip (tip);
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
}

void FloatingBandPanel::DotsButton::paintButton (juce::Graphics& g, bool over, bool)
{
    const auto& t = st::Theme::get();
    const auto c = getLocalBounds().toFloat().getCentre();
    if (over)
    {
        g.setColour (juce::Colours::white.withAlpha (0.09f));
        g.fillRoundedRectangle (getLocalBounds().toFloat().reduced (1.0f), 6.0f);
    }
    g.setColour (over ? t.text : t.silkInkQuiet);
    for (float dx : { -4.0f, 0.0f, 4.0f })
        g.fillEllipse (juce::Rectangle<float> (2.4f, 2.4f).withCentre (c.translated (dx, 0.0f)));
}

//==============================================================================
FloatingBandPanel::FloatingBandPanel (StSatProcessor& p, int b) : proc (p), band (b)
{
    const auto colour = look::bandColour (b);
    auto* um = &proc.undoManager;
    auto P = [this] (const char* s) -> juce::RangedAudioParameter& { return proc.bandParam (band, s); };

    bypass = std::make_unique<st::ToggleChip> (P ("bypass"), um, "", colour);
    bypass->setIcon (st::icons::Icon::power);
    bypass->setInverted (true);
    bypass->setTooltip ("Band on/off");

    solo = std::make_unique<st::ToggleChip> (P ("solo"), um, "S", colour);
    mute = std::make_unique<st::ToggleChip> (P ("mute"), um, "M", colour);
    solo->setTooltip ("Solo band");
    mute->setTooltip ("Mute band");

    channels = std::make_unique<st::Dropdown> (P ("chan"), um);
    channels->setAccent (colour);
    channels->setTooltip ("Process stereo, mid, side, left or right only");
    channels->setGlyph ([] (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c)
    {
        g.setColour (c);
        for (float dx : { -1.9f, 1.9f })
            g.drawEllipse (juce::Rectangle<float> (7.0f, 7.0f).withCentre ({ r.getX() + 6.4f + dx, r.getCentreY() }), 1.2f);
    });

    style = std::make_unique<st::Dropdown> (P ("style"), um);
    style->setAccent (colour);
    style->buildMenu = [] (int current) { return buildStyleMenu (current); };
    style->setTooltip ("Distortion style (mouse wheel to step)");
    style->setGlyph ([] (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c)
    {
        // a soft-clipping curve
        const float x = r.getX() + 1.5f, y = r.getCentreY();
        juce::Path s;
        s.startNewSubPath (x, y + 4.0f);
        s.cubicTo (x + 6.2f, y + 4.0f, x + 5.2f, y - 4.0f, x + 10.2f, y - 4.0f);
        s.lineTo (x + 12.6f, y - 4.0f);
        g.setColour (c);
        g.strokePath (s, juce::PathStrokeType (1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    });

    for (juce::Component* c : { (juce::Component*) bypass.get(), (juce::Component*) solo.get(), (juce::Component*) mute.get(),
                                (juce::Component*) channels.get(), (juce::Component*) style.get(), (juce::Component*) &closeButton })
        addAndMakeVisible (c);

    closeButton.setMinimal (true);
    closeButton.onClick = [this] { if (onRemoveBand) onRemoveBand(); };
    closeButton.setVisible (proc.getNumBands() > 1);

    auto knob = [&] (std::unique_ptr<st::Knob>& k, const char* id, const char* label, const char* tip)
    {
        k = std::make_unique<st::Knob> (P (id), um, label);
        k->setSize (st::Knob::Size::small);
        k->setDialSize (54.0f);
        k->setColour (colour);
        k->setTooltip (tip);
        addAndMakeVisible (*k);
    };

    knob (mix, "mix", "Mix", "Dry/wet for this band");
    knob (feedback, "fb", "Feedback", "Resonant feedback around the saturator");
    knob (fbFreq, "fb_freq", "Freq", "Feedback resonance frequency");
    knob (dynamics, "dyn", "Dynamics", "Upward + downward dynamics: right compresses (lifts quiet, tames loud), left expands");
    dynamics->setBipolar (true);
    knob (space, "space_mix", "Space", "Per-band reverb amount. Click the dots for sound, compression and ducking.");

    knob (drive, "drive", "Drive", "Middle: Drive, the amount of saturation. Ring: Gain, how loud the band comes out (the bar on the display is the "
                                   "same gain). Outer arc: how far modulation moves them.");
    drive->setLook (st::Knob::Look::dial);
    drive->setDialSize (0.0f);
    drive->valueToText = [] (float db) { return st::params::formatDb (db, 1, true, false); };
    drive->setRimParameter (&P ("level"), "Gain");
    drive->setRimStyle (st::Knob::RimStyle::ticks);
    drive->setRimCentreValue (0.0f);          // 0 dB points straight up
    drive->setCentreReadout (true);

    knob (sides, "drive_spread", "Spread", "Middle: Spread drives one side harder than the other. Ring: Pan moves the band left or right.");
    sides->setLook (st::Knob::Look::dial);
    sides->setDialSize (82.0f);
    sides->setCaptionOverlap (6.6f);
    sides->setBipolar (true);
    sides->setRimParameter (&P ("pan"), "Pan");
    sides->setRimStyle (st::Knob::RimStyle::mark);

    tone = std::make_unique<st::ToneCurve> (std::vector<st::ToneCurve::Point> {
        { &P ("tone_low"),  "Low",      "Tone: low shelf (110 Hz)" },
        { &P ("tone_lmid"), "Low mid",  "Tone: low mid (550 Hz)" },
        { &P ("tone_hmid"), "High mid", "Tone: high mid (2.6 kHz)" },
        { &P ("tone_high"), "High",     "Tone: high shelf (7.5 kHz)" } }, um, "Tone");
    tone->setColour (colour);
    addAndMakeVisible (*tone);

    dynDetail.onClick = [this] { if (onDynamicsDetail) onDynamicsDetail(); };
    spaceDetail.onClick = [this] { if (onSpaceDetail) onSpaceDetail(); };
    addAndMakeVisible (dynDetail);
    addAndMakeVisible (spaceDetail);
}

void FloatingBandPanel::showLevelMenu (const juce::MouseEvent& e)
{
    // the ring's half of the caption is the ring wherever its modulation arcs are
    drive->mouseDown (e.getEventRelativeTo (drive.get()).withNewPosition (drive->getLocalBounds().toFloat().getBottomRight().translated (-2.0f, -2.0f)));
}

juce::Point<int> FloatingBandPanel::getSpaceAnchor() const
{
    return { space->getBounds().getCentreX(), 0 };
}

juce::Point<int> FloatingBandPanel::getDynamicsAnchor() const
{
    return { dynamics->getBounds().getCentreX(), 0 };
}

void FloatingBandPanel::resized()
{
    // tabs
    constexpr int by = 14, bh = 22;
    bypass->setBounds (15, by, 28, bh);
    channels->setBounds (51, by, 81, bh);
    style->setBounds (140, by, 140, bh);
    solo->setBounds (601, by, 26, bh);
    mute->setBounds (633, by, 26, bh);
    closeButton.setBounds (670, by, 22, bh);

    // small knobs: dial centres on y = 68, captions on y = 108
    auto small = [] (st::Knob& k, int cx) { k.setBounds (cx - 33, 36, 66, 80); };
    small (*mix, 38);
    small (*feedback, 110);
    small (*fbFreq, 168);
    small (*dynamics, 242);
    small (*space, 661);
    dynDetail.setBounds (262, 39, 24, 16);
    spaceDetail.setBounds (680, 39, 24, 16);

    drive->setBounds (280, 3, 120, 136);
    tone->setBounds (405, 28, 106, 88);
    sides->setBounds (514, 25, 104, 91);
}

void FloatingBandPanel::paint (juce::Graphics& g)
{
    // the line that links Feedback and its Freq (a shown value needs the room)
    if (fbFreq->isShowingValue()) return;
    const float y = (float) feedback->getBottom() - 8.0f + 0.5f;
    g.setColour (juce::Colours::white.withAlpha (0.22f));
    g.fillRect (juce::Rectangle<float> (14.0f, 0.8f).withCentre ({ (float) fbFreq->getBounds().getCentreX() - 24.5f, y }));
}

//==============================================================================
/** Dark sunken area behind a graph. */
static void paintWell (juce::Graphics& g, juce::Rectangle<float> r)
{
    g.setColour (st::Theme::get().silkWell.withAlpha (0.8f));
    g.fillRoundedRectangle (r, 9.0f);
    g.setColour (juce::Colours::white.withAlpha (0.07f));
    g.drawRoundedRectangle (r.reduced (0.5f), 8.5f, 0.9f);
}

DynamicsPopover::DynamicsPopover (StSatProcessor& p, int b) : st::Popover ("Upward / downward dynamics", "Band " + juce::String (b + 1)), proc (p), band (b)
{
    const auto colour = look::bandColour (b);
    setTint (colour);
    auto* um = &proc.undoManager;
    auto P = [this] (const char* s) -> juce::RangedAudioParameter& { return proc.bandParam (band, s); };

    position = std::make_unique<st::Segmented> (P ("dyn_pos"), um, juce::StringArray { "Pre", "Post" });
    position->setAccent (colour);
    position->setTooltip ("Apply dynamics before or after the saturation");
    addAndMakeVisible (*position);

    auto knob = [&] (std::unique_ptr<st::Knob>& k, const char* id, const char* label, const char* tip)
    {
        k = std::make_unique<st::Knob> (P (id), um, label);
        k->setSize (st::Knob::Size::small);
        k->setColour (colour);
        k->setTooltip (tip);
        addAndMakeVisible (*k);
    };
    knob (upT, "dyn_up_thresh", "Up thresh", "Below this level the band is lifted (upward compression)");
    knob (upR, "dyn_up_ratio", "Up ratio", "Upward ratio");
    knob (attack, "dyn_attack", "Attack", "Detector attack");
    knob (downT, "dyn_down_thresh", "Down thresh", "Above this level the band is reduced (downward compression)");
    knob (downR, "dyn_down_ratio", "Down ratio", "Downward ratio");
    knob (release, "dyn_release", "Release", "Detector release");

    startTimerHz (30);
}

void DynamicsPopover::timerCallback()
{
    auto& bp = proc.getEngine().getBand (band);
    liveIn = bp.detectorDb.load();
    liveGain = bp.gainChangeDb.load();
    repaint (graph.toNearestInt().expanded (6));
}

void DynamicsPopover::layoutContent (juce::Rectangle<int> r)
{
    position->setBounds (getHeaderBounds().removeFromRight (96));
    graph = r.removeFromLeft (r.getHeight()).toFloat();
    r.removeFromLeft (12);
    const int w = r.getWidth() / 3, h = r.getHeight() / 2;
    auto r1 = r.removeFromTop (h), r2 = r;
    upT->setBounds (r1.removeFromLeft (w));   upR->setBounds (r1.removeFromLeft (w));   attack->setBounds (r1);
    downT->setBounds (r2.removeFromLeft (w)); downR->setBounds (r2.removeFromLeft (w)); release->setBounds (r2);
}

void DynamicsPopover::paintContent (juce::Graphics& g)
{
    const auto& t = st::Theme::get();

    const auto colour = look::bandColour (band);

    // Transfer curve
    paintWell (g, graph);

    auto v = [this] (const char* s) { return proc.apvts.getRawParameterValue (ids::band (band, s))->load(); };
    st::dsp::UpDownCompressor::Params p;
    p.depth = v ("dyn") * 0.01f;
    p.upThresholdDb = v ("dyn_up_thresh");
    p.upRatio = v ("dyn_up_ratio");
    p.downThresholdDb = v ("dyn_down_thresh");
    p.downRatio = v ("dyn_down_ratio");
    p.kneeDb = 6.0f;
    const bool active = std::abs (p.depth) > 0.0005f;

    constexpr float lo = -72.0f, hi = 0.0f;
    auto toX = [&] (float db) { return juce::jmap (db, lo, hi, graph.getX() + 6.0f, graph.getRight() - 6.0f); };
    auto toY = [&] (float db) { return juce::jmap (juce::jlimit (lo - 12.0f, hi + 12.0f, db), lo, hi, graph.getBottom() - 6.0f, graph.getY() + 6.0f); };

    g.saveState();
    g.reduceClipRegion (graph.toNearestInt());
    for (float db = -60.0f; db < 0.0f; db += 12.0f)
    {
        g.setColour (juce::Colours::white.withAlpha (0.04f));
        g.fillRect (toX (db), graph.getY(), 1.0f, graph.getHeight());
        g.fillRect (graph.getX(), toY (db), graph.getWidth(), 1.0f);
    }
    g.setColour (juce::Colours::white.withAlpha (0.10f));
    g.drawLine (toX (lo), toY (lo), toX (hi), toY (hi), 1.0f);

    juce::Path curve;
    for (int i = 0; i <= 96; ++i)
    {
        const float in = lo + (hi - lo) * (float) i / 96.0f;
        const float out = in + st::dsp::UpDownCompressor::computeStaticGainDb (in, p);
        if (i == 0) curve.startNewSubPath (toX (in), toY (out)); else curve.lineTo (toX (in), toY (out));
    }
    g.setColour (colour.withAlpha (active ? 1.0f : 0.35f));
    g.strokePath (curve, juce::PathStrokeType (1.8f, juce::PathStrokeType::curved));

    if (active && liveIn > lo)
    {
        auto dot = juce::Rectangle<float> (7.0f, 7.0f).withCentre ({ toX (liveIn), toY (liveIn + liveGain) });
        g.setColour (t.text);
        g.fillEllipse (dot);
    }
    g.restoreState();

    g.setFont (st::fonts::medium (10.5f));
    if (! active)
    {
        g.setColour (t.textFaint);
        g.drawFittedText ("Turn up Dynamics\nto engage", graph.reduced (10.0f, 8.0f).toNearestInt(), juce::Justification::topLeft, 2);
    }
    else
    {
        g.setColour (t.text);
        g.drawText (st::params::formatDb (liveGain, 1), graph.reduced (8.0f, 6.0f), juce::Justification::topLeft, false);
    }
}

//==============================================================================
SpacePopover::SpacePopover (StSatProcessor& p, int b) : st::Popover ("Space", "Band " + juce::String (b + 1)), proc (p), band (b)
{
    const auto colour = look::bandColour (b);
    setTint (colour);
    auto* um = &proc.undoManager;
    auto P = [this] (const char* s) -> juce::RangedAudioParameter& { return proc.bandParam (band, s); };

    type = std::make_unique<st::Segmented> (P ("space_type"), um, spaceTypeNames);
    type->setAccent (colour);
    type->setTooltip ("Reverb sound");
    addAndMakeVisible (*type);

    auto knob = [&] (std::unique_ptr<st::Knob>& k, const char* id, const char* label, const char* tip)
    {
        k = std::make_unique<st::Knob> (P (id), um, label);
        k->setSize (st::Knob::Size::small);
        k->setDialSize (50.0f);
        k->setColour (colour);
        k->setTooltip (tip);
        addAndMakeVisible (*k);
    };
    knob (amount, "space_mix", "Amount", "How much reverb is added to this band");
    knob (decay, "space_decay", "Decay", "Reverb time (RT60)");
    knob (size, "space_size", "Size", "Room size");
    knob (predelay, "space_predelay", "Pre-delay", "Gap before the reverb starts");
    knob (tone, "space_tone", "Tone", "Darker or brighter tail");
    tone->setBipolar (true);
    knob (width_, "space_width", "Width", "Stereo width of the reverb");
    knob (comp, "space_comp", "Compress", "Compresses the reverb tail so it sits steadier");
    knob (duck, "space_duck", "Duck", "Pulls the reverb down while the chosen source is playing");
    knob (release, "space_duck_release", "Release", "How quickly the reverb comes back after ducking");

    duckSource = std::make_unique<st::Dropdown> (P ("space_duck_src"), um);
    duckSource->setTooltip ("What the reverb ducks against");
    addAndMakeVisible (*duckSource);

    startTimerHz (30);
}

void SpacePopover::timerCallback()
{
    auto& bp = proc.getEngine().getBand (band);
    const float d = bp.spaceDuckDb.load(), w = bp.spaceLevelDb.load();
    if (std::abs (d - duckDb) > 0.05f || std::abs (w - wetDb) > 0.3f)
    {
        duckDb = d;
        wetDb = w;
        repaint (graph.toNearestInt().expanded (4));
        repaint (dynArea.toNearestInt().expanded (4));
    }
}

void SpacePopover::layoutContent (juce::Rectangle<int> r)
{
    type->setBounds (r.removeFromTop (26));
    r.removeFromTop (10);

    auto rowA = r.removeFromTop (78);
    graph = rowA.removeFromRight (172).toFloat().reduced (0.0f, 6.0f);
    rowA.removeFromRight (12);
    const int kw = rowA.getWidth() / 6;
    for (auto* k : { amount.get(), decay.get(), size.get(), predelay.get(), tone.get(), width_.get() })
        k->setBounds (rowA.removeFromLeft (kw));

    r.removeFromTop (30);
    auto rowB = r;
    dynArea = rowB.toFloat();
    rowB.removeFromLeft (8);
    comp->setBounds (rowB.removeFromLeft (kw));
    rowB.removeFromLeft (28);
    duck->setBounds (rowB.removeFromLeft (kw));
    release->setBounds (rowB.removeFromLeft (kw));
    rowB.removeFromLeft (16);
    duckSource->setBounds (rowB.removeFromLeft (150).withSizeKeepingCentre (150, 26).translated (0, -8));
}

void SpacePopover::paintContent (juce::Graphics& g)
{
    const auto& t = st::Theme::get();
    const auto colour = look::bandColour (band);
    const auto bg = getPanelBounds().toFloat();

    // Reverb envelope preview: pre-delay, build-up and decay, ducking shown as a dip.
    {
        paintWell (g, graph);

        auto v = [this] (const char* s) { return proc.apvts.getRawParameterValue (ids::band (band, s))->load(); };
        const float decaySec = v ("space_decay"), pre = v ("space_predelay") * 0.001f;
        const float span = juce::jmax (0.6f, pre + decaySec * 1.1f);
        const int typeIdx = (int) v ("space_type");
        const float attack = typeIdx == 7 ? 0.35f * decaySec : (typeIdx == 2 ? 0.01f : 0.04f);   // bloom swells, plate is instant

        auto area = graph.reduced (8.0f, 10.0f);
        juce::Path env, fill;
        fill.startNewSubPath (area.getX(), area.getBottom());
        for (int i = 0; i <= 120; ++i)
        {
            const float tt = span * (float) i / 120.0f;
            float a = 0.0f;
            if (tt >= pre)
            {
                const float x = tt - pre;
                const float build = juce::jmin (1.0f, x / juce::jmax (0.005f, attack));
                const float dec = std::pow (10.0f, -3.0f * x / juce::jmax (0.05f, decaySec));   // -60 dB at RT60
                a = build * std::sqrt (dec);
            }
            const float px = area.getX() + area.getWidth() * (float) i / 120.0f;
            const float py = area.getBottom() - area.getHeight() * a;
            if (i == 0) env.startNewSubPath (px, py); else env.lineTo (px, py);
            fill.lineTo (px, py);
        }
        fill.lineTo (area.getRight(), area.getBottom());
        fill.closeSubPath();

        const bool on = v ("space_mix") > 0.05f;
        g.setGradientFill (juce::ColourGradient (colour.withAlpha (on ? 0.28f : 0.08f), 0.0f, area.getY(),
                                                 colour.withAlpha (0.0f), 0.0f, area.getBottom(), false));
        g.fillPath (fill);
        g.setColour (colour.withAlpha (on ? 0.95f : 0.35f));
        g.strokePath (env, juce::PathStrokeType (1.6f, juce::PathStrokeType::curved));

        g.setFont (st::fonts::medium (10.0f));
        g.setColour (t.textFaint);
        g.drawText (spaceTypeNames[juce::jlimit (0, spaceTypeNames.size() - 1, typeIdx)], graph.reduced (8.0f, 5.0f),
                    juce::Justification::topRight, false);
    }

    // Dynamics group: caption + live duck meter
    {
        const auto capY = (float) comp->getY() - 2.0f;
        st::paint::caption (g, "Reverb dynamics", juce::Rectangle<float> ((float) comp->getX(), capY - 16.0f, 260.0f, 14.0f),
                            t.textFaint, juce::Justification::centredLeft, 9.5f);

        auto meter = juce::Rectangle<float> ((float) duckSource->getX(), (float) duckSource->getBottom() + 12.0f, (float) duckSource->getWidth(), 5.0f);
        g.setColour (juce::Colours::black.withAlpha (0.45f));
        g.fillRoundedRectangle (meter, 2.5f);
        const float amt = juce::jlimit (0.0f, 1.0f, -duckDb / 30.0f);
        g.setColour (colour);
        g.fillRoundedRectangle (meter.withWidth (meter.getWidth() * amt), 2.5f);
        g.setFont (st::fonts::medium (10.0f));
        g.setColour (t.textFaint);
        g.drawText ("Ducking " + st::params::formatDb (duckDb, 1), meter.translated (0.0f, 8.0f).withHeight (14.0f),
                    juce::Justification::centredLeft, false);
        st::paint::caption (g, "Duck from", juce::Rectangle<float> ((float) duckSource->getX(), (float) duckSource->getY() - 16.0f, 150.0f, 14.0f),
                            t.textFaint, juce::Justification::centredLeft, 9.5f);

        // soft divider between the shape and dynamics rows (fades at both ends)
        const float y = (float) comp->getY() - 24.0f;
        st::paint::fadedLine (g, { bg.getX() + 18.0f, y }, { bg.getRight() - 18.0f, y }, juce::Colours::white.withAlpha (0.08f), 1.0f, 0.5f);
    }
}

//==============================================================================
FooterBar::FooterBar (StSatProcessor& p)
    : quality (p.param (ids::quality), &p.undoManager),
      slope (p.param (ids::slope), &p.undoManager),
      autoGain (p.param (ids::autoGain), &p.undoManager, "Auto Gain", st::Theme::get().positive),
      delta (p.param (ids::delta), &p.undoManager, "Delta"),
      input (p.param (ids::inputGain), &p.undoManager, "In"),
      mix (p.param (ids::mix), &p.undoManager, "Mix"),
      output (p.param (ids::outputGain), &p.undoManager, "Out"),
      pan (p.param (ids::outputPan), &p.undoManager, "Pan")
{
    quality.setFlatStyle (true);
    quality.setCaption ("Oversampling");
    quality.setTakesWheel (false);              // it changes the latency
    slope.setFlatStyle (true);
    slope.setCaption ("Slope");
    autoGain.setFlatStyle (true);
    delta.setFlatStyle (true);
    delta.setPressAndHold (true);
    for (auto* n : { &input, &mix, &output, &pan }) n->setFlatStyle (true);

    quality.setTooltip ("Oversampling: higher = less aliasing, more CPU");
    slope.setTooltip ("Crossover steepness");
    autoGain.setTooltip ("Keeps loudness roughly constant as you change Drive");
    delta.setTooltip ("Hear only what ST Sat adds or takes away. Press and hold to listen just for that long.");
    const juce::String modulated = ". Drag to change; drop an LFO, envelope or macro on it, or right-click, to modulate it";
    input.setTooltip ("Input gain" + modulated);
    mix.setTooltip ("Global dry/wet, latency compensated" + modulated);
    output.setTooltip ("Output gain" + modulated);
    pan.setTooltip ("Output balance" + modulated);

    analyzer.setDropdownArrow (true);
    analyzer.onClick = [this]
    {
        juce::PopupMenu m;
        m.addItem (1, "Off", true, analyzerMode == 0);
        m.addItem (2, "Post", true, analyzerMode == 1);
        m.addItem (3, "Pre + Post", true, analyzerMode == 2);
        st::showMenu (m, &analyzer, [safe = juce::Component::SafePointer<FooterBar> (this)] (int r) { if (safe != nullptr && r > 0) safe->setAnalyzerMode (r - 1); });
    };

    for (juce::Component* c : { (juce::Component*) &quality, (juce::Component*) &slope, (juce::Component*) &autoGain, (juce::Component*) &analyzer, (juce::Component*) &delta,
                                (juce::Component*) &input, (juce::Component*) &mix, (juce::Component*) &output, (juce::Component*) &pan })
        addAndMakeVisible (c);
}

void FooterBar::setAnalyzerMode (int m)
{
    analyzerMode = juce::jlimit (0, 2, m);
    analyzer.setButtonText (analyzerMode == 0 ? "Off" : analyzerMode == 1 ? "Post" : "Pre + Post");
    analyzer.setDimmedText ("Analyzer  ");
    if (onAnalyzerModeChanged) onAnalyzerModeChanged (analyzerMode);
}

void FooterBar::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    const auto& t = st::Theme::get();
    g.setColour (t.bg0.interpolatedWith (t.bg1, 0.72f));
    g.fillRect (r);
    st::paint::fadedLine (g, { r.getX(), r.getY() + 0.5f }, { r.getRight(), r.getY() + 0.5f }, juce::Colours::white.withAlpha (0.08f), 1.0f, 0.05f);

    for (float x : dividers)
        st::paint::fadedLine (g, { x + 0.5f, r.getY() + 9.0f }, { x + 0.5f, r.getBottom() - 8.0f }, juce::Colours::white.withAlpha (0.11f), 1.0f, 0.25f);
}

void FooterBar::resized()
{
    auto r = getLocalBounds().reduced (24, 0);
    dividers.clear();
    auto divide = [this, &r] { dividers.push_back ((float) r.getX() + 8.0f); r.removeFromLeft (16); };

    quality.setBounds (r.removeFromLeft (150));
    divide();
    slope.setBounds (r.removeFromLeft (124));
    divide();
    autoGain.setBounds (r.removeFromLeft (82));
    divide();
    analyzer.setBounds (r.removeFromLeft (128));
    divide();
    delta.setBounds (r.removeFromLeft (62));

    pan.setBounds (r.removeFromRight (72));
    r.removeFromRight (8);
    output.setBounds (r.removeFromRight (96));
    r.removeFromRight (8);
    mix.setBounds (r.removeFromRight (82));
    r.removeFromRight (8);
    input.setBounds (r.removeFromRight (88));
    dividers.push_back ((float) input.getX() - 12.0f);
}

//==============================================================================
DrawerNotch::DrawerNotch() : juce::Button ("Modulation section")
{
    setTooltip ("Show or hide the LFOs, envelopes and macros");
    setMouseCursor (juce::MouseCursor::PointingHandCursor);
    setMouseClickGrabsKeyboardFocus (false);
}

void DrawerNotch::update (double dt, float open)
{
    hover.setTarget (isOver() ? 1.0f : 0.0f);
    const bool moving = hover.tick (dt, 16.0f);
    if (! moving && juce::exactlyEqual (open, openAmount)) return;
    openAmount = open;
    repaint();
}

bool DrawerNotch::hitTest (int x, int)
{
    return x >= 14 && x < getWidth() - 14;   // not the thin feet of the curve
}

void DrawerNotch::paintButton (juce::Graphics& g, bool, bool down)
{
    const auto& t = st::Theme::get();
    const float w = (float) getWidth(), h = (float) getHeight(), top = 0.8f, base = h - 0.5f;

    // the footer's edge swells up into a small tab and runs out flat on both sides
    juce::Path edge;
    edge.startNewSubPath (0.0f, base);
    edge.cubicTo (16.0f, base, 15.0f, top, 32.0f, top);
    edge.lineTo (w - 32.0f, top);
    edge.cubicTo (w - 15.0f, top, w - 16.0f, base, w, base);
    juce::Path face (edge);
    face.lineTo (w, h);
    face.lineTo (0.0f, h);
    face.closeSubPath();

    const auto footer = t.bg0.interpolatedWith (t.bg1, 0.72f);
    g.setGradientFill (juce::ColourGradient (footer.interpolatedWith (t.bg4, 0.25f + 0.35f * hover.current + (down ? 0.15f : 0.0f)), 0.0f, top, footer, 0.0f, h, false));
    g.fillPath (face);
    juce::ColourGradient light (juce::Colours::white.withAlpha (0.08f), 0.0f, 0.0f, juce::Colours::white.withAlpha (0.08f), w, 0.0f, false);
    light.addColour (0.5, juce::Colours::white.withAlpha (0.17f + 0.10f * hover.current));
    g.setGradientFill (light);
    g.strokePath (edge, juce::PathStrokeType (0.9f));

    const float cx = w * 0.5f, cy = h * 0.5f + 0.6f, bend = 2.1f * (2.0f * openAmount - 1.0f);
    juce::Path arrow;
    arrow.startNewSubPath (cx - 5.2f, cy - bend);
    arrow.lineTo (cx, cy + bend);
    arrow.lineTo (cx + 5.2f, cy - bend);
    g.setColour (t.textDim.interpolatedWith (t.text, 0.25f + 0.75f * hover.current));
    g.strokePath (arrow, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

} // namespace stsat
