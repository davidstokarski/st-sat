#pragma once
#include "SpectrumRaster.h"

namespace stsat
{

/** Full-window band display: one smooth level line across the window with a pill handle per band (drag = Level),
    crossover lines with grip buttons (handles and crossovers answer like knobs: double-click types, Cmd / Ctrl- or Alt-click
    resets, right-click opens the menu, the wheel turns), modulation dots, and behind them the analyser: the output in light grey and, glowing above
    it in the bands' colours, what the saturation adds. Everything eases (selection, hover, handle motion).

    Every crossover takes modulation like a knob: drop a source on its line or grip, or right-click it. The grip stays at the
    frequency that is set; a line in the source's colour shows where the split is now, and a bar at the top how far it goes
    (drag the bar = depth). */
class MultibandDisplay : public juce::Component, public juce::DragAndDropTarget
{
public:
    explicit MultibandDisplay (StSatProcessor&);
    ~MultibandDisplay() override;

    std::function<void (int band)> onBandSelected;
    /** Double-click on a band's handle: its level wants to be typed. */
    std::function<void (int band)> onTypeLevel;
    /** Right-click on a band's handle: the menu of its level. The band is selected by then. */
    std::function<void (const juce::MouseEvent&)> onLevelMenu;
    /** A crossover is about to be typed, in a field there. */
    std::function<void (juce::Rectangle<int>)> onFieldOpens;
    void setSelectedBand (int b) { selected = b; }
    int getSelectedBand() const noexcept { return selected; }

    /** off: no analyser. post: the output, with what the saturation adds in colour. preAndPost: the same plus a faint line for
        the input. (Saved with the session as 0 / 1 / 2.) */
    enum class AnalyzerMode { off, post, preAndPost };
    void setAnalyzerMode (AnalyzerMode m);

    /** Vertical range used for band handles (local y): top of travel and bottom of travel. */
    void setHandleRange (float topY, float bottomY);

    float getBandCentreX (int band) const;
    juce::Range<float> getBandXRange (int band) const;
    std::function<void (double dt)> onFrame;

    /** What lies behind the handles: backdrop, analyser and crossover lines, for a glass panel that blurs them: the analyser is
        drawn at a quarter of the resolution. */
    void paintBehindGlass (juce::Graphics&);
    /** The graphite backdrop of the whole window. The display paints its own part of it and blends into whatever is below;
        an editor can fill its background with this so both match exactly. */
    static void paintBackdrop (juce::Graphics&, juce::Rectangle<float> window);

    /** True while the wheel turns something here and the pointer rests below `y`: what would slide under it has to wait. */
    bool isTurnedBelow (float y) const noexcept { return wheel.isOn() && turnedAtY > y; }

    /** One frame of motion (the display's own clock calls it; public for tests). */
    void advanceFrame (double dt) { frame (dt); }
    /** Tests only: draw everything anew next time. */
    void forgetPictures();

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    bool isInterestedInDragSource (const SourceDetails&) override;
    void itemDragEnter (const SourceDetails&) override;
    void itemDragMove (const SourceDetails&) override;
    void itemDragExit (const SourceDetails&) override;
    void itemDropped (const SourceDetails&) override;

    /** A crossover's grip (local). */
    juce::Point<float> getCrossoverGrip (int i) const { return gripBounds (i).getCentre(); }
    /** What the modulation of a crossover looks like now (local x; not active = nothing is routed to it). */
    struct CrossoverModulation
    {
        bool active = false;
        float lo = 0.0f, hi = 0.0f, now = 0.0f, y = 0.0f;   // the range bar's ends and height, and where the split is
        juce::Colour colour;
        int depthPercent = 0;
    };
    const CrossoverModulation& getCrossoverModulation (int i) const { return xoverMod[(size_t) i]; }

private:
    StSatProcessor& proc;
    HarmonicsAnalyzer spectrum;
    SpectrumRaster raster;
    juce::Image backdrop, backdropSmall;       // the second at a quarter of the size, for the glass
    float backdropScale = 0.0f;
    AnalyzerMode analyzerMode = AnalyzerMode::post;
    int selected = 0;
    juce::Rectangle<float> plot;
    float handleTop = 90.0f, handleBottom = 300.0f;

    enum class Target { none, crossover, crossoverDepth, handle, bandBody };
    struct Hit { Target target = Target::none; int index = -1; };
    Hit hover, drag, turned;         // turned: by the wheel, which takes a handle away from under the pointer
    float turnedAtY = 0.0f;
    float dragStartValue = 0.0f;
    st::PointerTrail trail;          // a handle or crossover follows the pointer
    st::ValueDrag valueDrag;         // a band's open area and a modulation depth are turned
    st::WheelTurn wheel;
    juce::RangedAudioParameter* dragParam = nullptr;
    void endDrag();

    // modulation of the crossovers
    class CrossoverZone;
    std::array<std::unique_ptr<CrossoverZone>, kMaxCrossovers> zones;   // over the grips; the binder and the trails find them
    std::array<CrossoverModulation, kMaxCrossovers> xoverMod;
    int dropTarget = -1;                          // the crossover under a source that is being dragged
    float depthSign = 1.0f;
    void updateZones();
    bool updateCrossoverModulation();
    juce::Rectangle<float> modulationBounds (const CrossoverModulation&) const;
    int crossoverForDrop (juce::Point<float>) const;
    void setDropTarget (int);
    void drawCrossoverModulation (juce::Graphics&);

    // typing a crossover's frequency, over the grip
    st::ValueEntry valueEntry;
    juce::Component::SafePointer<juce::TextEditor> entry;      // its field, while it is open
    int typed = 0;
    void typeCrossover (int i);
    juce::Rectangle<float> bubbleBounds (int i, float width) const;

    std::array<st::Animated, kMaxBands> handleY, hoverAmt, selectAmt;
    std::array<st::Animated, kMaxCrossovers> xoverHover, xoverPos;
    st::Animated hintAlpha;
    double sinceCheck = 0.0;
    int lastBandCount = -1;

    /** Lines, grips, handles and their texts, kept while they stand still. */
    st::StillPicture<uint32_t> overlay;
    uint32_t overlayVersion = 0;
    juce::String overlayState;                    // everything in it that isn't animated
    juce::String describeOverlay() const;
    void drawOverlay (juce::Graphics&);
    std::unique_ptr<st::FrameClock> clock;

    static constexpr float minHz = 20.0f, maxHz = 20000.0f;
    float xForHz (float hz) const noexcept;
    float hzForX (float x) const noexcept;
    float yForDrive (float db) const noexcept;
    float driveForY (float y) const noexcept;

    int numBands() const { return proc.getNumBands(); }
    float crossover (int i) const;
    int bandAtX (float x) const;
    juce::Rectangle<float> handleBounds (int b) const;
    juce::Rectangle<float> gripBounds (int i) const;

    Hit hitTestAt (juce::Point<float>) const;
    Hit turnedOrAt (const juce::MouseEvent&);
    void frame (double dt);

    /** Half the width over which the level line passes from one band's level to the next at crossover i. */
    float easeWidth (int i) const;
    float lineY (float x) const;
    juce::Colour handleColour (int b) const;

    void drawBackdrop (juce::Graphics&, bool small);
    void drawSpectrum (juce::Graphics&, bool small);
    SpectrumRaster::Look spectrumLook() const;
    void drawCrossoverLines (juce::Graphics&);
    void drawLevelLine (juce::Graphics&);
    void drawGrips (juce::Graphics&);
    void drawHandles (juce::Graphics&);
    void drawModDots (juce::Graphics&);
};

} // namespace stsat
