#pragma once
// Pitch units. Absolute pitch is kept in cents above MIDI note 0 (C-1, 8.1758 Hz): 100 cents = 1 semitone,
// so A4 (440 Hz) = 6900 cents. Cents are not rounded to a 12-note grid anywhere.
#include <cmath>
#include <string>

namespace maxdsp::vocal
{
    constexpr double kA4Hz = 440.0;
    constexpr double kA4Cents = 6900.0;

    inline double hzToCents (double hz, double a4 = kA4Hz)    { return hz > 0.0 ? kA4Cents + 1200.0 * std::log2 (hz / a4) : 0.0; }
    inline double centsToHz (double cents, double a4 = kA4Hz) { return a4 * std::exp2 ((cents - kA4Cents) / 1200.0); }

    // the signed distance a - b folded into [-period/2, period/2) (pitch classes: which way round is shorter)
    double wrapCents (double cents, double period = 1200.0);

    // "A4", "C#3" ... the nearest 12-TET name with the cents off it, e.g. "A4 +14" (only for labels)
    std::string centsToName (double cents, bool withDeviation = true);
}
