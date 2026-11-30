/*
    Mac and Cheese - FFT helpers shared by the matcher, the EQ engine and Tame.
*/
#pragma once

#include <juce_dsp/juce_dsp.h>
#include <cmath>
#include <vector>

namespace mm
{

// smallest order with (1 << order) >= size
inline int fftOrder (int size)
{
    int order = 0;
    while ((1 << order) < size)
        ++order;
    return order;
}

// JUCE's inverse real transform scaling differs between backends: calibrate once.
inline float fftInverseScale (juce::dsp::FFT& fft)
{
    std::vector<float> d ((size_t) fft.getSize() * 2, 0.0f);
    d[0] = 1.0f;
    fft.performRealOnlyForwardTransform (d.data(), false);
    fft.performRealOnlyInverseTransform (d.data());
    return std::abs (d[0]) > 1e-12f ? 1.0f / d[0] : 1.0f;
}

} // namespace mm
