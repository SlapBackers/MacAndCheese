/*
    Mac and Cheese - PREP: fix the mix before it is matched.

    Unclump (a slow spectral leveller): mid and side are split into 5 bands (Linkwitz-Riley, phase-compensated so
    the bands sum flat). Each band's level is followed *relative to the rest of its channel* (everything but that
    band), so song dynamics are left alone and a swelling band isn't hidden by the mix swelling with it.
    The target is a standard tilt, not a reference: where each band would sit if the spectrum fell by Slope dB per
    octave (3 = pink noise, 4.5 = a typical modern master), rounded off below 40 Hz and above 12 kHz.
    Live, each band is levelled toward it, slowly: ratio 1:1 = off, 4:1 = three quarters of the way, inf:1 = glued
    to the target. Max boost / Max cut cap how far a band may be lifted / pulled down (0 = never).
    The side's lowest band is left alone (bass belongs in the middle: see Mono bass), and so is a (nearly) silent channel.

    Mono bass: side high-pass (24 dB/oct) = mono low end below the chosen frequency (monoBass(), first in the chain).
    The same class runs live and offline (to match the master on the prepped track).
*/
#pragma once

#include <juce_dsp/juce_dsp.h>
#include <array>
#include <vector>

namespace mm
{

constexpr int prepBands = 5;
constexpr std::array<float, prepBands - 1> prepCrossovers { 120.0f, 500.0f, 2500.0f, 5000.0f };

struct PrepSettings
{
    static constexpr float infRatio = 20.0f;  // the top of the ratio knob means inf:1
    float ratio = 1.0f;                       // Unclump, 1 = off
    std::array<float, prepBands> bands { 1, 1, 1, 1, 1 }; // weight per band, 1 = normal, 0..2
    float slopeDb = 4.5f;                     // target tilt, dB per octave (3 = pink noise)
    float boostDb = 6.0f, cutDb = 6.0f;       // furthest a band may be lifted / pulled down
    float monoHz = 0.0f;                      // < 20 = off
    float slope() const noexcept { return ratio >= infRatio ? 1.0f : 1.0f - 1.0f / juce::jmax (1.0f, ratio); }
    bool active() const noexcept { return ratio > 1.0f || monoHz >= 20.0f; }
};

class Prep
{
public:
    void prepare (double rate, int maxBlock)
    {
        sr = rate;
        const juce::dsp::ProcessSpec spec { rate, (juce::uint32) juce::jmax (1, maxBlock), 2 };
        for (size_t i = 0; i < split.size(); ++i)
        {
            split[i].prepare (spec);
            split[i].setCutoffFrequency (prepCrossovers[i]);
        }
        for (auto& a : align) { a.prepare (spec); a.setType (juce::dsp::LinkwitzRileyFilterType::allpass); }
        // band k is aligned with the splits above it: k=0 -> f2,f3,f4 ; k=1 -> f3,f4 ; k=2 -> f4
        const int f[6] = { 1, 2, 3, 2, 3, 3 };
        for (int i = 0; i < 6; ++i) align[(size_t) i].setCutoffFrequency (prepCrossovers[(size_t) f[i]]);
        for (auto& h : monoHp) { h.prepare ({ rate, spec.maximumBlockSize, 1 }); h.setType (juce::dsp::StateVariableTPTFilterType::highpass); }
        mix.reset (rate, 0.02);
        mix.setCurrentAndTargetValue (0.0f);
        env = {};
        mixEnv = {};
        targetSlope = -1.0f; // recomputed on the first block
        gainTarget = {};
        gainLin.fill ({ 1, 1, 1, 1, 1 });
        reduction = {};
        boost = {};
    }

    // where each band sits, relative to the rest of its channel, if the spectrum falls by slopeDb per octave:
    // power per Hz ~ f^(-slope/3.01), 2nd-order roll-offs at 40 Hz and 12 kHz, seen through the real
    // Linkwitz-Riley band shapes (they overlap at the crossovers, so a brick-wall split would read every band too loud)
    static std::array<std::array<float, prepBands>, 2> slopeTargets (float slopeDb, double rate)
    {
        constexpr int steps = 600;
        const double top = juce::jmin (20000.0, 0.5 * rate), k = slopeDb / (10.0 * std::log10 (2.0));
        std::array<double, prepBands> p {};
        double total[2] = { 0, 0 };
        for (int i = 0; i < steps; ++i)
        {
            const double f = 20.0 * std::pow (top / 20.0, (i + 0.5) / steps); // log steps: df ~ f
            const double hp = std::pow (f / 40.0, 4.0), lp = std::pow (f / 12000.0, 4.0);
            const double w = std::pow (f, 1.0 - k) * hp / (1.0 + hp) / (1.0 + lp);
            double pass = 1.0; // what is left above the crossovers so far (power)
            for (int b = 0; b < prepBands; ++b)
            {
                double lo = 1.0, hi = 0.0;
                if (b < prepBands - 1)
                {
                    const double r = std::pow (f / prepCrossovers[(size_t) b], 4.0);
                    lo = 1.0 / ((1.0 + r) * (1.0 + r)); // LR4 low-pass, power
                    hi = r * r * lo;                    // LR4 high-pass, power
                }
                p[(size_t) b] += w * pass * lo;
                if (b == 0) total[1] += w * hi;         // side: everything above the lowest band
                pass *= hi;
            }
            total[0] += w;                              // the bands sum flat (all-pass)
        }
        std::array<std::array<float, prepBands>, 2> t {};
        for (int c = 0; c < 2; ++c)
            for (int b = c; b < prepBands; ++b)
                t[(size_t) c][(size_t) b] = (float) (10.0 * std::log10 (p[(size_t) b] / (total[c] - p[(size_t) b])));
        return t;
    }

    // Mono bass, in place on the side channel (first in the chain)
    void monoBass (float* s, int n, float hz) noexcept
    {
        if (hz < 20.0f)
            return;
        for (auto& h : monoHp) h.setCutoffFrequency (hz);
        for (int i = 0; i < n; ++i)
            s[i] = monoHp[1].processSample (0, monoHp[0].processSample (0, s[i]));
    }

    // Unclump, in place, mid and side. dm/ds (optional): what was removed (negative where a band was lifted).
    void process (float* m, float* s, int n, const PrepSettings& set, float* dm = nullptr, float* ds = nullptr) noexcept
    {
        mix.setTargetValue (set.ratio > 1.0f ? 1.0f : 0.0f);
        if (! mix.isSmoothing() && mix.getTargetValue() == 0.0f)
        {
            for (auto* d : { dm, ds })
                if (d != nullptr) std::fill (d, d + n, 0.0f);
            return;
        }
        std::array<float, prepBands> coef;
        for (int b = 0; b < prepBands; ++b)
            coef[(size_t) b] = tc (averageMs[(size_t) b]);
        const float mixC = tc (mixMs);
        const float slope = set.slope();
        if (std::abs (set.slopeDb - targetSlope) > 1e-4f)
        {
            targetSlope = set.slopeDb;
            centre = slopeTargets (targetSlope, sr);
        }

        for (int i = 0; i < n; ++i)
        {
            float bands[2][prepBands];
            const float in[2] = { m[i], s[i] };
            for (int c = 0; c < 2; ++c)
            {
                splitSample (c, in[c], bands[c]);
                float x = 0.0f; // the channel as levelled: all its bands (side: without the lowest)
                for (int b = c; b < prepBands; ++b) x += bands[c][b];
                mixEnv[(size_t) c] += mixC * (x * x - mixEnv[(size_t) c]);
            }

            if (++ctl >= 16) // control rate: detectors -> target gains
            {
                ctl = 0;
                // a (nearly) silent channel is left alone: side 40 dB under the mid (mono), anything under -80 dB
                const bool live[2] = { mixEnv[0] > 1e-8f, mixEnv[1] > 1e-8f && mixEnv[1] > 1e-4f * mixEnv[0] };
                for (int c = 0; c < 2; ++c)
                    for (int b = 0; b < prepBands; ++b)
                    {
                        float g = 0.0f;
                        if (slope > 0.0f && live[c] && (c == 0 || b > 0))
                        {
                            const float rel = relDb (env[(size_t) c][(size_t) b], mixEnv[(size_t) c]);
                            const float k = juce::jmin (1.0f, slope * set.bands[(size_t) b]); // never past the target
                            g = juce::jlimit (-set.cutDb, set.boostDb, (centre[(size_t) c][(size_t) b] - rel) * k);
                        }
                        gainTarget[(size_t) c][(size_t) b] = juce::Decibels::decibelsToGain (g);
                        reduction[(size_t) b] = juce::jmax (reduction[(size_t) b], -g);
                        boost[(size_t) b] = juce::jmax (boost[(size_t) b], g);
                    }
            }
            float out[2] = { 0, 0 }, flat[2] = { 0, 0 }; // with the cuts / bands summed back untouched
            for (int c = 0; c < 2; ++c)
                for (int b = 0; b < prepBands; ++b)
                {
                    const float v = bands[c][b];
                    auto& e = env[(size_t) c][(size_t) b];
                    e += coef[(size_t) b] * (v * v - e);
                    auto& gl = gainLin[(size_t) c][(size_t) b];
                    gl += 0.01f * (gainTarget[(size_t) c][(size_t) b] - gl); // de-zipper
                    out[c] += v * gl;
                    flat[c] += v;
                }
            const float w = mix.getNextValue();
            m[i] += w * (out[0] - m[i]);
            s[i] += w * (out[1] - s[i]);
            if (dm != nullptr) dm[i] = w * (flat[0] - out[0]);
            if (ds != nullptr) ds[i] = w * (flat[1] - out[1]);
        }
    }

    // max reduction per band (dB) since the last call
    std::array<float, prepBands> popReduction() noexcept { auto r = reduction; reduction = {}; return r; }
    std::array<float, prepBands> popBoost() noexcept { auto r = boost; boost = {}; return r; }

private:
    // slow, symmetric detectors (a true average, so levels compare with the calculated target): levelling,
    // not catching single hits (fast ones made the delta sound gated)
    static constexpr std::array<float, prepBands> averageMs { 400, 325, 260, 250, 240 };
    static constexpr float mixMs = 250.0f;

    // band level relative to the rest of the mix (floored at 5 % of the mix: the envelopes have different speeds)
    static float relDb (float band, float mixPower) noexcept
    {
        return 10.0f * std::log10 ((band + 1e-12f) / (juce::jmax (mixPower - band, 0.05f * mixPower) + 1e-12f));
    }

    float tc (float ms) const noexcept { return 1.0f - std::exp (-1000.0f / (ms * (float) sr)); }

    void splitSample (int c, float x, float* out) noexcept
    {
        float lo, hi = x;
        for (int k = 0; k < prepBands - 1; ++k)
        {
            split[(size_t) k].processSample (c, hi, lo, hi);
            out[k] = lo;
        }
        out[prepBands - 1] = hi;
        out[0] = align[2].processSample (c, align[1].processSample (c, align[0].processSample (c, out[0])));
        out[1] = align[4].processSample (c, align[3].processSample (c, out[1]));
        out[2] = align[5].processSample (c, out[2]);
    }

    double sr = 44100.0;
    std::array<juce::dsp::LinkwitzRileyFilter<float>, prepBands - 1> split;
    std::array<juce::dsp::LinkwitzRileyFilter<float>, 6> align;
    std::array<juce::dsp::StateVariableTPTFilter<float>, 2> monoHp;
    juce::SmoothedValue<float> mix;
    std::array<std::array<float, prepBands>, 2> env {}, gainTarget {}, gainLin {};
    std::array<std::array<float, prepBands>, 2> centre {};
    std::array<float, prepBands> reduction {}, boost {};
    std::array<float, 2> mixEnv {};
    float targetSlope = -1.0f;
    int ctl = 0;
};

} // namespace mm
