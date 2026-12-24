#include "Look.h"
#include "../dsp/Saturation.h"

namespace stsat::look
{

void applyTheme()
{
    // The same graphite as ST EQ, so the two read as one family.
    auto& t = st::Theme::get();
    t.displayTop   = juce::Colour (0xff27252c);
    t.displayGlow  = juce::Colour (0xff3b3a43);
    t.bg0 = juce::Colour (0xff111013);
    t.bg1 = juce::Colour (0xff18171b);
    t.bg2 = juce::Colour (0xff1f1e23);
    t.bg3 = juce::Colour (0xff29282e);
    t.bg4 = juce::Colour (0xff36353c);
    t.stroke = juce::Colour (0xff36353b);
    t.strokeSoft = juce::Colour (0xff201f24);
    t.glassPanel = juce::Colour (0xa8292830);
    t.text = juce::Colour (0xffeeedf1);
    t.textDim = juce::Colour (0xffa3a1aa);
    t.textFaint = juce::Colour (0xff8f8d97);
    t.spectrum = juce::Colour (0xffd9d7e0);
    t.curve = juce::Colour (0xfff5f1ec);

    // Smoked glass, lifted tabs, open knob outlines; no red anywhere. What has no colour of its own (focus rings,
    // carets, Mix and Out) is a quiet light grey.
    t.style = st::Theme::Style::silk;
    t.accent  = juce::Colour (0xffc9c6d3);
    t.accent2 = juce::Colour (0xffdddae6);
    t.positive = juce::Colour (0xff4cd07d);
    t.warning  = juce::Colour (0xffd8d04f);
    t.danger   = juce::Colour (0xfff09a3d);
    t.modulation = juce::Colour (0xff4fd6e0);
    // modulation sources: LFO 1 cyan, Env 1 yellow, Macro 1 green, then the rest
    t.series = { juce::Colour (0xff4cd07d), juce::Colour (0xff4fd6e0), juce::Colour (0xff5b9bf0), juce::Colour (0xffd8d04f),
                 juce::Colour (0xffa873f2), juce::Colour (0xffe58bd0), juce::Colour (0xfff09a3d), juce::Colour (0xff8f9bf5) };
}

juce::Colour bandColour (int band) noexcept
{
    static const juce::uint32 colours[] { 0xfff09a3d, 0xffa873f2, 0xff5b9bf0, 0xff4cd07d, 0xffd8d04f, 0xff4fd6e0 };
    return juce::Colour (colours[(size_t) (((band % 6) + 6) % 6)]);
}

} // namespace stsat::look

namespace stsat
{

juce::PopupMenu buildStyleMenu (int currentStyle)
{
    juce::PopupMenu menu;
    for (auto& category : getStyleCategories())
    {
        menu.addSectionHeader (category);
        for (int i = 0; i < getNumStyles(); ++i)
            if (juce::String (getStyleInfo (i).category) == category)
                menu.addItem (juce::PopupMenu::Item (getStyleInfo (i).name).setID (i + 1).setTicked (i == currentStyle));
    }
    return menu;
}

} // namespace stsat
