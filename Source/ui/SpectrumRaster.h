#pragma once
#include "HarmonicsAnalyzer.h"

namespace stsat
{

/** Draws the analyser picture: a light-grey body with fine threads under its edge, and above it, in the bands' colours,
    what the saturation adds. Everything fades out towards the floor.

    It writes the pixels itself, column by column, into one image: the whole picture is a function of x, so this costs a
    fraction of filling paths with gradients, and the fade to the floor comes for free. */
class SpectrumRaster
{
public:
    struct Look
    {
        juce::Colour body, line;                       // fill and edge of the grey part
        std::array<juce::Colour, kMaxBands> bands;     // the colours of what each band adds
        bool input = false;                            // also a faint outline of the input
    };

    /** The picture covers `area` (component coordinates); 0 dB at its top, `floorDb` at its bottom; frequencies from
        loHz to hiHz. */
    void setGeometry (juce::Rectangle<float> area, float loHz, float hiHz, float floorDb);
    void markDirty() noexcept { dirty = true; }
    void draw (juce::Graphics&, const HarmonicsAnalyzer&, const Look&);

private:
    juce::Rectangle<float> area;
    float loHz = 20.0f, hiHz = 20000.0f, floorDb = -84.0f, scale = 0.0f;
    bool dirty = true;
    juce::Image image;

    // per pixel column: where it reads the analyser (point index, quadratic spline weights) and what it found
    struct Column { int point; float w0, w1, w2; };
    std::vector<Column> columns;
    std::vector<float> top, body, in, red, green, blue, glow, softTop, softBody, line;

    void prepare (float newScale);
    void render (const HarmonicsAnalyzer&, const Look&);
    void sample (const HarmonicsAnalyzer::Levels&, std::vector<float>& y) const;
    template <typename ColourAt> void stroke (juce::Image::BitmapData&, const std::vector<float>& y, float width, ColourAt&&) const;
    float fadeAt (float y) const noexcept;
};

} // namespace stsat
