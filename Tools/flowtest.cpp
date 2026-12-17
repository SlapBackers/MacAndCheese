/*
    End-to-end test of the plugin code (no DAW): load reference -> Learn -> matched playback,
    then renders the plugin window to PNGs.   usage: flowtest <output-folder>
*/
#include <juce_audio_utils/juce_audio_utils.h>
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "Core/TruePeak.h"
#include <iostream>
#include <random>
#include <numeric>
#include <complex>

namespace
{
juce::AudioBuffer<float> makeSong (double rate, double seconds, float tilt, float level, float width, unsigned seed)
{
    std::mt19937 rng (seed);
    std::normal_distribution<float> nd;
    const int n = (int) (rate * seconds);
    juce::AudioBuffer<float> b (2, n);
    float lpL = 0, lpR = 0;
    for (int i = 0; i < n; ++i)
    {
        const double t = i / rate;
        const float env = level * (0.35f + 0.65f * (std::fmod (t, 20.0) > 8.0 ? 1.0f : 0.3f));
        const float c = nd (rng), s = nd (rng) * width;
        lpL += tilt * ((c + s) - lpL);
        lpR += tilt * ((c - s) - lpR);
        b.setSample (0, i, lpL * env);
        b.setSample (1, i, lpR * env);
    }
    return b;
}

void playThrough (MacAndCheeseProcessor& p, const juce::AudioBuffer<float>& in, juce::AudioBuffer<float>* out)
{
    juce::MidiBuffer midi;
    juce::AudioBuffer<float> block (2, 512);
    for (int pos = 0; pos + 512 <= in.getNumSamples(); pos += 512)
    {
        for (int ch = 0; ch < 2; ++ch) block.copyFrom (ch, 0, in, ch, pos, 512);
        p.processBlock (block, midi);
        if (out != nullptr)
            for (int ch = 0; ch < 2; ++ch) out->copyFrom (ch, pos, block, ch, 0, 512);
        if ((pos / 512) % 64 == 0) juce::MessageManager::getInstance()->runDispatchLoopUntil (1);
    }
}

double rmsDb (const juce::AudioBuffer<float>& b, int start, int len)
{
    double acc = 0;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = start; i < start + len; ++i) acc += b.getSample (ch, i) * b.getSample (ch, i);
    return 10 * std::log10 (acc / (2.0 * len) + 1e-30);
}

// Plays a track through the plugin on its own thread, paced in real time like a DAW audio thread,
// and records a brightness indicator (HF / total energy, dB) per block.
struct RealtimeRunner : juce::Thread
{
    RealtimeRunner (MacAndCheeseProcessor& p, const juce::AudioBuffer<float>& t, double r)
        : juce::Thread ("rt-audio"), proc (p), track (t), rate (r) {}

    void run() override
    {
        juce::AudioBuffer<float> block (2, 512);
        juce::MidiBuffer midi;
        int pos = 0;
        const double blockMs = 512.0 * 1000.0 / rate;
        auto next = juce::Time::getMillisecondCounterHiRes();
        while (! threadShouldExit())
        {
            if (pos + 512 > track.getNumSamples()) pos = 0;
            for (int ch = 0; ch < 2; ++ch) block.copyFrom (ch, 0, track, ch, pos, 512);
            pos += 512;
            proc.processBlock (block, midi);
            double hf = 0, all = 0;
            for (int i = 1; i < 512; ++i)
            {
                const float x = block.getSample (0, i), d = x - block.getSample (0, i - 1);
                hf += d * d; all += x * x;
            }
            {
                const juce::ScopedLock sl (lock);
                times.push_back (juce::Time::getMillisecondCounterHiRes());
                values.push_back (10 * std::log10 ((hf + 1e-20) / (all + 1e-20)));
            }
            next += blockMs;
            const auto wait = next - juce::Time::getMillisecondCounterHiRes();
            if (wait > 0) juce::Thread::sleep ((int) wait);
        }
    }
    double average (double fromMs, double toMs)
    {
        const juce::ScopedLock sl (lock);
        double acc = 0; int n = 0;
        for (size_t i = 0; i < times.size(); ++i)
            if (times[i] >= fromMs && times[i] < toMs) { acc += values[i]; ++n; }
        return n > 0 ? acc / n : 0.0;
    }
    MacAndCheeseProcessor& proc;
    const juce::AudioBuffer<float>& track;
    double rate;
    juce::CriticalSection lock;
    std::vector<double> times, values;
};

void snapshot (juce::Component& c, const juce::File& f)
{
    auto img = c.createComponentSnapshot (c.getLocalBounds(), true, 2.0f);
    f.deleteFile();
    juce::FileOutputStream os (f);
    juce::PNGImageFormat().writeImageToStream (img, os);
    std::cout << "  image " << f.getFullPathName() << "\n";
}
} // namespace

// Tame on a synthetic mix: noise with a ringing 3 kHz tone. Returns failures.
int tameTest()
{
    int failures = 0;
    auto check = [&] (bool ok, const juce::String& what) { std::cout << (ok ? "  PASS  " : "  FAIL  ") << what << "\n"; if (! ok) ++failures; };
    const double sr = 44100;
    const int n = (int) (sr * 8);
    auto make = [&] (float toneAmp)
    {
        std::mt19937 rng (3);
        std::normal_distribution<float> nd;
        std::vector<float> m ((size_t) n), sd ((size_t) n);
        float lp = 0;
        for (int i = 0; i < n; ++i)
        {
            lp += 0.5f * (nd (rng) - lp);
            m[(size_t) i] = 0.05f * lp + toneAmp * std::sin (juce::MathConstants<float>::twoPi * 3000.0f * (float) i / (float) sr);
            sd[(size_t) i] = 0.01f * nd (rng);
        }
        return std::pair<std::vector<float>, std::vector<float>> (m, sd);
    };
    struct Out { std::vector<float> m, s, dm, ds; int latency; };
    auto run = [&] (std::pair<std::vector<float>, std::vector<float>> x, float depthDb)
    {
        mm::Tame t;
        t.prepare (sr);
        mm::TameSettings set;
        set.depthDb = depthDb;
        Out o { x.first, x.second, std::vector<float> ((size_t) n), std::vector<float> ((size_t) n), t.getLatencySamples() };
        for (int i = 0; i < n; i += 512)
        {
            const int k = std::min (512, n - i);
            t.process (o.m.data() + i, o.s.data() + i, k, set, o.dm.data() + i, o.ds.data() + i);
        }
        return o;
    };
    // level (dB) of the last 4 s, at one frequency (Goertzel) or through a band-pass
    auto toneDb = [&] (const std::vector<float>& v, float hz)
    {
        double re = 0, im = 0;
        for (int i = n / 2; i < n; ++i)
        {
            const double a = juce::MathConstants<double>::twoPi * hz * i / sr;
            re += v[(size_t) i] * std::cos (a);
            im -= v[(size_t) i] * std::sin (a);
        }
        return 10.0 * std::log10 (re * re + im * im + 1e-20);
    };
    auto bandDb = [&] (const std::vector<float>& v, double hz)
    {
        auto coef = juce::dsp::IIR::Coefficients<float>::makeBandPass (sr, hz, 2.0);
        std::array<juce::dsp::IIR::Filter<float>, 4> bp { coef, coef, coef, coef }; // steep: no leakage from the tone
        double e = 0;
        for (int i = 0; i < n; ++i)
        {
            float y = v[(size_t) i];
            for (auto& f : bp) y = f.processSample (y);
            if (i >= n / 2) e += y * y;
        }
        return 10.0 * std::log10 (e + 1e-20);
    };
    const auto ringing = make (0.05f), smooth = make (0.0f);
    const auto on = run (ringing, 12.0f), deep = run (ringing, 24.0f), off = run (ringing, 0.0f), flat = run (smooth, 12.0f);
    const double toneCut = toneDb (ringing.first, 3000.0f) - toneDb (on.m, 3000.0f);
    const double deepCut = toneDb (ringing.first, 3000.0f) - toneDb (deep.m, 3000.0f);
    const double bodyChange = std::abs (bandDb (off.m, 800.0) - bandDb (on.m, 800.0)); // same delay on both sides
    std::cout << "  info  Tame 12 dB: 3 kHz ringing -" << juce::String (toneCut, 1) << " dB (24 dB: -" << juce::String (deepCut, 1)
              << " dB), noise at 800 Hz changed " << juce::String (bodyChange, 2) << " dB\n";
    check (toneCut > 8.0 && toneCut < 14.0, "Tame 12 dB cuts a ringing resonance by about 12 dB");
    check (deepCut > toneCut + 6.0, "Tame 24 dB goes past it: deeper than its neighbours (too much is possible)");
    check (bodyChange < 1.0, "Tame leaves the rest of the spectrum alone");
    const double smoothChange = std::abs (bandDb (smooth.first, 3000.0) - bandDb (flat.m, 3000.0));
    check (smoothChange < 1.5, "Tame barely touches a smooth mix (" + juce::String (smoothChange, 2) + " dB at 3 kHz)");
    float errOff = 0, errDelta = 0;
    for (int i = on.latency; i < n; ++i)
    {
        const float dry = ringing.first[(size_t) (i - on.latency)];
        errOff = std::max (errOff, std::abs (off.m[(size_t) i] - dry));
        errDelta = std::max (errDelta, std::abs (on.m[(size_t) i] + on.dm[(size_t) i] - dry));
    }
    check (errOff < 1e-4f, "Tame 0 dB: output = input, delayed by its latency (" + juce::String (on.latency) + " samples)");
    check (errDelta < 1e-4f, "Tame delta = exactly what was removed (output + delta = input)");
    return failures;
}

// noise whose spectrum falls by slopeDb per octave, rounded off like Unclump's target (40 Hz, 12 kHz): about 11.9 s
std::vector<float> tiltedNoise (double sr, float slopeDb, unsigned seed)
{
    constexpr int order = 19, n = 1 << order;
    std::mt19937 rng (seed);
    std::uniform_real_distribution<float> ph (0.0f, juce::MathConstants<float>::twoPi);
    std::vector<std::complex<float>> spec ((size_t) n), out ((size_t) n);
    for (int k = 1; k < n / 2; ++k)
    {
        const double f = k * sr / n, hp = std::pow (f / 40.0, 4.0), lp = std::pow (f / 12000.0, 4.0);
        const double a = std::pow (f, -slopeDb / 6.02) * std::sqrt (hp / (1.0 + hp) / (1.0 + lp));
        spec[(size_t) k] = std::polar ((float) a, ph (rng));
        spec[(size_t) (n - k)] = std::conj (spec[(size_t) k]);
    }
    juce::dsp::FFT (order).perform (spec.data(), out.data(), true);
    std::vector<float> x ((size_t) n);
    float peak = 0;
    for (int i = 0; i < n; ++i) peak = std::max (peak, std::abs (x[(size_t) i] = out[(size_t) i].real()));
    for (auto& v : x) v *= 0.3f / peak;
    return x;
}

// PREP / Unclump: the slope target, Max boost / Max cut, and levelling a mud band (~250 Hz) that swells
// +8 dB for 1 s every 4 s. Returns failures.
int prepTest()
{
    int failures = 0;
    auto check = [&] (bool ok, const juce::String& what) { std::cout << (ok ? "  PASS  " : "  FAIL  ") << what << "\n"; if (! ok) ++failures; };
    const double sr = 44100;
    struct Run { std::array<float, mm::prepBands> cut, up; std::vector<float> m; float change; };
    auto run = [&] (std::vector<float> m, float ratio, float slope, float boost, float cut)
    {
        mm::Prep p;
        p.prepare (sr, 512);
        mm::PrepSettings set;
        set.ratio = ratio;
        set.slopeDb = slope;
        set.boostDb = boost;
        set.cutDb = cut;
        const auto dry = m;
        std::vector<float> s (m.size(), 0.0f);
        const int settle = (int) (sr * 4); // detectors and gains settle first
        p.process (m.data(), s.data(), settle, set);
        p.popReduction();
        p.popBoost();
        p.process (m.data() + settle, s.data() + settle, (int) m.size() - settle, set);
        float change = 0;
        for (size_t i = 0; i < m.size(); ++i) change = std::max (change, std::abs (m[i] - dry[i]));
        const auto c = p.popReduction();
        return Run { c, p.popBoost(), m, change };
    };
    auto most = [] (const Run& r) { float x = 0; for (int b = 0; b < mm::prepBands; ++b) x = std::max ({ x, r.cut[(size_t) b], r.up[(size_t) b] }); return x; };

    const auto on45 = tiltedNoise (sr, 4.5f, 3), pink = tiltedNoise (sr, 3.0f, 4);
    const auto same = run (on45, mm::PrepSettings::infRatio, 4.5f, 12, 12);
    check (most (same) < 1.5f, "Unclump inf:1: a mix already on the 4.5 dB/oct slope is left about alone (moves "
                                   + juce::String (most (same), 2) + " dB at most)");
    const auto bright = run (pink, mm::PrepSettings::infRatio, 4.5f, 12, 12);
    std::cout << "  info  pink noise toward 4.5 dB/oct: Bottom +" << juce::String (bright.up[0], 1) << " dB, Fizz -" << juce::String (bright.cut[4], 1) << " dB\n";
    check (bright.up[0] > 1.0f && bright.cut[4] > 1.0f, "Unclump: pink noise (brighter than 4.5 dB/oct) gets its bottom lifted and its top pulled down");
    const auto cutOnly = run (pink, mm::PrepSettings::infRatio, 4.5f, 0, 12), boostOnly = run (pink, mm::PrepSettings::infRatio, 4.5f, 12, 0);
    float lifted = 0, cutDown = 0;
    for (int b = 0; b < mm::prepBands; ++b) { lifted = std::max (lifted, cutOnly.up[(size_t) b]); cutDown = std::max (cutDown, boostOnly.cut[(size_t) b]); }
    check (lifted < 0.01f && cutOnly.cut[4] > 1.0f, "Max boost 0: Unclump only cuts");
    check (cutDown < 0.01f && boostOnly.up[0] > 1.0f, "Max cut 0: Unclump only boosts");
    const auto capped = run (pink, mm::PrepSettings::infRatio, 6.0f, 3, 3);
    check (most (capped) <= 3.01f, "Max boost / cut 3 dB: no band moves more than 3 dB (" + juce::String (most (capped), 2) + " dB)");
    check (run (pink, 1.0f, 4.5f, 12, 12).change == 0.0f, "Unclump 1:1 (off): output = input");

    // a swelling mud band: how much louder is it during the swell than between swells (dB)
    const int n = (int) (sr * 30);
    std::mt19937 rng (8);
    std::normal_distribution<float> nd;
    juce::dsp::IIR::Filter<float> bp (juce::dsp::IIR::Coefficients<float>::makeBandPass (sr, 250.0, 1.0));
    std::vector<float> bad ((size_t) n);
    float lp = 0;
    for (int i = 0; i < n; ++i)
    {
        lp += 0.3f * (nd (rng) - lp);
        bad[(size_t) i] = 0.05f * lp + 0.08f * (std::fmod (i / sr, 4.0) < 1.0 ? 2.5f : 1.0f) * bp.processSample (nd (rng));
    }
    auto swell = [&] (const std::vector<float>& x)
    {
        juce::dsp::IIR::Filter<float> f (juce::dsp::IIR::Coefficients<float>::makeBandPass (sr, 250.0, 1.0));
        double in = 0, out = 0;
        for (int i = (int) (sr * 8); i < n; ++i)
        {
            const float y = f.processSample (x[(size_t) i]);
            const double t = std::fmod (i / sr, 4.0);
            if (t >= 0.5 && t < 1.0) in += y * y; else if (t >= 2.0) out += y * y;
        }
        return (float) (10.0 * std::log10 ((in / 0.5) / (out / 2.0)));
    };
    const float before = swell (bad), mild = swell (run (bad, 2.0f, 4.5f, 12, 12).m), hard = swell (run (bad, mm::PrepSettings::infRatio, 4.5f, 12, 12).m);
    std::cout << "  info  Unclump, mud swell: " << juce::String (before, 1) << " dB -> 2:1 " << juce::String (mild, 1) << " dB, inf:1 " << juce::String (hard, 1) << " dB\n";
    check (mild < before - 0.5f, "Unclump 2:1 evens out a swelling mud band (slowly: a 1 s swell is only partly caught)");
    check (hard < mild - 0.5f, "Unclump inf:1 levels harder than 2:1 (too much is possible)");
    return failures;
}

// Real songs: flowtest --real <mix> <reference> [band %]. Learn (in 2 s chunks, GUI timer running), then Unclump at 4:1.
int realTest (const juce::File& mixFile, const juce::File& refFile, float bandPct)
{
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (mixFile));
    if (rd == nullptr) { std::cout << "can't read " << mixFile.getFullPathName() << "\n"; return 1; }
    const double rate = rd->sampleRate;
    juce::AudioBuffer<float> mix (2, (int) rd->lengthInSamples);
    rd->read (&mix, 0, mix.getNumSamples(), 0, true, true);
    auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
    MacAndCheeseProcessor proc;
    proc.setPlayConfigDetails (2, 2, rate, 512);
    proc.prepareToPlay (rate, 512);
    proc.loadReference (0, refFile);
    for (int t = 0; t < 600 && (proc.getSnapshot().slots[0].busy || ! proc.getSnapshot().slots[0].loaded); ++t) pump (50);
    std::cout << "mix: " << mixFile.getFileName() << " (" << juce::roundToInt (mix.getNumSamples() / rate) << " s)\ncheese: " << refFile.getFileName() << "\n";

    juce::MidiBuffer midi;
    juce::AudioBuffer<float> block (2, 512);
    auto play = [&] (int from, int to, std::array<float, mm::prepBands>* maxRed, std::array<double, mm::prepBands>* busy)
    {
        int blocks = 0;
        for (int pos = from; pos + 512 <= to; pos += 512, ++blocks)
        {
            for (int ch = 0; ch < 2; ++ch) block.copyFrom (ch, 0, mix, ch, pos, 512);
            proc.processBlock (block, midi);
            if (maxRed != nullptr)
                for (int b = 0; b < mm::prepBands; ++b)
                {
                    const float r = proc.bandReduction[(size_t) b].exchange (0.0f);
                    (*maxRed)[(size_t) b] = std::max ((*maxRed)[(size_t) b], r);
                    (*busy)[(size_t) b] += r > 1.0f ? 1.0 : 0.0;
                }
        }
        return blocks;
    };
    proc.startLearning();
    const int chunk = (int) (2 * rate);
    juce::String timeline;
    double enoughAt = -1;
    for (int pos = 0; pos + chunk <= mix.getNumSamples() && proc.getLearnState() == MacAndCheeseProcessor::LearnState::listening; pos += chunk)
    {
        play (pos, pos + chunk, nullptr, nullptr);
        pump (150);
        const double secs = proc.getCaptureSeconds();
        if (proc.learnEnough.load() && enoughAt < 0) enoughAt = secs;
        if (juce::roundToInt (secs) % 15 < 2) timeline << juce::roundToInt (secs) << "s:" << juce::String (proc.learnDeviationDb.load(), 1) << " ";
    }
    std::cout << "Learn: spectrum change per 15 s slice: " << timeline << "\n";
    std::cout << "Learn: " << (enoughAt >= 0 ? "says 'enough' at " + juce::String (enoughAt, 0) + " s" : juce::String ("never says 'enough'")) << "\n";
    proc.stopLearning();
    for (int t = 0; t < 1200 && ! proc.getSnapshot().slots[0].matched; ++t) pump (50);
    pump (500);

    auto* u = proc.apvts.getParameter ("unclump");
    u->setValueNotifyingHost (u->convertTo0to1 (4.0f)); // 4:1
    for (auto* id : { "bandBottom", "bandMud", "bandBody", "bandBite", "bandFizz" })
        proc.apvts.getParameter (id)->setValueNotifyingHost (bandPct / 100.0f);
    pump (12000); // re-match on the prepped track
    std::array<float, mm::prepBands> maxRed {};
    std::array<double, mm::prepBands> busy {};
    proc.maxClipDb = 0.0f; proc.maxGrDb = 0.0f;
    const int blocks = play (0, mix.getNumSamples(), &maxRed, &busy);
    std::cout << "Loudness (auto): clip set " << juce::String (proc.effClipDb.load(), 1) << " dB (max shaved " << juce::String (proc.maxClipDb.load(), 1)
              << ") > gain " << juce::String (proc.gainIntoLimiterDb.load(), 1) << " dB > limiter max " << juce::String (proc.maxGrDb.load(), 1)
              << " dB, ceiling " << juce::String (proc.effCeilingDb.load(), 1) << "\n";
    const char* names[] = { "Bottom", "Mud", "Body", "Bite", "Fizz" };
    std::cout << "Unclump 4:1, bands " << bandPct << " %: max cut / time cutting more than 1 dB\n";
    for (int b = 0; b < mm::prepBands; ++b)
        std::cout << "  " << names[b] << ": " << juce::String (maxRed[(size_t) b], 1) << " dB, " << juce::roundToInt (100.0 * busy[(size_t) b] / blocks) << " %\n";

    // Tame 12 dB alone: where it cuts, how deep, how often
    u->setValueNotifyingHost (0.0f);
    proc.apvts.getParameter ("tame")->setValueNotifyingHost (0.5f);
    pump (500);
    std::array<float, mm::Tame::displayPoints> deepest {};
    std::array<int, mm::Tame::displayPoints> often {};
    int tameBlocks = 0;
    for (int pos = 0; pos + 512 <= mix.getNumSamples(); pos += 512, ++tameBlocks)
    {
        for (int ch = 0; ch < 2; ++ch) block.copyFrom (ch, 0, mix, ch, pos, 512);
        proc.processBlock (block, midi);
        for (int p = 0; p < mm::Tame::displayPoints; ++p)
        {
            const float c = proc.tameReduction[(size_t) p].exchange (0.0f);
            deepest[(size_t) p] = std::max (deepest[(size_t) p], c);
            often[(size_t) p] += c > 1.0f ? 1 : 0;
        }
    }
    std::vector<int> order (mm::Tame::displayPoints);
    std::iota (order.begin(), order.end(), 0);
    std::sort (order.begin(), order.end(), [&] (int x, int y) { return often[(size_t) x] > often[(size_t) y]; });
    std::cout << "Tame 12 dB: most active frequencies (max cut / time cutting more than 1 dB)\n";
    for (int i = 0; i < 6; ++i)
    {
        const int p = order[(size_t) i];
        std::cout << "  " << juce::roundToInt (mm::Tame::displayHz (p)) << " Hz: " << juce::String (deepest[(size_t) p], 1) << " dB, "
                  << juce::roundToInt (100.0 * often[(size_t) p] / tameBlocks) << " %\n";
    }
    return 0;
}

int loadVst3 (const juce::String& path)
{
    juce::VST3PluginFormat fmt;
    juce::OwnedArray<juce::PluginDescription> found;
    fmt.findAllTypesForFile (found, path);
    if (found.isEmpty()) { std::cout << "  FAIL  no VST3 plugin found in " << path << "\n"; return 1; }
    std::cout << "  PASS  found VST3: " << found[0]->name << " by " << found[0]->manufacturerName << " (" << found[0]->category << "), uid "
              << juce::String::toHexString (found[0]->uniqueId) << "\n";
    juce::String err;
    auto inst = fmt.createInstanceFromDescription (*found[0], 48000, 512, err);
    if (inst == nullptr) { std::cout << "  FAIL  could not instantiate: " << err << "\n"; return 1; }
    inst->prepareToPlay (48000, 512);
    juce::AudioBuffer<float> b (2, 512); juce::MidiBuffer m;
    for (int i = 0; i < 200; ++i) { for (int ch = 0; ch < 2; ++ch) for (int j = 0; j < 512; ++j) b.setSample (ch, j, 0.1f * std::sin (j * 0.05f)); inst->processBlock (b, m); }
    std::cout << "  PASS  instantiated, processed audio, latency reported to host: " << inst->getLatencySamples() << " samples\n";
    std::unique_ptr<juce::AudioProcessorEditor> ed (inst->createEditorIfNeeded());
    std::cout << (ed != nullptr ? "  PASS  editor opens " : "  FAIL  no editor ") << (ed ? ed->getWidth() : 0) << "x" << (ed ? ed->getHeight() : 0) << "\n";
    ed.reset(); inst->releaseResources(); inst.reset();
    return 0;
}

int main (int argc, char* argv[])
{
    juce::ScopedJuceInitialiser_GUI gui;
    if (argc > 3 && juce::String (argv[1]) == "--real")
        return realTest (juce::File (juce::String::fromUTF8 (argv[2])), juce::File (juce::String::fromUTF8 (argv[3])), argc > 4 ? juce::String (argv[4]).getFloatValue() : 50.0f);
    if (argc > 2 && juce::String (argv[1]) == "--load-vst3")
        return loadVst3 (argv[2]);
    const juce::File outDir (argc > 1 ? argv[1] : juce::File::getCurrentWorkingDirectory().getFullPathName());
    outDir.createDirectory();
    int failures = prepTest() + tameTest();
    auto check = [&] (bool ok, const juce::String& what) { std::cout << (ok ? "  PASS  " : "  FAIL  ") << what << "\n"; if (! ok) ++failures; };

    using LS = MacAndCheeseProcessor::LearnState;
    const double rate = 48000;
    auto proc = std::make_unique<MacAndCheeseProcessor>();
    proc->setPlayConfigDetails (2, 2, rate, 512);
    proc->prepareToPlay (rate, 512);
    auto pump = [] (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); };
    pump (200);
    int latency = proc->getLatencySamples();
    std::cout << "  info  latency (linear EQ) " << latency << " samples (" << latency * 1000.0 / rate << " ms)\n";

    auto editor = std::unique_ptr<juce::AudioProcessorEditor> (proc->createEditor());
    snapshot (*editor, outDir.getChildFile ("1-start.png"));

    auto writeWav = [&] (const juce::AudioBuffer<float>& b, double r, const juce::String& name)
    {
        auto f = outDir.getChildFile (name);
        f.deleteFile();
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> w (wav.createWriterFor (new juce::FileOutputStream (f), r, 2, 24, {}, 0));
        w->writeFromAudioSampleBuffer (b, 0, b.getNumSamples());
        return f;
    };
    auto refBright = makeSong (44100, 45, 0.6f, 0.30f, 0.5f, 2);
    auto refWarm = makeSong (44100, 45, 0.15f, 0.25f, 0.1f, 3);
    proc->loadReference (0, writeWav (refBright, 44100, "bright-ref.wav"));
    proc->loadReference (1, writeWav (refWarm, 44100, "warm-ref.wav"));
    auto waitSlots = [&] { for (int t = 0; t < 400; ++t) { auto s = proc->getSnapshot(); if (s.slots[0].loaded && s.slots[1].loaded && ! s.slots[0].busy && ! s.slots[1].busy) return true; pump (50); } return false; };
    check (waitSlots(), "two references analysed into A and B");

    auto track = makeSong (rate, 40, 0.08f, 0.05f, 0.2f, 1);
    auto transparency = [&]
    {
        juce::AudioBuffer<float> out (2, track.getNumSamples());
        out.clear();
        playThrough (*proc, track, nullptr);
        playThrough (*proc, track, &out);
        double err = 0;
        for (int i = latency + 1000; i < track.getNumSamples() - 1000; ++i)
            err = std::max (err, (double) std::abs (out.getSample (0, i) - track.getSample (0, i - latency)));
        return err;
    };
    check (transparency() < 1e-3, "unmatched plugin is transparent");

    proc->selectSlot (0);
    proc->startLearning();
    check (proc->getLearnState() == LS::listening, "Learn starts listening");
    {
        // play in 2 s chunks, letting the GUI/timer run in between (like real time), up to two passes of the track
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> block (2, 512);
        const int chunk = (int) (2.0 * rate);
        bool earlyEnough = false;
        juce::String timeline;
        for (int pass = 0; pass < 2 && ! proc->learnEnough.load(); ++pass)
            for (int start = 0; start + chunk <= track.getNumSamples() && ! proc->learnEnough.load(); start += chunk)
            {
                for (int pos = start; pos + 512 <= start + chunk; pos += 512)
                {
                    for (int ch = 0; ch < 2; ++ch) block.copyFrom (ch, 0, track, ch, pos, 512);
                    proc->processBlock (block, midi);
                }
                pump (250);
                const double secs = proc->getCaptureSeconds();
                if (secs <= 12.5 && proc->learnEnough.load()) earlyEnough = true;
                if (proc->learnDeviationDb.load() >= 0.0f) timeline << juce::roundToInt (secs) << "s:" << juce::String (proc->learnDeviationDb.load(), 2) << " ";
            }
        std::cout << "  info  learn quality (spectrum change per check): " << timeline << "\n";
        check (! earlyEnough, "Learn quality: not 'enough' after only 12 s");
        check (proc->learnEnough.load(), "Learn quality: says 'enough' once the spectrum is stable (" + juce::String (proc->getCaptureSeconds(), 0) + " s)");
        std::cout << "  info  message: " << proc->getSnapshot().message << "\n";
    }
    pump (100);
    snapshot (*editor, outDir.getChildFile ("2-listening.png"));
    proc->stopLearning();
    bool done = false;
    for (int t = 0; t < 600 && ! done; ++t) { auto s = proc->getSnapshot(); done = proc->getLearnState() == LS::idle && s.slots[0].matched && s.slots[1].matched; pump (50); }
    check (done, "one Learn matched both profiles");
    pump (500);

    // ---- knob responsiveness: sweep Mid/Side EQ 0 -> 100 % over 2 s while audio runs in real time.
    //      Pass 1: GUI thread free. Pass 2: GUI thread busy (as in hosts that block it during a mouse drag).
    {
        auto setEq = [&] (float v) { proc->apvts.getParameter ("midEq")->setValueNotifyingHost (v); proc->apvts.getParameter ("sideEq")->setValueNotifyingHost (v); };
        auto now = [] { return juce::Time::getMillisecondCounterHiRes(); };
        for (int pass = 0; pass < 2; ++pass)
        {
            const bool guiBusy = pass == 1;
            setEq (0.0f);
            pump (600);
            RealtimeRunner rt (*proc, track, rate);
            rt.startThread (juce::Thread::Priority::highest);
            pump (800);
            const double t0 = now();
            pump (400);
            const double start = rt.average (t0, now());
            const double sweep0 = now();
            for (int step = 1; step <= 60; ++step)
            {
                setEq (step / 60.0f);
                if (guiBusy) juce::Thread::sleep (33); else pump (33);
            }
            const double sweep1 = now();
            if (guiBusy) juce::Thread::sleep (300); else pump (300);
            const double endOfDrag = rt.average (sweep1, now());          // knob still "held"
            const double halfway = rt.average (sweep0 + 900, sweep0 + 1100); // knob at ~50 %
            pump (800);                                                    // "mouse released"
            const double t2 = now();
            pump (400);
            const double final = rt.average (t2, now());
            rt.stopThread (2000);
            const double span = final - start;
            const double atEnd = std::abs (span) > 1e-6 ? (endOfDrag - start) / span : 1.0;
            const double atHalf = std::abs (span) > 1e-6 ? (halfway - start) / span : 1.0;
            std::cout << "  info  knob sweep, GUI thread " << (guiBusy ? "busy" : "free") << ": EQ change heard "
                      << juce::roundToInt (atHalf * 100) << "% at mid-turn, " << juce::roundToInt (atEnd * 100)
                      << "% before release (brightness " << juce::String (start, 1) << " -> " << juce::String (final, 1) << " dB)\n";
            check (atEnd > 0.85 && atHalf > 0.2 && atHalf < 0.97, // halfway: moving, not jumped (max correction caps early)
                   juce::String ("sound follows the EQ knobs while turning (GUI thread ") + (guiBusy ? "busy)" : "free)"));
        }
        setEq (1.0f);
        pump (600);
    }

    auto measure = [&] (const juce::String& label)
    {
        playThrough (*proc, track, nullptr);
        juce::AudioBuffer<float> out (2, track.getNumSamples());
        playThrough (*proc, track, &out);
        juce::AudioBuffer<float> aligned (2, out.getNumSamples() - latency);
        for (int ch = 0; ch < 2; ++ch) aligned.copyFrom (ch, 0, out, ch, latency, aligned.getNumSamples());
        float tp = 0;
        for (int ch = 0; ch < 2; ++ch) tp = std::max (tp, mm::TruePeakDetector::measure (aligned.getReadPointer (ch), aligned.getNumSamples()));
        mm::Config cfg;
        const double loudDb = 20 * std::log10 (mm::analyzeTarget (mm::toStereoAtRate (aligned, rate, 44100), cfg).matchRms);
        std::cout << "  info  " << label << ": loudness " << juce::String (loudDb, 2) << " dB, true peak " << juce::String (juce::Decibels::gainToDecibels (tp), 2) << " dBTP\n";
        return std::pair<double, float> (loudDb, juce::Decibels::gainToDecibels (tp));
    };
    mm::Config cfg;
    auto refLoud = [&] (const juce::AudioBuffer<float>& r) { auto p = mm::analyzeReference (r, cfg); return 20 * std::log10 (p.matchRms * p.finalAmplitudeCoef); };

    auto a = measure ("profile A (bright)");
    check (std::abs (a.first - refLoud (refBright)) < 1.5, "A matches its reference loudness (" + juce::String (refLoud (refBright), 2) + " dB)");
    check (a.second <= -0.9f, "limiter holds the -1 dBTP ceiling");

    // level-match monitor: EQ only, at the track's own loudness
    {
        auto* lm = proc->apvts.getParameter ("levelMatch");
        lm->setValueNotifyingHost (1.0f);
        pump (300);
        auto lmOut = measure ("level match (EQ only)");
        mm::Config c;
        const double trackLoud = 20 * std::log10 (mm::analyzeTarget (mm::toStereoAtRate (track, rate, 44100), c).matchRms);
        std::cout << "  info  original track loudness " << juce::String (trackLoud, 2) << " dB\n";
        check (std::abs (lmOut.first - trackLoud) < 0.5, "Level match: EQ'd track at the original loudness");
        lm->setValueNotifyingHost (0.0f);
        pump (300);
    }

    // Auto clip (default): the clipper takes all but the last ~1 dB of limiting
    proc->maxGrDb = 0.0f; proc->maxClipDb = 0.0f;
    measure ("auto clip");
    std::cout << "  info  auto clip: clipper max " << proc->maxClipDb.load() << " dB, limiter max " << proc->maxGrDb.load() << " dB\n";
    check (proc->maxGrDb.load() < 1.6f, "Auto clip: the limiter only does the last ~1 dB");
    const float autoClip = proc->effClipDb.load();
    proc->apvts.getParameter ("clipAuto")->setValueNotifyingHost (0.0f); // manual clip from here
    auto* clipNow = proc->apvts.getRawParameterValue ("clip");
    for (int t = 0; t < 40 && std::abs (clipNow->load() - autoClip) > 0.1f; ++t) pump (50); // the GUI reacts asynchronously
    std::cout << "  info  Auto off: auto clip was " << autoClip << " dB, knob now " << clipNow->load() << " dB\n";
    check (autoClip > 1.0f && std::abs (clipNow->load() - autoClip) <= 0.1f, "Auto off: Clip stays where Auto had it (no jump)");

    // clipper before the limiter
    auto setClip = [&] (float db) { auto* p = proc->apvts.getParameter ("clip"); p->setValueNotifyingHost (p->convertTo0to1 (db)); pump (300); };
    setClip (0.0f);
    proc->maxGrDb = 0.0f; proc->maxClipDb = 0.0f;
    measure ("clip 0 dB");
    const float grNoClip = proc->maxGrDb.load();
    check (proc->gainIntoLimiterDb.load() > 1.0f, "gain into the limiter shown (" + juce::String (proc->gainIntoLimiterDb.load(), 1) + " dB)");
    check (proc->maxClipDb.load() < 0.01f, "Clip 0 dB: clipper does nothing");
    setClip (3.0f);
    proc->maxGrDb = 0.0f; proc->maxClipDb = 0.0f;
    auto clipped = measure ("clip 3 dB");
    const float grClip = proc->maxGrDb.load(), shaved = proc->maxClipDb.load();
    std::cout << "  info  limiter max GR " << grNoClip << " dB -> " << grClip << " dB with Clip 3 dB; clipper shaved max " << shaved << " dB\n";
    check (shaved > 2.0f && shaved < 4.5f && grNoClip - grClip > 1.5f, "Clip 3 dB: clipper takes ~3 dB, limiter does less");
    check (clipped.second <= -0.9f, "Clip 3 dB: true peak still under the -1 dBTP ceiling");
    check (std::abs (clipped.first - a.first) < 1.0, "Clip 3 dB: loudness still matched");
    proc->apvts.getParameter ("limiter")->setValueNotifyingHost (0.0f);
    pump (600);
    auto clipNoLim = measure ("clip 3 dB, limiter off");
    check (clipNoLim.second <= -0.7f, "Clip 3 dB, limiter off: output stays under the ceiling");
    proc->apvts.getParameter ("limiter")->setValueNotifyingHost (1.0f);
    setClip (0.0f);
    proc->selectSlot (1);
    pump (400);
    auto b = measure ("profile B (warm)");
    check (std::abs (b.first - refLoud (refWarm)) < 1.5, "B matches its reference loudness (" + juce::String (refLoud (refWarm), 2) + " dB)");

    // limiter off (on the loud profile A): stays under the ceiling, suggests the missing gain
    proc->selectSlot (0);
    proc->apvts.getParameter ("limiter")->setValueNotifyingHost (0.0f);
    pump (400);
    auto off = measure ("limiter off");
    std::cout << "  info  suggestion: +" << proc->suggestionDb.load() << " dB into your limiter\n";
    check (off.second < 0.5f && proc->suggestionDb.load() > 0.0f, "limiter off keeps headroom and suggests gain");
    proc->apvts.getParameter ("limiter")->setValueNotifyingHost (1.0f);

    // Natural EQ: low latency
    proc->apvts.getParameter ("eqMode")->setValueNotifyingHost (1.0f);
    pump (400);
    latency = proc->getLatencySamples();
    std::cout << "  info  latency (natural EQ) " << latency << " samples (" << latency * 1000.0 / rate << " ms)\n";
    std::pair<double, float> nat;
    proc->selectSlot (1);
    pump (400);
    nat = measure ("profile B, natural EQ");
    check (latency < mm::Tame::fftSizeFor (rate) + 1000 && std::abs (nat.first - b.first) < 1.0, "Natural EQ: low latency, same loudness");

    proc->apvts.getParameter ("match")->setValueNotifyingHost (0.0f);
    pump (400);
    check (transparency() < 1e-3, "Match knob at 0% is transparent");
    proc->apvts.getParameter ("match")->setValueNotifyingHost (1.0f);
    { auto* sm = proc->apvts.getParameter ("smoothing"); sm->setValueNotifyingHost (sm->convertTo0to1 (1.0f)); } // 1 octave
    proc->apvts.getParameter ("eqMode")->setValueNotifyingHost (0.0f);
    proc->selectSlot (0);
    pump (1500);
    playThrough (*proc, track, nullptr);
    pump (300);
    snapshot (*editor, outDir.getChildFile ("3-matched.png"));
    for (auto* layer : editor->getChildren())
        for (auto* c : layer->getChildren())
            if (auto* btn = dynamic_cast<juce::TextButton*> (c); btn != nullptr && btn->getButtonText() == "Details")
                btn->triggerClick();
    pump (300);
    snapshot (*editor, outDir.getChildFile ("4-advanced.png"));

    // Tame on: the latency stays the same (it is always counted), the Tame tab shows its curve
    {
        const int before = proc->getLatencySamples();
        proc->apvts.getParameter ("tame")->setValueNotifyingHost (0.7f);
        pump (300);
        check (proc->getLatencySamples() == before, "Tame on: latency unchanged (safe to automate)");
        for (auto* layer : editor->getChildren())
            for (auto* c : layer->getChildren())
                if (auto* btn = dynamic_cast<juce::TextButton*> (c); btn != nullptr && btn->getButtonText() == "TAME")
                    btn->triggerClick();
        playThrough (*proc, track, nullptr);
        pump (100);
        snapshot (*editor, outDir.getChildFile ("5-tame.png"));
        proc->apvts.getParameter ("tame")->setValueNotifyingHost (0.0f);
        pump (300);
    }

    // PREP on: the master is re-matched on the prepped track, loudness and ceiling still hold
    {
        auto setP = [&] (const char* id, float v) { auto* p = proc->apvts.getParameter (id); p->setValueNotifyingHost (p->convertTo0to1 (v)); };
        proc->apvts.getParameter ("limiter")->setValueNotifyingHost (1.0f);
        const auto before = measure ("PREP off, EQ smoothing 1 octave (baseline)");
        check (std::abs (before.first - refLoud (refBright)) < 1.0, "EQ smoothing 1 octave: loudness still matches the reference");
        setP ("unclump", 4.0f);
        setP ("monoBase", 120.0f);
        const double t0 = juce::Time::getMillisecondCounterHiRes();
        const double g0 = proc->getSnapshot().gainDb;
        pump (8000); // re-match runs in the background after a 0.5 s pause
        std::cout << "  info  waited " << juce::roundToInt ((juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0) << " s for the re-match; loudness gain " << g0 << " -> " << proc->getSnapshot().gainDb << " dB\n";
        auto prepped = measure ("PREP on (Unclump 4:1, Mono base 120 Hz)");
        check (std::abs (prepped.first - before.first) < 1.0 && prepped.second <= -0.9f, "PREP on: loudness kept (re-matched on the prepped track), ceiling holds");
    }

    // save with the project -> reopen in a fresh instance: same sound without Learn
    {
        juce::MemoryBlock state;
        proc->getStateInformation (state);
        std::cout << "  info  project state size " << (int) (state.getSize() / 1024) << " KB\n";
        auto proc2 = std::make_unique<MacAndCheeseProcessor>();
        proc2->setPlayConfigDetails (2, 2, rate, 512);
        proc2->setStateInformation (state.getData(), (int) state.getSize());
        proc2->prepareToPlay (rate, 512);
        pump (1500);
        const auto s2 = proc2->getSnapshot();
        check (s2.slots[0].matched && s2.slots[1].matched && s2.slots[0].name == "bright-ref" && proc2->getActiveSlot() == 0,
               "reopened project: references, names and matches restored");
        check (! proc2->hasLearnedTrack(), "reopened project: learned audio is not stored (known limit)");
        std::cout << "  info  message after reopen: " << s2.message << "\n";
        juce::AudioBuffer<float> o1 (2, track.getNumSamples()), o2 (2, track.getNumSamples());
        playThrough (*proc, track, nullptr);
        playThrough (*proc, track, &o1);
        playThrough (*proc2, track, nullptr);
        playThrough (*proc2, track, &o2);
        double maxDiff = 0, maxOut = 0;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < track.getNumSamples(); ++i)
            {
                maxDiff = std::max (maxDiff, (double) std::abs (o1.getSample (ch, i) - o2.getSample (ch, i)));
                maxOut = std::max (maxOut, (double) std::abs (o1.getSample (ch, i)));
            }
        std::cout << "  info  max difference original vs reopened: " << juce::String (juce::Decibels::gainToDecibels (maxDiff / maxOut, -200.0), 1) << " dB below peak\n";
        check (maxDiff < maxOut * 1e-3, "reopened project sounds the same as before saving");
        proc2.reset();
    }

    editor.reset();
    proc.reset();
    std::cout << (failures == 0 ? "ALL FLOW TESTS PASSED\n" : "SOME FLOW TESTS FAILED\n");
    return failures == 0 ? 0 : 1;
}
