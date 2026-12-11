#pragma once
// Max Match "Dinamika": the hand-ride of a vocal's level, note by note (NOT a compressor).
//   A compressor reacts fast (attack / release) to what crosses a line and changes the sound; this does what a person
//   does with a fader: listens to the notes, finds the ones that sit louder or quieter than their neighbours and moves
//   each one a little - one slow, smooth gain per note, nothing inside the note's own envelope, nothing on the peaks.
//   (user 2026-12-12: "kompressiya emas, qo'lda tuzatib chiqishni o'rnini bosadigan funksiya... ozgina bir-biriga
//   yaqinlashtirib chiqish kerak ko'saklarni")
//   - target level of a note = a mix of the whole song's median note level and the median of the notes around it (the
//     song's own phrasing - a quiet verse, a loud chorus - stays: `keepPhrases`); the note moves `amount` of the way,
//     at most `maxGainDb` either way;
//   - breaths, pauses and consonants between notes are never raised (only lowered with the note before / after them);
//   - the gain track is smoothed (`smoothSeconds`), no step is heard; the output is checked not to clip.
// Plain C++20, no JUCE. Same pitch tracker + note split as the rest of the vocal engine.
#include "maxdsp/vocal/PYin.h"
#include "maxdsp/vocal/Signal.h"
#include <cmath>
#include <functional>
#include <limits>
#include <vector>

namespace maxdsp::vocal
{
    struct RiderSettings
    {
        double amount = 0.6;            // 0 = nothing moves, 1 = every note goes all the way to its target
        double maxGainDb = 4.0;         // a note moves at most this much, either way
        double keepPhrases = 0.4;       // 0 = every note goes to the song's median level, 1 = to its neighbours' (phrasing kept)
        double phraseSeconds = 8.0;     // "the notes around it": this long window
        double smoothSeconds = 0.05;    // the gain track's smoothing (a step is heard from about 20 ms)
        double minNoteSeconds = 0.08;   // shorter pieces are not ridden (they follow their neighbours' gain)
    };

    struct RiderNote
    {
        double t0 = 0.0, t1 = 0.0;      // seconds
        double levelDb = -200.0;        // the note's level: median of the 30 ms RMS, 40 ms in from each end
        double targetDb = -200.0;       // where it is taken to (before `amount`)
        double autoGainDb = 0.0;        // what the rider decided
        double manualGainDb = std::numeric_limits<double>::quiet_NaN();   // set by hand in the editor (NaN = the rider's own)
        bool rideable = false;
        double gainDb() const { return std::isnan (manualGainDb) ? autoGainDb : manualGainDb; }
    };

    struct RiderAnalysis
    {
        double hopSeconds = 0.005;
        double sampleRate = 44100.0;
        double lengthSeconds = 0.0;
        std::vector<float> levelDb;     // per hop: 30 ms RMS in dB (centred on the hop)
        std::vector<float> peak;        // per hop: the largest sample within +- one hop
        std::vector<RiderNote> notes;
        double noiseFloorDb = -100.0;   // the 5 % quietest hops
        double globalDb = -200.0;       // the song's median note level (duration weighted)
    };

    // the analysis from notes found earlier (their levels stay): only the levels / peaks of the signal are measured again - fast
    RiderAnalysis prepareRider (const Signal& guide, const std::vector<RiderNote>& notes, double hopSeconds = 0.005);
    RiderAnalysis analyseRider (const Signal& guide, const std::function<bool (double)>& progress = {});
    // fills targetDb / autoGainDb of every note (manual gains stay)
    void decideRider (RiderAnalysis& a, const RiderSettings& s);
    // the gain in dB per hop that renderRider applies
    std::vector<float> riderGainDb (const RiderAnalysis& a, const RiderSettings& s);
    std::vector<Signal> renderRider (const std::vector<Signal>& channels, const RiderAnalysis& a, const RiderSettings& s);

    struct RiderStats
    {
        int notes = 0, rideable = 0, moved = 0;     // moved: |gain| >= 0.3 dB
        double spreadBeforeDb = 0.0, spreadAfterDb = 0.0;   // standard deviation of the rideable notes' levels, as analysed / as rendered
        double meanAbsGainDb = 0.0, maxAbsGainDb = 0.0;
    };
    // `rendered`: the rider's own output (mono mix); the notes' levels are measured on it with the same method
    RiderStats measureRider (const RiderAnalysis& a, const Signal& rendered);
}
