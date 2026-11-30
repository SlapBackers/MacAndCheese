/*
    Mac and Cheese - Tame: soothe-style resonance taming.

    Short-time FFT on mid and side (sqrt-Hann windows, 75 % overlap). In every frame each frequency is compared
    with the spectrum smoothed around it (about 0.6 octave wide); what sticks out more than 3 dB is a resonance.
    Depth (dB) is the cut for a resonance 6 dB or more above that; smaller ones are cut proportionally.
    Depth may go past the neighbours (up to 24 dB, x2 per band): pushed hard it sounds hollow, on purpose.
    The cuts are smoothed across neighbouring frequencies: single-bin notches smear in time and sound watery.
    Latency = FFT size (about 43 ms at 44.1/48 kHz), always: at 0 % the output is the input, delayed. The optional delta output is what was removed.
*/
#pragma once

#include "Fft.h"
#include "Prep.h" // band layout: prepBands, prepCrossovers

namespace mm
{

struct TameSettings
{
    float depthDb = 0.0f;                                // 0..maxDepthDb
    std::array<float, prepBands> bands { 1, 1, 1, 1, 1 }; // weight per band: 1 = normal, 0..2
};

class Tame
{
public:
    static constexpr float maxDepthDb = 24.0f;
    static constexpr float threshold = 3.0f; // dB above the smoothed spectrum before anything counts as a resonance
    static constexpr float widthOct = 7.0f / 12.0f, followMs = 50.0f, attackMs = 19.0f, releaseMs = 162.0f;
    static constexpr int displayPoints = 64; // reduction curve, log-spaced 20 Hz - 20 kHz
    using Curve = std::array<float, displayPoints>;

    static float displayHz (int p) noexcept { return 20.0f * std::pow (1000.0f, (float) p / (displayPoints - 1)); }
    static int fftSizeFor (double rate) noexcept { return rate > 100000.0 ? 8192 : rate > 50000.0 ? 4096 : 2048; }
    int getLatencySamples() const noexcept { return n; }

    void prepare (double rate)
    {
        sr = rate;
        n = fftSizeFor (rate);
        hop = n / 4;
        bins = n / 2 + 1;
        fft = std::make_unique<juce::dsp::FFT> (fftOrder (n));
        // sqrt-Hann in and out: Hann at 75 % overlap sums to 2
        const float scale = fftInverseScale (*fft) * 0.5f;
        win.resize ((size_t) n);
        winOut.resize ((size_t) n);
        for (int k = 0; k < n; ++k)
        {
            win[(size_t) k] = std::sqrt (0.5f * (1.0f - std::cos (juce::MathConstants<float>::twoPi * (float) k / (float) n)));
            winOut[(size_t) k] = win[(size_t) k] * scale;
        }
        work.assign ((size_t) n * 2, 0.0f);
        db.assign ((size_t) bins, 0.0f);
        tgt.assign ((size_t) bins, 0.0f);
        sum.assign ((size_t) bins + 1, 0.0);
        band.assign ((size_t) bins, -1);
        for (int k = 0; k < bins; ++k)
        {
            const float hz = (float) (k * rate / n);
            if (hz < 20.0f)
                continue; // never below 20 Hz
            int b = 0;
            while (b < prepBands - 1 && hz >= prepCrossovers[(size_t) b])
                ++b;
            band[(size_t) k] = b;
        }
        for (int p = 0; p < displayPoints; ++p) // bins between the neighbouring display points
        {
            const float lo = displayHz (p) * 0.94f, hi = displayHz (p) * 1.06f;
            pointLo[(size_t) p] = juce::jlimit (1, bins - 1, (int) (lo * n / rate));
            pointHi[(size_t) p] = juce::jlimit (pointLo[(size_t) p], bins - 1, (int) std::ceil (hi * n / rate));
        }
        for (auto& c : ch)
        {
            c.in.assign ((size_t) n, 0.0f);
            c.acc.assign ((size_t) n, 0.0f);
            c.out.assign ((size_t) hop, 0.0f);
            c.dry.assign ((size_t) hop, 0.0f);
            c.cut.assign ((size_t) bins, 0.0f);
            c.level.assign ((size_t) bins, 0.0f);
        }
        fill = 0;
        reduction = {};
    }

    void reset() noexcept
    {
        for (auto& c : ch)
            for (auto* v : { &c.in, &c.acc, &c.out, &c.dry, &c.cut, &c.level })
                std::fill (v->begin(), v->end(), 0.0f);
        fill = 0;
    }

    // in place, mid and side. dm/ds (optional): what was removed, aligned with the output.
    void process (float* m, float* s, int num, const TameSettings& set, float* dm = nullptr, float* ds = nullptr) noexcept
    {
        float* io[2] = { m, s };
        float* delta[2] = { dm, ds };
        for (int i = 0; i < num; ++i)
        {
            for (int c = 0; c < 2; ++c)
            {
                auto& st = ch[(size_t) c];
                st.in[(size_t) (n - hop + fill)] = io[c][i];
                io[c][i] = st.out[(size_t) fill];
                if (delta[c] != nullptr)
                    delta[c][i] = st.dry[(size_t) fill] - st.out[(size_t) fill];
            }
            if (++fill == hop)
            {
                fill = 0;
                for (auto& st : ch)
                    frame (st, set);
            }
        }
    }

    // deepest cut (dB) per display point since the last call
    Curve popReduction() noexcept { auto r = reduction; reduction = {}; return r; }

private:
    struct Channel
    {
        std::vector<float> in, acc, out, dry, cut, level;
    };

    void frame (Channel& st, const TameSettings& set) noexcept
    {
        for (int k = 0; k < n; ++k)
        {
            work[(size_t) k] = st.in[(size_t) k] * win[(size_t) k];
            work[(size_t) (n + k)] = 0.0f;
        }
        fft->performRealOnlyForwardTransform (work.data(), true);

        // power per bin, followed over a few frames (a single frame of noise has random spikes),
        // and its running sum for the smoothed spectrum
        const float frameMs = 1000.0f * (float) hop / (float) sr;
        const float follow = 1.0f - std::exp (-frameMs / followMs);
        float top = -200.0f;
        sum[0] = 0.0;
        for (int k = 0; k < bins; ++k)
        {
            const float re = work[(size_t) (2 * k)], im = work[(size_t) (2 * k + 1)];
            auto& lvl = st.level[(size_t) k];
            lvl += follow * (re * re + im * im - lvl);
            db[(size_t) k] = 10.0f * std::log10 (lvl + 1e-20f);
            top = juce::jmax (top, db[(size_t) k]);
            sum[(size_t) k + 1] = sum[(size_t) k] + lvl;
        }

        const float halfOct = std::pow (2.0f, widthOct * 0.5f) - 1.0f;
        const float att = 1.0f - std::exp (-frameMs / attackMs);
        const float rel = 1.0f - std::exp (-frameMs / releaseMs);
        tgt[0] = 0.0f;
        for (int k = 1; k < bins; ++k)
        {
            float target = 0.0f;
            const int b = band[(size_t) k];
            if (b >= 0 && set.depthDb > 0.0f && db[(size_t) k] > top - 60.0f)
            {
                const int w = juce::jmax (1, (int) ((float) k * halfOct));
                const int lo = juce::jmax (1, k - w), hi = juce::jmin (bins - 1, k + w);
                const float env = 10.0f * std::log10 ((float) ((sum[(size_t) hi + 1] - sum[(size_t) lo]) / (hi - lo + 1)) + 1e-20f);
                target = set.depthDb * set.bands[(size_t) b] * juce::jlimit (0.0f, 1.0f, (db[(size_t) k] - env - threshold) / 6.0f);
            }
            tgt[(size_t) k] = target;
        }
        // 1-2-1 across bins, twice, into db (no longer needed): gives every cut sloped sides, no isolated notch
        db[0] = tgt[0];
        db[(size_t) bins - 1] = tgt[(size_t) bins - 1];
        for (int pass = 0; pass < 2; ++pass)
        {
            const auto& src = pass == 0 ? tgt : db;
            float prev = src[0];
            for (int k = 1; k < bins - 1; ++k)
            {
                const float here = src[(size_t) k];
                db[(size_t) k] = 0.25f * (prev + 2.0f * here + src[(size_t) k + 1]);
                prev = here;
            }
        }
        for (int k = 1; k < bins; ++k)
        {
            // the sides widen the cut, never make it shallower
            const float target = k < bins - 1 ? juce::jmax (tgt[(size_t) k], db[(size_t) k]) : tgt[(size_t) k];
            auto& cut = st.cut[(size_t) k];
            cut += (target > cut ? att : rel) * (target - cut);
            const float g = juce::Decibels::decibelsToGain (-cut);
            work[(size_t) (2 * k)] *= g;
            work[(size_t) (2 * k + 1)] *= g; // the inverse only reads bins 0..n/2
        }
        for (int p = 0; p < displayPoints; ++p)
            for (int k = pointLo[(size_t) p]; k <= pointHi[(size_t) p]; ++k)
                reduction[(size_t) p] = juce::jmax (reduction[(size_t) p], st.cut[(size_t) k]);

        fft->performRealOnlyInverseTransform (work.data());
        for (int k = 0; k < n; ++k)
            st.acc[(size_t) k] += work[(size_t) k] * winOut[(size_t) k];

        // the next hop of output is complete; the input it came from is the oldest hop in the window
        std::copy (st.acc.begin(), st.acc.begin() + hop, st.out.begin());
        std::copy (st.in.begin(), st.in.begin() + hop, st.dry.begin());
        std::copy (st.acc.begin() + hop, st.acc.end(), st.acc.begin());
        std::fill (st.acc.end() - hop, st.acc.end(), 0.0f);
        std::copy (st.in.begin() + hop, st.in.end(), st.in.begin());
    }

    double sr = 44100.0;
    int n = 2048, hop = 512, bins = 1025, fill = 0;
    std::unique_ptr<juce::dsp::FFT> fft;
    std::vector<float> win, winOut, work, db, tgt;
    std::vector<double> sum;
    std::vector<int> band;
    std::array<int, displayPoints> pointLo {}, pointHi {};
    std::array<Channel, 2> ch;
    Curve reduction {};
};

} // namespace mm
