#pragma once
#include <st_shell/st_shell.h>

namespace stsat::look
{

/** ST Sat's identity on the shell's theme: neutral near-black graphite, white logo, light-grey analyser. The only
    strong colours are the bands' own (bandColour) and the modulation sources'. Called once by the processor. */
void applyTheme();

/** Band b's colour: its handle, the harmonics it adds, and every control that edits it. */
juce::Colour bandColour (int band) noexcept;

} // namespace stsat::look

namespace stsat
{
/** The saturation styles by category (item ids: style + 1), the current one ticked. */
juce::PopupMenu buildStyleMenu (int currentStyle);
}
