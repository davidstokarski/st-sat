#pragma once

// Small, self-contained DSP building blocks for the ST Sat saturation engine.
// Everything here is header-only, allocation-free and designed from the actual
// sample rate so it behaves identically from 44.1 kHz up to 768 kHz.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <st_shell/st_shell.h>

namespace stsat::detail
{

constexpr double kPi = 3.14159265358979323846;

//==============================================================================
// Memoryless shaping primitives (all odd/C2 at the origin unless stated)

/** Smooth max(z, 0) with knee width k (hyperbolic). */
inline float smax (float z, float k) noexcept { return 0.5f * (z + std::sqrt (z * z + k * k)); }
inline st::dsp::Float4 smax4 (st::dsp::Float4 z, st::dsp::Float4 k2) noexcept
{
    using namespace st::dsp;
    return four (0.5f) * (z + squareRoot (z * z + k2));
}

/** Algebraic soft saturator, slope 1 at 0, ceiling +-1. Gentler knee than tanh. */
inline float algSat (float x) noexcept { return x / std::sqrt (1.0f + x * x); }
inline st::dsp::Float4 algSat4 (st::dsp::Float4 x) noexcept
{
    using namespace st::dsp;
    return x / squareRoot (four (1.0f) + x * x);
}

/** Rational tanh approximation (exact +-1 and zero slope at |x| = 3). */
inline float fastTanh (float x) noexcept
{
    x = std::clamp (x, -3.0f, 3.0f);
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}
inline st::dsp::Float4 fastTanh4 (st::dsp::Float4 x) noexcept
{
    using namespace st::dsp;
    x = larger (smaller (x, four (3.0f)), four (-3.0f));
    const Float4 x2 = x * x;
    return x * (four (27.0f) + x2) / (four (27.0f) + four (9.0f) * x2);
}

/** Asymmetric algebraic saturator: slope 1 at 0, ceilings +1/kp and -1/kn (C2 at 0). */
inline float asymAlg (float x, float kp, float kn) noexcept
{
    const float kx = (x >= 0.0f ? kp : kn) * x;
    return x / std::sqrt (1.0f + kx * kx);
}
inline st::dsp::Float4 asymAlg4 (st::dsp::Float4 x, st::dsp::Float4 kp, st::dsp::Float4 kn) noexcept
{
    using namespace st::dsp;
    const Float4 kx = ifLarger (x, four (0.0f), kp, kn) * x;
    return x / squareRoot (four (1.0f) + kx * kx);
}

/** "Root" saturator: slope 1 at 0, grows like sqrt|x| -> never flattens, very gentle. */
inline float rootSat (float x) noexcept { return x / std::sqrt (std::sqrt (1.0f + x * x)); }
inline st::dsp::Float4 rootSat4 (st::dsp::Float4 x) noexcept
{
    using namespace st::dsp;
    return x / squareRoot (squareRoot (four (1.0f) + x * x));
}
inline float rootSatSlope (float x) noexcept
{
    const float a = 1.0f + x * x;
    return (1.0f + 0.5f * x * x) / (a * std::sqrt (std::sqrt (a)));
}

/** Smooth-knee clipper: linear around 0, approaches +tPos / -tNeg with knee width k. f(0) = 0. */
inline float kneeClipOff (float tPos, float tNeg, float k) noexcept { return smax (-tPos, k) - smax (-tNeg, k); }
inline float kneeClip (float x, float tPos, float tNeg, float k, float off) noexcept
{
    return x - smax (x - tPos, k) + smax (-x - tNeg, k) + off;
}
inline float kneeClip (float x, float tPos, float tNeg, float k) noexcept
{
    return kneeClip (x, tPos, tNeg, k, kneeClipOff (tPos, tNeg, k));
}
inline float kneeClipSym (float x, float t, float k) noexcept
{
    return x - smax (x - t, k) + smax (-x - t, k);
}
inline st::dsp::Float4 kneeClip4 (st::dsp::Float4 x, st::dsp::Float4 tPos, st::dsp::Float4 tNeg, st::dsp::Float4 k2, st::dsp::Float4 off) noexcept
{
    return x - smax4 (x - tPos, k2) + smax4 (-x - tNeg, k2) + off;
}

/** Fast asinh(x), accurate to < 2.5e-7 (-132 dB) across all x (exact Taylor near 0, quickLog elsewhere). */
inline float fastAsinh (float x) noexcept
{
    const float a = std::abs (x);
    float r;
    if (a < 0.25f)
    {
        const float a2 = a * a;
        r = a * (1.0f + a2 * (-0.16666667f + a2 * (0.075f + a2 * (-0.044642857f + a2 * 0.030381944f))));
    }
    else
        r = st::dsp::quickLog (a + std::sqrt (a * a + 1.0f));
    return x < 0.0f ? -r : r;
}
inline st::dsp::Float4 fastAsinh4 (st::dsp::Float4 x) noexcept
{
    using namespace st::dsp;
    const Float4 a = magnitude (x);
    const Float4 a2 = a * a;
    const Float4 small = a * (four (1.0f) + a2 * (four (-0.16666667f) + a2 * (four (0.075f) + a2 * (four (-0.044642857f) + a2 * four (0.030381944f)))));
    const Float4 big = quickLog (a + squareRoot (a2 + four (1.0f)));
    const Float4 r = ifLarger (four (0.25f), a, small, big);
    return ifLarger (four (0.0f), x, -r, r);
}

/** sin() approximation, accurate to ~2e-4 for any argument (range reduced). */
inline float fastSin (float x) noexcept
{
    constexpr float twoPi = 6.28318530718f, invTwoPi = 0.159154943092f, halfPi = 1.57079632679f, pi = 3.14159265359f;
    x -= twoPi * std::floor (x * invTwoPi + 0.5f);
    if (x > halfPi)       x = pi - x;
    else if (x < -halfPi) x = -pi - x;
    const float x2 = x * x;
    return x * (1.0f + x2 * (-0.166666667f + x2 * (0.00833333310f + x2 * -0.000198408740f)));
}
inline st::dsp::Float4 fastSin4 (st::dsp::Float4 x) noexcept
{
    using namespace st::dsp;
    const Float4 twoPi = four (6.28318530718f), invTwoPi = four (0.159154943092f);
    const Float4 halfPi = four (1.57079632679f), pi = four (3.14159265359f);
    const Float4 scaled = x * invTwoPi + four (0.5f);
    alignas (16) float sArr[4];
    store4 (sArr, scaled);
    alignas (16) float fArr[4] = { std::floor (sArr[0]), std::floor (sArr[1]), std::floor (sArr[2]), std::floor (sArr[3]) };
    x -= twoPi * load4 (fArr);
    x = ifLarger (x, halfPi, pi - x, x);
    x = ifLarger (-halfPi, x, -pi - x, x);
    const Float4 x2 = x * x;
    return x * (four (1.0f) + x2 * (four (-0.166666667f) + x2 * (four (0.00833333310f) + x2 * four (-0.000198408740f))));
}

/** tan() approximation for 0 <= x <= ~1.4 (Pade 3/2), used for per-sample cutoff modulation. */
inline double fastTan (double x) noexcept
{
    x = std::min (x, 1.4);
    const double x2 = x * x;
    return x * (15.0 - x2) / (15.0 - 6.0 * x2);
}

//==============================================================================
// Triode model: Child-Langmuir 3/2 law with smooth cutoff, grid-conduction
// compression of positive swings and plate-current limiting (load line).
// Normalised so that triode(0) = 0 and slope at idle = 1. Asymmetric ceilings
// (~ +1.85 / -0.8): mostly 2nd harmonic at low level, grows richer when pushed.

inline float triodeRaw (float v) noexcept
{
    const float vg = v - 0.85f * smax (v - 0.5f, 0.35f);
    const float s  = smax (1.0f + vg, 0.25f);
    const float i  = s * std::sqrt (s);
    const float r  = i * (1.0f / 3.0f);
    return i / std::sqrt (1.0f + r * r);
}

struct TriodeConsts { float idle, invSlope; };

inline TriodeConsts makeTriodeConsts() noexcept
{
    const float h = 1.0e-3f;
    const float idle = triodeRaw (0.0f);
    const float slope = (triodeRaw (h) - triodeRaw (-h)) / (2.0f * h);
    return { idle, 1.0f / slope };
}

inline const TriodeConsts kTriode = makeTriodeConsts();

inline float triodeExact (float v) noexcept { return (triodeRaw (v) - kTriode.idle) * kTriode.invSlope; }

/** The triode curve is used in many cascaded stages, so it is tabulated once (8k points over
    the useful grid range) and read back with Catmull-Rom interpolation: error < 1e-6, ~3x cheaper.
    Outside [-4, 60] the exact curve is flat to within 1e-3 (cutoff / plate limit). */
struct TriodeTable
{
    static constexpr int size = 8192;
    static constexpr float lo = -4.0f, hi = 60.0f;
    static constexpr float step = (hi - lo) / (float) size, invStep = (float) size / (hi - lo);
    float v[size + 4] {};

    TriodeTable() noexcept
    {
        for (int i = 0; i < size + 4; ++i)
            v[i] = triodeExact (lo + (float) (i - 1) * step);   // v[1] corresponds to x = lo
    }

    float operator() (float x) const noexcept
    {
        // limited so that not a number lands on 0 too (std::clamp would pass it on, and (int) of it is undefined)
        const float raw = (x - lo) * invStep, top = (float) size - 1.0e-3f;
        const float pos = raw > 0.0f ? (raw < top ? raw : top) : 0.0f;
        const int i = (int) pos;
        const float t = pos - (float) i;
        const float* p = v + i;   // p[0..3] = points i-1 .. i+2
        const float a = p[0], b = p[1], c = p[2], d = p[3];
        return b + 0.5f * t * (c - a + t * (2.0f * a - 5.0f * b + 4.0f * c - d + t * (3.0f * (b - c) + d - a)));
    }
};

inline const TriodeTable kTriodeTable;

inline float triode (float v) noexcept { return kTriodeTable (v); }
inline st::dsp::Float4 triode4 (st::dsp::Float4 x) noexcept
{
    using namespace st::dsp;
    const Float4 pos = smaller (larger ((x - four (TriodeTable::lo)) * four (TriodeTable::invStep), four (0.0f)),
                                four ((float) TriodeTable::size - 1.0e-3f));
    alignas (16) float pArr[4];
    store4 (pArr, pos);
    const int i0 = (int) pArr[0], i1 = (int) pArr[1], i2 = (int) pArr[2], i3 = (int) pArr[3];
    alignas (16) const float iArr[4] = { (float) i0, (float) i1, (float) i2, (float) i3 };
    const Float4 t = pos - load4 (iArr);
    Float4 a = load4 (kTriodeTable.v + i0), b = load4 (kTriodeTable.v + i1),
           c = load4 (kTriodeTable.v + i2), d = load4 (kTriodeTable.v + i3);
    transpose (a, b, c, d);
    return b + four (0.5f) * t * (c - a + t * (four (2.0f) * a - four (5.0f) * b + four (4.0f) * c - d
                                               + t * (four (3.0f) * (b - c) + d - a)));
}

/** Push-pull pair of triodes: even orders cancel, symmetric ceiling ~1.3. */
inline float pushPull (float v) noexcept { return 0.5f * (triode (v) - triode (-v)); }
inline st::dsp::Float4 pushPull4 (st::dsp::Float4 v) noexcept { return st::dsp::four (0.5f) * (triode4 (v) - triode4 (-v)); }

/** Bipolar transistor (common emitter, normalised): exponential expansion upwards, soft cutoff to -1. */
inline float bjt (float v) noexcept
{
    v = std::clamp (v, -14.0f, 3.0f);
    if (std::abs (v) < 0.25f)
        return v * (1.0f + v * (0.5f + v * (0.16666667f + v * (0.041666668f + v * (0.0083333338f + v * 0.0013888889f)))));
    return st::dsp::quickExp (v) - 1.0f;
}
inline st::dsp::Float4 bjt4 (st::dsp::Float4 v) noexcept
{
    using namespace st::dsp;
    v = larger (smaller (v, four (3.0f)), four (-14.0f));
    const Float4 small = v * (four (1.0f) + v * (four (0.5f) + v * (four (0.16666667f) + v * (four (0.041666668f) + v * (four (0.0083333338f) + v * four (0.0013888889f))))));
    const Float4 big = quickExp (v) - four (1.0f);
    return ifLarger (four (0.25f), magnitude (v), small, big);
}

/** Biased algebraic stage with static offset removed and unity slope: even + odd harmonics. */
struct BiasedAlg
{
    float bias = 0.0f, offset = 0.0f, norm = 1.0f;

    void set (float b) noexcept
    {
        bias = b;
        offset = algSat (b);
        norm = std::pow (1.0f + b * b, 1.5f);
    }

    float operator() (float x) const noexcept { return (algSat (x + bias) - offset) * norm; }
    st::dsp::Float4 apply4 (st::dsp::Float4 x) const noexcept
    {
        using namespace st::dsp;
        return (algSat4 (x + four (bias)) - four (offset)) * four (norm);
    }
};

//==============================================================================
// Linear building blocks (double state: robust at 768 kHz with very low cutoffs)

/** Topology-preserving one-pole (LP; HP = x - LP), with lazy 4-sample BlockPolePlan cache. */
struct OnePole
{
    double G = 0.0, s = 0.0;
    st::dsp::BlockPolePlan lpPlan, hpPlan;
    bool planDirty = true;

    void setCutoff (double fc, double fs) noexcept
    {
        const double g = std::tan (kPi * std::clamp (fc, 1.0e-3, 0.49 * fs) / fs);
        G = g / (1.0 + g);
        planDirty = true;
    }

    void setG (double g) noexcept { G = g / (1.0 + g); planDirty = true; }

    void reset() noexcept { s = 0.0; }

    void ensurePlans() noexcept
    {
        if (! planDirty) return;
        const double a = 1.0 - 2.0 * G, b = 2.0 * G;
        lpPlan.set (a, b, 1.0 - G, G);
        hpPlan.set (a, b, G - 1.0, 1.0 - G);
        planDirty = false;
    }

    double lp (double x) noexcept
    {
        const double v = (x - s) * G;
        const double y = v + s;
        s = y + v;
        return y;
    }

    double hp (double x) noexcept { return x - lp (x); }

    void processLpMono (float* x, int n) noexcept { ensurePlans(); lpPlan.processMono (s, x, n); }
    void processHpMono (float* x, int n) noexcept { ensurePlans(); hpPlan.processMono (s, x, n); }

    static void processLpStereo (OnePole& a, OnePole& b, float* ch0, float* ch1, int n) noexcept
    {
        a.ensurePlans();
        a.lpPlan.processStereo (a.s, b.s, ch0, ch1, n);
    }
    static void processHpStereo (OnePole& a, OnePole& b, float* ch0, float* ch1, int n) noexcept
    {
        a.ensurePlans();
        a.hpPlan.processStereo (a.s, b.s, ch0, ch1, n);
    }
    /** Writes lo = LP(in) and hi = in - lo (exact TPT split). */
    static void processSplitMono (OnePole& a, const float* in, float* lo, float* hi, int n) noexcept
    {
        using namespace st::dsp;
        std::copy (in, in + n, lo);
        a.processLpMono (lo, n);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (hi + i, load4 (in + i) - load4 (lo + i));
        for (; i < n; ++i) hi[i] = in[i] - lo[i];
    }
    static void processSplitStereo (OnePole& a, OnePole& b, const float* in0, const float* in1,
                                    float* lo0, float* lo1, float* hi0, float* hi1, int n) noexcept
    {
        using namespace st::dsp;
        std::copy (in0, in0 + n, lo0);
        std::copy (in1, in1 + n, lo1);
        processLpStereo (a, b, lo0, lo1, n);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            store4 (hi0 + i, load4 (in0 + i) - load4 (lo0 + i));
            store4 (hi1 + i, load4 (in1 + i) - load4 (lo1 + i));
        }
        for (; i < n; ++i) { hi0[i] = in0[i] - lo0[i]; hi1[i] = in1[i] - lo1[i]; }
    }
};

/** Andrew Simper's linear trapezoidal state-variable filter (stable under any setting), with precomputed BlockSectionPlan. */
struct Svf
{
    enum class Type { lowpass, highpass, bandpass, bell, lowShelf, highShelf };

    double a1 = 0.0, a2 = 0.0, a3 = 0.0, m0 = 1.0, m1 = 0.0, m2 = 0.0;
    double ic1 = 0.0, ic2 = 0.0;
    st::dsp::BlockSectionPlan plan;

    void set (Type type, double fc, double q, double gainDb, double fs) noexcept
    {
        fc = std::clamp (fc, 1.0, 0.49 * fs);
        const double w = std::tan (kPi * fc / fs);
        const double A = std::pow (10.0, gainDb / 40.0);
        double g = w, k = 1.0 / q;

        switch (type)
        {
            case Type::lowpass:   m0 = 0.0; m1 = 0.0; m2 = 1.0; break;
            case Type::highpass:  m0 = 1.0; m1 = -k;  m2 = -1.0; break;
            case Type::bandpass:  m0 = 0.0; m1 = k;   m2 = 0.0; break;
            case Type::bell:      k = 1.0 / (q * A); m0 = 1.0; m1 = k * (A * A - 1.0); m2 = 0.0; break;
            case Type::lowShelf:  g = w / std::sqrt (A); m0 = 1.0; m1 = k * (A - 1.0); m2 = A * A - 1.0; break;
            case Type::highShelf: g = w * std::sqrt (A); m0 = A * A; m1 = k * (1.0 - A) * A; m2 = 1.0 - A * A; break;
        }

        a1 = 1.0 / (1.0 + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
        plan = st::dsp::BlockSectionPlan::fromSvf (a1, a2, a3, m0, m1, m2);
    }

    void reset() noexcept { ic1 = ic2 = 0.0; }

    double tick (double v0) noexcept
    {
        const double v3 = v0 - ic2;
        const double v1 = a1 * ic1 + a2 * v3;
        const double v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0 * v1 - ic1;
        ic2 = 2.0 * v2 - ic2;
        return m0 * v0 + m1 * v1 + m2 * v2;
    }

    float operator() (float x) noexcept { return (float) tick ((double) x); }

    void processMono (float* x, int n) noexcept { plan.processMono (ic1, ic2, x, n); }
    static void processStereo (Svf& a, Svf& b, float* ch0, float* ch1, int n) noexcept
    {
        a.plan.processStereo (a.ic1, a.ic2, b.ic1, b.ic2, ch0, ch1, n);
    }
};

/** Attack/release envelope follower (one-pole, sample-rate aware, denormal-safe). */
struct Env
{
    double att = 1.0, rel = 1.0, s = 0.0;

    void set (double attackMs, double releaseMs, double fs) noexcept
    {
        att = 1.0 - std::exp (-1.0 / (std::max (attackMs, 0.001) * 1.0e-3 * fs));
        rel = 1.0 - std::exp (-1.0 / (std::max (releaseMs, 0.001) * 1.0e-3 * fs));
    }

    void reset() noexcept { s = 0.0; }

    float tick (float x) noexcept
    {
        s += ((double) x - s) * ((double) x > s ? att : rel);
        if (s < 1.0e-25) s = 0.0;
        return (float) s;
    }

    float value() const noexcept { return (float) s; }
};

/** Rate-independent magnetic memory: a play (backlash) operator, lightly smoothed. */
struct Hysteresis
{
    double m = 0.0, leak = 0.0;
    OnePole smooth;

    void prepare (double fs) noexcept
    {
        smooth.setCutoff (15000.0, fs);
        leak = 1.0 - std::exp (-1.0 / (0.02 * fs));   // remanence relaxes over ~20 ms (no stuck offsets)
    }

    void reset() noexcept { m = 0.0; smooth.reset(); }

    float tick (float x, float width) noexcept
    {
        const double xd = x, w = width;
        m -= m * leak;
        if (xd > m + w)      m = xd - w;
        else if (xd < m - w) m = xd + w;
        if (std::abs (m) < 1.0e-25) m = 0.0;
        return (float) smooth.lp (m);
    }
};

} // namespace stsat::detail
