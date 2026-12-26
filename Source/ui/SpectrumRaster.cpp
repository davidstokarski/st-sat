#include "SpectrumRaster.h"

namespace stsat
{

namespace
{
    constexpr float threadAlpha[] = { 0.22f, 0.16f, 0.11f, 0.07f };
    constexpr float threadWidth = 0.9f, edgeWidth = 1.0f, glowWidth = 1.25f, faintest = 0.004f;

    /** An opaque colour (0xffRRGGBB) over a premultiplied pixel, two channels at a time; alpha 0..1. */
    inline juce::uint32 over (juce::uint32 p, juce::uint32 colour, float alpha) noexcept
    {
        const auto a = (juce::uint32) (int) (alpha * 256.0f + 0.5f), keep = 256u - a;
        const juce::uint32 rb = (p & 0xff00ffu) * keep + (colour & 0xff00ffu) * a + 0x800080u,
                           ag = ((p >> 8) & 0xff00ffu) * keep + ((colour >> 8) & 0xff00ffu) * a + 0x800080u;
        return ((rb >> 8) & 0xff00ffu) | (ag & 0xff00ff00u);
    }

    inline juce::uint32 packed (float r, float g, float b) noexcept
    {
        auto level = [] (float v) { return (juce::uint32) juce::jlimit (0, 255, (int) (v * 255.0f + 0.5f)); };
        return 0xff000000u | (level (r) << 16) | (level (g) << 8) | level (b);
    }

    /** Columns of n pixels, each `apart` after the one before,  into w columns of an image whose lines are `stride`
        pixels long. */
    void columnsToLines (const juce::uint32* from, int apart, int n, juce::uint32* to, int stride, int w) noexcept
    {
        int x = 0;
        for (; x + 4 <= w; x += 4)
        {
            const juce::uint32 *a = from + x * apart, *b = a + apart, *c = b + apart, *d = c + apart;
            auto* line = to + x;
            int y = 0;
           #if JUCE_ARM && defined (__ARM_NEON)
            for (; y + 4 <= n; y += 4, line += 4 * stride)
            {
                const auto ab = vtrnq_u32 (vld1q_u32 (a + y), vld1q_u32 (b + y)), cd = vtrnq_u32 (vld1q_u32 (c + y), vld1q_u32 (d + y));
                vst1q_u32 (line,              vcombine_u32 (vget_low_u32 (ab.val[0]),  vget_low_u32 (cd.val[0])));
                vst1q_u32 (line + stride,     vcombine_u32 (vget_low_u32 (ab.val[1]),  vget_low_u32 (cd.val[1])));
                vst1q_u32 (line + 2 * stride, vcombine_u32 (vget_high_u32 (ab.val[0]), vget_high_u32 (cd.val[0])));
                vst1q_u32 (line + 3 * stride, vcombine_u32 (vget_high_u32 (ab.val[1]), vget_high_u32 (cd.val[1])));
            }
           #elif JUCE_INTEL
            auto load = [] (const juce::uint32* p) { return _mm_loadu_si128 (reinterpret_cast<const __m128i*> (p)); };
            auto store = [] (juce::uint32* p, __m128i v) { _mm_storeu_si128 (reinterpret_cast<__m128i*> (p), v); };
            for (; y + 4 <= n; y += 4, line += 4 * stride)
            {
                const auto va = load (a + y), vb = load (b + y), vc = load (c + y), vd = load (d + y);
                const auto ab0 = _mm_unpacklo_epi32 (va, vb), ab1 = _mm_unpackhi_epi32 (va, vb), cd0 = _mm_unpacklo_epi32 (vc, vd), cd1 = _mm_unpackhi_epi32 (vc, vd);
                store (line,              _mm_unpacklo_epi64 (ab0, cd0));
                store (line + stride,     _mm_unpackhi_epi64 (ab0, cd0));
                store (line + 2 * stride, _mm_unpacklo_epi64 (ab1, cd1));
                store (line + 3 * stride, _mm_unpackhi_epi64 (ab1, cd1));
            }
           #endif
            for (; y < n; ++y, line += stride) { line[0] = a[y]; line[1] = b[y]; line[2] = c[y]; line[3] = d[y]; }
        }
        for (; x < w; ++x)
            for (int y = 0; y < n; ++y) to[y * stride + x] = from[x * apart + y];
    }
}

void SpectrumRaster::setGeometry (juce::Rectangle<float> a, float lo, float hi, float floor)
{
    if (a == area && juce::approximatelyEqual (lo, loHz) && juce::approximatelyEqual (hi, hiHz) && juce::approximatelyEqual (floor, floorDb)) return;
    area = a;
    loHz = lo;
    hiHz = hi;
    floorDb = floor;
    full.scale = small.scale = 0.0f;
}

//==============================================================================
void SpectrumRaster::Picture::prepare (const SpectrumRaster& o, float newScale)
{
    scale = newScale;
    width = juce::jmax (1, juce::roundToInt (o.area.getWidth() * scale));
    height = juce::jmax (1, juce::roundToInt (o.area.getHeight() * scale));
    const auto w = (size_t) width;
    columns.resize (w);
    for (auto* v : { &top, &body, &red, &green, &blue, &glow, &softTop, &softBody }) v->assign (w, 0.0f);
    for (auto& l : lines)
    {
        for (auto* v : { &l.y, &l.alpha, &l.perRow }) v->assign (w, 0.0f);
        l.first.assign (w, 0);
        l.last.assign (w, 0);
    }
    firstRow.assign (w, 0);
    evenFrom.assign (w, 0);
    edgeFrom.assign (w, 0);
    fullFrom.assign (w, 0);

    const float p0 = HarmonicsAnalyzer::pointForFrequency (o.loHz), p1 = HarmonicsAnalyzer::pointForFrequency (o.hiHz);
    for (int x = 0; x < width; ++x)
    {
        // quadratic B-spline through the analyser's points: the same soft line st::SpectrumAnalyzer::createPath draws
        const float p = juce::jlimit (1.0f, (float) HarmonicsAnalyzer::numPoints - 2.001f, p0 + (p1 - p0) * ((float) x + 0.5f) / (float) width);
        const int c = (int) (p + 0.5f);
        const float t = p - (float) c;   // -0.5 .. 0.5
        columns[(size_t) x] = { c, 0.5f * juce::square (0.5f - t), 0.75f - t * t, 0.5f * juce::square (0.5f + t) };
    }

    for (auto* v : { &fade, &glowAlpha, &bodyAlpha }) v->assign ((size_t) height + 4, 0.0f);   // (four more, all dark, see drawLine)
    evenColumn.clear();
    for (int y = 0; y < height; ++y)
    {
        const auto i = (size_t) y;
        const float down = (float) y / (float) height;
        fade[i] = juce::jlimit (0.0f, 1.0f, (1.0f - down) / 0.275f);   // full down to about seven tenths, gone at the floor
        glowAlpha[i] = 255.0f * fade[i] * 0.5f;
        bodyAlpha[i] = 255.0f * fade[i] * juce::jmap (juce::jlimit (0.0f, 1.0f, (down - 0.48f) / 0.52f), 0.40f, 0.14f);   // the grey thins out
    }
}

void SpectrumRaster::Picture::sample (const HarmonicsAnalyzer::Levels& db, float floorDb, std::vector<float>& y) const
{
    const float perDb = (float) height / floorDb;   // negative: pixels down per dB
    const float lowest = floorDb - 8.0f;
    for (size_t x = 0; x < columns.size(); ++x)
    {
        const auto& c = columns[x];
        auto at = [&] (int i) { return juce::jlimit (lowest, 0.0f, db[(size_t) i]); };
        y[x] = (c.w0 * at (c.point - 1) + c.w1 * at (c.point) + c.w2 * at (c.point + 1)) * perDb;
    }
}

void SpectrumRaster::Picture::place (Line& l, float lineWidth)
{
    // the rows each line touches: a steep one crosses many within a column
    l.half = 0.5f * lineWidth * scale;
    const float bottom = (float) (height - 1);
    const auto* y = l.y.data();
    for (int x = 0; x < width; ++x)
    {
        const float slope = 0.5f * (y[juce::jmin (width - 1, x + 1)] - y[juce::jmax (0, x - 1)]);
        const float stretch = std::sqrt (1.0f + slope * slope), reach = (l.half + 0.5f) * stretch + 0.5f;
        l.perRow[(size_t) x] = 1.0f / stretch;
        l.first[(size_t) x] = (int) juce::jlimit (0.0f, bottom + 1.0f, std::floor (y[x] - reach));
        l.last[(size_t) x] = (int) juce::jlimit (-1.0f, bottom, std::ceil (y[x] + reach - 1.0f));
    }
    for (size_t x = 0; x < (size_t) width; ++x)
        if (l.alpha[x] >= faintest && l.last[x] >= l.first[x])
        {
            firstRow[x] = juce::jmin (firstRow[x], l.first[x]);
            evenFrom[x] = juce::jmax (evenFrom[x], l.last[x] + 1);
        }
}

void SpectrumRaster::Picture::read (const SpectrumRaster& o, const HarmonicsAnalyzer& an, const Look& newLook)
{
    if (evenColumn.empty() || newLook.body != look.body)
    {
        evenColumn.resize ((size_t) height);
        for (size_t y = 0; y < evenColumn.size(); ++y)
        {
            const float a = bodyAlpha[y];
            evenColumn[y] = ((juce::uint32) (int) (a + 0.5f) << 24)
                          | ((juce::uint32) (int) (a * newLook.body.getFloatRed() + 0.5f) << 16)
                          | ((juce::uint32) (int) (a * newLook.body.getFloatGreen() + 0.5f) << 8)
                          |  (juce::uint32) (int) (a * newLook.body.getFloatBlue() + 0.5f);
        }
    }
    look = newLook;
    const int w = width, h = height;
    sample (an.getOutputDb(), o.floorDb, top);
    sample (an.getCleanDb(), o.floorDb, body);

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

    // where each column begins, and from where on nothing changes any more
    for (int x = 0; x < w; ++x)
    {
        const auto i = (size_t) x;
        const float t = 0.5f / softTop[i], b = 0.5f / softBody[i];
        firstRow[i] = edgeFrom[i] = juce::jlimit (0, h, (int) std::floor (juce::jmin (top[i] - t, body[i] - b) - 0.5f));
        evenFrom[i] = fullFrom[i] = juce::jlimit (0, h, (int) std::ceil (juce::jmax (top[i] + t, body[i] + b) + 0.5f));
    }

    // the threads under the body's edge: the same line, each a little lower and flatter; then the edge itself, the input and
    // the outline of what is added
    for (int k = 0; k < 4; ++k)
    {
        const float squash = 1.0f - 0.045f * (float) (k + 1), drop = 7.2f * scale * (float) (k + 1);
        auto& l = lines[(size_t) k];
        for (int x = 0; x < w; ++x) l.y[(size_t) x] = (float) h - ((float) h - body[(size_t) x]) * squash + drop;
        std::fill (l.alpha.begin(), l.alpha.end(), threadAlpha[k]);
        place (l, threadWidth);
    }
    auto& edge = lines[lineEdge];
    edge.y = body;
    std::fill (edge.alpha.begin(), edge.alpha.end(), 0.62f);
    place (edge, edgeWidth);
    auto& input = lines[lineInput];
    std::fill (input.alpha.begin(), input.alpha.end(), look.input ? 0.34f : 0.0f);
    if (look.input) { sample (an.getInputDb(), o.floorDb, input.y); place (input, edgeWidth); }
    auto& outline = lines[lineGlow];
    outline.y = top;
    outline.alpha = glow;
    place (outline, glowWidth);
}

//==============================================================================
void SpectrumRaster::Picture::drawLine (juce::uint32* column, int x, int y0, int y1, const Line& l, juce::uint32 colour) const
{
    const auto i = (size_t) x;
    if (l.alpha[i] < faintest) return;
    const int first = juce::jmax (y0, l.first[i]), count = juce::jmin (y1 - 1, l.last[i]) - first + 1;
    if (count <= 0) return;
    const float edge = l.half + 0.5f, most = juce::jmin (1.0f, 2.0f * l.half), perRow = l.perRow[i], alpha = l.alpha[i];
    const float start = (float) first + 0.5f - l.y[i];
    auto* p = column + (first - y0);
    const float* f = fade.data() + first;
    const int rows = (count + 3) & ~3;   // whole groups of four, which the processor does at once: the line is not there in the extra rows
    for (int k = 0; k < rows; ++k)
    {
        const float cover = juce::jmax (0.0f, juce::jmin (most, edge - std::abs (start + (float) k) * perRow));
        p[k] = over (p[k], colour, alpha * cover * f[k]);
    }
}

void SpectrumRaster::Picture::write (juce::Image::BitmapData& bd, int atX, int atY, int x0, int x1, int y0, int y1)
{
    if (x1 - x0 > tileWidth)
    {
        for (int x = x0; x < x1; x += tileWidth) write (bd, atX + x - x0, atY, x, juce::jmin (x1, x + tileWidth), y0, y1);
        return;
    }

    // Column by column into a buffer that holds each of them in one piece: a column has only a few rows to work out, one
    // after the other in memory.
    const int rows = y1 - y0, columnSize = rows + 4;
    scratch.resize ((size_t) (tileWidth * columnSize));
    const auto lineColour = packed (look.line.getFloatRed(), look.line.getFloatGreen(), look.line.getFloatBlue());
    const float bodyRed = look.body.getFloatRed(), bodyGreen = look.body.getFloatGreen(), bodyBlue = look.body.getFloatBlue();
    for (int x = x0; x < x1; ++x)
    {
        const auto i = (size_t) x;
        auto* const column = scratch.data() + (x - x0) * columnSize;
        const int from = juce::jlimit (y0, y1, edgeFrom[i]), to = juce::jlimit (from, y1, fullFrom[i]);
        std::fill (column, column + (from - y0), 0u);
        std::copy (evenColumn.begin() + to, evenColumn.begin() + y1, column + (to - y0));

        const float t = top[i], b = body[i], st = softTop[i], sb = softBody[i], r = red[i], g = green[i], bl = blue[i];
        const float *ga0 = glowAlpha.data() + from, *ba0 = bodyAlpha.data() + from;
        auto* px = column + (from - y0);
        const float start = (float) from + 0.5f;
        for (int k = 0; k < to - from; ++k)
        {
            const float y = start + (float) k;
            const float ct = juce::jmin (1.0f, juce::jmax (0.0f, (y - t) * st + 0.5f));
            const float cb = juce::jmin (1.0f, juce::jmax (0.0f, (y - b) * sb + 0.5f));
            const float ga = juce::jmax (0.0f, ct - cb) * ga0[k], ba = cb * ba0[k];
            // premultiplied 0xAARRGGBB, JUCE's pixel layout on macOS and Windows
            px[k] = ((juce::uint32) (int) (ga + ba + 0.5f) << 24)
                  | ((juce::uint32) (int) (ga * r + ba * bodyRed + 0.5f) << 16)
                  | ((juce::uint32) (int) (ga * g + ba * bodyGreen + 0.5f) << 8)
                  |  (juce::uint32) (int) (ga * bl + ba * bodyBlue + 0.5f);
        }

        const auto glowColour = packed (r, g, bl);
        for (int k = 0; k < numLines; ++k) drawLine (column, x, y0, y1, lines[(size_t) k], k == lineGlow ? glowColour : lineColour);
    }
    columnsToLines (scratch.data(), columnSize, rows, reinterpret_cast<juce::uint32*> (bd.getPixelPointer (atX, atY)), bd.lineStride / 4, x1 - x0);
}

//==============================================================================
void SpectrumRaster::readFull (const HarmonicsAnalyzer& an, const Look& look)
{
    if (look.body != full.look.body) even = {};
    full.read (*this, an, look);
    full.version = version;
    tilesValid = wholeValid = false;
}

juce::Rectangle<int> SpectrumRaster::update (const HarmonicsAnalyzer& an, const Look& look)
{
    ++version;
    if (full.scale <= 0.0f) return area.getSmallestIntegerContainer();   // not painted yet
    readFull (an, look);
    const int first = *std::min_element (full.firstRow.begin(), full.firstRow.end()), last = *std::max_element (full.evenFrom.begin(), full.evenFrom.end());
    const int y0 = juce::jmin (first, shownFirst), y1 = juce::jmax (last, shownEven);
    shownFirst = first;
    shownEven = last;
    const float perRow = area.getHeight() / (float) full.height;
    return area.withTop (area.getY() + (float) y0 * perRow).withBottom (area.getY() + (float) y1 * perRow).getSmallestIntegerContainer();
}

void SpectrumRaster::makeTiles()
{
    // Pack the tiles into a few columns, always the next one where there is most room.
    tiles.clear();
    evenArea.clear();
    const int number = (full.width + tileWidth - 1) / tileWidth, slots = juce::jmax (1, number / 3);
    slotFill.assign ((size_t) slots, 0);
    for (int x0 = 0; x0 < full.width; x0 += tileWidth)
    {
        const int x1 = juce::jmin (full.width, x0 + tileWidth);
        const int y0 = *std::min_element (full.firstRow.begin() + x0, full.firstRow.begin() + x1);
        const int y1 = *std::max_element (full.evenFrom.begin() + x0, full.evenFrom.begin() + x1);
        if (y1 < full.height) evenArea.addWithoutMerging ({ x0, y1, x1 - x0, full.height - y1 });
        if (y1 <= y0) continue;
        const auto slot = std::min_element (slotFill.begin(), slotFill.end());
        tiles.push_back ({ x0, x1, y0, y1, (int) (slot - slotFill.begin()) * tileWidth, *slot });
        *slot += y1 - y0;
    }

    const int w = slots * tileWidth, h = *std::max_element (slotFill.begin(), slotFill.end());
    if (atlas.getWidth() != w || atlas.getHeight() < h || atlas.getHeight() > h + 96)
        atlas = juce::Image (juce::Image::ARGB, w, h + 48, true);
    juce::Image::BitmapData bd (atlas, juce::Image::BitmapData::writeOnly);
    for (const auto& t : tiles) full.write (bd, t.atX, t.atY, t.x0, t.x1, t.y0, t.y1);
}

void SpectrumRaster::makeEven()
{
    even = juce::Image (juce::Image::ARGB, full.width, full.height, false);
    juce::Image::BitmapData bd (even, juce::Image::BitmapData::writeOnly);
    for (int y = 0; y < full.height; ++y)
    {
        auto* px = reinterpret_cast<juce::uint32*> (bd.getLinePointer (y));
        std::fill (px, px + full.width, full.evenColumn[(size_t) y]);
    }
}

void SpectrumRaster::draw (juce::Graphics& g, const HarmonicsAnalyzer& an, const Look& look, bool aligned)
{
    if (area.isEmpty()) return;
    const float wanted = juce::jlimit (1.0f, 2.0f, g.getInternalContext().getPhysicalPixelScaleFactor());
    if (std::abs (wanted - full.scale) > 0.01f)
    {
        full.prepare (*this, wanted);
        whole = atlas = even = {};
        full.version = 0;
        shownFirst = 0;
        shownEven = full.height;
    }
    if (full.version != version) readFull (an, look);

    g.setOpacity (1.0f);
    if (! aligned)
    {
        if (! wholeValid)
        {
            if (whole.isNull()) whole = juce::Image (juce::Image::ARGB, full.width, full.height, false);
            juce::Image::BitmapData bd (whole, juce::Image::BitmapData::writeOnly);
            full.write (bd, 0, 0, 0, full.width, 0, full.height);
            wholeValid = true;
        }
        g.drawImage (whole, area, juce::RectanglePlacement::stretchToFit);
        return;
    }

    whole = {};
    if (! tilesValid) { makeTiles(); tilesValid = true; }
    if (even.isNull()) makeEven();
    const juce::Graphics::ScopedSaveState state (g);
    g.addTransform (juce::AffineTransform::scale (1.0f / full.scale).translated (area.getX(), area.getY()));   // from here on in pixels
    if (! evenArea.isEmpty())
    {
        const juce::Graphics::ScopedSaveState clip (g);
        if (g.reduceClipRegion (evenArea)) g.drawImageAt (even, 0, 0);
    }
    for (const auto& t : tiles)
    {
        const juce::Graphics::ScopedSaveState clip (g);
        if (g.reduceClipRegion (t.x0, t.y0, t.x1 - t.x0, t.y1 - t.y0)) g.drawImageAt (atlas, t.x0 - t.atX, t.y0 - t.atY);
    }
}

void SpectrumRaster::drawSmall (juce::Graphics& g, const HarmonicsAnalyzer& an, const Look& look)
{
    if (area.isEmpty()) return;
    if (small.scale <= 0.0f)
    {
        small.prepare (*this, 0.25f);
        small.version = 0;
        smallImage = juce::Image (juce::Image::ARGB, small.width, small.height, true, juce::SoftwareImageType());
    }
    if (small.version != version) { small.read (*this, an, look); small.version = version; }

    const auto visible = ((g.getClipBounds().toFloat() - area.getPosition()) * small.scale).getSmallestIntegerContainer().expanded (1)
                             .getIntersection (smallImage.getBounds());
    if (visible.isEmpty()) return;
    {
        juce::Image::BitmapData bd (smallImage, juce::Image::BitmapData::writeOnly);
        small.write (bd, visible.getX(), visible.getY(), visible.getX(), visible.getRight(), visible.getY(), visible.getBottom());
    }
    g.setOpacity (1.0f);
    g.drawImage (smallImage, area, juce::RectanglePlacement::stretchToFit);
}

} // namespace stsat
