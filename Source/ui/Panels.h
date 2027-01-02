#pragma once
#include "../PluginProcessor.h"

namespace stsat
{

//==============================================================================
/** The controls of one band, laid out on the glass that floats over the display (st::FrostPane draws the glass, so
    that stays put while the controls of two bands cross-fade). All of them use the band's colour.

    The big knob: Drive in the middle, Gain (`level`) on the ring. The left / right knob: Spread (`drive_spread`) in
    the middle, Pan on the ring. The four tone parameters are points on one curve. */
class FloatingBandPanel : public juce::Component
{
public:
    FloatingBandPanel (StSatProcessor&, int band);

    int getBand() const noexcept { return band; }
    static constexpr int width = 708, height = 147;
    static constexpr float radius = 16.0f;

    /** Called when the user clicks the dots next to Dynamics / Space (to open the detail popover). */
    std::function<void()> onDynamicsDetail;
    std::function<void()> onSpaceDetail;
    juce::Point<int> getSpaceAnchor() const;
    /** Opens the text field for the band's gain (the ring of the big knob). */
    void typeLevel() { drive->showRimTextEntry(); }
    /** The same menu as a right-click on that ring, for one on the band's handle in the display. */
    void showLevelMenu (const juce::MouseEvent&);
    std::function<void()> onRemoveBand;
    juce::Point<int> getDynamicsAnchor() const;   // local, top-centre of the dynamics knob

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    /** Three dots: opens more controls. */
    struct DotsButton : public juce::Button
    {
        explicit DotsButton (const juce::String& tip);
        void paintButton (juce::Graphics&, bool over, bool down) override;
    };

    StSatProcessor& proc;
    const int band;

    std::unique_ptr<st::ToggleChip> bypass, solo, mute;
    std::unique_ptr<st::Dropdown> channels, style;
    st::IconButton closeButton { st::icons::Icon::close, "Remove band" };
    std::unique_ptr<st::Knob> mix, feedback, fbFreq, dynamics, drive, sides, space;
    std::unique_ptr<st::ToneCurve> tone;
    DotsButton dynDetail { "Upward / downward dynamics detail" };
    DotsButton spaceDetail { "Space: reverb sound, compression and ducking" };
};

//==============================================================================
/** Upward / downward dynamics editor shown as a popover above the band panel. */
class DynamicsPopover : public st::Popover, private juce::Timer
{
public:
    DynamicsPopover (StSatProcessor&, int band);
    ~DynamicsPopover() override { stopTimer(); }
    static constexpr int panelWidth = 430, panelHeight = 182;
    static constexpr int width = panelWidth + 2 * margin, height = panelHeight + 2 * margin;
    int getBand() const noexcept { return band; }

protected:
    void layoutContent (juce::Rectangle<int>) override;
    void paintContent (juce::Graphics&) override;

private:
    StSatProcessor& proc;
    const int band;
    std::unique_ptr<st::Segmented> position;
    std::unique_ptr<st::Knob> upT, upR, downT, downR, attack, release;
    juce::Rectangle<float> graph;
    float liveIn = -100.0f, liveGain = 0.0f;

    void timerCallback() override;
};

//==============================================================================
/** Per-band Space (reverb) editor: sound, shape, compression and ducking. */
class SpacePopover : public st::Popover, private juce::Timer
{
public:
    SpacePopover (StSatProcessor&, int band);
    ~SpacePopover() override { stopTimer(); }

    static constexpr int panelWidth = 660, panelHeight = 270;
    static constexpr int width = panelWidth + 2 * margin, height = panelHeight + 2 * margin;
    int getBand() const noexcept { return band; }

protected:
    void layoutContent (juce::Rectangle<int>) override;
    void paintContent (juce::Graphics&) override;

private:
    StSatProcessor& proc;
    const int band;
    std::unique_ptr<st::Segmented> type;
    std::unique_ptr<st::Knob> amount, decay, size, predelay, tone, width_, comp, duck, release;
    std::unique_ptr<st::Dropdown> duckSource;
    juce::Rectangle<float> graph, dynArea;
    float duckDb = 0.0f, wetDb = -100.0f;

    void timerCallback() override;
};

//==============================================================================
/** Bottom bar: text-only settings on the left, master values on the right. */
class FooterBar : public juce::Component
{
public:
    explicit FooterBar (StSatProcessor&);
    std::function<void (int)> onAnalyzerModeChanged;
    void setAnalyzerMode (int);

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    st::Dropdown quality, slope;
    st::ToggleChip autoGain, delta;
    st::FlatButton analyzer { "", "Spectrum analyser" };
    st::NumberBox input, mix, output, pan;
    int analyzerMode = 1;
    std::vector<float> dividers;
};

//==============================================================================
/** The notch in the middle of the footer's top edge: opens and closes the modulation section above it. Its arrow shows
    where a click sends that section: down while it is open, up while it is closed. */
class DrawerNotch : public juce::Button
{
public:
    DrawerNotch();
    static constexpr int width = 104, height = 17;

    /** Eases the arrow and the hover light. `open` is how far the section is open (0..1). */
    void update (double dt, float open);
    void paintButton (juce::Graphics&, bool over, bool down) override;
    bool hitTest (int x, int y) override;

private:
    st::Animated hover;
    float openAmount = 1.0f;
};

} // namespace stsat
