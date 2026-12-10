#pragma once
// Match to Reference: the result checked by measurement (user 2026-11-23: the window shows what was found, no guessing).
// Three things a listener hears on a render, each located in time so the app can mark the places:
//   falsh    a steady stretch (200 ms, pitch within 15 c) that sits more than 15 c off the song's semitone grid
//            (the method of tools/vocalmatch/steady.py, on the render's own pitch from our pYIN)
//   crackle  a new impulse in the render: the LPC residual (order 2 + sr/1000, 40 ms Hann blocks) over 9 x its
//            surroundings where the input has none within 3 ms (tools/vocalmatch/impulses.py)
//   robot    a step between two notes (>= 80 c within 250 ms) that the render makes in less than half the time the
//            singer's own step took (tools/vocalmatch/rise.py's step finder, render against input)
#include "maxdsp/vocal/PYin.h"
#include "maxdsp/vocal/Signal.h"
#include <functional>
#include <vector>

namespace maxdsp::vocal
{
    struct CheckMark
    {
        enum Kind { falsh, crackle, robot };
        Kind kind = falsh;
        double time = 0.0;          // seconds into the clip
        double value = 0.0;         // falsh: cents off the grid; robot: the render's step ms; crackle: 0
        double other = 0.0;         // robot: the singer's own step ms; crackle: how strong (x the residual around it, 9 and up)
    };

    struct MatchCheck
    {
        int steadyStretches = 0;            // 200 ms stretches measured (stepped by 100 ms)
        int falshStretches = 0;             // of them over 15 c off the grid
        double falshShare = 0.0;            // falshStretches / steadyStretches
        int crackles = 0;
        int strongCrackles = 0;             // of them 12 x and more: the ones to be heard. (The line itself, 9 x, is where
                                            // a voice's own sharp pulses already sit: on a pressed male voice - the user's
                                            // third song, 479 such pulses in the input - the render had 51-76 "new" ones,
                                            // every one of them between 9 and 11.3 x: pulses that crossed the line, no clicks.)
        int steps = 0;                      // note-to-note steps found in the render
        int robots = 0;
        std::vector<CheckMark> marks;       // by time
        std::vector<double> renderCents;    // the render's own pitch per 5 ms hop (0 = unvoiced), as tracked for the check
        bool ok = false;
    };

    // the note-to-note steps of a pitch track (>= 80 c within 250 ms between two voiced stretches of 60 ms): when, and
    // the time from 10 % to 90 % of the way
    struct PitchStep { double time = 0.0, ms = 0.0; };
    std::vector<PitchStep> pitchSteps (const F0Track& track);

    // input: the vocal before, render: after (same length, same rate); tuningCents: the song's tuning against A=440
    // progress 0..1, return false to cancel
    // inputTrack (optional): the vocal's own pitch track when the caller has it already (the analysis'), so it is not tracked again
    MatchCheck checkMatch (const Signal& input, const Signal& render, double tuningCents, const std::function<bool (double)>& progress = {},
                           const F0Track* inputTrack = nullptr);
}
