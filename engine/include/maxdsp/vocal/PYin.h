#pragma once
// F0 and voicing for a monophonic voice, built on the pYIN idea (Mauch & Dixon, 2014): YIN's cumulative mean
// normalised difference gives several period candidates, each weighted over a whole distribution of thresholds
// instead of one fixed threshold; a hidden Markov model then picks a smooth path.
//
// This implementation (written for Max Studio Pitch):
//  - difference function through an FFT (O(N log N) per frame), double precision
//  - parabolic interpolation of each trough: periods to a fraction of a sample, so pitch to fractions of a cent
//  - voicing: a two-state HMM over the candidate probability and the frame energy
//  - pitch: a sparse Viterbi over the candidates of each voiced run, with a jump cost in cents (no 12-note grid)
#include "maxdsp/vocal/Signal.h"
#include <functional>
#include <vector>

namespace maxdsp::vocal
{
    struct PYinParams
    {
        double fminHz = 55.0, fmaxHz = 1760.0;
        double hopSeconds = 0.005;          // 5 ms
        double windowSeconds = 0.0232;      // the integration window W (1024 samples at 44.1 kHz)
        double betaA = 2.0, betaB = 18.0;   // the prior over thresholds (mean 0.1)
        double absMinWeight = 0.01;         // weight of the global minimum when no trough is under a threshold
        double voicingSwitch = 0.02;        // probability of a voiced <-> unvoiced change between frames
        double silenceDb = -60.0;           // frames quieter than this (dBFS RMS) are unvoiced
        double relativeSilenceDb = -45.0;   // ... or this far under the loudest frame
        double jumpCostPerCent = 0.015;     // Viterbi cost (nats) per cent of pitch change between frames
    };

    struct F0Candidate { double hz = 0.0, cents = 0.0, prob = 0.0; };

    struct F0Frame
    {
        double time = 0.0;          // seconds (centre of the frame)
        double hz = 0.0;            // 0 when unvoiced
        double cents = 0.0;         // absolute cents (see Units.h); 0 when unvoiced
        bool voiced = false;
        double voicedProb = 0.0;    // how sure the frame is voiced (0..1)
        double confidence = 0.0;    // how sure the pitch is right (0..1): voicedProb x the chosen candidate's share
        double rmsDb = -200.0;
    };

    struct F0Track
    {
        double hopSeconds = 0.005;
        double sampleRate = 44100.0;
        std::vector<F0Frame> frames;
    };

    class PYin
    {
    public:
        explicit PYin (PYinParams p = {}) : params (p) {}

        // progress: 0..1, return false to cancel (then the track is empty)
        F0Track analyse (const Signal& signal, const std::function<bool (double)>& progress = {}) const;

        // the raw candidates of one frame starting at `start` (for tests and the research tools)
        std::vector<F0Candidate> candidatesAt (const Signal& signal, long start) const;

        const PYinParams& getParams() const { return params; }

    private:
        PYinParams params;
    };
}
