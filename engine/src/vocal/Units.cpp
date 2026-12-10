#include "maxdsp/vocal/Units.h"

namespace maxdsp::vocal
{
    double wrapCents (double cents, double period)
    {
        auto c = std::fmod (cents + period * 0.5, period);
        if (c < 0) c += period;
        return c - period * 0.5;
    }

    std::string centsToName (double cents, bool withDeviation)
    {
        static const char* names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        const auto nearest = std::round (cents / 100.0);
        const int midi = (int) nearest;
        const int pc = ((midi % 12) + 12) % 12;
        const int octave = (int) std::floor (midi / 12.0) - 1;
        std::string s = std::string (names[pc]) + std::to_string (octave);
        if (withDeviation)
        {
            const int dev = (int) std::lround (cents - nearest * 100.0);
            if (dev != 0) s += (dev > 0 ? " +" : " ") + std::to_string (dev);
        }
        return s;
    }
}
