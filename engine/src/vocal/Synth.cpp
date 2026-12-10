#include "maxdsp/vocal/Synth.h"
#include "maxdsp/vocal/Units.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <random>

namespace maxdsp::vocal
{
    namespace
    {
        constexpr double twoPi = 6.283185307179586;

        // a vowel-like spectral envelope: three resonances (an "a": ~730 / 1090 / 2440 Hz) over a gentle tilt
        // vowels: "a" (the default, as before), "e", "i", "o", "u" (typical adult formants F1 / F2 / F3, Hz)
        constexpr double vowelTable[5][3] = { { 730, 1090, 2440 }, { 530, 1840, 2480 }, { 270, 2290, 3010 }, { 570, 840, 2410 }, { 300, 870, 2240 } };
        double vowelGain (double hz, double shift, int vowel = 0, double tilt = 0.9)
        {
            auto peak = [] (double f, double centre, double width) { const double x = (f - centre) / width; return 1.0 / (1.0 + x * x); };
            const auto& v = vowelTable[std::clamp (vowel, 0, 4)];
            const double f1 = v[0] * shift, f2 = v[1] * shift, f3 = v[2] * shift;
            const double env = 0.25 + 1.0 * peak (hz, f1, 90) + 0.6 * peak (hz, f2, 110) + 0.3 * peak (hz, f3, 160);
            return env / std::pow (1.0 + hz / 500.0, tilt);
        }

    }

    double synthEnvelopeDb (double hz, double formantShift) { return 20.0 * std::log10 (vowelGain (hz, formantShift)); }

    namespace
    {
        double noteBasePitch (const SynthScore& s, int i, double t)
        {
            const auto& n = s.notes[(size_t) i];
            double c = n.cents;
            if (n.glideIn > 0.0 && i > 0 && t < n.start + n.glideIn)
            {
                // a smooth (raised-cosine) slide from the previous note's pitch
                const double from = s.notes[(size_t) i - 1].cents;
                const double x = std::clamp ((t - n.start) / n.glideIn, 0.0, 1.0);
                const double w = 0.5 - 0.5 * std::cos (x * 3.141592653589793);
                c = from + (n.cents - from) * w;
            }
            if (n.vibratoDepth > 0.0)
            {
                const double age = t - n.start - n.glideIn;
                if (age > 0.0)
                {
                    const double ramp = n.vibratoOnset > 0.0 ? std::min (1.0, age / n.vibratoOnset) : 1.0;
                    c += n.vibratoDepth * ramp * std::sin (twoPi * n.vibratoRate * age);
                }
            }
            return c;
        }
    }

    double scorePitchAt (const SynthScore& s, double t, int* noteIndex)
    {
        for (int i = 0; i < (int) s.notes.size(); ++i)
        {
            const auto& n = s.notes[(size_t) i];
            if (t >= n.start && t < n.start + n.duration)
            {
                if (noteIndex != nullptr) *noteIndex = i;
                return noteBasePitch (s, i, t);
            }
        }
        if (noteIndex != nullptr) *noteIndex = -1;
        return -1.0;
    }

    Signal synthesize (const SynthScore& s, GroundTruth* truth, double hop)
    {
        Signal out;
        out.sampleRate = s.sampleRate;
        double end = 0.0;
        for (auto& n : s.notes) end = std::max (end, n.start + n.duration);
        end += 0.3;
        const size_t len = (size_t) std::ceil (end * s.sampleRate);
        out.samples.assign (len, 0.0f);

        std::mt19937 rng (s.seed);
        std::normal_distribution<double> gauss (0.0, 1.0);
        std::vector<double> phase ((size_t) s.harmonics, 0.0);
        const double nyquist = s.sampleRate * 0.5;
        const double fade = 0.012;                 // 12 ms attack / release: no clicks, a voice-like edge
        int lastNote = -2;
        for (size_t k = 0; k < len; ++k)
        {
            const double t = (double) k / s.sampleRate;
            int ni = -1;
            const double c = scorePitchAt (s, t, &ni);
            double v = 0.0;
            if (ni >= 0)
            {
                const auto& n = s.notes[(size_t) ni];
                // legato (glide in) keeps the phase going; a new attack restarts it
                if (ni != lastNote && n.glideIn <= 0.0) std::fill (phase.begin(), phase.end(), 0.0);
                const double f0 = centsToHz (c);
                const double env = std::min ({ 1.0, (t - n.start) / fade, (n.start + n.duration - t) / fade });
                const double legatoIn = n.glideIn > 0.0 ? 1.0 : std::max (0.0, env);
                const double amp = std::pow (10.0, n.gainDb / 20.0) * (n.glideIn > 0.0 ? std::min (1.0, (n.start + n.duration - t) / fade) : legatoIn);
                double sum = 0.0, norm = 0.0;
                for (int h = 1; h <= s.harmonics; ++h)
                {
                    const double fh = f0 * h;
                    if (fh >= nyquist * 0.95) break;
                    auto& ph = phase[(size_t) h - 1];
                    ph += twoPi * fh / s.sampleRate;
                    if (ph > twoPi) ph -= twoPi * std::floor (ph / twoPi);
                    const double g = vowelGain (fh, s.formantShift, n.vowel >= 0 ? n.vowel : s.vowel, s.tilt);
                    sum += g * std::sin (ph);
                    norm += g * g;
                }
                v = 0.35 * amp * sum / std::sqrt (std::max (1e-9, norm));
            }
            else if (s.breathDb > -150.0)
            {
                // a breath / consonant stand-in: noise in the short gaps between notes
                v = std::pow (10.0, s.breathDb / 20.0) * gauss (rng);
            }
            lastNote = ni;
            if (s.noiseDb > -150.0) v += std::pow (10.0, s.noiseDb / 20.0) * gauss (rng);
            out.samples[k] = (float) v;
        }

        // sibilants: white noise through a band-pass (two biquads), 8 ms fades, scaled to their RMS
        std::mt19937 srng (s.seed * 7919u + 13u);
        for (auto& sb : s.sibilants)
        {
            const size_t a = (size_t) std::max (0.0, sb.start * s.sampleRate), n = (size_t) (sb.duration * s.sampleRate);
            if (n < 16 || a >= len) continue;
            std::vector<double> x (n);
            for (auto& v : x) v = gauss (srng);
            const double fc = std::sqrt (sb.lowHz * sb.highHz), q = fc / std::max (100.0, sb.highHz - sb.lowHz);
            const double w0 = 2.0 * 3.141592653589793 * std::min (fc, s.sampleRate * 0.45) / s.sampleRate, alpha = std::sin (w0) / (2.0 * q);
            const double a0 = 1 + alpha, b0 = alpha / a0, b2 = -alpha / a0, a1 = -2 * std::cos (w0) / a0, a2 = (1 - alpha) / a0;
            for (int pass = 0; pass < 2; ++pass)
            {
                double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
                for (auto& v : x) { const double y = b0 * v + b2 * x2 - a1 * y1 - a2 * y2; x2 = x1; x1 = v; y2 = y1; y1 = y; v = y; }
            }
            double rms = 0; for (double v : x) rms += v * v; rms = std::sqrt (rms / (double) n);
            const double g = std::pow (10.0, sb.gainDb / 20.0) / std::max (1e-9, rms);
            const size_t fadeN = (size_t) (0.008 * s.sampleRate);
            for (size_t i = 0; i < n && a + i < len; ++i)
            {
                const double e = std::min ({ 1.0, (double) i / fadeN, (double) (n - 1 - i) / fadeN });
                out.samples[a + i] += (float) (x[i] * g * e);
            }
        }

        if (truth != nullptr)
        {
            truth->hopSeconds = hop;
            const size_t frames = (size_t) std::floor (end / hop);
            truth->cents.assign (frames, 0.0); truth->voiced.assign (frames, false); truth->noteIndex.assign (frames, -1);
            for (size_t f = 0; f < frames; ++f)
            {
                int ni = -1;
                const double c = scorePitchAt (s, (double) f * hop, &ni);
                if (ni >= 0) { truth->cents[f] = c; truth->voiced[f] = true; truth->noteIndex[f] = ni; }
            }
            truth->sibilant.assign (frames, false);
            for (auto& sb : s.sibilants)
                for (size_t f = (size_t) std::max (0.0, std::ceil (sb.start / hop)); f < frames && (double) f * hop < sb.start + sb.duration; ++f) truth->sibilant[f] = true;
        }
        return out;
    }

    bool writeGroundTruthJson (const std::string& path, const SynthScore& s, const GroundTruth& g)
    {
        nlohmann::json j;
        j["format"] = "mspitch-synth-ground-truth";
        j["version"] = 1;
        j["name"] = s.name;
        j["sampleRate"] = s.sampleRate;
        j["noiseDb"] = s.noiseDb;
        j["notes"] = nlohmann::json::array();
        for (auto& n : s.notes)
            j["notes"].push_back ({ { "start", n.start }, { "duration", n.duration }, { "cents", n.cents }, { "hz", centsToHz (n.cents) },
                                    { "vibratoDepth", n.vibratoDepth }, { "vibratoRate", n.vibratoRate }, { "vibratoOnset", n.vibratoOnset },
                                    { "glideIn", n.glideIn }, { "gainDb", n.gainDb }, { "label", n.label } });
        j["hopSeconds"] = g.hopSeconds;
        auto& f0 = j["f0Cents"] = nlohmann::json::array();
        for (size_t i = 0; i < g.cents.size(); ++i) f0.push_back (g.voiced[i] ? std::round (g.cents[i] * 100.0) / 100.0 : 0.0);
        std::ofstream o (path);
        if (! o) return false;
        o << j.dump (1);
        return (bool) o;
    }

    namespace TestScores
    {
        static SynthNote note (double start, double dur, double cents, std::string label = "stable")
        {
            SynthNote n; n.start = start; n.duration = dur; n.cents = cents; n.label = std::move (label); return n;
        }

        SynthScore stableMicrotonal (double sr)
        {
            SynthScore s; s.name = "stable-microtonal"; s.sampleRate = sr;
            // on the grid and between it: 0, +14, -31, +50 (a quarter tone), +33, -47, +7, -18 cents off 12-TET
            const double offs[] = { 0, 14, -31, 50, 33, -47, 7, -18 };
            const double base[] = { 6000, 6200, 6400, 6500, 6700, 6900, 7100, 7200 };   // C4 ... C5
            double t = 0.1;
            for (int i = 0; i < 8; ++i) { s.notes.push_back (note (t, 0.6, base[i] + offs[i])); t += 0.75; }
            s.breathDb = -45;
            return s;
        }

        SynthScore lowMaleRegister (double sr)
        {
            SynthScore s; s.name = "low-male"; s.sampleRate = sr; s.formantShift = 0.85;
            const double c[] = { 4000, 4300, 4537, 4700, 4900, 5100, 5250, 5700 };     // E2 (82 Hz) ... A3 (220 Hz), some between
            double t = 0.1;
            for (double x : c) { s.notes.push_back (note (t, 0.6, x)); t += 0.75; }
            s.breathDb = -45;
            return s;
        }

        SynthScore highRegister (double sr)
        {
            SynthScore s; s.name = "high"; s.sampleRate = sr; s.formantShift = 1.15;
            const double c[] = { 7200, 7400, 7550, 7700, 7900, 8100, 8150, 7800 };     // C5 (523 Hz) ... A5 (880 Hz)
            double t = 0.1;
            for (double x : c) { s.notes.push_back (note (t, 0.5, x)); t += 0.65; }
            return s;
        }

        SynthScore vibrato (double sr)
        {
            SynthScore s; s.name = "vibrato"; s.sampleRate = sr;
            struct V { double c, depth, rate; } v[] = { { 6700, 20, 5.0 }, { 6900, 50, 5.5 }, { 7100, 100, 6.0 }, { 6400, 50, 4.5 }, { 6200, 70, 7.0 } };
            double t = 0.1;
            for (auto& x : v)
            {
                auto n = note (t, 1.4, x.c, "vibrato"); n.vibratoDepth = x.depth; n.vibratoRate = x.rate; n.vibratoOnset = 0.25;
                s.notes.push_back (n); t += 1.6;
            }
            return s;
        }

        SynthScore portamento (double sr)
        {
            SynthScore s; s.name = "portamento"; s.sampleRate = sr;
            const double c[] = { 6200, 6900, 6500, 7200, 6700, 6000 };
            const double g[] = { 0.0, 0.12, 0.08, 0.30, 0.20, 0.25 };
            double t = 0.1;
            for (int i = 0; i < 6; ++i)
            {
                auto n = note (t, 0.7, c[i], i == 0 ? "stable" : "portamento"); n.glideIn = g[i];
                s.notes.push_back (n); t += 0.7;           // legato: each note starts where the last one ends
            }
            return s;
        }

        SynthScore melisma (double sr)
        {
            SynthScore s; s.name = "melisma"; s.sampleRate = sr;
            // a run up and down with microtonal steps, 90-140 ms per note, short glides between them
            const double c[] = { 6700, 6850, 6950, 7100, 7250, 7100, 6950, 6850, 6700, 6550, 6700, 6950 };
            double t = 0.1;
            for (int i = 0; i < 12; ++i)
            {
                const double d = 0.09 + 0.05 * ((i * 7) % 5) / 4.0;
                auto n = note (t, d, c[i], i == 0 ? "stable" : "melisma"); n.glideIn = i == 0 ? 0.0 : 0.025;
                s.notes.push_back (n); t += d;
            }
            s.notes.back().duration = 0.5;
            return s;
        }

        SynthScore withNoise (double snrDb, double sr)
        {
            auto s = stableMicrotonal (sr);
            s.name = "noise-snr" + std::to_string ((int) snrDb);
            s.noiseDb = -12.1 - snrDb;         // the voice is ~ -12.1 dBFS RMS (0.35 x 0.707): the noise sits snrDb below it
            return s;
        }

        SynthScore phrases (uint32_t seed, double sr)
        {
            // 4 phrases of 5-9 notes: held notes, vibrato on the long ones, slides and jumps, a short run now and
            // then; centres anywhere (not only 12-TET), a breath between phrases
            SynthScore s; s.name = "phrases-" + std::to_string (seed); s.sampleRate = sr; s.seed = seed; s.breathDb = -42; s.noiseDb = -70;
            std::mt19937 rng (seed);
            std::uniform_real_distribution<double> u (0.0, 1.0);
            double t = 0.15, c = 5800 + 900 * u (rng);
            for (int ph = 0; ph < 4; ++ph)
            {
                const int n = 5 + (int) (u (rng) * 5);
                for (int k = 0; k < n; ++k)
                {
                    SynthNote x;
                    const bool run = u (rng) < 0.18;
                    x.duration = run ? 0.09 + 0.06 * u (rng) : 0.18 + 0.7 * u (rng);
                    const double step = (u (rng) < 0.5 ? -1 : 1) * (run ? 80 + 120 * u (rng) : 100 + 400 * u (rng));
                    c = std::clamp (c + step, 4600.0, 7900.0);
                    x.cents = std::round (c / 5.0) * 5.0;           // any 5-cent step
                    x.start = t;
                    x.glideIn = (k > 0 && u (rng) < 0.45) ? (run ? 0.02 : 0.04 + 0.16 * u (rng)) : 0.0;
                    if (x.glideIn > x.duration * 0.6) x.glideIn = x.duration * 0.6;
                    if (x.duration > 0.55 && u (rng) < 0.7) { x.vibratoDepth = 20 + 60 * u (rng); x.vibratoRate = 4.5 + 2.5 * u (rng); x.vibratoOnset = 0.2; }
                    x.label = run ? "melisma" : (x.vibratoDepth > 0 ? "vibrato" : (x.glideIn > 0 ? "portamento" : "stable"));
                    // legato into the next note, or a short gap (re-attack) now and then
                    t += x.duration + (u (rng) < 0.3 ? 0.04 + 0.08 * u (rng) : 0.0);
                    s.notes.push_back (x);
                }
                t += 0.35 + 0.3 * u (rng);         // breath
            }
            // a note after a gap cannot slide from the previous one
            for (size_t i = 1; i < s.notes.size(); ++i)
                if (s.notes[i].start - (s.notes[i - 1].start + s.notes[i - 1].duration) > 0.001) s.notes[i].glideIn = 0.0;
            return s;
        }

        SynthScore withSibilants (uint32_t seed, double sr)
        {
            // the phrases, with "s" / "sh" right before a note after a gap ("sa") and right after the last note of a
            // phrase ("as"); levels -26 .. -14 dB RMS (the vowels are about -12 dB)
            auto s = phrases (seed, sr);
            s.name = "sibilants-" + std::to_string (seed);
            std::mt19937 rng (seed * 31u + 5u);
            std::uniform_real_distribution<double> u (0.0, 1.0);
            auto add = [&] (double start, double dur)
            {
                SynthSibilant x;
                x.start = start; x.duration = dur;
                if (u (rng) < 0.6) { x.lowHz = 4500 + 1000 * u (rng); x.highHz = 9500 + 1500 * u (rng); x.label = "s"; }
                else { x.lowHz = 2200 + 500 * u (rng); x.highHz = 5500 + 1000 * u (rng); x.label = "sh"; }
                x.gainDb = -26 + 12 * u (rng);
                s.sibilants.push_back (x);
            };
            for (size_t i = 0; i < s.notes.size(); ++i)
            {
                const double end = s.notes[i].start + s.notes[i].duration;
                const double gap = i + 1 < s.notes.size() ? s.notes[i + 1].start - end : 0.5;
                if (gap > 0.3)                                       // the end of a phrase: "...as", then the breath
                    add (end, 0.07 + 0.08 * u (rng));
                if (gap > 0.07 && i + 1 < s.notes.size())            // before the next note: "sa"
                {
                    const double d = std::min (gap - 0.01, 0.06 + 0.1 * u (rng));
                    add (s.notes[i + 1].start - d, d);
                }
            }
            if (! s.notes.empty()) add (std::max (0.0, s.notes[0].start - 0.12), 0.11);
            return s;
        }

        std::vector<SynthScore> all (double sr)
        {
            return { stableMicrotonal (sr), lowMaleRegister (sr), highRegister (sr), vibrato (sr), portamento (sr), melisma (sr), withNoise (20, sr), withNoise (10, sr) };
        }
    }
}
