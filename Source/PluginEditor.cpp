#include "PluginEditor.h"

using namespace stsat;

StSatEditor::StSatEditor (StSatProcessor& p)
    : EditorBase (p, designWidth, designHeight),
      proc (p),
      display (p),
      bypassNote (p),
      glass (display, [this] (juce::Graphics& g, juce::Rectangle<int>) { paintBackground (g, { 0, 0, designWidth, designHeight }); }),
      footer (p)
{
    header.setProductName ("Sat");
    header.setLogoColour (juce::Colours::white);
    header.setMultiViewCallback ([this] { toggleMultiView(); });

    auto& content = getContent();
    content.addAndMakeVisible (display);
    headerStrip.setInterceptsMouseClicks (false, false);
    headerStrip.setBufferedToImage (true);
    content.addAndMakeVisible (headerStrip);
    glass.setRadius (FloatingBandPanel::radius);
    glass.setBackdropStandsStill (true);
    glass.setBehindPainter ([this] (juce::Graphics& g) { display.paintBehindGlass (g); });
    content.addAndMakeVisible (glass);
    content.addAndMakeVisible (footer);
    footer.setBufferedToImage (true);
    header.setBufferedToImage (true);
    header.toFront (false);

    modOpen.snap ((bool) proc.uiState.getProperty ("modulationOpen", false) ? 1.0f : 0.0f);
    display.onBandSelected = [this] (int b) { selectBand (b); };
    display.onTypeLevel = [this] (int b) { selectBand (b); bandPanel->typeLevel(); };
    display.onLevelMenu = [this] (const juce::MouseEvent& e) { bandPanel->showLevelMenu (e); };
    display.onFieldOpens = [this] (juce::Rectangle<int> area)
    {
        // a crossover can be taken above a popover that covers its grip
        if (popover != nullptr && popover->getBounds().reduced (st::Popover::margin).intersects (area)) closePopover();
    };
    display.onFrame = [this] (double dt) { animate (dt); };

    footer.onAnalyzerModeChanged = [this] (int m)
    {
        proc.uiState.setProperty ("analyzer", m, nullptr);
        display.setAnalyzerMode ((MultibandDisplay::AnalyzerMode) juce::jlimit (0, 2, m));
    };
    footer.setAnalyzerMode ((int) proc.uiState.getProperty ("analyzer", 1));

    panelFade.snap (1.0f);
    selectBand (juce::jlimit (0, proc.getNumBands() - 1, (int) proc.uiState.getProperty ("selectedBand", 0)), false);

    modStrip = std::make_unique<st::ModulationStrip> (proc.modMatrix);
    getContent().addAndMakeVisible (*modStrip);
    modStrip->toBehind (&glass);   // the band panel and the footer slide over the tiles
    notch.onClick = [this] { setModulationOpen (! isModulationOpen()); };
    getContent().addAndMakeVisible (notch);
    getContent().addChildComponent (bypassNote);
    bypassNote.refresh();
    modBinder = std::make_unique<st::ModulationBinder> (proc.modMatrix, getContent());
    modBinder->attachStrip (modStrip.get());
    modTrails = std::make_unique<st::ModulationTrails> (proc.modMatrix, *modStrip, getContent());
    header.toFront (false);
    proc.param (ids::numBands).addListener (this);
    ++proc.openEditors;
    relayout();
}

StSatEditor::~StSatEditor()
{
    --proc.openEditors;
    proc.param (ids::numBands).removeListener (this);
    cancelPendingUpdate();
    modTrails.reset();
    modBinder.reset();
    modStrip.reset();
}

void StSatEditor::handleAsyncUpdate()
{
    const int nb = proc.getNumBands();
    // Band count changed: rebuild the panel (its remove button depends on the count).
    selectBand (juce::jmin (selectedBand, nb - 1), true, true);
}

void StSatEditor::selectBand (int b, bool animateChange, bool force)
{
    b = juce::jlimit (0, juce::jmax (0, proc.getNumBands() - 1), b);
    selectedBand = b;
    proc.uiState.setProperty ("selectedBand", b, nullptr);
    display.setSelectedBand (b);

    if (! force && bandPanel != nullptr && bandPanel->getBand() == b)
        return;

    if (animateChange && bandPanel != nullptr)
    {
        outgoingPanel = std::move (bandPanel);
        outgoingPanel->setInterceptsMouseClicks (false, false);
        outgoingFade.snap (1.0f);
    }

    const auto reopen = popoverKind;
    closePopover();

    bandPanel = std::make_unique<FloatingBandPanel> (proc, b);
    bandPanel->setBufferedToImage (true);
    bandPanel->onDynamicsDetail = [this] { togglePopover (PopoverKind::dynamics); };
    bandPanel->onSpaceDetail = [this] { togglePopover (PopoverKind::space); };
    bandPanel->onRemoveBand = [this]
    {
        juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<StSatEditor> (this), band = selectedBand]
        {
            if (safe != nullptr) safe->proc.removeBand (band);
        });
    };
    getContent().addAndMakeVisible (*bandPanel);
    header.toFront (false);
    if (modTrails != nullptr) modTrails->toFront (false);

    if (animateChange && outgoingPanel != nullptr)
        panelFade.snap (0.0f);
    else
    {
        panelX.snap (targetPanelX());
        panelFade.snap (1.0f);
    }

    bandPanel->setBounds (juce::roundToInt (panelX.current), panelY(), FloatingBandPanel::width, FloatingBandPanel::height);

    if (reopen != PopoverKind::none) togglePopover (reopen);
    if (modBinder != nullptr) modBinder->refresh();
    if (modTrails != nullptr) modTrails->refresh();
}

void StSatEditor::closePopover()
{
    popover.reset();
    popoverKind = PopoverKind::none;
}

void StSatEditor::togglePopover (PopoverKind kind)
{
    const bool same = popoverKind == kind;
    closePopover();
    if (same || kind == PopoverKind::none) return;

    auto onClose = [this] { juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<StSatEditor> (this)] { if (safe != nullptr) safe->closePopover(); }); };

    if (kind == PopoverKind::dynamics)
    {
        auto p = std::make_unique<DynamicsPopover> (proc, selectedBand);
        p->onClose = onClose;
        popover = std::move (p);
    }
    else
    {
        auto p = std::make_unique<SpacePopover> (proc, selectedBand);
        p->onClose = onClose;
        popover = std::move (p);
    }

    popoverKind = kind;
    getContent().addAndMakeVisible (*popover);
    if (modTrails != nullptr) modTrails->toFront (false);
    popover->toFront (true);
    popoverFade.snap (0.0f);
    animate (0.0);
    if (modBinder != nullptr) modBinder->refresh();
}

float StSatEditor::targetPanelX() const
{
    const float w = (float) FloatingBandPanel::width;
    const float centre = display.getBandCentreX (selectedBand);
    return juce::jlimit (8.0f, (float) designWidth - 8.0f - w, centre - w * 0.5f);
}

int StSatEditor::panelY() const
{
    return juce::roundToInt (juce::jmap (modOpen.current, (float) panelYClosed, (float) panelYOpen));
}

void StSatEditor::setModulationOpen (bool open)
{
    if (open == isModulationOpen()) return;
    proc.uiState.setProperty ("modulationOpen", open, nullptr);
    if (! open) modStrip->closePopover();
    modOpen.setTarget (open ? 1.0f : 0.0f);
}

void StSatEditor::placeModulation()
{
    display.setHandleRange (104.0f, (float) panelY() - 38.0f);   // the style name below a handle stays clear of the glass
    if (modStrip == nullptr) return;

    // the tiles sink towards the footer as they fade; the trails go first, as their ends are on the move
    const float open = modOpen.current;
    modStrip->setBounds (0, modStripY + juce::roundToInt ((1.0f - open) * 36.0f), designWidth, st::ModulationStrip::preferredHeight);
    modStrip->setAlpha (open);
    modStrip->setVisible (open > 0.004f);
    if (modTrails != nullptr)
    {
        const float trails = juce::jlimit (0.0f, 1.0f, (open - 0.7f) / 0.29f);
        modTrails->setAlpha (trails);
        modTrails->setVisible (trails > 0.0f);
    }
}

void StSatEditor::animate (double dt)
{
    if (bandPanel == nullptr) return;

    if (! juce::exactlyEqual (modOpen.current, modOpen.target))
    {
        modOpen.tick (dt, 13.0f);
        placeModulation();
    }
    notch.update (dt, modOpen.current);

    // (it must not slide under a pointer that rests on a crossover while the wheel turns that)
    if (! display.isTurnedBelow (popover != nullptr ? 0.0f : (float) panelY())) panelX.setTarget (targetPanelX());
    panelX.tick (dt, 11.0f);
    panelFade.setTarget (1.0f);
    panelFade.tick (dt, 14.0f);

    bandPanel->setBounds (juce::roundToInt (panelX.current), panelY() + juce::roundToInt ((1.0f - panelFade.current) * 5.0f),
                          FloatingBandPanel::width, FloatingBandPanel::height);
    bandPanel->setAlpha (panelFade.current);
    glass.setGlassBounds ({ bandPanel->getX(), panelY(), FloatingBandPanel::width, FloatingBandPanel::height });

    if (outgoingPanel != nullptr)
    {
        outgoingFade.setTarget (0.0f);
        if (! outgoingFade.tick (dt, 18.0f) || outgoingFade.current < 0.02f) outgoingPanel.reset();
        else
        {
            outgoingPanel->setAlpha (outgoingFade.current);
            outgoingPanel->setTopLeftPosition (bandPanel->getX(), panelY());   // stays on the glass while that slides over
        }
    }

    if (popover != nullptr)
    {
        popoverFade.setTarget (1.0f);
        popoverFade.tick (dt, 16.0f);
        const auto anchor = (popoverKind == PopoverKind::space ? bandPanel->getSpaceAnchor() : bandPanel->getDynamicsAnchor())
                            + bandPanel->getPosition();
        const int m = DynamicsPopover::margin;   // both popovers share the same shadow margin
        const int w = popover->getWidth() > 0 ? popover->getWidth() : (popoverKind == PopoverKind::space ? SpacePopover::width : DynamicsPopover::width);
        const int h = popoverKind == PopoverKind::space ? SpacePopover::height : DynamicsPopover::height;
        const int x = juce::jlimit (8 - m, designWidth - 8 + m - w, anchor.x - w / 2);
        const int y = panelY() - h + m - 6 + juce::roundToInt ((1.0f - popoverFade.current) * 10.0f);
        popover->setBounds (x, y, popoverKind == PopoverKind::space ? SpacePopover::width : DynamicsPopover::width, h);
        popover->setAlpha (popoverFade.current);
    }
}

void StSatEditor::toggleMultiView()
{
    if (multiView != nullptr) { multiView.reset(); return; }
    closePopover();
    st::MultiView::Options o;
    o.leftmostKind = "ST EQ";   // EQ first on every track, then ST Sat and the others
    multiView = std::make_unique<st::MultiView> (proc, o);
    multiView->onClose = [this]
    {
        juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<StSatEditor> (this)] { if (safe != nullptr && safe->multiView != nullptr) safe->toggleMultiView(); });
    };
    getContent().addAndMakeVisible (*multiView);
    multiView->setBounds (getContent().getLocalBounds());
    multiView->toFront (true);
}

void StSatEditor::paintBackground (juce::Graphics& g, juce::Rectangle<int> area)
{
    // The display's own backdrop, over the whole window, so the two match where the display fades out. It sits behind
    // everything that animates: drawn once per pixel scale, then only copied.
    const float scale = juce::jmax (1.0f, g.getInternalContext().getPhysicalPixelScaleFactor());
    if (windowBackdrop.isNull() || std::abs (scale - windowBackdropScale) > 0.01f)
    {
        windowBackdropScale = scale;
        windowBackdrop = juce::Image (juce::Image::RGB, juce::roundToInt (designWidth * scale), juce::roundToInt (designHeight * scale), true);   // (its last row may be half covered)
        {
            juce::Graphics bg (windowBackdrop);
            bg.addTransform (juce::AffineTransform::scale (scale));
            MultibandDisplay::paintBackdrop (bg, { 0.0f, 0.0f, (float) designWidth, (float) designHeight });
        }
        // a trace of noise, as in the display, so the long dark gradient shows no bands
        juce::Random rng (0x5717);
        juce::Image::BitmapData bd (windowBackdrop, juce::Image::BitmapData::readWrite);
        for (int y = 0; y < bd.height; ++y)
            for (int x = 0; x < bd.width; ++x)
            {
                auto* p = bd.getPixelPointer (x, y);
                const float n = rng.nextFloat() + rng.nextFloat() - 0.5f;
                for (int c = 0; c < 3; ++c) p[c] = (juce::uint8) juce::jlimit (0, 255, (int) std::floor ((float) p[c] + n));
            }
    }
    g.setOpacity (1.0f);
    g.drawImage (windowBackdrop, area.toFloat(), juce::RectanglePlacement::stretchToFit);
}

void StSatEditor::HeaderStrip::paint (juce::Graphics& g)
{
    const auto& t = st::Theme::get();
    const auto r = getLocalBounds().toFloat();
    g.setGradientFill (juce::ColourGradient (t.bg2, 0.0f, 0.0f, t.bg1, 0.0f, r.getBottom(), false));
    g.fillRect (r);
    g.setColour (juce::Colours::white.withAlpha (0.09f));
    g.fillRect (r.withTop (r.getBottom() - 0.8f));
}

void StSatEditor::layout (juce::Rectangle<int>)
{
    auto all = getContent().getLocalBounds();
    display.setBounds (all.withHeight (displayHeight));
    if (multiView != nullptr) multiView->setBounds (all);
    headerStrip.setBounds (all.withHeight (headerHeight));
    bypassNote.setBounds (st::BypassNote::getBoundsIn (all));
    footer.setBounds (all.removeFromBottom (footerHeight));
    notch.setBounds ((designWidth - DrawerNotch::width) / 2, footer.getY() + 1 - DrawerNotch::height, DrawerNotch::width, DrawerNotch::height);
    placeModulation();
    panelX.snap (targetPanelX());
    animate (0.0);
}
