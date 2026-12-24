#pragma once
#include "../PluginProcessor.h"

namespace stsat
{

/** ST Sat's card in the multiview (st::MultiView via StSatProcessor::createStripView). Small: a bar per band, as high as its
    drive. Otherwise the output spectrum in the bands' colours with the drive as a line over it; in the open card a band's
    pill moves its drive and brings its knobs, the crossovers can be dragged and the chip opens the style menu. */
class SatStrip : public st::CardView
{
public:
    explicit SatStrip (StSatProcessor&);
    int getSelectedBand() const noexcept { return selected; }

private:
    StSatProcessor& proc;
    st::card::Spectrum spectrum;
    struct State
    {
        int bands = 0;
        std::array<float, kMaxBands> drive {};
        std::array<int, kMaxBands> style {};
        std::array<bool, kMaxBands> on {};
        std::array<float, kMaxCrossovers> crossover {};
        bool operator== (const State&) const = default;
    } state;
    int selected = 0;

    State readState() const;
    float edge (int i) const;       // left edge of band i, 0..1 (i = the number of bands: 1)
    static float yOf (float drive, juce::Rectangle<float> r) { return r.getY() + r.getHeight() * (0.66f - 0.46f * drive / 48.0f); }
    void showStyleMenu();
    void paintPicture (juce::Graphics&, juce::Rectangle<float>, Mode) override;
    bool advance (double dt) override;
    Heading getHeading() const override;
    std::vector<Handle> getHandles (juce::Rectangle<float>) const override;
    std::vector<KnobSpec> getKnobs() const override;
};

} // namespace stsat
