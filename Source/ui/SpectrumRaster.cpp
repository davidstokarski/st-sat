#include "SpectrumRaster.h"

namespace stsat
{

void SpectrumRaster::setGeometry (juce::Rectangle<float> a, float lo, float hi, float floor)
{
    if (a == area && juce::approximatelyEqual (lo, loHz) && juce::approximatelyEqual (hi, hiHz) && juce::approximatelyEqual (floor, floorDb)) return;
    area = a;
    loHz = lo;
    hiHz = hi;
    floorDb = floor;
    scale = 0.0f;
}

void SpectrumRaster::prepare (float newScale)
{
    scale = newScale;
    const int w = juce::jmax (1, juce::roundToInt (area.getWidth() * scale)), h = juce::jmax (1, juce::roundToInt (area.getHeight() * scale));
    image = juce::Image (juce::Image::ARGB, w, h, false);
    columns.resize ((size_t) w);
    for (auto* v : { &top, &body, &in, &red, &green, &blue, &glow, &softTop, &softBody, &line }) v->assign ((size_t) w, 0.0f);

    const float p0 = HarmonicsAnalyzer::pointForFrequency (loHz), p1 = HarmonicsAnalyzer::pointForFrequency (hiHz);
    for (int x = 0; x < w; ++x)
    {
        // quadratic B-spline through the analyser's points: the same soft line st::SpectrumAnalyzer::createPath draws
        const float p = juce::jlimit (1.0f, (float) HarmonicsAnalyzer::numPoints - 2.001f, p0 + (p1 - p0) * ((float) x + 0.5f) / (float) w);
        const int c = (int) (p + 0.5f);
        const float t = p - (float) c;   // -0.5 .. 0.5
        columns[(size_t) x] = { c, 0.5f * juce::square (0.5f - t), 0.75f - t * t, 0.5f * juce::square (0.5f + t) };
    }
    dirty = true;
}

void SpectrumRaster::sample (const HarmonicsAnalyzer::Levels& db, std::vector<float>& y) const
{
    const float perDb = (float) image.getHeight() / floorDb;   // negative: pixels down per dB
    const float lowest = floorDb - 8.0f;
    for (size_t x = 0; x < columns.size(); ++x)
    {
        const auto& c = columns[x];
        auto at = [&] (int i) { return juce::jlimit (lowest, 0.0f, db[(size_t) i]); };
        y[x] = (c.w0 * at (c.point - 1) + c.w1 * at (c.point) + c.w2 * at (c.point + 1)) * perDb;
    }
}

float SpectrumRaster::fadeAt (float y) const noexcept
{
    // full down to about seven tenths, gone at the floor
    const float t = y / (float) image.getHeight();
    return juce::jlimit (0.0f, 1.0f, (1.0f - t) / 0.275f);
}

namespace
{
    /** Premultiplied colour over a premultiplied pixel. */
    inline void blend (juce::PixelARGB& p, float r, float g, float b, float a) noexcept
    {
        const float keep = 1.0f - a;
        auto mix = [keep] (juce::uint8 old, float add) { return (juce::uint8) juce::jmin (255.0f, (float) old * keep + add * 255.0f + 0.5f); };
        p.setARGB (mix (p.getAlpha(), a), mix (p.getRed(), r * a), mix (p.getGreen(), g * a), mix (p.getBlue(), b * a));
    }
}

template <typename ColourAt>
void SpectrumRaster::stroke (juce::Image::BitmapData& bd, const std::vector<float>& y, float width, ColourAt&& colourAt) const
{
    const int w = bd.width, h = bd.height;
    const float half = 0.5f * width * scale;
    for (int x = 0; x < w; ++x)
    {
        float r, g, b, a;
        colourAt (x, r, g, b, a);
        if (a < 0.004f) continue;
        const float yc = y[(size_t) x], slope = 0.5f * (y[(size_t) juce::jmin (w - 1, x + 1)] - y[(size_t) juce::jmax (0, x - 1)]);
        const float stretch = std::sqrt (1.0f + slope * slope), reach = (half + 0.5f) * stretch;
        const int y0 = juce::jmax (0, (int) std::floor (yc - reach - 0.5f)), y1 = juce::jmin (h - 1, (int) std::ceil (yc + reach - 0.5f));
        for (int yy = y0; yy <= y1; ++yy)
        {
            const float cover = juce::jlimit (0.0f, juce::jmin (1.0f, 2.0f * half), half + 0.5f - std::abs ((float) yy + 0.5f - yc) / stretch);
            if (cover > 0.0f) blend (*reinterpret_cast<juce::PixelARGB*> (bd.getPixelPointer (x, yy)), r, g, b, a * cover * fadeAt ((float) yy));
        }
    }
}

void SpectrumRaster::render (const HarmonicsAnalyzer& an, const Look& look)
{
    const int w = image.getWidth(), h = image.getHeight();
    sample (an.getOutputDb(), top);
    sample (an.getCleanDb(), body);

    // Colour of what is added, per column; its outline appears only where there is something to outline.
    for (int x = 0; x < w; ++x)
    {
        const auto& c = columns[(size_t) x];
        float r = 0.0f, g = 0.0f, b = 0.0f;
        for (int k = 0; k < kMaxBands; ++k)
        {
            const float s = c.w0 * an.getBandShare (c.point - 1, k) + c.w1 * an.getBandShare (c.point, k) + c.w2 * an.getBandShare (c.point + 1, k);
            if (s <= 0.0f) continue;
            r += s * look.bands[(size_t) k].getFloatRed();
            g += s * look.bands[(size_t) k].getFloatGreen();
            b += s * look.bands[(size_t) k].getFloatBlue();
        }
        red[(size_t) x] = r;
        green[(size_t) x] = g;
        blue[(size_t) x] = b;
        const float t = juce::jlimit (0.0f, 1.0f, ((body[(size_t) x] - top[(size_t) x]) / scale - 0.4f) / 2.4f);
        glow[(size_t) x] = t * t * (3.0f - 2.0f * t);
    }

    // a steep edge crosses several rows within one column: spread it over as many
    auto softness = [w] (const std::vector<float>& y, std::vector<float>& out)
    {
        for (int x = 0; x < w; ++x)
            out[(size_t) x] = 1.0f / juce::jmax (1.0f, 0.5f * std::abs (y[(size_t) juce::jmin (w - 1, x + 1)] - y[(size_t) juce::jmax (0, x - 1)]));
    };
    softness (top, softTop);
    softness (body, softBody);

    juce::Image::BitmapData bd (image, juce::Image::BitmapData::writeOnly);
    const int first = juce::jlimit (0, h, (int) std::floor (*std::min_element (top.begin(), top.end())) - 4);
    for (int y = 0; y < first; ++y) juce::zeromem (bd.getLinePointer (y), (size_t) (w * bd.pixelStride));

    const float bodyRed = look.body.getFloatRed(), bodyGreen = look.body.getFloatGreen(), bodyBlue = look.body.getFloatBlue();
    for (int y = first; y < h; ++y)
    {
        const float fade = 255.0f * fadeAt ((float) y), yy = (float) y + 0.5f;
        // the grey thins out towards the floor
        const float bodyAlpha = fade * juce::jmap (juce::jlimit (0.0f, 1.0f, ((float) y / (float) h - 0.48f) / 0.52f), 0.40f, 0.14f), glowAlpha = fade * 0.5f;
        auto* px = reinterpret_cast<juce::uint32*> (bd.getLinePointer (y));
        const float *t = top.data(), *b = body.data(), *st = softTop.data(), *sb = softBody.data(), *r = red.data(), *g = green.data(), *bl = blue.data();
        for (int x = 0; x < w; ++x)
        {
            const float ct = juce::jmin (1.0f, juce::jmax (0.0f, (yy - t[x]) * st[x] + 0.5f));
            const float cb = juce::jmin (1.0f, juce::jmax (0.0f, (yy - b[x]) * sb[x] + 0.5f));
            const float ga = juce::jmax (0.0f, ct - cb) * glowAlpha, ba = cb * bodyAlpha;
            // premultiplied 0xAARRGGBB, JUCE's pixel layout on macOS and Windows
            px[x] = ((juce::uint32) (int) (ga + ba + 0.5f) << 24)
                  | ((juce::uint32) (int) (ga * r[x] + ba * bodyRed + 0.5f) << 16)
                  | ((juce::uint32) (int) (ga * g[x] + ba * bodyGreen + 0.5f) << 8)
                  |  (juce::uint32) (int) (ga * bl[x] + ba * bodyBlue + 0.5f);
        }
    }

    const float lr = look.line.getFloatRed(), lg = look.line.getFloatGreen(), lb = look.line.getFloatBlue();
    auto grey = [&] (float alpha) { return [=] (int, float& r, float& g, float& b, float& a) { r = lr; g = lg; b = lb; a = alpha; }; };

    // the body's edge, and under it a few threads: the same line, each a little lower and flatter
    static constexpr float threads[] = { 0.22f, 0.16f, 0.11f, 0.07f };
    for (int k = 0; k < 4; ++k)
    {
        const float squash = 1.0f - 0.045f * (float) (k + 1), drop = 7.2f * scale * (float) (k + 1);
        for (int x = 0; x < w; ++x) line[(size_t) x] = (float) h - ((float) h - body[(size_t) x]) * squash + drop;
        stroke (bd, line, 0.9f, grey (threads[k]));
    }
    stroke (bd, body, 1.0f, grey (0.62f));

    if (look.input)
    {
        sample (an.getInputDb(), in);
        stroke (bd, in, 1.0f, grey (0.34f));
    }

    stroke (bd, top, 1.25f, [this] (int x, float& r, float& g, float& b, float& a) { const auto i = (size_t) x; r = red[i]; g = green[i]; b = blue[i]; a = glow[i]; });
}

void SpectrumRaster::draw (juce::Graphics& g, const HarmonicsAnalyzer& an, const Look& look)
{
    if (area.isEmpty()) return;
    const float wanted = juce::jlimit (1.0f, 2.0f, g.getInternalContext().getPhysicalPixelScaleFactor());
    if (std::abs (wanted - scale) > 0.01f || image.isNull()) prepare (wanted);
    if (dirty) render (an, look);
    dirty = false;
    g.setOpacity (1.0f);
    g.drawImage (image, area, juce::RectanglePlacement::stretchToFit);
}

} // namespace stsat
