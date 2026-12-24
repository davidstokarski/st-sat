#pragma once
#include "PluginProcessor.h"
#include "ui/MultibandDisplay.h"
#include "ui/Panels.h"

class StSatEditor : public st::EditorBase, private juce::AudioProcessorParameter::Listener, private juce::AsyncUpdater
{
public:
    explicit StSatEditor (StSatProcessor&);
    ~StSatEditor() override;

    static constexpr int designWidth = 1040, designHeight = 690;
    static constexpr int footerHeight = 40, displayHeight = designHeight - footerHeight;
    static constexpr int panelYOpen = 330, panelYClosed = 476, modStripY = 486;   // the band panel moves down when the modulation section closes

private:
    StSatProcessor& proc;

    stsat::MultibandDisplay display;
    st::BypassNote bypassNote;
    st::FrostPane glass;                       // the pane the band controls lie on
    juce::Image windowBackdrop;                // the display's backdrop over the whole window, at the window's pixel scale
    float windowBackdropScale = 0.0f;
    struct HeaderStrip : public juce::Component { void paint (juce::Graphics&) override; } headerStrip;   // darker strip behind the header
    std::unique_ptr<stsat::FloatingBandPanel> bandPanel, outgoingPanel;
    std::unique_ptr<juce::Component> popover;
    enum class PopoverKind { none, dynamics, space };
    PopoverKind popoverKind = PopoverKind::none;
    std::unique_ptr<st::ModulationStrip> modStrip;
    std::unique_ptr<st::ModulationBinder> modBinder;
    std::unique_ptr<st::ModulationTrails> modTrails;
    stsat::FooterBar footer;
    stsat::DrawerNotch notch;
    std::unique_ptr<st::MultiView> multiView;

    st::Animated panelX, panelFade, outgoingFade, popoverFade;
    st::Animated modOpen;                      // the modulation section: 0 closed .. 1 open
    int selectedBand = 0;

    void layout (juce::Rectangle<int> body) override;
    void paintBackground (juce::Graphics&, juce::Rectangle<int>) override;

    void selectBand (int b, bool animate = true, bool force = false);
    void togglePopover (PopoverKind);
    void closePopover();
    void toggleMultiView();

public:
    /** Opens the multiview (every ST plug-in in the session; covers the whole plugin window). */
    void openMultiView() { if (multiView == nullptr) toggleMultiView(); }
    st::MultiView* getMultiView() noexcept { return multiView.get(); }

    /** Opens or closes the modulation section (LFOs, envelopes, macros). Saved with the session. */
    void setModulationOpen (bool open);
    bool isModulationOpen() const noexcept { return modOpen.target > 0.5f; }

private:
    void animate (double dt);
    float targetPanelX() const;
    int panelY() const;
    void placeModulation();

    void parameterValueChanged (int, float) override { triggerAsyncUpdate(); }
    void parameterGestureChanged (int, bool) override {}
    void handleAsyncUpdate() override;
};
