#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "Core/TruePeak.h"

namespace
{
    constexpr int maxCaptureSamples = 180 * 48000;      // ~3 min @ 48k (90 s @ 96k)
    constexpr double minCaptureSeconds = 5.0;
    constexpr double maxReferenceSeconds = 15.0 * 60.0; // Matchering's max_length
    const juce::StringArray slotNames { "A", "B", "C" };
    const char* const bandIds[mm::prepBands] = { "bandBottom", "bandMud", "bandBody", "bandBite", "bandFizz" };
    const char* const bandNames[mm::prepBands] = { "Bottom", "Mud", "Body", "Bite", "Fizz" };
    const char* const tameBandIds[mm::prepBands] = { "tameBottom", "tameMud", "tameBody", "tameBite", "tameFizz" };
    constexpr float clipOffDb = 24.0f;    // clip point far above any signal: clipper is a pure delay
    constexpr float clipSoftStart = 0.9549925859f; // ClipOnly2 starts softening here (-0.2 dB)
}

MacAndCheeseProcessor::MacAndCheeseProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PARAMS", createLayout())
{
    formats.registerBasicFormats();
    pMatch = apvts.getRawParameterValue ("match");
    pMidEq = apvts.getRawParameterValue ("midEq");
    pSideEq = apvts.getRawParameterValue ("sideEq");
    pGain = apvts.getRawParameterValue ("gain");
    pGainAuto = apvts.getRawParameterValue ("gainAuto");
    pClipAuto = apvts.getRawParameterValue ("clipAuto");
    pCeilingAuto = apvts.getRawParameterValue ("ceilingAuto");
    pSmoothing = apvts.getRawParameterValue ("smoothing");
    pMaxCorr = apvts.getRawParameterValue ("maxCorr");
    pEqMode = apvts.getRawParameterValue ("eqMode");
    pLimiter = apvts.getRawParameterValue ("limiter");
    pTruePeak = apvts.getRawParameterValue ("truePeak");
    pCeiling = apvts.getRawParameterValue ("ceiling");
    pClip = apvts.getRawParameterValue ("clip");
    pLevelMatch = apvts.getRawParameterValue ("levelMatch");
    pUnclump = apvts.getRawParameterValue ("unclump");
    pMonoBase = apvts.getRawParameterValue ("monoBase");
    pUnclumpRange = apvts.getRawParameterValue ("unclumpRange");
    for (int b = 0; b < mm::prepBands; ++b)
    {
        pBand[(size_t) b] = apvts.getRawParameterValue (bandIds[b]);
        pTameBand[(size_t) b] = apvts.getRawParameterValue (tameBandIds[b]);
    }
    pTame = apvts.getRawParameterValue ("tame");
    pDeltaTame = apvts.getRawParameterValue ("deltaTame");
    pDeltaUnclump = apvts.getRawParameterValue ("deltaUnclump");
    pProfile = apvts.getRawParameterValue ("profile");
    startTimerHz (30);
    builder.startThread (juce::Thread::Priority::high);
}

MacAndCheeseProcessor::~MacAndCheeseProcessor()
{
    stopTimer();
    builder.stopThread (4000);
    pool.removeAllJobs (true, 10000);
}

juce::AudioProcessorValueTreeState::ParameterLayout MacAndCheeseProcessor::createLayout()
{
    using F = juce::AudioParameterFloat;
    using B = juce::AudioParameterBool;
    using Ch = juce::AudioParameterChoice;
    auto pct = juce::AudioParameterFloatAttributes().withStringFromValueFunction (
        [] (float v, int) { return juce::String (juce::roundToInt (v)) + " %"; });
    auto db = juce::AudioParameterFloatAttributes().withStringFromValueFunction (
        [] (float v, int) { return juce::String (v, 1) + " dB"; });
    const juce::NormalisableRange<float> percent (0.0f, 100.0f, 0.1f);

    juce::AudioProcessorValueTreeState::ParameterLayout l;
    l.add (std::make_unique<F> (juce::ParameterID { "match", 1 }, "Match", percent, 100.0f, pct));
    // PREP (fix the mix)
    {
        juce::NormalisableRange<float> ratio (1.0f, mm::PrepSettings::infRatio, 0.01f);
        ratio.setSkewForCentre (3.0f);
        l.add (std::make_unique<F> (juce::ParameterID { "unclump", 1 }, "Unclump", ratio, 1.0f,
                                    juce::AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int)
                                    {
                                        return v <= 1.005f ? juce::String ("off") : v >= mm::PrepSettings::infRatio - 0.01f ? juce::String::fromUTF8 ("\xe2\x88\x9e:1")
                                                                                                                            : juce::String (v, v < 10.0f ? 1 : 0) + ":1";
                                    })));
    }
    l.add (std::make_unique<F> (juce::ParameterID { "monoBase", 1 }, "Mono Bass", juce::NormalisableRange<float> (0.0f, 300.0f, 1.0f), 0.0f,
                                juce::AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int) { return v < 20.0f ? juce::String ("Off") : juce::String (juce::roundToInt (v)) + " Hz"; })));
    for (int b = 0; b < mm::prepBands; ++b)
        l.add (std::make_unique<F> (juce::ParameterID { bandIds[b], 1 }, bandNames[b], percent, 50.0f, // 50 % = normal
                                    juce::AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int) { return std::abs (v - 50.0f) < 0.5f ? juce::String ("normal") : juce::String (juce::roundToInt (v)) + " %"; })));
    l.add (std::make_unique<F> (juce::ParameterID { "unclumpRange", 1 }, "Unclump Range", juce::NormalisableRange<float> (0.0f, 12.0f, 0.1f), 6.0f,
                                juce::AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int) { return juce::String::fromUTF8 ("\xc2\xb1") + juce::String (v, 1) + " dB"; })));
    // Tame (resonances)
    l.add (std::make_unique<F> (juce::ParameterID { "tame", 1 }, "Tame", juce::NormalisableRange<float> (0.0f, mm::Tame::maxDepthDb, 0.1f), 0.0f, db));
    for (int b = 0; b < mm::prepBands; ++b)
        l.add (std::make_unique<F> (juce::ParameterID { tameBandIds[b], 1 }, juce::String ("Tame ") + bandNames[b], percent, 50.0f, // 50 % = normal
                                    juce::AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int) { return std::abs (v - 50.0f) < 0.5f ? juce::String ("normal") : juce::String (juce::roundToInt (v)) + " %"; })));
    // listening switches: hear only what Tame / Unclump remove (not automatable)
    l.add (std::make_unique<B> (juce::ParameterID { "deltaTame", 1 }, "Tame Delta", false, juce::AudioParameterBoolAttributes().withAutomatable (false)));
    l.add (std::make_unique<B> (juce::ParameterID { "deltaUnclump", 1 }, "Unclump Delta", false, juce::AudioParameterBoolAttributes().withAutomatable (false)));
    l.add (std::make_unique<Ch> (juce::ParameterID { "profile", 1 }, "Profile", slotNames, 0));
    // EQ
    l.add (std::make_unique<F> (juce::ParameterID { "midEq", 1 }, "Mid EQ", percent, 100.0f, pct));
    l.add (std::make_unique<F> (juce::ParameterID { "sideEq", 1 }, "Side EQ", percent, 100.0f, pct));
    {
        juce::NormalisableRange<float> oct (1.0f / 12.0f, 2.0f, 0.001f);
        oct.setSkewForCentre (0.5f);
        l.add (std::make_unique<F> (juce::ParameterID { "smoothing", 1 }, "EQ Smoothing", oct, 0.375f, // Matchering's own
                                    juce::AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int) { return juce::String (v, 2) + " oct"; })));
    }
    l.add (std::make_unique<F> (juce::ParameterID { "maxCorr", 1 }, "Max EQ", juce::NormalisableRange<float> (3.0f, 24.0f, 0.1f), 12.0f, db));
    l.add (std::make_unique<Ch> (juce::ParameterID { "eqMode", 1 }, "EQ Mode", juce::StringArray { "Linear", "Natural" }, 0,
                                 juce::AudioParameterChoiceAttributes().withAutomatable (false))); // changes the latency: never mid-song
    // loudness: clipper -> gain -> limiter, each automatic or manual
    l.add (std::make_unique<B> (juce::ParameterID { "clipAuto", 1 }, "Clip Auto", true));
    l.add (std::make_unique<F> (juce::ParameterID { "clip", 1 }, "Clip", juce::NormalisableRange<float> (0.0f, clipRangeDb, 0.1f), 0.0f, db));
    l.add (std::make_unique<B> (juce::ParameterID { "gainAuto", 1 }, "Gain Auto", true));
    l.add (std::make_unique<F> (juce::ParameterID { "gain", 1 }, "Gain", juce::NormalisableRange<float> (-12.0f, 36.0f, 0.1f), 0.0f, db));
    l.add (std::make_unique<B> (juce::ParameterID { "ceilingAuto", 1 }, "Ceiling Auto", true));
    l.add (std::make_unique<B> (juce::ParameterID { "limiter", 1 }, "Limiter", true));
    // monitoring switch: hear the EQ match only, at the original track's loudness (not automatable)
    l.add (std::make_unique<B> (juce::ParameterID { "levelMatch", 1 }, "Level Match", false,
                                juce::AudioParameterBoolAttributes().withAutomatable (false)));
    l.add (std::make_unique<B> (juce::ParameterID { "truePeak", 1 }, "True Peak", true));
    l.add (std::make_unique<F> (juce::ParameterID { "ceiling", 1 }, "Ceiling", juce::NormalisableRange<float> (-6.0f, 0.0f, 0.1f), -1.0f, db));
    return l;
}

bool MacAndCheeseProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::stereo() && out != juce::AudioChannelSet::mono())
        return false;
    return layouts.getMainInputChannelSet() == out;
}

void MacAndCheeseProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    hostRate = sampleRate;
    maxBlock = juce::jmax (1, samplesPerBlock);
    firSize = mm::firSizeForRate (sampleRate);

    midBuf.setSize (1, maxBlock);
    sideBuf.setSize (1, maxBlock);

    limiter.prepare (sampleRate, 2);
    clipper.prepare (sampleRate);
    prep.prepare (sampleRate, maxBlock);
    tame.prepare (sampleRate);
    deltaBuf.setSize (4, maxBlock);
    applyPrepStats();
    clipThresholdDb.reset (sampleRate, 0.05);
    clipThresholdDb.setCurrentAndTargetValue (clipOffDb);
    clipGainCache = -1.0f;
    loudGain.reset (sampleRate, 0.05);
    finalGain.reset (sampleRate, 0.05);
    loudGain.setCurrentAndTargetValue (1.0f);
    finalGain.setCurrentAndTargetValue (1.0f);

    {
        const juce::ScopedLock sl (builderLock);
        midConv.prepare (convBlock, firSize);
        sideConv.prepare (convBlock, firSize);
        enginePrepared = true;
        buildAndOffer (true);
    }
    updateLatency();
}

void MacAndCheeseProcessor::updateLatency()
{
    const bool natural = pEqMode->load() > 0.5f;
    setLatencySamples (tame.getLatencySamples() /* always: Tame never changes the latency */ + (natural ? 0 : firSize / 2) + convBlock
                       + clipper.getLatencySamples() + limiter.getLatencySamples());
}

void MacAndCheeseProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int numCh = juce::jmin (buffer.getNumChannels(), 2);
    const int total = buffer.getNumSamples();
    if (numCh == 0 || total == 0)
        return;

    // ---- Learn: record the incoming (unprocessed) track
    if (capturing.load (std::memory_order_acquire))
    {
        const int pos = capturePos.load();
        const int n = juce::jmin (total, capture.getNumSamples() - pos);
        if (n > 0)
        {
            capture.copyFrom (0, pos, buffer, 0, 0, n);
            capture.copyFrom (1, pos, buffer, numCh > 1 ? 1 : 0, 0, n);
            capturePos.store (pos + n);
        }
        if (pos + n >= capture.getNumSamples())
            capturing.store (false); // buffer full: the timer finishes learning
    }

    // ---- gain staging
    const bool matched = activeMatched.load();
    const float match = matched ? pMatch->load() * 0.01f : 0.0f;
    const bool limOn = pLimiter->load() > 0.5f;
    const bool gainAuto = pGainAuto->load() > 0.5f, clipAuto = pClipAuto->load() > 0.5f;
    const float ceilingDb = pCeilingAuto->load() > 0.5f ? -1.0f : pCeiling->load(); // auto: -1 dBTP
    limiter.setCeiling (juce::Decibels::decibelsToGain (ceilingDb));
    limiter.setTruePeak (pTruePeak->load() > 0.5f);

    const float eqAmt = match * pMidEq->load() * 0.01f;
    const float estPeakDb = activeTrackPeakDb.load() + (activeEqPeakDb.load() - activeTrackPeakDb.load()) * eqAmt; // EQ'd track, unity gain

    // Gain: auto = the reference's loudness; manual = as set.  Clip: dB shaved off the loudest peaks before
    // the limiter; auto = everything above the last 1 dB of limiting (max 6 dB).
    float preDb = gainAuto ? activeGainDb.load() * match : pGain->load();
    float postDb = activeRefDb.load() * match;
    float clipDb = ! matched ? 0.0f : clipAuto ? juce::jlimit (0.0f, clipRangeDb, estPeakDb + preDb - ceilingDb - 1.0f) : pClip->load() * match;
    float floorDb = ceilingDb; // the clipper never clips below this
    if (! limOn)
    {
        // no limiter: auto gain keeps the output under the ceiling (clipper 1 dB under it) and reports what's missing
        suggestionDb.store (0.0f);
        postDb = 0.0f;
        floorDb = ceilingDb - 1.0f;
        if (gainAuto && matched)
        {
            const float targetDb = preDb + activeRefDb.load() * match;
            const float peakDb = exactPeakValid.load() ? exactPeakDb.load() : estPeakDb + 2.0f; // estimate + margin until measured
            if (clipAuto)
                clipDb = juce::jlimit (0.0f, clipRangeDb, targetDb - (floorDb - peakDb));
            const float topDb = clipDb > 0.01f ? floorDb : ceilingDb;
            preDb = juce::jmin (targetDb, topDb - peakDb + clipDb);
            suggestionDb.store (juce::jmax (0.0f, targetDb - preDb));
        }
    }
    else
        suggestionDb.store (0.0f);
    float clipPointDb = clipDb > 0.01f ? juce::jmax (floorDb, estPeakDb + preDb - clipDb) : clipOffDb;
    effClipDb.store (clipDb);
    effCeilingDb.store (ceilingDb);
    const bool levelMatch = pLevelMatch->load() > 0.5f;
    if (levelMatch)
    {
        // EQ match only, kept at the track's own loudness: undo the level change the EQ causes (measured at Learn)
        preDb = ! matched ? 0.0f : exactEqLevelValid.load() ? -exactEqLevelDb.load() : -activeEqLevelDb.load() * eqAmt;
        postDb = 0.0f;
        clipPointDb = clipOffDb;
        suggestionDb.store (0.0f);
    }
    // Clipper -> clean gain -> limiter: clipping at T then adding G is identical to adding G then clipping at T+G,
    // which is how it's computed here; preDb is the clean gain the user sees between the two stages.
    gainIntoLimiterDb.store (levelMatch ? 0.0f : preDb);
    loudGain.setTargetValue (juce::Decibels::decibelsToGain (preDb));
    finalGain.setTargetValue (juce::Decibels::decibelsToGain (postDb));
    clipThresholdDb.setTargetValue (clipPointDb);

    const auto prepSet = prepSettings();
    const auto tameSet = tameSettings();
    const bool deltaT = pDeltaTame->load() > 0.5f, deltaU = pDeltaUnclump->load() > 0.5f;
    float peakL = 0.0f, peakR = 0.0f;
    for (int off = 0; off < total; off += maxBlock)
    {
        const int n = juce::jmin (maxBlock, total - off);
        float* l = buffer.getWritePointer (0, off);
        float* r = numCh > 1 ? buffer.getWritePointer (1, off) : nullptr;
        float* m = midBuf.getWritePointer (0);
        float* s = sideBuf.getWritePointer (0);

        for (int i = 0; i < n; ++i) // dsp.lr_to_ms
        {
            const float li = l[i], ri = r != nullptr ? r[i] : li;
            m[i] = (li + ri) * 0.5f;
            s[i] = m[i] - ri;
        }

        // 1 FIX THE MIX: Mono bass -> Tame -> Unclump (dt/du: what Tame / Unclump remove, for Δ listening)
        float* dt[2] = { deltaBuf.getWritePointer (0), deltaBuf.getWritePointer (1) };
        float* du[2] = { deltaBuf.getWritePointer (2), deltaBuf.getWritePointer (3) };
        prep.monoBass (s, n, prepSet.monoHz);
        tame.process (m, s, n, tameSet, deltaT ? dt[0] : nullptr, deltaT ? dt[1] : nullptr);
        prep.process (m, s, n, prepSet, deltaU ? du[0] : nullptr, deltaU ? du[1] : nullptr);
        midConv.process (m, n);
        sideConv.process (s, n);

        for (int i = 0; i < n; ++i) // dsp.ms_to_lr + loudness + clipper
        {
            const float g = loudGain.getNextValue();
            if (clipThresholdDb.isSmoothing() || clipGainCache < 0.0f)
            {
                clipGainCache = juce::Decibels::decibelsToGain (clipThresholdDb.getNextValue());
                clipInvCache = 1.0f / clipGainCache;
            }
            const float xl = (m[i] + s[i]) * g * clipInvCache;
            clipOver = juce::jmax (clipOver, std::abs (xl));
            l[i] = clipper.process (0, xl) * clipGainCache;
            if (r != nullptr)
            {
                const float xr = (m[i] - s[i]) * g * clipInvCache;
                clipOver = juce::jmax (clipOver, std::abs (xr));
                r[i] = clipper.process (1, xr) * clipGainCache;
            }
        }

        float* chans[2] = { l, r };
        limiter.process (chans, r != nullptr ? 2 : 1, n, limOn && ! levelMatch);
        const bool delta = deltaT || deltaU;
        for (int i = 0; i < n; ++i)
        {
            const float fg = finalGain.getNextValue();
            l[i] *= fg;
            if (r != nullptr)
                r[i] *= fg;
            if (delta) // Δ: only what Tame and/or Unclump remove (the rest of the chain keeps running, unheard)
            {
                const float dm = (deltaT ? dt[0][i] : 0.0f) + (deltaU ? du[0][i] : 0.0f);
                const float ds = (deltaT ? dt[1][i] : 0.0f) + (deltaU ? du[1][i] : 0.0f);
                l[i] = dm + ds;
                if (r != nullptr)
                    r[i] = dm - ds;
            }
            peakL = juce::jmax (peakL, std::abs (l[i]));
            if (r != nullptr)
                peakR = juce::jmax (peakR, std::abs (r[i]));
        }
    }

    meterL.store (juce::jmax (peakL, meterL.load() * 0.92f));
    meterR.store (juce::jmax (numCh > 1 ? peakR : peakL, meterR.load() * 0.92f));
    const auto tameCut = tame.popReduction();
    for (int p = 0; p < mm::Tame::displayPoints; ++p)
        tameReduction[(size_t) p].store (juce::jmax (tameCut[(size_t) p], tameReduction[(size_t) p].load() * 0.9f));
    const auto red = prep.popReduction();
    const auto up = prep.popBoost();
    for (int b = 0; b < mm::prepBands; ++b)
    {
        bandReduction[(size_t) b].store (juce::jmax (red[(size_t) b], bandReduction[(size_t) b].load() * 0.92f));
        bandBoost[(size_t) b].store (juce::jmax (up[(size_t) b], bandBoost[(size_t) b].load() * 0.92f));
    }
    const float shaved = clipOver > clipSoftStart ? juce::Decibels::gainToDecibels (clipOver / clipSoftStart) : 0.0f;
    clipOver = 0.0f;
    clipDbNow.store (juce::jmax (shaved, clipDbNow.load() * 0.92f));
    maxClipDb.store (juce::jmax (maxClipDb.load(), shaved));
    const float g = limiter.popMinGain();
    meterGr.store (juce::jmin (meterGr.load(), g));
    maxGrDb.store (juce::jmax (maxGrDb.load(), -juce::Decibels::gainToDecibels (g, -60.0f)));
}

// ------------------------------------------------------------------ references / learn

mm::Config MacAndCheeseProcessor::configFor (double frac) const
{
    auto c = config;
    c.lowessFrac = frac;
    c.maxBoostDb = pMaxCorr->load();
    return c;
}

double MacAndCheeseProcessor::currentFrac() const
{
    return mm::lowessFracForOctaves (pSmoothing->load(), config);
}

void MacAndCheeseProcessor::loadReference (int slot, const juce::File& file)
{
    if (slot < 0 || slot >= numSlots || ! file.existsAsFile() || slotBusy[(size_t) slot])
        return;
    slotBusy[(size_t) slot] = true;
    setMessage ({}, false);

    pool.addJob ([this, slot, file]
    {
        try
        {
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
            if (reader == nullptr)
                throw std::runtime_error ("this file format can't be read.");

            const auto len = (int) std::min<juce::int64> (reader->lengthInSamples,
                                                            (juce::int64) (maxReferenceSeconds * reader->sampleRate));
            juce::AudioBuffer<float> raw ((int) juce::jmax (1u, reader->numChannels), len);
            reader->read (&raw, 0, len, 0, true, true);

            const auto st = mm::toStereoAtRate (raw, reader->sampleRate, config.sampleRate);
            auto ref = std::make_shared<mm::ReferenceProfile> (mm::analyzeReference (st, config));
            std::vector<float> mid ((size_t) st.getNumSamples()), side (mid.size());
            for (int i = 0; i < st.getNumSamples(); ++i)
            {
                mid[(size_t) i] = 0.5f * (st.getSample (0, i) + st.getSample (1, i));
                side[(size_t) i] = 0.5f * (st.getSample (0, i) - st.getSample (1, i));
            }
            const auto bands = mm::Prep::analyse (mid, side, config.sampleRate);
            {
                const juce::ScopedLock sl (dataLock);
                auto& s = slots[(size_t) slot];
                s.ref = ref;
                s.result = nullptr;
                s.name = file.getFileNameWithoutExtension();
                s.bands = bands;
            }
            resultsChanged = true;
            matchSlots ({ slot });
        }
        catch (const std::exception& e)
        {
            setMessage ("Reference " + slotNames[slot] + ": " + e.what(), true);
        }
        slotBusy[(size_t) slot] = false;
    });

    selectSlot (slot);
}

void MacAndCheeseProcessor::selectSlot (int slot)
{
    if (auto* p = apvts.getParameter ("profile"))
        p->setValueNotifyingHost (p->convertTo0to1 ((float) slot));
}

int MacAndCheeseProcessor::getActiveSlot() const
{
    return juce::jlimit (0, numSlots - 1, (int) std::lround (pProfile->load()));
}

void MacAndCheeseProcessor::startLearning()
{
    if (capturing.load() || learnState != LearnState::idle)
        return;
    if (capture.getNumSamples() != maxCaptureSamples)
        capture.setSize (2, maxCaptureSamples); // audio thread only writes while capturing
    captureRate = hostRate;
    capturePos = 0;
    learnState = LearnState::listening;
    learnDeviationDb = -1.0f;
    learnEnough = false;
    if (! learnCheckPending.load())
    {
        learnSlices.clear();
        learnShape.clear();
        learnStableChecks = 0;
    }
    setMessage ({}, false);
    capturing.store (true, std::memory_order_release);
}

void MacAndCheeseProcessor::stopLearning()
{
    if (learnState != LearnState::listening)
        return;
    capturing.store (false, std::memory_order_release);

    const int n = capturePos.load();
    if ((double) n / captureRate < minCaptureSeconds)
    {
        learnState = LearnState::idle;
        setMessage ("Too short - play at least " + juce::String ((int) minCaptureSeconds) + " seconds of your track", true);
        return;
    }

    juce::AudioBuffer<float> copy (2, n);
    copy.copyFrom (0, 0, capture, 0, 0, n);
    copy.copyFrom (1, 0, capture, 1, 0, n);
    learnState = LearnState::analysing;

    pool.addJob ([this, buf = std::move (copy), rate = captureRate]
    {
        try
        {
            auto t = std::make_shared<mm::TargetProfile> (
                mm::analyzeTarget (mm::toStereoAtRate (buf, rate, config.sampleRate), config));
            const auto tb = mm::Prep::analyse (t->mid, t->side, config.sampleRate);
            {
                const juce::ScopedLock sl (dataLock);
                track = t;
                trackBands = tb;
            }
            matchSlots ({ 0, 1, 2 });
        }
        catch (const std::exception& e)
        {
            setMessage (juce::String ("Learn: ") + e.what(), true);
        }
        learnState = LearnState::idle;
    });
}

// Learn quality, on fixed 15 s slices of the capture (boundaries never move as it grows):
// "enough" once the loudest slice hasn't been beaten (by > 1 dB) for 30 s, or the averaged spectrum of
// the loudest slices changes < 1 dB on average (60 Hz - 12 kHz) for two slices in a row.
void MacAndCheeseProcessor::checkLearnQuality()
{
    const int sliceLen = (int) (15.0 * captureRate);
    const int done = capturePos.load() / sliceLen;
    if (done <= (int) learnSlices.size() || learnCheckPending.load())
        return;
    learnCheckPending = true;
    pool.addJob ([this, done, sliceLen, rate = captureRate]
    {
        constexpr int order = 12, n = 1 << order;
        juce::dsp::FFT fft (order);
        std::vector<float> buf (2 * n), win (n);
        for (int i = 0; i < n; ++i) win[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * i / n);
        std::vector<double> edges;
        for (int k = -12; k <= 11; ++k) edges.push_back (1000.0 * std::pow (2.0, k / 3.0)); // ~63 Hz - 12.7 kHz, 1/3 oct

        for (int sl = (int) learnSlices.size(); sl < done; ++sl) // the audio thread only writes beyond capturePos
        {
            Slice s;
            s.bands.assign (edges.size(), 0.0);
            const float* l = capture.getReadPointer (0, sl * sliceLen);
            const float* r = capture.getReadPointer (1, sl * sliceLen);
            double acc = 0;
            for (int i = 0; i < sliceLen; ++i) { const double m = 0.5 * (l[i] + r[i]); acc += m * m; }
            s.rmsDb = 10.0 * std::log10 (acc / sliceLen + 1e-20);
            for (int f = 0; f + n <= sliceLen; f += n)
            {
                for (int i = 0; i < n; ++i) buf[(size_t) i] = 0.5f * (l[f + i] + r[f + i]) * win[(size_t) i];
                std::fill (buf.begin() + n, buf.end(), 0.0f);
                fft.performFrequencyOnlyForwardTransform (buf.data());
                for (size_t b = 0; b < edges.size(); ++b)
                    for (int k = (int) (edges[b] / std::cbrt (2.0) * n / rate); k < (int) (edges[b] * n / rate) + 1; ++k)
                        s.bands[b] += buf[(size_t) k] * buf[(size_t) k];
            }
            learnSlices.push_back (std::move (s));
        }

        // loudest slices (within 3 dB of the loudest), averaged spectrum shape in dB
        double top = -1e9;
        int loudest = 0;
        for (int i = 0; i < (int) learnSlices.size(); ++i)
            if (learnSlices[(size_t) i].rmsDb > top + (i > 0 ? 1.0 : 0.0)) { top = learnSlices[(size_t) i].rmsDb; loudest = i; }
        std::vector<double> shape (edges.size(), 0.0);
        for (const auto& s : learnSlices)
            if (s.rmsDb > top - 3.0)
                for (size_t b = 0; b < shape.size(); ++b) shape[b] += s.bands[b];
        double mean = 0;
        for (auto& v : shape) { v = 10.0 * std::log10 (v + 1e-20); mean += v / (double) shape.size(); }
        float dev = -1.0f;
        if (learnShape.size() == shape.size())
        {
            double d = 0;
            for (size_t b = 0; b < shape.size(); ++b) d += std::abs ((shape[b] - mean) - learnShape[b]) / (double) shape.size();
            dev = (float) d;
        }
        for (auto& v : shape) v -= mean;
        learnShape = shape;
        learnStableChecks = dev >= 0.0f && dev < 1.0f ? learnStableChecks + 1 : 0;
        const bool loudestHeard = (int) learnSlices.size() - 1 - loudest >= 2; // loudest not beaten for 30 s
        if (learnState == LearnState::listening)
        {
            learnDeviationDb = dev;
            learnEnough = learnSlices.size() >= 2 && (learnStableChecks >= 2 || loudestHeard);
        }
        learnCheckPending = false;
    });
}

void MacAndCheeseProcessor::matchSlots (std::vector<int> which)
{
    std::shared_ptr<mm::TargetProfile> t;
    mm::BandStats tb;
    const double frac = currentFrac();
    {
        const juce::ScopedLock sl (dataLock);
        t = track;
        tb = trackBands;
    }
    if (t == nullptr)
        return;
    const auto set = prepSettings();

    for (int i : which)
    {
        std::shared_ptr<mm::ReferenceProfile> ref;
        mm::BandStats rb;
        {
            const juce::ScopedLock sl (dataLock);
            ref = slots[(size_t) i].ref;
            rb = slots[(size_t) i].bands; // one reference drives both the fix and the match
        }
        if (ref == nullptr)
            continue;
        try
        {
            // the master is matched on the *prepped* track: run PREP offline on the learned audio first
            auto tgt = t;
            if (set.active() && tb.valid)
            {
                mm::Prep p;
                p.prepare (config.sampleRate, 512);
                p.setStats (tb, rb);
                auto m = t->mid, s = t->side;
                p.monoBass (s.data(), (int) s.size(), set.monoHz);
                p.process (m.data(), s.data(), (int) m.size(), set);
                juce::AudioBuffer<float> lr (2, (int) m.size());
                for (size_t k = 0; k < m.size(); ++k)
                {
                    lr.setSample (0, (int) k, m[k] + s[k]);
                    lr.setSample (1, (int) k, m[k] - s[k]);
                }
                tgt = std::make_shared<mm::TargetProfile> (mm::analyzeTarget (lr, config));
            }
            auto res = std::make_shared<mm::MatchResult> (mm::match (*tgt, *ref, configFor (frac)));
            const juce::ScopedLock sl (dataLock);
            if (slots[(size_t) i].ref == ref)
                slots[(size_t) i].result = res;
        }
        catch (const std::exception& e)
        {
            setMessage ("Reference " + slotNames[i] + ": " + e.what(), true);
        }
    }
    resultsChanged = true;
}

mm::PrepSettings MacAndCheeseProcessor::prepSettings() const
{
    mm::PrepSettings s;
    s.ratio = pUnclump->load();
    s.monoHz = pMonoBase->load();
    s.rangeDb = pUnclumpRange->load();
    for (int b = 0; b < mm::prepBands; ++b)
        s.bands[(size_t) b] = pBand[(size_t) b]->load() / 50.0f; // 50 % = 1x (normal), 100 % = 2x
    return s;
}

mm::TameSettings MacAndCheeseProcessor::tameSettings() const
{
    mm::TameSettings s;
    s.depthDb = pTame->load();
    for (int b = 0; b < mm::prepBands; ++b)
        s.bands[(size_t) b] = pTameBand[(size_t) b]->load() / 50.0f; // 50 % = normal, 100 % = 2x
    return s;
}

void MacAndCheeseProcessor::applyPrepStats()
{
    const juce::ScopedLock sl (dataLock);
    prep.setStats (trackBands, slots[(size_t) getActiveSlot()].bands); // tables only; a torn read lasts one control tick
}

void MacAndCheeseProcessor::resmooth (double frac)
{
    for (int i = 0; i < numSlots; ++i)
    {
        std::shared_ptr<mm::MatchResult> old;
        {
            const juce::ScopedLock sl (dataLock);
            old = slots[(size_t) i].result;
        }
        if (old == nullptr)
            continue;
        auto res = std::make_shared<mm::MatchResult> (*old);
        const auto cfg = configFor (frac);
        res->midCurve = mm::smoothMatchingCurve (res->midMatching, cfg);
        res->sideCurve = mm::smoothMatchingCurve (res->sideMatching, cfg);
        const juce::ScopedLock sl (dataLock);
        if (slots[(size_t) i].result == old)
            slots[(size_t) i].result = res;
    }
    resultsChanged = true;
}

bool MacAndCheeseProcessor::hasLearnedTrack() const
{
    const juce::ScopedLock sl (dataLock);
    return track != nullptr;
}

double MacAndCheeseProcessor::getCaptureSeconds() const noexcept { return capturePos.load() / juce::jmax (1.0, captureRate); }
double MacAndCheeseProcessor::getMaxCaptureSeconds() const noexcept { return maxCaptureSamples / juce::jmax (1.0, hostRate); }

void MacAndCheeseProcessor::setMessage (const juce::String& m, bool isError)
{
    const juce::ScopedLock sl (dataLock);
    message = m;
    messageIsError = isError;
}

MacAndCheeseProcessor::Snapshot MacAndCheeseProcessor::getSnapshot() const
{
    const int active = getActiveSlot();
    const juce::ScopedLock sl (dataLock);
    Snapshot s;
    bool anyRef = false;
    for (int i = 0; i < numSlots; ++i)
    {
        const auto& slot = slots[(size_t) i];
        auto& info = s.slots[(size_t) i];
        info.loaded = slot.ref != nullptr;
        info.busy = slotBusy[(size_t) i];
        info.matched = slot.result != nullptr;
        info.name = slot.name;
        anyRef |= info.loaded || info.busy;
    }
    if (const auto& r = slots[(size_t) active].result)
    {
        s.midCurve = r->midCurve;
        s.sideCurve = r->sideCurve;
        s.curveRate = r->curveSampleRate;
        s.curveFft = r->curveFftSize;
        s.gainDb = juce::Decibels::gainToDecibels (r->totalGain(), -100.0);
        s.refLevelDb = juce::Decibels::gainToDecibels (r->finalAmplitudeCoef, -100.0);
    }

    s.messageIsError = messageIsError && message.isNotEmpty();
    if (s.messageIsError)
        s.message = message;
    else if (learnState == LearnState::listening)
    {
        const float dev = learnDeviationDb.load();
        if (learnEnough.load())
            s.message = "Enough - the sound of your track is stable, you can press Stop";
        else if (dev < 0.0f)
            s.message = "Listening - play the loudest part of your track";
        else if (dev < 1.0f)
            s.message = "Almost there - keep playing (at least 30 s, loudest part included)";
        else
            s.message = "Keep playing - the sound is still changing (" + juce::String (dev, 1) + " dB). Include the loudest part";
    }
    else if (learnState == LearnState::analysing)
        s.message = "Matching your track to the references...";
    else if (! anyRef && track == nullptr)
        s.message = "Drop up to 3 great-sounding songs into A, B, C - then press Learn and play your track";
    else if (track == nullptr && restoredFromProject && s.slots[(size_t) active].matched)
        s.message = "Restored from the project - learn again before loading a new reference";
    else if (track == nullptr)
        s.message = "Press Learn and play your track";
    else if (! s.slots[(size_t) active].loaded)
        s.message = "Drop a song into reference " + slotNames[active];
    else if (s.slots[(size_t) active].matched && pUnclump->load() > 0.0f && ! (trackBands.valid && slots[(size_t) active].bands.valid))
    {
        s.message = "Unclump has no data for this reference: reload it and Learn again (it was loaded or learned before v2.2)";
        s.messageIsError = true;
    }
    else if (s.slots[(size_t) active].matched)
        s.message = "Reference " + slotNames[active] + " matched - switch A / B / C to compare";
    return s;
}

// ------------------------------------------------------------------ message-thread housekeeping

void MacAndCheeseProcessor::timerCallback()
{
    if (learnState == LearnState::listening && ! capturing.load())
        stopLearning(); // capture buffer filled up
    if (learnState == LearnState::listening)
        checkLearnQuality();

    const int active = getActiveSlot();
    if (resultsChanged.exchange (false) || active != shownSlot)
        applyActiveSlot();

    const auto ps = prepSettings();
    juce::String key = juce::String (ps.ratio, 2) + ":" + juce::String ((int) ps.monoHz) + ":" + juce::String (active) + ":" + juce::String (ps.rangeDb, 1);
    for (auto b : ps.bands) key << ":" << juce::String (b, 2);
    // Max EQ and EQ smoothing change the EQ, so the loudness match must follow them too
    key << ":" << juce::String (pMaxCorr->load(), 1) << ":" << juce::String (pSmoothing->load(), 3);
    const double now = juce::Time::getMillisecondCounterHiRes();
    if (key != lastPrepKey)
    {
        lastPrepKey = key;
        prepChangedAt = now;
        applyPrepStats();
    }
    else if (prepChangedAt > 0.0 && now - prepChangedAt > 500.0)
    {
        prepChangedAt = 0.0; // settled: re-match (after reopening a project there is no track: re-smooth the curves only)
        pool.addJob ([this] { if (hasLearnedTrack()) matchSlots ({ 0, 1, 2 }); else resmooth (currentFrac()); });
    }

    const int mode = pEqMode->load() > 0.5f ? 1 : 0;
    if (mode != latencyMode)
    {
        latencyMode = mode;
        updateLatency();
    }

    if (pLimiter->load() < 0.5f || pLevelMatch->load() > 0.5f)
        updateHeadroom();
}

void MacAndCheeseProcessor::updateHeadroom()
{
    std::shared_ptr<mm::MatchResult> src;
    std::shared_ptr<mm::TargetProfile> t;
    {
        const juce::ScopedLock sl (dataLock);
        t = track;
        src = firSource;
    }
    if (src == nullptr || t == nullptr)
        return;

    const float match = pMatch->load() * 0.01f;
    const float midAmt = match * pMidEq->load() * 0.01f, sideAmt = match * pSideEq->load() * 0.01f;
    const float maxCorr = pMaxCorr->load();
    const bool natural = pEqMode->load() > 0.5f;
    const auto key = juce::String::toHexString ((juce::pointer_sized_int) src.get()) + ":" + juce::String (midAmt, 3) + ":"
                     + juce::String (sideAmt, 3) + ":" + juce::String (maxCorr, 1) + ":" + juce::String ((int) natural);
    if (key == lastPeakKey || peakJobPending.load())
        return;
    lastPeakKey = key;
    exactPeakValid = false;
    exactEqLevelValid = false;
    peakJobPending = true;

    pool.addJob ([this, src, t, midAmt, sideAmt, maxCorr, natural, key]
    {
        // same EQ as the live chain, designed at the analysis rate, run over the learned track
        const auto& c = config;
        auto midFir = mm::designFir (src->midCurve, src->curveSampleRate, src->curveFftSize, c.sampleRate, c.fftSize, midAmt, maxCorr, natural);
        auto sideFir = mm::designFir (src->sideCurve, src->curveSampleRate, src->curveFftSize, c.sampleRate, c.fftSize, sideAmt, maxCorr, natural);
        auto m = mm::convolveSame (t->mid, midFir);
        auto sd = mm::convolveSame (t->side, sideFir);
        if (natural) // minimum-phase FIR has no centre delay: undo convolveSame's centring
        {
            const int shift = (c.fftSize - 1) / 2;
            auto fullM = std::vector<float> (m.size(), 0.0f), fullS = fullM;
            for (size_t i = (size_t) shift; i < m.size(); ++i) { fullM[i] = m[i - (size_t) shift]; fullS[i] = sd[i - (size_t) shift]; }
            m.swap (fullM);
            sd.swap (fullS);
        }
        std::vector<float> l (m.size()), r (m.size());
        for (size_t i = 0; i < m.size(); ++i) { l[i] = m[i] + sd[i]; r[i] = m[i] - sd[i]; }
        const float pk = std::max (mm::TruePeakDetector::measure (l.data(), (int) l.size()),
                                   mm::TruePeakDetector::measure (r.data(), (int) r.size()));
        const float levelDb = (float) juce::Decibels::gainToDecibels (
            mm::loudestPiecesRms (m, t->pieceSize, t->divisions) / juce::jmax (1e-9, t->matchRms), -100.0);
        if (key == lastPeakKey)
        {
            exactEqLevelDb = levelDb;
            exactEqLevelValid = true;
            exactPeakDb = juce::Decibels::gainToDecibels (pk, -120.0f) + 0.8f; // margin: measured at 44.1 kHz, plays at the host rate
            exactPeakValid = true;
        }
        peakJobPending = false;
    });
}

void MacAndCheeseProcessor::applyActiveSlot()
{
    const int active = getActiveSlot();
    if (active != shownSlot)
    {
        maxGrDb = 0.0f;
        maxClipDb = 0.0f;
    }
    shownSlot = active;
    std::shared_ptr<mm::MatchResult> src;
    {
        const juce::ScopedLock sl (dataLock);
        firSource = slots[(size_t) active].result;
        src = firSource;
    }
    if (src != nullptr)
    {
        activeGainDb = (float) juce::Decibels::gainToDecibels (src->totalGain(), -100.0);
        activeEqLevelDb = (float) src->eqLevelDb;
        activeRefDb = (float) juce::Decibels::gainToDecibels (src->finalAmplitudeCoef, -100.0);
        activeTrackPeakDb = (float) src->trackPeakDb;
        activeEqPeakDb = (float) src->eqPeakDb;
    }
    activeMatched = src != nullptr;
    applyPrepStats();
    forceRebuild = true;
}

void MacAndCheeseProcessor::builderTick()
{
    const juce::ScopedLock sl (builderLock);
    midConv.collectGarbage();
    sideConv.collectGarbage();
    if (enginePrepared)
        buildAndOffer (false);
}

void MacAndCheeseProcessor::buildAndOffer (bool immediate)
{
    std::shared_ptr<mm::MatchResult> src;
    {
        const juce::ScopedLock sl (dataLock);
        src = firSource;
    }
    const float match = pMatch->load() * 0.01f;
    const float midAmt = src != nullptr ? match * pMidEq->load() * 0.01f : 0.0f;
    const float sideAmt = src != nullptr ? match * pSideEq->load() * 0.01f : 0.0f;
    const float maxCorr = pMaxCorr->load();
    const int mode = pEqMode->load() > 0.5f ? 1 : 0;

    const bool force = immediate || forceRebuild.exchange (false) || src != builtSource;
    const bool common = force || mode != builtMode || std::abs (maxCorr - builtMaxCorr) > 0.05f;

    auto design = [&] (const std::vector<float>* curve, float amt)
    {
        static const std::vector<float> flat { 1.0f, 1.0f };
        const auto& c = curve != nullptr ? *curve : flat;
        const double cr = src != nullptr ? src->curveSampleRate : config.sampleRate;
        const int cf = src != nullptr ? src->curveFftSize : config.fftSize;
        return mm::designFir (c, cr, cf, hostRate, firSize, curve != nullptr ? amt : 0.0f, maxCorr, mode == 1);
    };
    auto install = [immediate] (mm::PartitionedConvolver& conv, const std::vector<float>& fir)
    {
        auto k = conv.makeKernel (fir);
        if (immediate) conv.setImmediately (std::move (k));
        else conv.offer (std::move (k));
    };

    if (common || std::abs (midAmt - builtMid) > 0.002f)
    {
        install (midConv, design (src != nullptr ? &src->midCurve : nullptr, midAmt));
        builtMid = midAmt;
    }
    if (common || std::abs (sideAmt - builtSide) > 0.002f)
    {
        install (sideConv, design (src != nullptr ? &src->sideCurve : nullptr, sideAmt));
        builtSide = sideAmt;
    }
    builtMaxCorr = maxCorr;
    builtMode = mode;
    builtSource = src;
}

// ------------------------------------------------------------------ state: parameters, references, matches

namespace
{
    // arrays are stored as float32 blobs (plenty of precision for spectra and curves)
    template <typename T>
    juce::MemoryBlock toBlob (const std::vector<T>& v)
    {
        std::vector<float> f (v.begin(), v.end());
        return juce::MemoryBlock (f.data(), f.size() * sizeof (float));
    }
    template <typename T>
    std::vector<T> fromBlob (const juce::var& v)
    {
        std::vector<T> out;
        if (auto* mb = v.getBinaryData())
        {
            const auto* f = static_cast<const float*> (mb->getData());
            out.assign (f, f + mb->getSize() / sizeof (float));
        }
        return out;
    }
    juce::MemoryBlock bandsBlob (const mm::BandStats& b)
    {
        return b.valid ? juce::MemoryBlock (&b.q, sizeof (b.q)) : juce::MemoryBlock();
    }
    mm::BandStats bandsFrom (const juce::var& v)
    {
        mm::BandStats b;
        if (auto* mb = v.getBinaryData(); mb != nullptr && mb->getSize() == sizeof (b.q))
        {
            std::memcpy (&b.q, mb->getData(), sizeof (b.q));
            b.valid = true;
        }
        return b;
    }
    const juce::Identifier idState ("MatchMasterState"), idSlot ("Slot"), idRef ("Reference"), idResult ("Result");
    constexpr int stateVersion = 1;
}

void MacAndCheeseProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    juce::ValueTree root (idState);
    root.setProperty ("version", stateVersion, nullptr);
    root.appendChild (apvts.copyState(), nullptr);
    {
        const juce::ScopedLock sl (dataLock);
        root.setProperty ("trackBands", bandsBlob (trackBands), nullptr);
        for (int i = 0; i < numSlots; ++i)
        {
            const auto& slot = slots[(size_t) i];
            juce::ValueTree st (idSlot);
            st.setProperty ("index", i, nullptr);
            st.setProperty ("name", slot.name, nullptr);
            st.setProperty ("bands", bandsBlob (slot.bands), nullptr);
            if (const auto& r = slot.ref)
            {
                juce::ValueTree rt (idRef);
                rt.setProperty ("midSpectrum", toBlob (r->midSpectrum), nullptr);
                rt.setProperty ("sideSpectrum", toBlob (r->sideSpectrum), nullptr);
                rt.setProperty ("matchRms", r->matchRms, nullptr);
                rt.setProperty ("finalAmplitudeCoef", r->finalAmplitudeCoef, nullptr);
                rt.setProperty ("peak", r->peak, nullptr);
                st.appendChild (rt, nullptr);
            }
            if (const auto& m = slot.result)
            {
                juce::ValueTree mt (idResult);
                mt.setProperty ("midCurve", toBlob (m->midCurve), nullptr);
                mt.setProperty ("sideCurve", toBlob (m->sideCurve), nullptr);
                mt.setProperty ("midMatching", toBlob (m->midMatching), nullptr);
                mt.setProperty ("sideMatching", toBlob (m->sideMatching), nullptr);
                mt.setProperty ("trackPeakDb", m->trackPeakDb, nullptr);
                mt.setProperty ("eqPeakDb", m->eqPeakDb, nullptr);
                mt.setProperty ("eqLevelDb", m->eqLevelDb, nullptr);
                mt.setProperty ("rmsCoefficient", m->rmsCoefficient, nullptr);
                mt.setProperty ("correctionGain", m->correctionGain, nullptr);
                mt.setProperty ("finalAmplitudeCoef", m->finalAmplitudeCoef, nullptr);
                mt.setProperty ("curveSampleRate", m->curveSampleRate, nullptr);
                mt.setProperty ("curveFftSize", m->curveFftSize, nullptr);
                st.appendChild (mt, nullptr);
            }
            root.appendChild (st, nullptr);
        }
    }
    juce::MemoryOutputStream raw;
    root.writeToStream (raw);
    juce::MemoryOutputStream out (dest, false);
    out.writeInt (0x4d4d5354); // "MMST"
    juce::GZIPCompressorOutputStream gz (out, 6);
    gz.write (raw.getData(), raw.getDataSize());
    gz.flush();
}

void MacAndCheeseProcessor::setStateInformation (const void* data, int size)
{
    // v2.0 projects: parameters only, as XML
    if (auto xml = getXmlFromBinary (data, size))
    {
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
        return;
    }
    if (size < 4)
        return;
    juce::MemoryInputStream in (data, (size_t) size, false);
    if (in.readInt() != 0x4d4d5354)
        return;
    juce::GZIPDecompressorInputStream gz (in);
    juce::MemoryBlock rawBlock;
    gz.readIntoMemoryBlock (rawBlock);
    const auto root = juce::ValueTree::readFromData (rawBlock.getData(), rawBlock.getSize());
    if (! root.hasType (idState))
        return;

    const auto params = root.getChildWithName (apvts.state.getType());
    if (params.isValid())
        apvts.replaceState (params.createCopy());

    std::array<Slot, numSlots> restored;
    for (const auto& st : root)
    {
        if (! st.hasType (idSlot))
            continue;
        const int i = st.getProperty ("index", -1);
        if (i < 0 || i >= numSlots)
            continue;
        auto& slot = restored[(size_t) i];
        slot.name = st.getProperty ("name").toString();
        slot.bands = bandsFrom (st["bands"]);
        const auto rt = st.getChildWithName (idRef);
        if (rt.isValid())
        {
            auto r = std::make_shared<mm::ReferenceProfile>();
            r->midSpectrum = fromBlob<double> (rt["midSpectrum"]);
            r->sideSpectrum = fromBlob<double> (rt["sideSpectrum"]);
            r->matchRms = rt["matchRms"];
            r->finalAmplitudeCoef = rt["finalAmplitudeCoef"];
            r->peak = rt["peak"];
            if (r->isValid())
                slot.ref = r;
        }
        const auto mt = st.getChildWithName (idResult);
        if (mt.isValid() && slot.ref != nullptr)
        {
            auto m = std::make_shared<mm::MatchResult>();
            m->midCurve = fromBlob<float> (mt["midCurve"]);
            m->sideCurve = fromBlob<float> (mt["sideCurve"]);
            m->midMatching = fromBlob<double> (mt["midMatching"]);
            m->sideMatching = fromBlob<double> (mt["sideMatching"]);
            m->trackPeakDb = mt["trackPeakDb"];
            m->eqPeakDb = mt["eqPeakDb"];
            m->eqLevelDb = mt.getProperty ("eqLevelDb", 0.0);
            m->rmsCoefficient = mt["rmsCoefficient"];
            m->correctionGain = mt["correctionGain"];
            m->finalAmplitudeCoef = mt["finalAmplitudeCoef"];
            m->curveSampleRate = mt["curveSampleRate"];
            m->curveFftSize = mt["curveFftSize"];
            if (m->isValid())
                slot.result = m;
        }
    }
    {
        const juce::ScopedLock sl (dataLock);
        slots = restored;
        trackBands = bandsFrom (root["trackBands"]);
        track = nullptr;       // the learned audio itself is not stored in the project
        restoredFromProject = true;
    }
    lastPeakKey = {};
    exactPeakValid = false;
    exactEqLevelValid = false;
    resultsChanged = true;
}

juce::AudioProcessorEditor* MacAndCheeseProcessor::createEditor() { return new MacAndCheeseEditor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new MacAndCheeseProcessor(); }
