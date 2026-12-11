// maxmatch_double <vocal.wav> <outdir> [--copies 2] [--timing 16] [--pitch 8] [--formant 12] [--level 1] [--width 0.8]
//                                      [--copylevel -4] [--seed 1] [--nomeasure]
//   Max Match "Double" (VocalDouble.h): copies of the one vocal, moved the way a second take would differ.
//   Writes  <outdir>/double.wav (stereo, 24 bit: the main voice + the copies spread left and right),
//   <outdir>/double_only.wav (the copies alone, stereo - to mix against the main voice in a DAW) and <outdir>/report.json
//   (the settings, and per copy what was MEASURED on the render: timing / pitch offsets against the main voice, the
//   correlation with it).  Progress on stderr as "PROGRESS <0..100>".  Exit 0 = done, 1 = failed.
#include "maxdsp/vocal/VocalDouble.h"
#include "maxdsp/vocal/WavIO.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace maxdsp::vocal;
using json = nlohmann::json;

namespace
{
    int failWith (const std::string& dir, const std::string& msg)
    {
        std::fprintf (stderr, "error: %s\n", msg.c_str());
        std::ofstream (dir + "/report.json") << json { { "ok", false }, { "error", msg } }.dump() << "\n";
        return 1;
    }
    double r3 (double x) { return std::round (x * 1000.0) / 1000.0; }

    // peaks.json: min / max per column in thousandths of full scale (the page draws from it, no big audio decode)
    void writePeaks (const std::string& path, const std::vector<std::pair<std::string, const Signal*>>& sigs)
    {
        const int cols = 4000;
        std::ofstream pk (path);
        pk << "{\n";
        for (size_t s = 0; s < sigs.size(); ++s)
        {
            const auto& sig = *sigs[s].second;
            pk << "  \"" << sigs[s].first << "\": [";
            const double per = (double) sig.samples.size() / cols;
            for (int c = 0; c < cols; ++c)
            {
                float lo = 0, hi = 0;
                const size_t i0 = (size_t) (c * per), i1 = std::min (sig.samples.size(), (size_t) ((c + 1) * per) + 1);
                for (size_t i = i0; i < i1; ++i) { lo = std::min (lo, sig.samples[i]); hi = std::max (hi, sig.samples[i]); }
                pk << (c ? "," : "") << (int) std::lround (std::clamp (lo, -1.0f, 1.0f) * 1000.0f) << "," << (int) std::lround (std::clamp (hi, -1.0f, 1.0f) * 1000.0f);
            }
            pk << "]" << (s + 1 < sigs.size() ? ",\n" : "\n");
        }
        pk << "}\n";
    }
}

int main (int argc, char** argv)
{
    if (argc < 3) { std::fprintf (stderr, "usage: maxmatch_double <vocal.wav> <outdir> [--copies n] [--timing ms] [--pitch cents] [--formant cents] [--level dB] [--width x] [--copylevel dB] [--seed n]\n"); return 2; }
    const std::string vocalPath = argv[1], dir = argv[2];
    DoubleSettings s; bool measure = true;
    for (int i = 3; i < argc; ++i)
    {
        const std::string x = argv[i];
        auto val = [&] { return i + 1 < argc ? std::atof (argv[++i]) : 0.0; };
        if (x == "--copies") s.copies = (int) val();
        else if (x == "--timing") s.timingMs = val();
        else if (x == "--pitch") s.pitchCents = val();
        else if (x == "--formant") s.formantCents = val();
        else if (x == "--level") s.levelDb = val();
        else if (x == "--width") s.width = val();
        else if (x == "--copylevel") s.copyLevelDb = val();
        else if (x == "--seed") s.seed = (unsigned) val();
        else if (x == "--nomeasure") measure = false;
    }
    s.copies = std::clamp (s.copies, 1, 3); s.timingMs = std::clamp (s.timingMs, 0.0, 40.0); s.pitchCents = std::clamp (s.pitchCents, 0.0, 30.0);
    s.formantCents = std::clamp (s.formantCents, 0.0, 40.0); s.levelDb = std::clamp (s.levelDb, 0.0, 4.0); s.width = std::clamp (s.width, 0.0, 1.0);
    s.copyLevelDb = std::clamp (s.copyLevelDb, -20.0, 3.0);

    Signal v; std::string err;
    if (! readWav (vocalPath, v, -1, &err)) return failWith (dir, "vocal file: " + err);
    if (v.durationSeconds() < 2.0) return failWith (dir, "the file is shorter than 2 seconds");
    std::vector<Signal> chans;
    for (int ch = 0; ch < std::min (2, wavChannelCount (vocalPath)); ++ch) { Signal c; if (readWav (vocalPath, c, ch, nullptr)) chans.push_back (c); }
    if (chans.empty()) chans.push_back (v);

    int last = -1;
    const auto a = analyseDouble (v, [&] (double x) { const int p = (int) (x * 30); if (p != last) { last = p; std::fprintf (stderr, "PROGRESS %d\n", p); } return true; });
    if (a.notes.empty()) return failWith (dir, "no sung notes were found in the vocal");

    std::vector<Signal> copies;
    json per = json::array();
    for (int c = 0; c < s.copies; ++c)
    {
        copies.push_back (makeDoubleCopy (a, s, c));
        std::fprintf (stderr, "PROGRESS %d\n", 30 + (int) (60.0 * (c + 1) / s.copies));
        if (measure)
        {
            const auto st = measureDouble (a, copies.back());
            per.push_back ({ { "pan", doublePan (s.copies, c) }, { "max_timing_ms", r3 (st.maxTimingMs) }, { "mean_abs_timing_ms", r3 (st.meanAbsTimingMs) },
                             { "max_pitch_cents", r3 (st.maxPitchCents) }, { "mean_abs_pitch_cents", r3 (st.meanAbsPitchCents) }, { "correlation", r3 (st.correlation) }, { "notes_measured", st.notesMeasured } });
        }
    }
    auto mix = mixDouble (chans, copies, s);
    float peak = 0; for (auto& c : mix.withMain) for (float x : c.samples) peak = std::max (peak, std::abs (x));
    double scaleDb = 0.0;
    if (peak > 0.99f)
    {
        const float g = 0.99f / peak; scaleDb = 20.0 * std::log10 (g);
        for (auto* set : { &mix.withMain, &mix.copiesOnly }) for (auto& c : *set) for (auto& x : c.samples) x *= g;
    }
    if (! writeWavChannels (dir + "/double.wav", mix.withMain, 24)) return failWith (dir, "could not write double.wav");
    if (! writeWavChannels (dir + "/double_only.wav", mix.copiesOnly, 24)) return failWith (dir, "could not write double_only.wav");
    {
        Signal m0 = mix.withMain[0], m1 = mix.withMain[1], co = mix.copiesOnly[0];
        writePeaks (dir + "/peaks.json", { { "vocal", &chans[0] }, { "doubleL", &m0 }, { "doubleR", &m1 }, { "copies", &co } });
    }
    json rep = { { "ok", true }, { "duration", r3 (v.durationSeconds()) }, { "notes", (int) a.notes.size() }, { "scaled_db", r3 (scaleDb) },
                 { "settings", { { "copies", s.copies }, { "timing_ms", s.timingMs }, { "pitch_cents", s.pitchCents }, { "formant_cents", s.formantCents }, { "level_db", s.levelDb },
                                 { "width", s.width }, { "copy_level_db", s.copyLevelDb }, { "seed", s.seed } } },
                 { "copies", per } };
    std::ofstream (dir + "/report.json") << rep.dump() << "\n";
    std::fprintf (stderr, "PROGRESS 100\n");
    return 0;
}
