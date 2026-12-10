#pragma once
// A first, rule-based split of the F0 track into notes (stage 1 preview; the measured segmentation with a small
// model comes in stage 2). Vibrato and slow wobble stay inside one note: the split looks at a pitch curve smoothed
// over ~ one vibrato period, so only lasting moves of the centre start a new note.
#include "maxdsp/vocal/PYin.h"
#include <vector>

namespace maxdsp::vocal
{
    struct Note
    {
        int firstFrame = 0, lastFrame = 0;      // inclusive, into F0Track::frames
        double start = 0.0, end = 0.0;          // seconds
        double centreCents = 0.0;               // median pitch of the note (vibrato averages out)
        double lowCents = 0.0, highCents = 0.0; // the range the curve covers inside the note
        double rmsDb = -200.0;                  // mean level
        double confidence = 0.0;                // mean frame confidence
    };

    struct NoteSplitParams
    {
        double smoothSeconds = 0.16;    // the window of the smoothed curve (one vibrato period at ~6 Hz)
        double splitCents = 55.0;       // a lasting move this far from the note's centre starts a new note
        double minNoteSeconds = 0.05;   // shorter pieces join their neighbour (glides, scoops)
        double bridgeSeconds = 0.015;   // unvoiced gaps up to this long do not end a note
    };

    std::vector<Note> splitNotes (const F0Track& track, const NoteSplitParams& p = {});
}
