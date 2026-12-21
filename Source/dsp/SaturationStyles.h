#pragma once

// The individual saturation styles of ST Sat. Each style is a small struct with
//   prepare (Setup)   - design all filters from the actual (oversampled) rate, reset state
//   reset()           - clear state only (coefficients kept)
//   process (x, ctx)  - one sample of one channel
//   curve (x, ctx)    - static, stateless approximation of the transfer curve (UI)
// Levels are raw here; per-style unity trims and auto-gain live in SaturationCalibration.h.

#include "SaturationDetail.h"

namespace stsat::detail
{

struct Setup
{
    double fs = 48000.0;      // the rate processFrame() runs at (oversampled)
    double baseFs = 48000.0;  // host rate (fs / oversampling factor)
};

struct FrameCtx
{
    float G = 1.0f;   // drive as linear gain
    float dB = 0.0f;  // drive in dB (smoothed)
    float t = 0.0f;   // drive normalised 0..1 (0..48 dB)
    uint32_t version = 1;   // bumped whenever the drive changes (cheap coefficient-update check)
};

using SvfT = Svf::Type;

//==============================================================================
// TUBE

struct CleanTriode
{
    OnePole miller;
    double fs = 48000.0;
    uint32_t seen = 0;

    void prepare (const Setup& s) noexcept { fs = s.fs; seen = 0; reset(); }
    void reset() noexcept { miller.reset(); }
    void sync (const FrameCtx& c) noexcept { if (c.version != seen) { seen = c.version; miller.setCutoff (40000.0 - 18000.0 * c.t, fs); } }

    static float core (float x, const FrameCtx& c) noexcept { return triode (0.55f * c.G * x); }

    float process (float x, const FrameCtx& c) noexcept
    {
        sync (c);
        return (float) miller.lp (core (x, c));
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        sync (c);
        const float k = 0.55f * c.G;
        const Float4 vk = four (k);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, triode4 (vk * load4 (x + i)));
        for (; i < n; ++i) x[i] = triode (k * x[i]);
        miller.processLpMono (x, n);
    }

    void processBlockStereo (CleanTriode& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        sync (c); r.sync (c);
        const float k = 0.55f * c.G;
        const Float4 vk = four (k);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, triode4 (vk * load4 (x0 + i)));
            store4 (x1 + i, triode4 (vk * load4 (x1 + i)));
        }
        for (; i < n; ++i) { x0[i] = triode (k * x0[i]); x1[i] = triode (k * x1[i]); }
        OnePole::processLpStereo (miller, r.miller, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept { return core (x, c); }
};

struct WarmValve
{
    Svf preLow, postLow;
    OnePole couple, miller;
    double fs = 48000.0;
    uint32_t seen = 0;

    void prepare (const Setup& s) noexcept
    {
        fs = s.fs; seen = 0;
        preLow.set (SvfT::lowShelf, 220.0, 0.7, 3.5, fs);
        postLow.set (SvfT::lowShelf, 220.0, 0.7, -3.5, fs);
        couple.setCutoff (18.0, fs);
        reset();
    }

    void reset() noexcept { preLow.reset(); postLow.reset(); couple.reset(); miller.reset(); }
    void sync (const FrameCtx& c) noexcept { if (c.version != seen) { seen = c.version; miller.setCutoff (24000.0 - 13000.0 * c.t, fs); } }

    static float stage2 (float y) noexcept { return -triode (-1.7f * y) * (1.0f / 1.7f); }
    static st::dsp::Float4 stage2_4 (st::dsp::Float4 y) noexcept { return -triode4 (st::dsp::four (-1.7f) * y) * st::dsp::four (1.0f / 1.7f); }

    float process (float x, const FrameCtx& c) noexcept
    {
        sync (c);
        float y = triode (0.75f * c.G * preLow (x));
        y = stage2 ((float) couple.hp (y));
        return postLow ((float) miller.lp (y));
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        sync (c);
        preLow.processMono (x, n);
        const float k = 0.75f * c.G;
        const Float4 vk = four (k);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, triode4 (vk * load4 (x + i)));
        for (; i < n; ++i) x[i] = triode (k * x[i]);
        couple.processHpMono (x, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (x + i, stage2_4 (load4 (x + i)));
        for (; i < n; ++i) x[i] = stage2 (x[i]);
        miller.processLpMono (x, n);
        postLow.processMono (x, n);
    }

    void processBlockStereo (WarmValve& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        sync (c); r.sync (c);
        Svf::processStereo (preLow, r.preLow, x0, x1, n);
        const float k = 0.75f * c.G;
        const Float4 vk = four (k);
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, triode4 (vk * load4 (x0 + i))); store4 (x1 + i, triode4 (vk * load4 (x1 + i))); }
        for (; i < n; ++i) { x0[i] = triode (k * x0[i]); x1[i] = triode (k * x1[i]); }
        OnePole::processHpStereo (couple, r.couple, x0, x1, n);
        for (i = 0; i + 4 <= n; i += 4) { store4 (x0 + i, stage2_4 (load4 (x0 + i))); store4 (x1 + i, stage2_4 (load4 (x1 + i))); }
        for (; i < n; ++i) { x0[i] = stage2 (x0[i]); x1[i] = stage2 (x1[i]); }
        OnePole::processLpStereo (miller, r.miller, x0, x1, n);
        Svf::processStereo (postLow, r.postLow, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept { return stage2 (triode (0.75f * c.G * x)); }
};

struct PushedValve
{
    Env grid, supply;
    OnePole couple, miller;
    double fs = 48000.0;
    uint32_t seen = 0;
    float gridOff = 0.0f;

    void prepare (const Setup& s) noexcept
    {
        fs = s.fs; seen = 0;
        grid.set (5.0, 250.0, fs);
        supply.set (30.0, 350.0, fs);
        couple.setCutoff (30.0, fs);
        gridOff = smax (-0.2f, 0.05f);
        reset();
    }

    void reset() noexcept { grid.reset(); supply.reset(); couple.reset(); miller.reset(); }
    void sync (const FrameCtx& c) noexcept { if (c.version != seen) { seen = c.version; miller.setCutoff (20000.0 - 11000.0 * c.t, fs); } }

    float process (float x, const FrameCtx& c) noexcept
    {
        sync (c);

        // grid current charges the coupling cap -> bias slides towards cutoff under load
        const float v = 1.3f * c.G * x - 0.7f * grid.value();
        grid.tick (std::max (0.0f, smax (v - 0.2f, 0.05f) - gridOff));
        float y = (float) couple.hp (triode (v));
        y = -triode (-1.8f * y) * (1.0f / 1.8f);

        // power supply sag: the output ceiling drops with sustained load
        const float sag = supply.tick (y * y);
        const float denom = 1.0f + 1.2f * std::sqrt (sag);
        y = algSat (y * denom) / denom;
        return (float) miller.lp (y);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        sync (c);
        const float k = 1.3f * c.G, off = gridOff;
        for (int i = 0; i < n; ++i)
        {
            const float v = k * x[i] - 0.7f * grid.value();
            grid.tick (std::max (0.0f, smax (v - 0.2f, 0.05f) - off));
            x[i] = triode (v);
        }
        couple.processHpMono (x, n);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, -triode4 (four (-1.8f) * load4 (x + i)) * four (1.0f / 1.8f));
        for (; i < n; ++i) x[i] = -triode (-1.8f * x[i]) * (1.0f / 1.8f);
        for (i = 0; i < n; ++i)
        {
            const float y = x[i];
            const float denom = 1.0f + 1.2f * std::sqrt (supply.tick (y * y));
            x[i] = algSat (y * denom) / denom;
        }
        miller.processLpMono (x, n);
    }

    void processBlockStereo (PushedValve& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        sync (c); r.sync (c);
        const float k = 1.3f * c.G, off = gridOff;
        for (int i = 0; i < n; ++i)
        {
            const float v0 = k * x0[i] - 0.7f * grid.value();
            const float v1 = k * x1[i] - 0.7f * r.grid.value();
            grid.tick (std::max (0.0f, smax (v0 - 0.2f, 0.05f) - off));
            r.grid.tick (std::max (0.0f, smax (v1 - 0.2f, 0.05f) - off));
            x0[i] = triode (v0); x1[i] = triode (v1);
        }
        OnePole::processHpStereo (couple, r.couple, x0, x1, n);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, -triode4 (four (-1.8f) * load4 (x0 + i)) * four (1.0f / 1.8f));
            store4 (x1 + i, -triode4 (four (-1.8f) * load4 (x1 + i)) * four (1.0f / 1.8f));
        }
        for (; i < n; ++i) { x0[i] = -triode (-1.8f * x0[i]) * (1.0f / 1.8f); x1[i] = -triode (-1.8f * x1[i]) * (1.0f / 1.8f); }
        for (i = 0; i < n; ++i)
        {
            const float y0 = x0[i], y1 = x1[i];
            const float d0 = 1.0f + 1.2f * std::sqrt (supply.tick (y0 * y0));
            const float d1 = 1.0f + 1.2f * std::sqrt (r.supply.tick (y1 * y1));
            x0[i] = algSat (y0 * d0) / d0;
            x1[i] = algSat (y1 * d1) / d1;
        }
        OnePole::processLpStereo (miller, r.miller, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        float y = triode (1.3f * c.G * x);
        y = -triode (-1.8f * y) * (1.0f / 1.8f);
        return algSat (y);
    }
};

struct GlassRadio
{
    Svf hp, bell, lp;
    OnePole postLp, postHp;

    void prepare (const Setup& s) noexcept
    {
        hp.set (SvfT::highpass, 320.0, 0.65, 0.0, s.fs);
        bell.set (SvfT::bell, 1700.0, 1.0, 7.0, s.fs);
        lp.set (SvfT::lowpass, 4800.0, 0.85, 0.0, s.fs);
        postLp.setCutoff (6500.0, s.fs);
        postHp.setCutoff (180.0, s.fs);
        reset();
    }

    void reset() noexcept { hp.reset(); bell.reset(); lp.reset(); postLp.reset(); postHp.reset(); }

    static float core (float x, float G) noexcept { return asymAlg (triode (1.8f * G * x), 0.9f, 1.2f); }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float f = lp (bell (hp (x)));
        return (float) postHp.hp (postLp.lp (core (f, c.G)));
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        hp.processMono (x, n); bell.processMono (x, n); lp.processMono (x, n);
        const float k = 1.8f * c.G;
        const Float4 vk = four (k), kp = four (0.9f), kn = four (1.2f);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, asymAlg4 (triode4 (vk * load4 (x + i)), kp, kn));
        for (; i < n; ++i) x[i] = core (x[i], c.G);
        postLp.processLpMono (x, n); postHp.processHpMono (x, n);
    }

    void processBlockStereo (GlassRadio& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        Svf::processStereo (hp, r.hp, x0, x1, n);
        Svf::processStereo (bell, r.bell, x0, x1, n);
        Svf::processStereo (lp, r.lp, x0, x1, n);
        const float k = 1.8f * c.G;
        const Float4 vk = four (k), kp = four (0.9f), kn = four (1.2f);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, asymAlg4 (triode4 (vk * load4 (x0 + i)), kp, kn));
            store4 (x1 + i, asymAlg4 (triode4 (vk * load4 (x1 + i)), kp, kn));
        }
        for (; i < n; ++i) { x0[i] = core (x0[i], c.G); x1[i] = core (x1[i], c.G); }
        OnePole::processLpStereo (postLp, r.postLp, x0, x1, n);
        OnePole::processHpStereo (postHp, r.postHp, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept { return core (x, c.G); }
};

struct PentodeEdge
{
    Svf preHi, preMid, postHi;
    Env screen;
    float off = 0.0f, kcOff = 0.0f;
    static constexpr float bias = 0.08f;

    void prepare (const Setup& s) noexcept
    {
        preHi.set (SvfT::highShelf, 2400.0, 0.7, 6.0, s.fs);
        preMid.set (SvfT::bell, 1000.0, 0.8, 2.0, s.fs);
        postHi.set (SvfT::highShelf, 2400.0, 0.7, -4.5, s.fs);
        screen.set (1.5, 90.0, s.fs);
        kcOff = kneeClipOff (0.75f, 0.95f, 0.22f);
        off = kneeClip (bias, 0.75f, 0.95f, 0.22f, kcOff);
        reset();
    }

    void reset() noexcept { preHi.reset(); preMid.reset(); postHi.reset(); screen.reset(); }

    float process (float x, const FrameCtx& c) noexcept
    {
        float v = 1.1f * c.G * preMid (preHi (x));
        v /= (1.0f + 0.3f * screen.value());   // screen-grid compression
        screen.tick (std::abs (v));
        return postHi (kneeClip (v + bias, 0.75f, 0.95f, 0.22f, kcOff) - off);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        preHi.processMono (x, n); preMid.processMono (x, n);
        const float k = 1.1f * c.G;
        for (int i = 0; i < n; ++i)
        {
            float v = k * x[i] / (1.0f + 0.3f * screen.value());
            screen.tick (std::abs (v));
            x[i] = v + bias;
        }
        const Float4 tp = four (0.75f), tn = four (0.95f), k2 = four (0.22f * 0.22f), vo = four (kcOff - off);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, kneeClip4 (load4 (x + i), tp, tn, k2, vo));
        for (; i < n; ++i) x[i] = kneeClip (x[i], 0.75f, 0.95f, 0.22f, kcOff) - off;
        postHi.processMono (x, n);
    }

    void processBlockStereo (PentodeEdge& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        Svf::processStereo (preHi, r.preHi, x0, x1, n);
        Svf::processStereo (preMid, r.preMid, x0, x1, n);
        const float k = 1.1f * c.G;
        for (int i = 0; i < n; ++i)
        {
            const float v0 = k * x0[i] / (1.0f + 0.3f * screen.value());
            const float v1 = k * x1[i] / (1.0f + 0.3f * r.screen.value());
            screen.tick (std::abs (v0)); r.screen.tick (std::abs (v1));
            x0[i] = v0 + bias; x1[i] = v1 + bias;
        }
        const Float4 tp = four (0.75f), tn = four (0.95f), k2 = four (0.22f * 0.22f), vo = four (kcOff - off);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, kneeClip4 (load4 (x0 + i), tp, tn, k2, vo));
            store4 (x1 + i, kneeClip4 (load4 (x1 + i), tp, tn, k2, vo));
        }
        for (; i < n; ++i)
        {
            x0[i] = kneeClip (x0[i], 0.75f, 0.95f, 0.22f, kcOff) - off;
            x1[i] = kneeClip (x1[i], 0.75f, 0.95f, 0.22f, kcOff) - off;
        }
        Svf::processStereo (postHi, r.postHi, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        return kneeClip (1.1f * c.G * x + bias, 0.75f, 0.95f, 0.22f) - kneeClip (bias, 0.75f, 0.95f, 0.22f);
    }
};

//==============================================================================
// TAPE

struct SoftTape
{
    Svf pre, post, bump;
    OnePole hfLoss;
    Hysteresis hyst;
    Env level;
    BiasedAlg sat;

    void prepare (const Setup& s) noexcept
    {
        sat.set (0.04f);
        pre.set (SvfT::highShelf, 3500.0, 0.6, 5.0, s.fs);
        post.set (SvfT::highShelf, 3500.0, 0.6, -5.0, s.fs);
        bump.set (SvfT::bell, 65.0, 0.9, 1.2, s.fs);
        hfLoss.setCutoff (20000.0, s.fs);
        hyst.prepare (s.fs);
        level.set (5.0, 120.0, s.fs);
        reset();
    }

    void reset() noexcept { pre.reset(); post.reset(); bump.reset(); hfLoss.reset(); hyst.reset(); level.reset(); }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float u = 0.55f * c.G * pre (x);
        const float e = level.tick (std::abs (u));
        const float m = hyst.tick (u, 0.12f * e + 1.0e-6f);
        const float y = sat (0.85f * u + 0.15f * m);
        return (float) hfLoss.lp (bump (post (y)));
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        pre.processMono (x, n);
        const float k = 0.55f * c.G;
        for (int i = 0; i < n; ++i)
        {
            const float u = k * x[i];
            const float e = level.tick (std::abs (u));
            x[i] = 0.85f * u + 0.15f * hyst.tick (u, 0.12f * e + 1.0e-6f);
        }
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, sat.apply4 (load4 (x + i)));
        for (; i < n; ++i) x[i] = sat (x[i]);
        post.processMono (x, n); bump.processMono (x, n); hfLoss.processLpMono (x, n);
    }

    void processBlockStereo (SoftTape& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        Svf::processStereo (pre, r.pre, x0, x1, n);
        const float k = 0.55f * c.G;
        for (int i = 0; i < n; ++i)
        {
            const float u0 = k * x0[i], u1 = k * x1[i];
            const float e0 = level.tick (std::abs (u0)), e1 = r.level.tick (std::abs (u1));
            x0[i] = 0.85f * u0 + 0.15f * hyst.tick (u0, 0.12f * e0 + 1.0e-6f);
            x1[i] = 0.85f * u1 + 0.15f * r.hyst.tick (u1, 0.12f * e1 + 1.0e-6f);
        }
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, sat.apply4 (load4 (x0 + i))); store4 (x1 + i, sat.apply4 (load4 (x1 + i))); }
        for (; i < n; ++i) { x0[i] = sat (x0[i]); x1[i] = sat (x1[i]); }
        Svf::processStereo (post, r.post, x0, x1, n);
        Svf::processStereo (bump, r.bump, x0, x1, n);
        OnePole::processLpStereo (hfLoss, r.hfLoss, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept { return algSat (0.55f * c.G * x); }
};

struct HotTape
{
    Svf pre, post, bump, dip;
    OnePole dyn;
    Hysteresis hyst;
    Env level, hfEnv;
    BiasedAlg sat;
    double piOverFs = 0.0, fcMax = 21000.0;

    void prepare (const Setup& s) noexcept
    {
        pre.set (SvfT::highShelf, 3000.0, 0.6, 8.0, s.fs);
        post.set (SvfT::highShelf, 3000.0, 0.6, -8.0, s.fs);
        bump.set (SvfT::bell, 55.0, 1.3, 2.5, s.fs);
        dip.set (SvfT::bell, 140.0, 1.0, -1.2, s.fs);
        hyst.prepare (s.fs);
        level.set (3.0, 100.0, s.fs);
        hfEnv.set (0.5, 60.0, s.fs);
        sat.set (0.1f);
        piOverFs = kPi / s.fs;
        fcMax = std::min (21000.0, 0.45 * s.fs);
        reset();
    }

    void reset() noexcept
    {
        pre.reset(); post.reset(); bump.reset(); dip.reset(); dyn.reset();
        hyst.reset(); level.reset(); hfEnv.reset();
    }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float u = 1.1f * c.G * pre (x);
        const float e = level.tick (std::abs (u));
        const float m = hyst.tick (u, 0.2f * e + 1.0e-6f);
        float y = post (sat (0.7f * u + 0.3f * m));

        // level-dependent HF loss (self-erasure / HF compression)
        const float he = hfEnv.tick (std::abs (y));
        dyn.setG (fastTan (piOverFs * fcMax / (1.0 + 1.5 * he)));
        y = (float) dyn.lp (y);
        return dip (bump (y));
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        pre.processMono (x, n);
        const float k = 1.1f * c.G;
        for (int i = 0; i < n; ++i)
        {
            const float u = k * x[i];
            const float e = level.tick (std::abs (u));
            x[i] = 0.7f * u + 0.3f * hyst.tick (u, 0.2f * e + 1.0e-6f);
        }
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, sat.apply4 (load4 (x + i)));
        for (; i < n; ++i) x[i] = sat (x[i]);
        post.processMono (x, n);
        const double pf = piOverFs * fcMax;
        for (i = 0; i < n; ++i)
        {
            const float he = hfEnv.tick (std::abs (x[i]));
            dyn.setG (fastTan (pf / (1.0 + 1.5 * he)));
            x[i] = (float) dyn.lp (x[i]);
        }
        bump.processMono (x, n); dip.processMono (x, n);
    }

    void processBlockStereo (HotTape& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        Svf::processStereo (pre, r.pre, x0, x1, n);
        const float k = 1.1f * c.G;
        for (int i = 0; i < n; ++i)
        {
            const float u0 = k * x0[i], u1 = k * x1[i];
            const float e0 = level.tick (std::abs (u0)), e1 = r.level.tick (std::abs (u1));
            x0[i] = 0.7f * u0 + 0.3f * hyst.tick (u0, 0.2f * e0 + 1.0e-6f);
            x1[i] = 0.7f * u1 + 0.3f * r.hyst.tick (u1, 0.2f * e1 + 1.0e-6f);
        }
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, sat.apply4 (load4 (x0 + i))); store4 (x1 + i, sat.apply4 (load4 (x1 + i))); }
        for (; i < n; ++i) { x0[i] = sat (x0[i]); x1[i] = sat (x1[i]); }
        Svf::processStereo (post, r.post, x0, x1, n);
        const double pf = piOverFs * fcMax;
        for (i = 0; i < n; ++i)
        {
            const float he0 = hfEnv.tick (std::abs (x0[i])), he1 = r.hfEnv.tick (std::abs (x1[i]));
            dyn.setG (fastTan (pf / (1.0 + 1.5 * he0)));
            r.dyn.setG (fastTan (pf / (1.0 + 1.5 * he1)));
            x0[i] = (float) dyn.lp (x0[i]); x1[i] = (float) r.dyn.lp (x1[i]);
        }
        Svf::processStereo (bump, r.bump, x0, x1, n);
        Svf::processStereo (dip, r.dip, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        BiasedAlg s; s.set (0.1f);
        return s (1.1f * c.G * x);
    }
};

struct WornCassette
{
    OnePole hp, dyn;
    Svf pre, post, lp2, box;
    Hysteresis hyst;
    Env level, hfEnv;
    BiasedAlg sat;
    double piOverFs = 0.0, fcMax = 12000.0;

    void prepare (const Setup& s) noexcept
    {
        hp.setCutoff (45.0, s.fs);
        pre.set (SvfT::highShelf, 2200.0, 0.6, 9.0, s.fs);
        post.set (SvfT::highShelf, 2200.0, 0.6, -9.0, s.fs);
        lp2.set (SvfT::lowpass, 9500.0, 0.65, 0.0, s.fs);
        box.set (SvfT::bell, 420.0, 0.8, 1.5, s.fs);
        hyst.prepare (s.fs);
        level.set (3.0, 150.0, s.fs);
        hfEnv.set (0.5, 80.0, s.fs);
        sat.set (0.12f);
        piOverFs = kPi / s.fs;
        fcMax = std::min (12000.0, 0.45 * s.fs);
        reset();
    }

    void reset() noexcept
    {
        hp.reset(); dyn.reset(); pre.reset(); post.reset(); lp2.reset(); box.reset();
        hyst.reset(); level.reset(); hfEnv.reset();
    }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float u = 1.4f * c.G * pre ((float) hp.hp (x));
        const float e = level.tick (std::abs (u));
        float z = 0.65f * u + 0.35f * hyst.tick (u, 0.25f * e + 1.0e-6f);

        // worn-oxide grit: small-signal crossover graininess relative to programme level
        const float w = 0.05f * e + 1.0e-6f;
        const float r = z / w;
        z *= 1.0f - 0.3f / (1.0f + r * r);

        float y = post (sat (z));
        const float he = hfEnv.tick (std::abs (y));
        dyn.setG (fastTan (piOverFs * fcMax / (1.0 + 3.0 * he)));
        y = (float) dyn.lp (y);
        return box (lp2 (y));
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        hp.processHpMono (x, n); pre.processMono (x, n);
        const float k = 1.4f * c.G;
        for (int i = 0; i < n; ++i)
        {
            const float u = k * x[i];
            const float e = level.tick (std::abs (u));
            float z = 0.65f * u + 0.35f * hyst.tick (u, 0.25f * e + 1.0e-6f);
            const float rr = z / (0.05f * e + 1.0e-6f);
            x[i] = z * (1.0f - 0.3f / (1.0f + rr * rr));
        }
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, sat.apply4 (load4 (x + i)));
        for (; i < n; ++i) x[i] = sat (x[i]);
        post.processMono (x, n);
        const double pf = piOverFs * fcMax;
        for (i = 0; i < n; ++i)
        {
            const float he = hfEnv.tick (std::abs (x[i]));
            dyn.setG (fastTan (pf / (1.0 + 3.0 * he)));
            x[i] = (float) dyn.lp (x[i]);
        }
        lp2.processMono (x, n); box.processMono (x, n);
    }

    void processBlockStereo (WornCassette& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        OnePole::processHpStereo (hp, r.hp, x0, x1, n);
        Svf::processStereo (pre, r.pre, x0, x1, n);
        const float k = 1.4f * c.G;
        for (int i = 0; i < n; ++i)
        {
            const float u0 = k * x0[i], u1 = k * x1[i];
            const float e0 = level.tick (std::abs (u0)), e1 = r.level.tick (std::abs (u1));
            float z0 = 0.65f * u0 + 0.35f * hyst.tick (u0, 0.25f * e0 + 1.0e-6f);
            float z1 = 0.65f * u1 + 0.35f * r.hyst.tick (u1, 0.25f * e1 + 1.0e-6f);
            const float r0 = z0 / (0.05f * e0 + 1.0e-6f), r1 = z1 / (0.05f * e1 + 1.0e-6f);
            x0[i] = z0 * (1.0f - 0.3f / (1.0f + r0 * r0));
            x1[i] = z1 * (1.0f - 0.3f / (1.0f + r1 * r1));
        }
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, sat.apply4 (load4 (x0 + i))); store4 (x1 + i, sat.apply4 (load4 (x1 + i))); }
        for (; i < n; ++i) { x0[i] = sat (x0[i]); x1[i] = sat (x1[i]); }
        Svf::processStereo (post, r.post, x0, x1, n);
        const double pf = piOverFs * fcMax;
        for (i = 0; i < n; ++i)
        {
            const float he0 = hfEnv.tick (std::abs (x0[i])), he1 = r.hfEnv.tick (std::abs (x1[i]));
            dyn.setG (fastTan (pf / (1.0 + 3.0 * he0)));
            r.dyn.setG (fastTan (pf / (1.0 + 3.0 * he1)));
            x0[i] = (float) dyn.lp (x0[i]); x1[i] = (float) r.dyn.lp (x1[i]);
        }
        Svf::processStereo (lp2, r.lp2, x0, x1, n);
        Svf::processStereo (box, r.box, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        BiasedAlg s; s.set (0.12f);
        return s (1.4f * c.G * x);
    }
};

//==============================================================================
// SATURATION

struct GentleGlow
{
    float off = 0.0f, norm = 1.0f;
    static constexpr float bias = 0.15f;

    void prepare (const Setup&) noexcept { off = rootSat (bias); norm = 1.0f / rootSatSlope (bias); }
    void reset() noexcept {}

    float process (float x, const FrameCtx& c) const noexcept { return asymAlg ((rootSat (0.5f * c.G * x + bias) - off) * norm, 0.25f, 0.25f); }

    void processBlockMono (float* x, int n, const FrameCtx& c) const noexcept
    {
        using namespace st::dsp;
        const Float4 vk = four (0.5f * c.G), vb = four (bias), vo = four (off), vn = four (norm), vq = four (0.25f);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, asymAlg4 ((rootSat4 (vk * load4 (x + i) + vb) - vo) * vn, vq, vq));
        for (; i < n; ++i) x[i] = process (x[i], c);
    }

    void processBlockStereo (const GentleGlow&, float* x0, float* x1, int n, const FrameCtx& c) const noexcept
    {
        processBlockMono (x0, n, c); processBlockMono (x1, n, c);
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        return asymAlg ((rootSat (0.5f * c.G * x + bias) - rootSat (bias)) / rootSatSlope (bias), 0.25f, 0.25f);
    }
};

struct Dense
{
    Svf preLow, postLow;
    Env rms;
    OnePole couple, smooth;

    void prepare (const Setup& s) noexcept
    {
        preLow.set (SvfT::lowShelf, 300.0, 0.7, 2.5, s.fs);
        postLow.set (SvfT::lowShelf, 300.0, 0.7, -2.5, s.fs);
        rms.set (15.0, 160.0, s.fs);
        couple.setCutoff (12.0, s.fs);
        smooth.setCutoff (15000.0, s.fs);
        reset();
    }

    void reset() noexcept { preLow.reset(); postLow.reset(); rms.reset(); couple.reset(); smooth.reset(); }

    static float s1 (float u) noexcept { return algSat (1.4f * u) * (1.0f / 1.4f); }
    static float s2 (float u) noexcept { return asymAlg (1.5f * u, 0.9f, 1.15f) * (1.0f / 1.5f); }
    static float s3 (float u) noexcept { return fastTanh (1.6f * u) * (1.0f / 1.6f); }

    float process (float x, const FrameCtx& c) noexcept
    {
        float u = 0.7f * c.G * preLow (x);
        const float g = 1.0f / (1.0f + 0.5f * std::sqrt (rms.value()));   // slow "glue" compression
        rms.tick (u * u);
        u *= g;
        float y = (float) couple.hp (s1 (u));
        y = (float) smooth.lp (s2 (y));
        return postLow (s3 (y));
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        preLow.processMono (x, n);
        const float k = 0.7f * c.G;
        for (int i = 0; i < n; ++i)
        {
            const float u = k * x[i];
            const float g = 1.0f / (1.0f + 0.5f * std::sqrt (rms.value()));
            rms.tick (u * u);
            x[i] = u * g;
        }
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, algSat4 (four (1.4f) * load4 (x + i)) * four (1.0f / 1.4f));
        for (; i < n; ++i) x[i] = s1 (x[i]);
        couple.processHpMono (x, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (x + i, asymAlg4 (four (1.5f) * load4 (x + i), four (0.9f), four (1.15f)) * four (1.0f / 1.5f));
        for (; i < n; ++i) x[i] = s2 (x[i]);
        smooth.processLpMono (x, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (x + i, fastTanh4 (four (1.6f) * load4 (x + i)) * four (1.0f / 1.6f));
        for (; i < n; ++i) x[i] = s3 (x[i]);
        postLow.processMono (x, n);
    }

    void processBlockStereo (Dense& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        Svf::processStereo (preLow, r.preLow, x0, x1, n);
        const float k = 0.7f * c.G;
        for (int i = 0; i < n; ++i)
        {
            const float u0 = k * x0[i], u1 = k * x1[i];
            const float g0 = 1.0f / (1.0f + 0.5f * std::sqrt (rms.value()));
            const float g1 = 1.0f / (1.0f + 0.5f * std::sqrt (r.rms.value()));
            rms.tick (u0 * u0); r.rms.tick (u1 * u1);
            x0[i] = u0 * g0; x1[i] = u1 * g1;
        }
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, algSat4 (four (1.4f) * load4 (x0 + i)) * four (1.0f / 1.4f));
            store4 (x1 + i, algSat4 (four (1.4f) * load4 (x1 + i)) * four (1.0f / 1.4f));
        }
        for (; i < n; ++i) { x0[i] = s1 (x0[i]); x1[i] = s1 (x1[i]); }
        OnePole::processHpStereo (couple, r.couple, x0, x1, n);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, asymAlg4 (four (1.5f) * load4 (x0 + i), four (0.9f), four (1.15f)) * four (1.0f / 1.5f));
            store4 (x1 + i, asymAlg4 (four (1.5f) * load4 (x1 + i), four (0.9f), four (1.15f)) * four (1.0f / 1.5f));
        }
        for (; i < n; ++i) { x0[i] = s2 (x0[i]); x1[i] = s2 (x1[i]); }
        OnePole::processLpStereo (smooth, r.smooth, x0, x1, n);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, fastTanh4 (four (1.6f) * load4 (x0 + i)) * four (1.0f / 1.6f));
            store4 (x1 + i, fastTanh4 (four (1.6f) * load4 (x1 + i)) * four (1.0f / 1.6f));
        }
        for (; i < n; ++i) { x0[i] = s3 (x0[i]); x1[i] = s3 (x1[i]); }
        Svf::processStereo (postLow, r.postLow, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept { return s3 (s2 (s1 (0.7f * c.G * x))); }
};

struct IronTransformer
{
    OnePole split;
    Env level;
    Hysteresis hyst;
    float kcOff = 0.0f;

    void prepare (const Setup& s) noexcept
    {
        split.setCutoff (100.0, s.fs);
        level.set (10.0, 200.0, s.fs);
        hyst.prepare (s.fs);
        kcOff = kneeClipOff (0.65f, 0.62f, 0.3f);
        reset();
    }

    void reset() noexcept { split.reset(); level.reset(); hyst.reset(); }

    static float core (float flux) noexcept { return kneeClip (flux, 0.65f, 0.62f, 0.3f); }
    static float out (float y) noexcept { return asymAlg (y, 0.45f, 0.47f); }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float u = 1.2f * c.G * x;
        const float lo = (float) split.lp (u);
        const float hi = u - lo;
        const float e = level.tick (std::abs (lo));
        const float flux = 0.8f * lo + 0.2f * hyst.tick (lo, 0.06f * e + 1.0e-6f);
        return out (kneeClip (flux, 0.65f, 0.62f, 0.3f, kcOff) + hi);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = 1.2f * c.G;
        const Float4 vk = four (k);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, vk * load4 (x + i));
        for (; i < n; ++i) x[i] *= k;
        float lo[64], hi[64];
        OnePole::processSplitMono (split, x, lo, hi, n);
        for (i = 0; i < n; ++i)
        {
            const float e = level.tick (std::abs (lo[i]));
            lo[i] = 0.8f * lo[i] + 0.2f * hyst.tick (lo[i], 0.06f * e + 1.0e-6f);
        }
        const Float4 tp = four (0.65f), tn = four (0.62f), k2 = four (0.09f), vo = four (kcOff);
        const Float4 kp = four (0.45f), kn = four (0.47f);
        for (i = 0; i + 4 <= n; i += 4)
            store4 (x + i, asymAlg4 (kneeClip4 (load4 (lo + i), tp, tn, k2, vo) + load4 (hi + i), kp, kn));
        for (; i < n; ++i) x[i] = out (kneeClip (lo[i], 0.65f, 0.62f, 0.3f, kcOff) + hi[i]);
    }

    void processBlockStereo (IronTransformer& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = 1.2f * c.G;
        const Float4 vk = four (k);
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, vk * load4 (x0 + i)); store4 (x1 + i, vk * load4 (x1 + i)); }
        for (; i < n; ++i) { x0[i] *= k; x1[i] *= k; }
        float lo0[64], lo1[64], hi0[64], hi1[64];
        OnePole::processSplitStereo (split, r.split, x0, x1, lo0, lo1, hi0, hi1, n);
        for (i = 0; i < n; ++i)
        {
            const float e0 = level.tick (std::abs (lo0[i])), e1 = r.level.tick (std::abs (lo1[i]));
            lo0[i] = 0.8f * lo0[i] + 0.2f * hyst.tick (lo0[i], 0.06f * e0 + 1.0e-6f);
            lo1[i] = 0.8f * lo1[i] + 0.2f * r.hyst.tick (lo1[i], 0.06f * e1 + 1.0e-6f);
        }
        const Float4 tp = four (0.65f), tn = four (0.62f), k2 = four (0.09f), vo = four (kcOff);
        const Float4 kp = four (0.45f), kn = four (0.47f);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, asymAlg4 (kneeClip4 (load4 (lo0 + i), tp, tn, k2, vo) + load4 (hi0 + i), kp, kn));
            store4 (x1 + i, asymAlg4 (kneeClip4 (load4 (lo1 + i), tp, tn, k2, vo) + load4 (hi1 + i), kp, kn));
        }
        for (; i < n; ++i)
        {
            x0[i] = out (kneeClip (lo0[i], 0.65f, 0.62f, 0.3f, kcOff) + hi0[i]);
            x1[i] = out (kneeClip (lo1[i], 0.65f, 0.62f, 0.3f, kcOff) + hi1[i]);
        }
    }

    static float curve (float x, const FrameCtx& c) noexcept { return out (core (1.2f * c.G * x)); }
};

struct ConsoleBus
{
    OnePole split;
    BiasedAlg classA;
    float prev = 0.0f, slewStep = 1.0f, invSlewStep = 1.0f, railsOff = 0.0f;

    void prepare (const Setup& s) noexcept
    {
        split.setCutoff (70.0, s.fs);
        classA.set (0.07f);
        slewStep = (float) (2.0 * kPi * 20000.0 / s.fs);   // full-scale 20 kHz sine just reaches the slew limit
        invSlewStep = 1.0f / slewStep;
        railsOff = kneeClipOff (1.1f, 1.0f, 0.12f);
        reset();
    }

    void reset() noexcept { split.reset(); prev = 0.0f; }

    static float rails (float y) noexcept { return kneeClip (y, 1.1f, 1.0f, 0.12f); }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float u = 0.9f * c.G * x;
        const float lo = (float) split.lp (u);
        const float a = classA (algSat (1.2f * lo) * (1.0f / 1.2f) + (u - lo));
        prev += slewStep * fastTanh ((a - prev) * invSlewStep);   // soft slew-rate limiting (rate independent)
        return kneeClip (prev, 1.1f, 1.0f, 0.12f, railsOff);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = 0.9f * c.G;
        const Float4 vk = four (k);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, vk * load4 (x + i));
        for (; i < n; ++i) x[i] *= k;
        float lo[64], hi[64];
        OnePole::processSplitMono (split, x, lo, hi, n);
        for (i = 0; i + 4 <= n; i += 4)
            store4 (x + i, classA.apply4 (algSat4 (four (1.2f) * load4 (lo + i)) * four (1.0f / 1.2f) + load4 (hi + i)));
        for (; i < n; ++i) x[i] = classA (algSat (1.2f * lo[i]) * (1.0f / 1.2f) + hi[i]);
        float p = prev;
        const float st = slewStep, ist = invSlewStep;
        for (i = 0; i < n; ++i) { p += st * fastTanh ((x[i] - p) * ist); x[i] = p; }
        prev = p;
        const Float4 tp = four (1.1f), tn = four (1.0f), k2 = four (0.12f * 0.12f), vo = four (railsOff);
        for (i = 0; i + 4 <= n; i += 4) store4 (x + i, kneeClip4 (load4 (x + i), tp, tn, k2, vo));
        for (; i < n; ++i) x[i] = kneeClip (x[i], 1.1f, 1.0f, 0.12f, railsOff);
    }

    void processBlockStereo (ConsoleBus& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = 0.9f * c.G;
        const Float4 vk = four (k);
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, vk * load4 (x0 + i)); store4 (x1 + i, vk * load4 (x1 + i)); }
        for (; i < n; ++i) { x0[i] *= k; x1[i] *= k; }
        float lo0[64], lo1[64], hi0[64], hi1[64];
        OnePole::processSplitStereo (split, r.split, x0, x1, lo0, lo1, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, classA.apply4 (algSat4 (four (1.2f) * load4 (lo0 + i)) * four (1.0f / 1.2f) + load4 (hi0 + i)));
            store4 (x1 + i, classA.apply4 (algSat4 (four (1.2f) * load4 (lo1 + i)) * four (1.0f / 1.2f) + load4 (hi1 + i)));
        }
        for (; i < n; ++i)
        {
            x0[i] = classA (algSat (1.2f * lo0[i]) * (1.0f / 1.2f) + hi0[i]);
            x1[i] = classA (algSat (1.2f * lo1[i]) * (1.0f / 1.2f) + hi1[i]);
        }
        float p0 = prev, p1 = r.prev;
        const float st = slewStep, ist = invSlewStep;
        for (i = 0; i < n; ++i)
        {
            p0 += st * fastTanh ((x0[i] - p0) * ist); x0[i] = p0;
            p1 += st * fastTanh ((x1[i] - p1) * ist); x1[i] = p1;
        }
        prev = p0; r.prev = p1;
        const Float4 tp = four (1.1f), tn = four (1.0f), k2 = four (0.12f * 0.12f), vo = four (railsOff);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, kneeClip4 (load4 (x0 + i), tp, tn, k2, vo));
            store4 (x1 + i, kneeClip4 (load4 (x1 + i), tp, tn, k2, vo));
        }
        for (; i < n; ++i) { x0[i] = kneeClip (x0[i], 1.1f, 1.0f, 0.12f, railsOff); x1[i] = kneeClip (x1[i], 1.1f, 1.0f, 0.12f, railsOff); }
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        BiasedAlg a; a.set (0.07f);
        return rails (a (0.9f * c.G * x));
    }
};

//==============================================================================
// AMP  (lows below the split bypass the preamp gain chain -> tight low end)

struct CleanCombo
{
    OnePole split, couple;
    Svf bright, mid, post;

    void prepare (const Setup& s) noexcept
    {
        split.setCutoff (110.0, s.fs);
        couple.setCutoff (60.0, s.fs);
        bright.set (SvfT::highShelf, 2500.0, 0.7, 4.0, s.fs);
        mid.set (SvfT::bell, 450.0, 0.8, -3.0, s.fs);
        post.set (SvfT::lowpass, 11000.0, 0.6, 0.0, s.fs);
        reset();
    }

    void reset() noexcept { split.reset(); couple.reset(); bright.reset(); mid.reset(); post.reset(); }

    static float pre (float h) noexcept { return triode (1.5f * h) * (1.0f / 1.5f); }
    static float power (float h) noexcept { return pushPull (1.3f * h) * (1.0f / 1.3f); }
    static float low (float l) noexcept { return 0.5f * algSat (l * 2.0f); }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float u = 0.6f * c.G * x;
        const float lo = (float) split.lp (u);
        float h = pre (bright (u - lo));
        h = power (mid ((float) couple.hp (h)));
        return post (h) + low (lo);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = 0.6f * c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, four (k) * load4 (x + i));
        for (; i < n; ++i) x[i] *= k;
        float lo[64], hi[64];
        OnePole::processSplitMono (split, x, lo, hi, n);
        bright.processMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (hi + i, triode4 (four (1.5f) * load4 (hi + i)) * four (1.0f / 1.5f));
        for (; i < n; ++i) hi[i] = pre (hi[i]);
        couple.processHpMono (hi, n); mid.processMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (hi + i, pushPull4 (four (1.3f) * load4 (hi + i)) * four (1.0f / 1.3f));
        for (; i < n; ++i) hi[i] = power (hi[i]);
        post.processMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (x + i, load4 (hi + i) + four (0.5f) * algSat4 (four (2.0f) * load4 (lo + i)));
        for (; i < n; ++i) x[i] = hi[i] + low (lo[i]);
    }

    void processBlockStereo (CleanCombo& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = 0.6f * c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, four (k) * load4 (x0 + i)); store4 (x1 + i, four (k) * load4 (x1 + i)); }
        for (; i < n; ++i) { x0[i] *= k; x1[i] *= k; }
        float lo0[64], lo1[64], hi0[64], hi1[64];
        OnePole::processSplitStereo (split, r.split, x0, x1, lo0, lo1, hi0, hi1, n);
        Svf::processStereo (bright, r.bright, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (hi0 + i, triode4 (four (1.5f) * load4 (hi0 + i)) * four (1.0f / 1.5f));
            store4 (hi1 + i, triode4 (four (1.5f) * load4 (hi1 + i)) * four (1.0f / 1.5f));
        }
        for (; i < n; ++i) { hi0[i] = pre (hi0[i]); hi1[i] = pre (hi1[i]); }
        OnePole::processHpStereo (couple, r.couple, hi0, hi1, n);
        Svf::processStereo (mid, r.mid, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (hi0 + i, pushPull4 (four (1.3f) * load4 (hi0 + i)) * four (1.0f / 1.3f));
            store4 (hi1 + i, pushPull4 (four (1.3f) * load4 (hi1 + i)) * four (1.0f / 1.3f));
        }
        for (; i < n; ++i) { hi0[i] = power (hi0[i]); hi1[i] = power (hi1[i]); }
        Svf::processStereo (post, r.post, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, load4 (hi0 + i) + four (0.5f) * algSat4 (four (2.0f) * load4 (lo0 + i)));
            store4 (x1 + i, load4 (hi1 + i) + four (0.5f) * algSat4 (four (2.0f) * load4 (lo1 + i)));
        }
        for (; i < n; ++i) { x0[i] = hi0[i] + low (lo0[i]); x1[i] = hi1[i] + low (lo1[i]); }
    }

    static float curve (float x, const FrameCtx& c) noexcept { return power (pre (0.6f * c.G * x)); }
};

struct CrunchStack
{
    OnePole split, cpl1, mil1, cpl2, mil2;
    Svf preMid, toneMid, toneHi, post;
    Env sag;

    void prepare (const Setup& s) noexcept
    {
        split.setCutoff (160.0, s.fs);
        cpl1.setCutoff (90.0, s.fs);  mil1.setCutoff (12000.0, s.fs);
        cpl2.setCutoff (45.0, s.fs);  mil2.setCutoff (9000.0, s.fs);
        preMid.set (SvfT::bell, 750.0, 0.9, 5.0, s.fs);
        toneMid.set (SvfT::bell, 480.0, 0.7, -4.0, s.fs);
        toneHi.set (SvfT::highShelf, 2800.0, 0.7, 3.0, s.fs);
        post.set (SvfT::lowpass, 7500.0, 0.7, 0.0, s.fs);
        sag.set (20.0, 250.0, s.fs);
        reset();
    }

    void reset() noexcept
    {
        split.reset(); cpl1.reset(); mil1.reset(); cpl2.reset(); mil2.reset();
        preMid.reset(); toneMid.reset(); toneHi.reset(); post.reset(); sag.reset();
    }

    static float low (float l) noexcept { return 0.45f * algSat (l * (2.5f / 0.45f)); }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float u = c.G * x;
        const float lo = (float) split.lp (u);
        float h = triode (2.5f * preMid (u - lo));
        h = (float) mil1.lp (cpl1.hp (h));
        h = -triode (-2.2f * h);
        h = (float) mil2.lp (cpl2.hp (h));
        h = toneHi (toneMid (h));
        const float denom = 1.0f + 0.6f * std::sqrt (sag.value());
        sag.tick (h * h);
        h = pushPull (1.4f * h * denom) * ((1.0f / 1.4f) / denom);
        return 0.6f * post (h) + low (lo);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, four (k) * load4 (x + i));
        for (; i < n; ++i) x[i] *= k;
        float lo[64], hi[64];
        OnePole::processSplitMono (split, x, lo, hi, n);
        preMid.processMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (hi + i, triode4 (four (2.5f) * load4 (hi + i)));
        for (; i < n; ++i) hi[i] = triode (2.5f * hi[i]);
        cpl1.processHpMono (hi, n); mil1.processLpMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (hi + i, -triode4 (four (-2.2f) * load4 (hi + i)));
        for (; i < n; ++i) hi[i] = -triode (-2.2f * hi[i]);
        cpl2.processHpMono (hi, n); mil2.processLpMono (hi, n);
        toneMid.processMono (hi, n); toneHi.processMono (hi, n);
        for (i = 0; i < n; ++i)
        {
            const float h = hi[i];
            const float denom = 1.0f + 0.6f * std::sqrt (sag.value());
            sag.tick (h * h);
            hi[i] = pushPull (1.4f * h * denom) * ((1.0f / 1.4f) / denom);
        }
        post.processMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (x + i, four (0.6f) * load4 (hi + i) + four (0.45f) * algSat4 (four (2.5f / 0.45f) * load4 (lo + i)));
        for (; i < n; ++i) x[i] = 0.6f * hi[i] + low (lo[i]);
    }

    void processBlockStereo (CrunchStack& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, four (k) * load4 (x0 + i)); store4 (x1 + i, four (k) * load4 (x1 + i)); }
        for (; i < n; ++i) { x0[i] *= k; x1[i] *= k; }
        float lo0[64], lo1[64], hi0[64], hi1[64];
        OnePole::processSplitStereo (split, r.split, x0, x1, lo0, lo1, hi0, hi1, n);
        Svf::processStereo (preMid, r.preMid, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4) { store4 (hi0 + i, triode4 (four (2.5f) * load4 (hi0 + i))); store4 (hi1 + i, triode4 (four (2.5f) * load4 (hi1 + i))); }
        for (; i < n; ++i) { hi0[i] = triode (2.5f * hi0[i]); hi1[i] = triode (2.5f * hi1[i]); }
        OnePole::processHpStereo (cpl1, r.cpl1, hi0, hi1, n);
        OnePole::processLpStereo (mil1, r.mil1, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4) { store4 (hi0 + i, -triode4 (four (-2.2f) * load4 (hi0 + i))); store4 (hi1 + i, -triode4 (four (-2.2f) * load4 (hi1 + i))); }
        for (; i < n; ++i) { hi0[i] = -triode (-2.2f * hi0[i]); hi1[i] = -triode (-2.2f * hi1[i]); }
        OnePole::processHpStereo (cpl2, r.cpl2, hi0, hi1, n);
        OnePole::processLpStereo (mil2, r.mil2, hi0, hi1, n);
        Svf::processStereo (toneMid, r.toneMid, hi0, hi1, n);
        Svf::processStereo (toneHi, r.toneHi, hi0, hi1, n);
        for (i = 0; i < n; ++i)
        {
            const float h0 = hi0[i], h1 = hi1[i];
            const float d0 = 1.0f + 0.6f * std::sqrt (sag.value()), d1 = 1.0f + 0.6f * std::sqrt (r.sag.value());
            sag.tick (h0 * h0); r.sag.tick (h1 * h1);
            hi0[i] = pushPull (1.4f * h0 * d0) * ((1.0f / 1.4f) / d0);
            hi1[i] = pushPull (1.4f * h1 * d1) * ((1.0f / 1.4f) / d1);
        }
        Svf::processStereo (post, r.post, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, four (0.6f) * load4 (hi0 + i) + four (0.45f) * algSat4 (four (2.5f / 0.45f) * load4 (lo0 + i)));
            store4 (x1 + i, four (0.6f) * load4 (hi1 + i) + four (0.45f) * algSat4 (four (2.5f / 0.45f) * load4 (lo1 + i)));
        }
        for (; i < n; ++i) { x0[i] = 0.6f * hi0[i] + low (lo0[i]); x1[i] = 0.6f * hi1[i] + low (lo1[i]); }
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        float h = triode (2.5f * c.G * x);
        h = -triode (-2.2f * h);
        return 0.6f * pushPull (1.4f * h) * (1.0f / 1.4f);
    }
};

struct LeadStack
{
    OnePole split, cpl1, mil1, cpl2, mil2, cpl3, mil3;
    Svf preMid, toneMid, presence, post;
    Env sag;

    void prepare (const Setup& s) noexcept
    {
        split.setCutoff (180.0, s.fs);
        cpl1.setCutoff (120.0, s.fs); mil1.setCutoff (11000.0, s.fs);
        cpl2.setCutoff (60.0, s.fs);  mil2.setCutoff (8000.0, s.fs);
        cpl3.setCutoff (40.0, s.fs);  mil3.setCutoff (7000.0, s.fs);
        preMid.set (SvfT::bell, 850.0, 1.0, 4.0, s.fs);
        toneMid.set (SvfT::bell, 520.0, 0.8, -3.0, s.fs);
        presence.set (SvfT::bell, 1500.0, 0.9, 2.0, s.fs);
        post.set (SvfT::lowpass, 6500.0, 0.7, 0.0, s.fs);
        sag.set (15.0, 300.0, s.fs);
        reset();
    }

    void reset() noexcept
    {
        split.reset(); cpl1.reset(); mil1.reset(); cpl2.reset(); mil2.reset(); cpl3.reset(); mil3.reset();
        preMid.reset(); toneMid.reset(); presence.reset(); post.reset(); sag.reset();
    }

    static float low (float l) noexcept { return 0.35f * algSat (l * (4.0f / 0.35f)); }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float u = c.G * x;
        const float lo = (float) split.lp (u);
        float h = triode (3.0f * preMid (u - lo));
        h = (float) mil1.lp (cpl1.hp (h));
        h = -triode (-3.2f * h);
        h = (float) mil2.lp (cpl2.hp (h));
        h = triode (2.5f * h);
        h = (float) mil3.lp (cpl3.hp (h));
        h = toneMid (h);
        const float denom = 1.0f + std::sqrt (sag.value());
        sag.tick (h * h);
        h = pushPull (1.5f * h * denom) * ((1.0f / 1.5f) / denom);
        return 0.55f * post (presence (h)) + low (lo);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, four (k) * load4 (x + i));
        for (; i < n; ++i) x[i] *= k;
        float lo[64], hi[64];
        OnePole::processSplitMono (split, x, lo, hi, n);
        preMid.processMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (hi + i, triode4 (four (3.0f) * load4 (hi + i)));
        for (; i < n; ++i) hi[i] = triode (3.0f * hi[i]);
        cpl1.processHpMono (hi, n); mil1.processLpMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (hi + i, -triode4 (four (-3.2f) * load4 (hi + i)));
        for (; i < n; ++i) hi[i] = -triode (-3.2f * hi[i]);
        cpl2.processHpMono (hi, n); mil2.processLpMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (hi + i, triode4 (four (2.5f) * load4 (hi + i)));
        for (; i < n; ++i) hi[i] = triode (2.5f * hi[i]);
        cpl3.processHpMono (hi, n); mil3.processLpMono (hi, n);
        toneMid.processMono (hi, n);
        for (i = 0; i < n; ++i)
        {
            const float h = hi[i];
            const float denom = 1.0f + std::sqrt (sag.value());
            sag.tick (h * h);
            hi[i] = pushPull (1.5f * h * denom) * ((1.0f / 1.5f) / denom);
        }
        presence.processMono (hi, n); post.processMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (x + i, four (0.55f) * load4 (hi + i) + four (0.35f) * algSat4 (four (4.0f / 0.35f) * load4 (lo + i)));
        for (; i < n; ++i) x[i] = 0.55f * hi[i] + low (lo[i]);
    }

    void processBlockStereo (LeadStack& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, four (k) * load4 (x0 + i)); store4 (x1 + i, four (k) * load4 (x1 + i)); }
        for (; i < n; ++i) { x0[i] *= k; x1[i] *= k; }
        float lo0[64], lo1[64], hi0[64], hi1[64];
        OnePole::processSplitStereo (split, r.split, x0, x1, lo0, lo1, hi0, hi1, n);
        Svf::processStereo (preMid, r.preMid, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4) { store4 (hi0 + i, triode4 (four (3.0f) * load4 (hi0 + i))); store4 (hi1 + i, triode4 (four (3.0f) * load4 (hi1 + i))); }
        for (; i < n; ++i) { hi0[i] = triode (3.0f * hi0[i]); hi1[i] = triode (3.0f * hi1[i]); }
        OnePole::processHpStereo (cpl1, r.cpl1, hi0, hi1, n); OnePole::processLpStereo (mil1, r.mil1, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4) { store4 (hi0 + i, -triode4 (four (-3.2f) * load4 (hi0 + i))); store4 (hi1 + i, -triode4 (four (-3.2f) * load4 (hi1 + i))); }
        for (; i < n; ++i) { hi0[i] = -triode (-3.2f * hi0[i]); hi1[i] = -triode (-3.2f * hi1[i]); }
        OnePole::processHpStereo (cpl2, r.cpl2, hi0, hi1, n); OnePole::processLpStereo (mil2, r.mil2, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4) { store4 (hi0 + i, triode4 (four (2.5f) * load4 (hi0 + i))); store4 (hi1 + i, triode4 (four (2.5f) * load4 (hi1 + i))); }
        for (; i < n; ++i) { hi0[i] = triode (2.5f * hi0[i]); hi1[i] = triode (2.5f * hi1[i]); }
        OnePole::processHpStereo (cpl3, r.cpl3, hi0, hi1, n); OnePole::processLpStereo (mil3, r.mil3, hi0, hi1, n);
        Svf::processStereo (toneMid, r.toneMid, hi0, hi1, n);
        for (i = 0; i < n; ++i)
        {
            const float h0 = hi0[i], h1 = hi1[i];
            const float d0 = 1.0f + std::sqrt (sag.value()), d1 = 1.0f + std::sqrt (r.sag.value());
            sag.tick (h0 * h0); r.sag.tick (h1 * h1);
            hi0[i] = pushPull (1.5f * h0 * d0) * ((1.0f / 1.5f) / d0);
            hi1[i] = pushPull (1.5f * h1 * d1) * ((1.0f / 1.5f) / d1);
        }
        Svf::processStereo (presence, r.presence, hi0, hi1, n);
        Svf::processStereo (post, r.post, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, four (0.55f) * load4 (hi0 + i) + four (0.35f) * algSat4 (four (4.0f / 0.35f) * load4 (lo0 + i)));
            store4 (x1 + i, four (0.55f) * load4 (hi1 + i) + four (0.35f) * algSat4 (four (4.0f / 0.35f) * load4 (lo1 + i)));
        }
        for (; i < n; ++i) { x0[i] = 0.55f * hi0[i] + low (lo0[i]); x1[i] = 0.55f * hi1[i] + low (lo1[i]); }
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        float h = triode (3.0f * c.G * x);
        h = -triode (-3.2f * h);
        h = triode (2.5f * h);
        return 0.55f * pushPull (1.5f * h) * (1.0f / 1.5f);
    }
};

struct BassRig
{
    OnePole split;
    Svf growl, post, scoop;
    Env comp;

    void prepare (const Setup& s) noexcept
    {
        split.setCutoff (250.0, s.fs);
        growl.set (SvfT::bell, 900.0, 1.0, 3.0, s.fs);
        post.set (SvfT::lowpass, 4200.0, 0.7, 0.0, s.fs);
        scoop.set (SvfT::bell, 450.0, 0.7, -2.5, s.fs);
        comp.set (10.0, 150.0, s.fs);
        reset();
    }

    void reset() noexcept { split.reset(); growl.reset(); post.reset(); scoop.reset(); comp.reset(); }

    static float diode (float v) noexcept
    {
        return v >= 0.0f ? 0.35f * fastAsinh (v * (1.0f / 0.35f)) : 0.55f * fastAsinh (v * (1.0f / 0.55f));
    }
    static st::dsp::Float4 diode4 (st::dsp::Float4 v) noexcept
    {
        using namespace st::dsp;
        const Float4 scale = ifLarger (v, four (0.0f), four (0.35f), four (0.55f));
        const Float4 inv = ifLarger (v, four (0.0f), four (1.0f / 0.35f), four (1.0f / 0.55f));
        return scale * fastAsinh4 (v * inv);
    }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float u = c.G * x;
        const float lo = (float) split.lp (u);
        const float gc = 1.0f / (1.0f + 0.4f * std::sqrt (comp.value()));
        comp.tick (lo * lo);
        const float l = triode (1.4f * lo * gc) * (1.0f / 1.4f);
        const float h = post (diode (5.0f * growl (u - lo)));
        return scoop (l + 0.4f * h);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, four (k) * load4 (x + i));
        for (; i < n; ++i) x[i] *= k;
        float lo[64], hi[64];
        OnePole::processSplitMono (split, x, lo, hi, n);
        for (i = 0; i < n; ++i)
        {
            const float l = lo[i];
            const float gc = 1.0f / (1.0f + 0.4f * std::sqrt (comp.value()));
            comp.tick (l * l);
            lo[i] = 1.4f * l * gc;
        }
        for (i = 0; i + 4 <= n; i += 4) store4 (lo + i, triode4 (load4 (lo + i)) * four (1.0f / 1.4f));
        for (; i < n; ++i) lo[i] = triode (lo[i]) * (1.0f / 1.4f);
        growl.processMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (hi + i, diode4 (four (5.0f) * load4 (hi + i)));
        for (; i < n; ++i) hi[i] = diode (5.0f * hi[i]);
        post.processMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (x + i, load4 (lo + i) + four (0.4f) * load4 (hi + i));
        for (; i < n; ++i) x[i] = lo[i] + 0.4f * hi[i];
        scoop.processMono (x, n);
    }

    void processBlockStereo (BassRig& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, four (k) * load4 (x0 + i)); store4 (x1 + i, four (k) * load4 (x1 + i)); }
        for (; i < n; ++i) { x0[i] *= k; x1[i] *= k; }
        float lo0[64], lo1[64], hi0[64], hi1[64];
        OnePole::processSplitStereo (split, r.split, x0, x1, lo0, lo1, hi0, hi1, n);
        for (i = 0; i < n; ++i)
        {
            const float l0 = lo0[i], l1 = lo1[i];
            const float gc0 = 1.0f / (1.0f + 0.4f * std::sqrt (comp.value())), gc1 = 1.0f / (1.0f + 0.4f * std::sqrt (r.comp.value()));
            comp.tick (l0 * l0); r.comp.tick (l1 * l1);
            lo0[i] = 1.4f * l0 * gc0; lo1[i] = 1.4f * l1 * gc1;
        }
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (lo0 + i, triode4 (load4 (lo0 + i)) * four (1.0f / 1.4f));
            store4 (lo1 + i, triode4 (load4 (lo1 + i)) * four (1.0f / 1.4f));
        }
        for (; i < n; ++i) { lo0[i] = triode (lo0[i]) * (1.0f / 1.4f); lo1[i] = triode (lo1[i]) * (1.0f / 1.4f); }
        Svf::processStereo (growl, r.growl, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (hi0 + i, diode4 (four (5.0f) * load4 (hi0 + i)));
            store4 (hi1 + i, diode4 (four (5.0f) * load4 (hi1 + i)));
        }
        for (; i < n; ++i) { hi0[i] = diode (5.0f * hi0[i]); hi1[i] = diode (5.0f * hi1[i]); }
        Svf::processStereo (post, r.post, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, load4 (lo0 + i) + four (0.4f) * load4 (hi0 + i));
            store4 (x1 + i, load4 (lo1 + i) + four (0.4f) * load4 (hi1 + i));
        }
        for (; i < n; ++i) { x0[i] = lo0[i] + 0.4f * hi0[i]; x1[i] = lo1[i] + 0.4f * hi1[i]; }
        Svf::processStereo (scoop, r.scoop, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        const float u = c.G * x;
        return triode (1.4f * u) * (1.0f / 1.4f) * 0.5f + 0.4f * 0.5f * diode (5.0f * u);
    }
};

struct FuzzPedal
{
    OnePole split, couple;
    Svf post, tone;
    Env env;
    float q1Off = 0.0f, q2Off = 0.0f;

    void prepare (const Setup& s) noexcept
    {
        split.setCutoff (100.0, s.fs);
        couple.setCutoff (40.0, s.fs);
        post.set (SvfT::lowpass, 5500.0, 0.7, 0.0, s.fs);
        tone.set (SvfT::highShelf, 2500.0, 0.7, -3.0, s.fs);
        env.set (2.0, 120.0, s.fs);
        q1Off = kneeClipOff (0.8f, 5.0f, 0.05f);
        q2Off = kneeClipOff (0.7f, 0.75f, 0.03f);
        reset();
    }

    void reset() noexcept { split.reset(); couple.reset(); post.reset(); tone.reset(); env.reset(); }

    static float q1 (float v) noexcept { return kneeClip (bjt (v), 0.8f, 5.0f, 0.05f); }
    static float q2 (float a) noexcept { return kneeClip (3.0f * a, 0.7f, 0.75f, 0.03f); }
    static float low (float l) noexcept { return 0.3f * algSat (l * (2.0f / 0.3f)); }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float u = c.G * x;
        const float lo = (float) split.lp (u);
        const float hi = u - lo;
        const float e = env.value();
        const float bias = 0.015f / (e + 0.1f);
        env.tick (std::abs (hi));
        const float a = (float) couple.hp (kneeClip (bjt (10.0f * hi + bias), 0.8f, 5.0f, 0.05f, q1Off) - kneeClip (bjt (bias), 0.8f, 5.0f, 0.05f, q1Off));
        return 0.7f * tone (post (kneeClip (3.0f * a, 0.7f, 0.75f, 0.03f, q2Off))) + low (lo);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, four (k) * load4 (x + i));
        for (; i < n; ++i) x[i] *= k;
        float lo[64], hi[64], bArr[64];
        OnePole::processSplitMono (split, x, lo, hi, n);
        for (i = 0; i < n; ++i)
        {
            const float e = env.value();
            bArr[i] = 0.015f / (e + 0.1f);
            env.tick (std::abs (hi[i]));
        }
        const Float4 tp1 = four (0.8f), tn1 = four (5.0f), k12 = four (0.05f * 0.05f), vo1 = four (q1Off);
        for (i = 0; i + 4 <= n; i += 4)
        {
            const Float4 bv = load4 (bArr + i);
            store4 (hi + i, kneeClip4 (bjt4 (four (10.0f) * load4 (hi + i) + bv), tp1, tn1, k12, vo1)
                          - kneeClip4 (bjt4 (bv), tp1, tn1, k12, vo1));
        }
        for (; i < n; ++i)
            hi[i] = kneeClip (bjt (10.0f * hi[i] + bArr[i]), 0.8f, 5.0f, 0.05f, q1Off) - kneeClip (bjt (bArr[i]), 0.8f, 5.0f, 0.05f, q1Off);
        couple.processHpMono (hi, n);
        const Float4 tp2 = four (0.7f), tn2 = four (0.75f), k22 = four (0.03f * 0.03f), vo2 = four (q2Off);
        for (i = 0; i + 4 <= n; i += 4) store4 (hi + i, kneeClip4 (four (3.0f) * load4 (hi + i), tp2, tn2, k22, vo2));
        for (; i < n; ++i) hi[i] = kneeClip (3.0f * hi[i], 0.7f, 0.75f, 0.03f, q2Off);
        post.processMono (hi, n); tone.processMono (hi, n);
        for (i = 0; i + 4 <= n; i += 4) store4 (x + i, four (0.7f) * load4 (hi + i) + four (0.3f) * algSat4 (four (2.0f / 0.3f) * load4 (lo + i)));
        for (; i < n; ++i) x[i] = 0.7f * hi[i] + low (lo[i]);
    }

    void processBlockStereo (FuzzPedal& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, four (k) * load4 (x0 + i)); store4 (x1 + i, four (k) * load4 (x1 + i)); }
        for (; i < n; ++i) { x0[i] *= k; x1[i] *= k; }
        float lo0[64], lo1[64], hi0[64], hi1[64], b0[64], b1[64];
        OnePole::processSplitStereo (split, r.split, x0, x1, lo0, lo1, hi0, hi1, n);
        for (i = 0; i < n; ++i)
        {
            b0[i] = 0.015f / (env.value() + 0.1f); env.tick (std::abs (hi0[i]));
            b1[i] = 0.015f / (r.env.value() + 0.1f); r.env.tick (std::abs (hi1[i]));
        }
        const Float4 tp1 = four (0.8f), tn1 = four (5.0f), k12 = four (0.05f * 0.05f), vo1 = four (q1Off);
        for (i = 0; i + 4 <= n; i += 4)
        {
            const Float4 bv0 = load4 (b0 + i), bv1 = load4 (b1 + i);
            store4 (hi0 + i, kneeClip4 (bjt4 (four (10.0f) * load4 (hi0 + i) + bv0), tp1, tn1, k12, vo1) - kneeClip4 (bjt4 (bv0), tp1, tn1, k12, vo1));
            store4 (hi1 + i, kneeClip4 (bjt4 (four (10.0f) * load4 (hi1 + i) + bv1), tp1, tn1, k12, vo1) - kneeClip4 (bjt4 (bv1), tp1, tn1, k12, vo1));
        }
        for (; i < n; ++i)
        {
            hi0[i] = kneeClip (bjt (10.0f * hi0[i] + b0[i]), 0.8f, 5.0f, 0.05f, q1Off) - kneeClip (bjt (b0[i]), 0.8f, 5.0f, 0.05f, q1Off);
            hi1[i] = kneeClip (bjt (10.0f * hi1[i] + b1[i]), 0.8f, 5.0f, 0.05f, q1Off) - kneeClip (bjt (b1[i]), 0.8f, 5.0f, 0.05f, q1Off);
        }
        OnePole::processHpStereo (couple, r.couple, hi0, hi1, n);
        const Float4 tp2 = four (0.7f), tn2 = four (0.75f), k22 = four (0.03f * 0.03f), vo2 = four (q2Off);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (hi0 + i, kneeClip4 (four (3.0f) * load4 (hi0 + i), tp2, tn2, k22, vo2));
            store4 (hi1 + i, kneeClip4 (four (3.0f) * load4 (hi1 + i), tp2, tn2, k22, vo2));
        }
        for (; i < n; ++i) { hi0[i] = kneeClip (3.0f * hi0[i], 0.7f, 0.75f, 0.03f, q2Off); hi1[i] = kneeClip (3.0f * hi1[i], 0.7f, 0.75f, 0.03f, q2Off); }
        Svf::processStereo (post, r.post, hi0, hi1, n);
        Svf::processStereo (tone, r.tone, hi0, hi1, n);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, four (0.7f) * load4 (hi0 + i) + four (0.3f) * algSat4 (four (2.0f / 0.3f) * load4 (lo0 + i)));
            store4 (x1 + i, four (0.7f) * load4 (hi1 + i) + four (0.3f) * algSat4 (four (2.0f / 0.3f) * load4 (lo1 + i)));
        }
        for (; i < n; ++i) { x0[i] = 0.7f * hi0[i] + low (lo0[i]); x1[i] = 0.7f * hi1[i] + low (lo1[i]); }
    }

    static float curve (float x, const FrameCtx& c) noexcept { return 0.7f * q2 (q1 (10.0f * c.G * x)); }
};

//==============================================================================
// CLIP

struct SoftClip
{
    void prepare (const Setup&) noexcept {}
    void reset() noexcept {}
    static float curve (float x, const FrameCtx& c) noexcept { return kneeClipSym (1.2f * c.G * x, 0.65f, 0.45f); }
    float process (float x, const FrameCtx& c) const noexcept { return curve (x, c); }
    void processBlockMono (float* x, int n, const FrameCtx& c) const noexcept
    {
        using namespace st::dsp;
        const Float4 vk = four (1.2f * c.G), vt = four (0.65f), k2 = four (0.45f * 0.45f), z = four (0.0f);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, kneeClip4 (vk * load4 (x + i), vt, vt, k2, z));
        for (; i < n; ++i) x[i] = curve (x[i], c);
    }
    void processBlockStereo (const SoftClip&, float* x0, float* x1, int n, const FrameCtx& c) const noexcept
    {
        processBlockMono (x0, n, c); processBlockMono (x1, n, c);
    }
};

struct HardClip
{
    void prepare (const Setup&) noexcept {}
    void reset() noexcept {}
    static float curve (float x, const FrameCtx& c) noexcept { return kneeClipSym (c.G * x, 1.0f, 0.015f); }
    float process (float x, const FrameCtx& c) const noexcept { return curve (x, c); }
    void processBlockMono (float* x, int n, const FrameCtx& c) const noexcept
    {
        using namespace st::dsp;
        const Float4 vk = four (c.G), vt = four (1.0f), k2 = four (0.015f * 0.015f), z = four (0.0f);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, kneeClip4 (vk * load4 (x + i), vt, vt, k2, z));
        for (; i < n; ++i) x[i] = curve (x[i], c);
    }
    void processBlockStereo (const HardClip&, float* x0, float* x1, int n, const FrameCtx& c) const noexcept
    {
        processBlockMono (x0, n, c); processBlockMono (x1, n, c);
    }
};

struct DiodePair
{
    OnePole rc;

    void prepare (const Setup& s) noexcept { rc.setCutoff (18000.0, s.fs); reset(); }
    void reset() noexcept { rc.reset(); }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        const float u = c.G * x;
        return u >= 0.0f ? 0.22f * fastAsinh (u * (1.0f / 0.22f)) : 0.4f * fastAsinh (u * (1.0f / 0.4f));
    }
    static st::dsp::Float4 curve4 (st::dsp::Float4 x, float G) noexcept
    {
        using namespace st::dsp;
        const Float4 u = four (G) * x;
        const Float4 sc = ifLarger (u, four (0.0f), four (0.22f), four (0.4f));
        const Float4 iv = ifLarger (u, four (0.0f), four (1.0f / 0.22f), four (1.0f / 0.4f));
        return sc * fastAsinh4 (u * iv);
    }

    float process (float x, const FrameCtx& c) noexcept { return (float) rc.lp (curve (x, c)); }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, curve4 (load4 (x + i), c.G));
        for (; i < n; ++i) x[i] = curve (x[i], c);
        rc.processLpMono (x, n);
    }
    void processBlockStereo (DiodePair& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, curve4 (load4 (x0 + i), c.G)); store4 (x1 + i, curve4 (load4 (x1 + i), c.G)); }
        for (; i < n; ++i) { x0[i] = curve (x0[i], c); x1[i] = curve (x1[i], c); }
        OnePole::processLpStereo (rc, r.rc, x0, x1, n);
    }
};

struct Silicon
{
    OnePole couple, bw;
    float o1 = 0.0f, o2 = 0.0f;

    void prepare (const Setup& s) noexcept
    {
        couple.setCutoff (20.0, s.fs); bw.setCutoff (20000.0, s.fs);
        o1 = kneeClipOff (0.85f, 4.0f, 0.08f);
        o2 = kneeClipOff (0.9f, 4.0f, 0.1f);
        reset();
    }
    void reset() noexcept { couple.reset(); bw.reset(); }

    static float st1 (float v) noexcept { return kneeClip (bjt (v), 0.85f, 4.0f, 0.08f); }
    static float st2 (float a) noexcept { return -kneeClip (bjt (-1.1f * a), 0.9f, 4.0f, 0.1f) * (1.0f / 1.1f); }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float a = (float) couple.hp (kneeClip (bjt (1.2f * c.G * x), 0.85f, 4.0f, 0.08f, o1));
        return (float) bw.lp (-kneeClip (bjt (-1.1f * a), 0.9f, 4.0f, 0.1f, o2) * (1.0f / 1.1f));
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const Float4 vk = four (1.2f * c.G), tp1 = four (0.85f), tn = four (4.0f), k1 = four (0.08f * 0.08f), vo1 = four (o1);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, kneeClip4 (bjt4 (vk * load4 (x + i)), tp1, tn, k1, vo1));
        for (; i < n; ++i) x[i] = kneeClip (bjt (1.2f * c.G * x[i]), 0.85f, 4.0f, 0.08f, o1);
        couple.processHpMono (x, n);
        const Float4 tp2 = four (0.9f), k2 = four (0.1f * 0.1f), vo2 = four (o2);
        for (i = 0; i + 4 <= n; i += 4) store4 (x + i, -kneeClip4 (bjt4 (four (-1.1f) * load4 (x + i)), tp2, tn, k2, vo2) * four (1.0f / 1.1f));
        for (; i < n; ++i) x[i] = -kneeClip (bjt (-1.1f * x[i]), 0.9f, 4.0f, 0.1f, o2) * (1.0f / 1.1f);
        bw.processLpMono (x, n);
    }

    void processBlockStereo (Silicon& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const Float4 vk = four (1.2f * c.G), tp1 = four (0.85f), tn = four (4.0f), k1 = four (0.08f * 0.08f), vo1 = four (o1);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, kneeClip4 (bjt4 (vk * load4 (x0 + i)), tp1, tn, k1, vo1));
            store4 (x1 + i, kneeClip4 (bjt4 (vk * load4 (x1 + i)), tp1, tn, k1, vo1));
        }
        for (; i < n; ++i)
        {
            x0[i] = kneeClip (bjt (1.2f * c.G * x0[i]), 0.85f, 4.0f, 0.08f, o1);
            x1[i] = kneeClip (bjt (1.2f * c.G * x1[i]), 0.85f, 4.0f, 0.08f, o1);
        }
        OnePole::processHpStereo (couple, r.couple, x0, x1, n);
        const Float4 tp2 = four (0.9f), k2 = four (0.1f * 0.1f), vo2 = four (o2);
        for (i = 0; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, -kneeClip4 (bjt4 (four (-1.1f) * load4 (x0 + i)), tp2, tn, k2, vo2) * four (1.0f / 1.1f));
            store4 (x1 + i, -kneeClip4 (bjt4 (four (-1.1f) * load4 (x1 + i)), tp2, tn, k2, vo2) * four (1.0f / 1.1f));
        }
        for (; i < n; ++i)
        {
            x0[i] = -kneeClip (bjt (-1.1f * x0[i]), 0.9f, 4.0f, 0.1f, o2) * (1.0f / 1.1f);
            x1[i] = -kneeClip (bjt (-1.1f * x1[i]), 0.9f, 4.0f, 0.1f, o2) * (1.0f / 1.1f);
        }
        OnePole::processLpStereo (bw, r.bw, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept { return st2 (st1 (1.2f * c.G * x)); }
};

//==============================================================================
// FX

struct FullWave
{
    OnePole dc;

    void prepare (const Setup& s) noexcept { dc.setCutoff (12.0, s.fs); reset(); }
    void reset() noexcept { dc.reset(); }

    static float core (float x, float G) noexcept
    {
        const float u = G * x;
        return asymAlg (rootSat (std::sqrt (u * u + 1.0e-6f) - 1.0e-3f), 0.2f, 0.2f);
    }

    float process (float x, const FrameCtx& c) noexcept { return (float) dc.hp (core (x, c.G)); }
    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const Float4 vg = four (c.G), v2 = four (0.2f);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            const Float4 u = vg * load4 (x + i);
            store4 (x + i, asymAlg4 (rootSat4 (squareRoot (u * u + four (1.0e-6f)) - four (1.0e-3f)), v2, v2));
        }
        for (; i < n; ++i) x[i] = core (x[i], c.G);
        dc.processHpMono (x, n);
    }
    void processBlockStereo (FullWave& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const Float4 vg = four (c.G), v2 = four (0.2f);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            const Float4 u0 = vg * load4 (x0 + i), u1 = vg * load4 (x1 + i);
            store4 (x0 + i, asymAlg4 (rootSat4 (squareRoot (u0 * u0 + four (1.0e-6f)) - four (1.0e-3f)), v2, v2));
            store4 (x1 + i, asymAlg4 (rootSat4 (squareRoot (u1 * u1 + four (1.0e-6f)) - four (1.0e-3f)), v2, v2));
        }
        for (; i < n; ++i) { x0[i] = core (x0[i], c.G); x1[i] = core (x1[i], c.G); }
        OnePole::processHpStereo (dc, r.dc, x0, x1, n);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return core (x, c.G); }
};

struct HalfWave
{
    OnePole dc;

    void prepare (const Setup& s) noexcept { dc.setCutoff (12.0, s.fs); reset(); }
    void reset() noexcept { dc.reset(); }

    static float core (float x, float G) noexcept
    {
        return asymAlg (smax (G * x, 1.0e-3f) - 5.0e-4f, 0.4f, 0.4f);
    }

    float process (float x, const FrameCtx& c) noexcept { return (float) dc.hp (core (x, c.G)); }
    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const Float4 vg = four (c.G), v4 = four (0.4f), k2 = four (1.0e-6f), vo = four (5.0e-4f);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, asymAlg4 (smax4 (vg * load4 (x + i), k2) - vo, v4, v4));
        for (; i < n; ++i) x[i] = core (x[i], c.G);
        dc.processHpMono (x, n);
    }
    void processBlockStereo (HalfWave& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const Float4 vg = four (c.G), v4 = four (0.4f), k2 = four (1.0e-6f), vo = four (5.0e-4f);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, asymAlg4 (smax4 (vg * load4 (x0 + i), k2) - vo, v4, v4));
            store4 (x1 + i, asymAlg4 (smax4 (vg * load4 (x1 + i), k2) - vo, v4, v4));
        }
        for (; i < n; ++i) { x0[i] = core (x0[i], c.G); x1[i] = core (x1[i], c.G); }
        OnePole::processHpStereo (dc, r.dc, x0, x1, n);
    }
    static float curve (float x, const FrameCtx& c) noexcept { return core (x, c.G); }
};

struct Wavefold
{
    OnePole dc;
    float gTaper = 1.0f, biasPhase = 0.0f, sinBias = 0.0f;
    uint32_t seen = 0;

    void prepare (const Setup& s) noexcept { dc.setCutoff (12.0, s.fs); seen = 0; reset(); }
    void reset() noexcept { dc.reset(); }
    void sync (const FrameCtx& c) noexcept
    {
        if (c.version != seen)
        {
            seen = c.version;
            constexpr float halfPi = 1.57079632679f;
            gTaper = halfPi * 1.1f * std::pow (c.G, 0.7f);
            biasPhase = halfPi * 0.15f * c.t;
            sinBias = fastSin (biasPhase);
        }
    }

    static float core (float x, const FrameCtx& c) noexcept
    {
        constexpr float halfPi = 1.57079632679f;
        const float b = 0.15f * c.t;                       // asymmetric fold grows with drive
        const float u = 1.1f * std::pow (c.G, 0.7f) * x;   // gentler drive taper (folds multiply fast)
        return (fastSin (halfPi * (u + b)) - fastSin (halfPi * b)) * (1.0f / halfPi);
    }

    float process (float x, const FrameCtx& c) noexcept
    {
        sync (c);
        constexpr float invHalfPi = 1.0f / 1.57079632679f;
        const float y = (fastSin (gTaper * x + biasPhase) - sinBias) * invHalfPi;
        return (float) dc.hp (y);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        sync (c);
        constexpr float invHalfPi = 1.0f / 1.57079632679f;
        const Float4 vg = four (gTaper), vb = four (biasPhase), vs = four (sinBias), vi = four (invHalfPi);
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, (fastSin4 (vg * load4 (x + i) + vb) - vs) * vi);
        for (; i < n; ++i) x[i] = (fastSin (gTaper * x[i] + biasPhase) - sinBias) * invHalfPi;
        dc.processHpMono (x, n);
    }

    void processBlockStereo (Wavefold& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        sync (c); r.sync (c);
        constexpr float invHalfPi = 1.0f / 1.57079632679f;
        const Float4 vg = four (gTaper), vb = four (biasPhase), vs = four (sinBias), vi = four (invHalfPi);
        int i = 0;
        for (; i + 4 <= n; i += 4)
        {
            store4 (x0 + i, (fastSin4 (vg * load4 (x0 + i) + vb) - vs) * vi);
            store4 (x1 + i, (fastSin4 (vg * load4 (x1 + i) + vb) - vs) * vi);
        }
        for (; i < n; ++i)
        {
            x0[i] = (fastSin (gTaper * x0[i] + biasPhase) - sinBias) * invHalfPi;
            x1[i] = (fastSin (gTaper * x1[i] + biasPhase) - sinBias) * invHalfPi;
        }
        OnePole::processHpStereo (dc, r.dc, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept { return core (x, c); }
};

struct Sputter
{
    Env env;
    OnePole dc;
    float kcOff = 0.0f;

    void prepare (const Setup& s) noexcept { env.set (1.0, 300.0, s.fs); dc.setCutoff (12.0, s.fs); kcOff = kneeClipOff (0.6f, 0.75f, 0.08f); reset(); }
    void reset() noexcept { env.reset(); dc.reset(); }

    static float shape (float u, float e, float t, float off) noexcept
    {
        const float dz = (0.06f + 0.22f * t) * e;
        const float k = 0.15f * dz + 1.0e-6f;
        const float d = smax (u - dz, k) - smax (-u - 1.4f * dz, k) - (smax (-dz, k) - smax (-1.4f * dz, k));
        return kneeClip (2.0f * d, 0.6f, 0.75f, 0.08f, off);
    }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float e = env.tick (std::abs (1.5f * x)) * c.G;
        return (float) dc.hp (shape (1.5f * c.G * x, e, c.t, kcOff));
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        const float g = c.G, t = c.t, off = kcOff;
        for (int i = 0; i < n; ++i)
        {
            const float u = 1.5f * x[i];
            const float e = env.tick (std::abs (u)) * g;
            x[i] = shape (u * g, e, t, off);
        }
        dc.processHpMono (x, n);
    }

    void processBlockStereo (Sputter& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        const float g = c.G, t = c.t, off = kcOff;
        for (int i = 0; i < n; ++i)
        {
            const float u0 = 1.5f * x0[i], u1 = 1.5f * x1[i];
            const float e0 = env.tick (std::abs (u0)) * g, e1 = r.env.tick (std::abs (u1)) * g;
            x0[i] = shape (u0 * g, e0, t, off);
            x1[i] = shape (u1 * g, e1, t, off);
        }
        OnePole::processHpStereo (dc, r.dc, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept { return shape (1.5f * c.G * x, 1.5f * c.G * 0.7f, c.t, kneeClipOff (0.6f, 0.75f, 0.08f)); }
};

struct Smear
{
    Env env;
    OnePole slow, smudge, dc;
    double piOverFs = 0.0, fcMax = 9000.0;

    void prepare (const Setup& s) noexcept
    {
        env.set (4.0, 120.0, s.fs);
        slow.setCutoff (35.0, s.fs);
        dc.setCutoff (12.0, s.fs);
        piOverFs = kPi / s.fs;
        fcMax = std::min (9000.0, 0.45 * s.fs);
        reset();
    }

    void reset() noexcept { env.reset(); slow.reset(); smudge.reset(); dc.reset(); }

    float process (float x, const FrameCtx& c) noexcept
    {
        const float u = 1.5f * c.G * x;
        const float e = env.tick (std::abs (u));
        const float b = 0.35f * e + 0.5f * (float) slow.lp (u);
        const float y = algSat (u + b) - algSat (b);
        smudge.setG (fastTan (piOverFs * fcMax / (1.0 + 4.0 * e)));
        const float s = (float) smudge.lp (y);
        return (float) dc.hp (0.55f * y + 0.45f * s);
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = 1.5f * c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) store4 (x + i, four (k) * load4 (x + i));
        for (; i < n; ++i) x[i] *= k;
        float lo[64];
        std::copy (x, x + n, lo);
        slow.processLpMono (lo, n);
        const double pf = piOverFs * fcMax;
        for (i = 0; i < n; ++i)
        {
            const float u = x[i];
            const float e = env.tick (std::abs (u));
            const float b = 0.35f * e + 0.5f * lo[i];
            const float y = algSat (u + b) - algSat (b);
            smudge.setG (fastTan (pf / (1.0 + 4.0 * e)));
            x[i] = 0.55f * y + 0.45f * (float) smudge.lp (y);
        }
        dc.processHpMono (x, n);
    }

    void processBlockStereo (Smear& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        using namespace st::dsp;
        const float k = 1.5f * c.G;
        int i = 0;
        for (; i + 4 <= n; i += 4) { store4 (x0 + i, four (k) * load4 (x0 + i)); store4 (x1 + i, four (k) * load4 (x1 + i)); }
        for (; i < n; ++i) { x0[i] *= k; x1[i] *= k; }
        float lo0[64], lo1[64];
        std::copy (x0, x0 + n, lo0); std::copy (x1, x1 + n, lo1);
        OnePole::processLpStereo (slow, r.slow, lo0, lo1, n);
        const double pf = piOverFs * fcMax;
        for (i = 0; i < n; ++i)
        {
            const float u0 = x0[i], u1 = x1[i];
            const float e0 = env.tick (std::abs (u0)), e1 = r.env.tick (std::abs (u1));
            const float b0 = 0.35f * e0 + 0.5f * lo0[i], b1 = 0.35f * e1 + 0.5f * lo1[i];
            const float y0 = algSat (u0 + b0) - algSat (b0), y1 = algSat (u1 + b1) - algSat (b1);
            smudge.setG (fastTan (pf / (1.0 + 4.0 * e0)));
            r.smudge.setG (fastTan (pf / (1.0 + 4.0 * e1)));
            x0[i] = 0.55f * y0 + 0.45f * (float) smudge.lp (y0);
            x1[i] = 0.55f * y1 + 0.45f * (float) r.smudge.lp (y1);
        }
        OnePole::processHpStereo (dc, r.dc, x0, x1, n);
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        const float u = 1.5f * c.G * x;
        const float b = 0.35f * std::abs (u) * 0.5f;
        return algSat (u + b) - algSat (b);
    }
};

struct RateCrush
{
    double fs = 48000.0, baseFs = 48000.0;
    double phase = 1.0, inc = 1.0;
    float held = 0.0f, levels = 2048.0f, invLevels = 1.0f / 2048.0f, inGain = 1.0f;
    uint32_t seen = 0;

    void prepare (const Setup& s) noexcept { fs = s.fs; baseFs = s.baseFs; seen = 0; reset(); }
    void setBaseRate (double b) noexcept { baseFs = b; seen = 0; }
    void reset() noexcept { phase = 1.0; held = 0.0f; }

    void update (const FrameCtx& c) noexcept
    {
        seen = c.version;
        const double ratio = 1.5 * std::exp2 (4.0 * c.t);                 // hold 1.5x .. 24x the base period
        inc = std::min (1.0, baseFs / (ratio * fs));
        levels = (float) std::exp2 (11.0 - 7.5 * c.t);                      // ~12 bit .. ~4.5 bit
        invLevels = 1.0f / levels;
        inGain = 1.0f + 2.0f * c.t;
    }

    static float quant (float v, float levels, float invLevels) noexcept
    {
        return std::floor (v * levels + 0.5f) * invLevels;
    }

    float process (float x, const FrameCtx& c) noexcept
    {
        if (c.version != seen) update (c);
        phase += inc;
        if (phase >= 1.0)
        {
            phase -= 1.0;
            held = quant (algSat (inGain * x), levels, invLevels);
        }
        return held;
    }

    void processBlockMono (float* x, int n, const FrameCtx& c) noexcept
    {
        if (c.version != seen) update (c);
        double ph = phase;
        float h = held;
        const double d = inc;
        const float ig = inGain, lv = levels, ilv = invLevels;
        for (int i = 0; i < n; ++i)
        {
            ph += d;
            if (ph >= 1.0) { ph -= 1.0; h = quant (algSat (ig * x[i]), lv, ilv); }
            x[i] = h;
        }
        phase = ph; held = h;
    }

    void processBlockStereo (RateCrush& r, float* x0, float* x1, int n, const FrameCtx& c) noexcept
    {
        processBlockMono (x0, n, c);
        r.processBlockMono (x1, n, c);
    }

    static float curve (float x, const FrameCtx& c) noexcept
    {
        const float levels = std::exp2 (11.0f - 7.5f * c.t);
        return quant (algSat ((1.0f + 2.0f * c.t) * x), levels, 1.0f / levels);
    }
};

//==============================================================================

constexpr int kNumStylesInternal = 27;

/** All style instances for one channel; dispatch by index. */
struct StyleBank
{
    CleanTriode s0; WarmValve s1; PushedValve s2; GlassRadio s3; PentodeEdge s4;
    SoftTape s5; HotTape s6; WornCassette s7;
    GentleGlow s8; Dense s9; IronTransformer s10; ConsoleBus s11;
    CleanCombo s12; CrunchStack s13; LeadStack s14; BassRig s15; FuzzPedal s16;
    SoftClip s17; HardClip s18; DiodePair s19; Silicon s20;
    FullWave s21; HalfWave s22; Wavefold s23; Sputter s24; Smear s25; RateCrush s26;

    template <typename Fn>
    void forAll (Fn&& fn)
    {
        fn (s0); fn (s1); fn (s2); fn (s3); fn (s4); fn (s5); fn (s6); fn (s7); fn (s8); fn (s9);
        fn (s10); fn (s11); fn (s12); fn (s13); fn (s14); fn (s15); fn (s16); fn (s17); fn (s18);
        fn (s19); fn (s20); fn (s21); fn (s22); fn (s23); fn (s24); fn (s25); fn (s26);
    }

    template <typename Fn>
    void with (int i, Fn&& fn)
    {
        switch (i)
        {
            case 0:  fn (s0);  break;  case 1:  fn (s1);  break;  case 2:  fn (s2);  break;
            case 3:  fn (s3);  break;  case 4:  fn (s4);  break;  case 5:  fn (s5);  break;
            case 6:  fn (s6);  break;  case 7:  fn (s7);  break;  case 8:  fn (s8);  break;
            case 9:  fn (s9);  break;  case 10: fn (s10); break;  case 11: fn (s11); break;
            case 12: fn (s12); break;  case 13: fn (s13); break;  case 14: fn (s14); break;
            case 15: fn (s15); break;  case 16: fn (s16); break;  case 17: fn (s17); break;
            case 18: fn (s18); break;  case 19: fn (s19); break;  case 20: fn (s20); break;
            case 21: fn (s21); break;  case 22: fn (s22); break;  case 23: fn (s23); break;
            case 24: fn (s24); break;  case 25: fn (s25); break;  default: fn (s26); break;
        }
    }

    /** fn (style i here, style i of the other channel's bank); returns what it returns. */
    template <typename Fn>
    auto withBoth (int i, StyleBank& o, Fn&& fn)
    {
        switch (i)
        {
            case 0:  return fn (s0, o.s0);    case 1:  return fn (s1, o.s1);    case 2:  return fn (s2, o.s2);
            case 3:  return fn (s3, o.s3);    case 4:  return fn (s4, o.s4);    case 5:  return fn (s5, o.s5);
            case 6:  return fn (s6, o.s6);    case 7:  return fn (s7, o.s7);    case 8:  return fn (s8, o.s8);
            case 9:  return fn (s9, o.s9);    case 10: return fn (s10, o.s10);  case 11: return fn (s11, o.s11);
            case 12: return fn (s12, o.s12);  case 13: return fn (s13, o.s13);  case 14: return fn (s14, o.s14);
            case 15: return fn (s15, o.s15);  case 16: return fn (s16, o.s16);  case 17: return fn (s17, o.s17);
            case 18: return fn (s18, o.s18);  case 19: return fn (s19, o.s19);  case 20: return fn (s20, o.s20);
            case 21: return fn (s21, o.s21);  case 22: return fn (s22, o.s22);  case 23: return fn (s23, o.s23);
            case 24: return fn (s24, o.s24);  case 25: return fn (s25, o.s25);  default: return fn (s26, o.s26);
        }
    }

    void prepare (const Setup& s) noexcept { forAll ([&] (auto& st) { st.prepare (s); }); }
    void reset (int i) noexcept { with (i, [] (auto& st) { st.reset(); }); }
    void resetAll() noexcept { forAll ([] (auto& st) { st.reset(); }); }

    float process (int i, float x, const FrameCtx& c) noexcept
    {
        switch (i)
        {
            case 0:  return s0.process (x, c);   case 1:  return s1.process (x, c);
            case 2:  return s2.process (x, c);   case 3:  return s3.process (x, c);
            case 4:  return s4.process (x, c);   case 5:  return s5.process (x, c);
            case 6:  return s6.process (x, c);   case 7:  return s7.process (x, c);
            case 8:  return s8.process (x, c);   case 9:  return s9.process (x, c);
            case 10: return s10.process (x, c);  case 11: return s11.process (x, c);
            case 12: return s12.process (x, c);  case 13: return s13.process (x, c);
            case 14: return s14.process (x, c);  case 15: return s15.process (x, c);
            case 16: return s16.process (x, c);  case 17: return s17.process (x, c);
            case 18: return s18.process (x, c);  case 19: return s19.process (x, c);
            case 20: return s20.process (x, c);  case 21: return s21.process (x, c);
            case 22: return s22.process (x, c);  case 23: return s23.process (x, c);
            case 24: return s24.process (x, c);  case 25: return s25.process (x, c);
            default: return s26.process (x, c);
        }
    }

    static float curve (int i, float x, const FrameCtx& c) noexcept
    {
        switch (i)
        {
            case 0:  return CleanTriode::curve (x, c);      case 1:  return WarmValve::curve (x, c);
            case 2:  return PushedValve::curve (x, c);      case 3:  return GlassRadio::curve (x, c);
            case 4:  return PentodeEdge::curve (x, c);      case 5:  return SoftTape::curve (x, c);
            case 6:  return HotTape::curve (x, c);          case 7:  return WornCassette::curve (x, c);
            case 8:  return GentleGlow::curve (x, c);       case 9:  return Dense::curve (x, c);
            case 10: return IronTransformer::curve (x, c);  case 11: return ConsoleBus::curve (x, c);
            case 12: return CleanCombo::curve (x, c);       case 13: return CrunchStack::curve (x, c);
            case 14: return LeadStack::curve (x, c);        case 15: return BassRig::curve (x, c);
            case 16: return FuzzPedal::curve (x, c);        case 17: return SoftClip::curve (x, c);
            case 18: return HardClip::curve (x, c);         case 19: return DiodePair::curve (x, c);
            case 20: return Silicon::curve (x, c);          case 21: return FullWave::curve (x, c);
            case 22: return HalfWave::curve (x, c);         case 23: return Wavefold::curve (x, c);
            case 24: return Sputter::curve (x, c);          case 25: return Smear::curve (x, c);
            default: return RateCrush::curve (x, c);
        }
    }
};

} // namespace stsat::detail
