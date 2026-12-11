#pragma once
// Max Match "Double": a double of one (cleaned) vocal, made from that one take (user 2026-12-12: "bitta ovozni 2-3 marta
// ayttirib double qilgandan ko'ra, bitta tozalangan ovozimizni tashlab double yasa olish").
//   Not a chorus or a delay (those sound metallic and phase): every copy is the vocal itself, moved the way a second
//   take would differ - each NOTE a little earlier or later (timing, a few to ~25 ms), a little sharp or flat (cents) with a
//   slow wander on top, a little other in timbre (formants) and level - by the PSOLA shifter (the pitch and the timbre,
//   the voice kept) and a local time warp (the timing). The copies are spread left and right.
//   It will not be a real second take; how real it sounds is for the ear. What is measured (see the tests and the job's
//   report.json): the timing and pitch offsets stay inside the settings, the copy is not the main voice again (correlation),
//   no clicks.
#include "maxdsp/vocal/PYin.h"
#include "maxdsp/vocal/Signal.h"
#include <functional>
#include <vector>

namespace maxdsp::vocal
{
    struct DoubleSettings
    {
        int copies = 2;                 // 1..3
        double timingMs = 16.0;         // a note starts up to this far from the main voice's (either way)
        double pitchCents = 8.0;        // a note sits up to this far from the main voice's pitch
        double formantCents = 12.0;     // the timbre of a note moved up to this much (small)
        double levelDb = 1.0;           // a note's level differs up to this much
        double width = 0.8;             // 0 = all in the middle, 1 = the outer copies fully left / right
        double copyLevelDb = -4.0;      // the copies under the main voice in the mix
        unsigned seed = 1;              // the same seed gives the same double
    };

    struct DoubleAnalysis
    {
        F0Track track;                  // the main voice, strays repaired
        std::vector<double> hz;         // per hop: the pitch (0 = none) the shifter starts from
        struct Note { int first = 0, last = 0; double start = 0.0, end = 0.0; };
        std::vector<Note> notes;
        Signal guide;                   // mono mix
    };

    DoubleAnalysis analyseDouble (const Signal& guide, const std::function<bool (double)>& progress = {});
    // copy number `index` (0-based) of the vocal: mono (the guide's mix), same length
    Signal makeDoubleCopy (const DoubleAnalysis& a, const DoubleSettings& s, int index);
    // the pan of copy `index` of `copies`, -1..1 (before `width`)
    double doublePan (int copies, int index);

    struct DoubleMix { std::vector<Signal> withMain; std::vector<Signal> copiesOnly; };   // stereo each
    // main voice (its own channels, 1 or 2) + the copies panned; copiesOnly: the copies alone
    DoubleMix mixDouble (const std::vector<Signal>& main, const std::vector<Signal>& copies, const DoubleSettings& s);

    struct DoubleStats
    {
        double maxTimingMs = 0.0, meanAbsTimingMs = 0.0;    // measured: the copy's offset against the main voice, per note
        double maxPitchCents = 0.0, meanAbsPitchCents = 0.0; // measured: the copy's note centres against the main voice's
        double correlation = 0.0;                            // of the copy with the main voice (1 = the same signal)
        int notesMeasured = 0;
    };
    DoubleStats measureDouble (const DoubleAnalysis& a, const Signal& copy);
}
