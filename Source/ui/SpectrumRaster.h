#pragma once
#include "HarmonicsAnalyzer.h"

namespace stsat
{

/** Draws the analyser picture: a light-grey body with fine threads under its edge, and above it, in the bands' colours,
    what the saturation adds. Everything fades out towards the floor.

    It writes the pixels itself: the whole picture is a function of x, so this costs a fraction of filling paths with
    gradients, and the fade to the floor comes for free. A picture that is new in every frame costs its size again to hand to
    the system, though. Above the curves there is nothing, and from a few rows below them down to the floor every pixel of a
    row is the same: so only the ribbon in between is computed, in narrow tiles packed into one small image, and the
    even part below comes from a picture that is kept. */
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

    juce::Rectangle<float> getArea() const noexcept { return area; }

    /** Call when the analyser has something new to show. Returns the area to repaint for it. */
    juce::Rectangle<int> update (const HarmonicsAnalyzer&, const Look&);

    /** `aligned`: the picture's pixels lie exactly on the window's, so tiles meet without a seam. Otherwise it is drawn in one
        piece. */
    void draw (juce::Graphics&, const HarmonicsAnalyzer&, const Look&, bool aligned);
    /** The same picture at a quarter of the resolution, for a glass pane that blurs it (st::FrostPane). */
    void drawSmall (juce::Graphics&, const HarmonicsAnalyzer&, const Look&);

    /** Works everything out anew next time. */
    void forget() { full.scale = small.scale = 0.0f; }

private:
    juce::Rectangle<float> area;
    float loHz = 20.0f, hiHz = 20000.0f, floorDb = -84.0f;
    uint32_t version = 1;

    static constexpr int tileWidth = 64;

    /** One resolution of the picture. */
    struct Picture
    {
        float scale = 0.0f;
        int width = 0, height = 0;

        // per pixel column: where it reads the analyser (point index, quadratic spline weights) and what it found
        struct Column { int point; float w0, w1, w2; };
        std::vector<Column> columns;
        std::vector<float> top, body, red, green, blue, glow, softTop, softBody;
        struct Line
        {
            std::vector<float> y, alpha, perRow;   // its height, how strong it is, and how much of its thickness a row makes up
            std::vector<int> first, last;          // the rows it touches
            float half = 0.5f;                     // half its thickness
        };
        enum { lineEdge = 4, lineInput, lineGlow, numLines };   // before these: the threads
        std::array<Line, numLines> lines;

        // the rows of a column: empty above firstRow; its edge begins at edgeFrom; the body is full from fullFrom on; no line lies on it
        // any more from evenFrom on
        std::vector<int> firstRow, edgeFrom, fullFrom, evenFrom;
        std::vector<float> fade, glowAlpha, bodyAlpha;   // per row
        std::vector<juce::uint32> evenColumn, scratch;   // a column with nothing but body; tileWidth columns being written
        Look look;
        uint32_t version = 0;                  // of the levels it shows

        void prepare (const SpectrumRaster&, float newScale);
        void read (const SpectrumRaster&, const HarmonicsAnalyzer&, const Look&);
        /** Writes the columns x0..x1 and rows y0..y1 of the picture to `bd`, whose pixel (atX, atY) is (x0, y0). */
        void write (juce::Image::BitmapData& bd, int atX, int atY, int x0, int x1, int y0, int y1);

    private:
        void sample (const HarmonicsAnalyzer::Levels&, float floorDb, std::vector<float>& y) const;
        void place (Line&, float width);
        void drawLine (juce::uint32* column, int x, int y0, int y1, const Line&, juce::uint32 colour) const;
    };
    Picture full, small;
    juce::Image whole, smallImage;
    int shownFirst = 0, shownEven = 0;         // rows of `full` that differ from an empty or even picture, as last painted

    struct Tile { int x0, x1, y0, y1; int atX, atY; };   // the part of the picture and its place in the atlas
    std::vector<Tile> tiles;
    std::vector<int> slotFill;
    juce::Image atlas, even;
    juce::RectangleList<int> evenArea;
    bool tilesValid = false, wholeValid = false, evenValid = false;

    void readFull (const HarmonicsAnalyzer&, const Look&);
    void makeTiles();
    void makeEven();
};

} // namespace stsat
