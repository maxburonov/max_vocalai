#pragma once
// A mono signal in 32-bit float (the editor's working format) with its sample rate.
#include <cstddef>
#include <vector>

namespace maxdsp::vocal
{
    struct Signal
    {
        std::vector<float> samples;
        double sampleRate = 44100.0;

        double durationSeconds() const { return sampleRate > 0 ? (double) samples.size() / sampleRate : 0.0; }
        bool empty() const { return samples.empty(); }
    };
}
