#pragma once
// A small WAV reader / writer for tests and tools (PCM 16 / 24 / 32-bit and 32-bit float). Max Studio itself reads
// audio with its own engine; this keeps the core free of JUCE.
#include "maxdsp/vocal/Signal.h"
#include <string>

namespace maxdsp::vocal
{
    // channel: which channel of a multichannel file (-1 = the mean of all channels)
    bool readWav (const std::string& path, Signal& out, int channel = -1, std::string* error = nullptr);
    // how many channels the file has (0 = not a WAV file this reader knows)
    int wavChannelCount (const std::string& path);
    bool writeWav (const std::string& path, const Signal& in, int bitsPerSample = 32);   // 32 = float
    // several channels (all the same length and rate) into one interleaved file: 16 / 24 bit PCM or 32 = float
    bool writeWavChannels (const std::string& path, const std::vector<Signal>& channels, int bitsPerSample = 24);
    // samples [s0, s1) of a file writeWavChannels wrote (24-bit, same channels and length) rewritten in place - the editor
    // changes a second of a song without writing the whole file again. false = the file is not such a file (nothing written)
    bool patchWavChannels (const std::string& path, const std::vector<Signal>& channels, size_t s0, size_t s1);
}
