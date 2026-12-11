// maxmatch_dyn <vocal.wav> <outdir> [--amount 0.6] [--max 4] [--keep 0.4] [--manual "3:2.5,7:nan"] [--again]
//   Max Match "Dinamika": the hand-ride of the vocal's level, note by note (VocalRider.h - not a compressor).
//   Writes  <outdir>/dynamic.wav (every channel of the input, 24 bit), <outdir>/dyn.json (what the page draws and edits:
//   the notes with their level / target / gain, the level before and after and the gain every 10 ms, the settings)
//   and <outdir>/report.json (measured: how much the notes' level spread shrank, how far the notes moved).
//   --again : the notes are read from <outdir>/dyn.json (no pitch analysis: fast); only the settings / the manual gains
//             changed. --manual "idx:db,..." sets a note's gain by hand ("nan" gives it back to the rider).
//   Progress on stderr as "PROGRESS <0..100>". Exit 0 = done, 1 = failed (report.json {"ok": false, "error": ...}).
#include "maxdsp/vocal/VocalRider.h"
#include "maxdsp/vocal/WavIO.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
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
    double r1 (double x) { return std::round (x * 10.0) / 10.0; }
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
    if (argc < 3) { std::fprintf (stderr, "usage: maxmatch_dyn <vocal.wav> <outdir> [--amount x] [--max dB] [--keep x] [--manual idx:db,...] [--again]\n"); return 2; }
    const std::string vocalPath = argv[1], dir = argv[2];
    RiderSettings s;
    bool again = false;
    std::string manual;
    for (int i = 3; i < argc; ++i)
    {
        const std::string x = argv[i];
        auto val = [&] { return i + 1 < argc ? std::string (argv[++i]) : std::string(); };
        if (x == "--amount") s.amount = std::atof (val().c_str());
        else if (x == "--max") s.maxGainDb = std::atof (val().c_str());
        else if (x == "--keep") s.keepPhrases = std::atof (val().c_str());
        else if (x == "--manual") manual = val();
        else if (x == "--again") again = true;
    }
    s.amount = std::clamp (s.amount, 0.0, 1.0); s.maxGainDb = std::clamp (s.maxGainDb, 0.0, 12.0); s.keepPhrases = std::clamp (s.keepPhrases, 0.0, 1.0);

    Signal v; std::string err;
    if (! readWav (vocalPath, v, -1, &err)) return failWith (dir, "vocal file: " + err);
    if (v.durationSeconds() < 2.0) return failWith (dir, "the file is shorter than 2 seconds");
    std::vector<Signal> chans;
    for (int ch = 0; ch < std::min (2, wavChannelCount (vocalPath)); ++ch) { Signal c; if (readWav (vocalPath, c, ch, nullptr)) chans.push_back (c); }
    if (chans.empty()) chans.push_back (v);

    RiderAnalysis a;
    if (again)
    {
        std::ifstream f (dir + "/dyn.json");
        if (! f) return failWith (dir, "dyn.json is missing (analyse first)");
        json j = json::parse (f, nullptr, false);
        if (j.is_discarded() || ! j.contains ("notes")) return failWith (dir, "dyn.json is not readable");
        std::vector<RiderNote> notes;
        for (auto& n : j["notes"])
        {
            RiderNote r; r.t0 = n[0]; r.t1 = n[1]; r.levelDb = n[2];
            if (n.size() > 5 && ! n[5].is_null()) r.manualGainDb = n[5].get<double>();
            notes.push_back (r);
        }
        a = prepareRider (v, notes, j.value ("hop", 0.005));
    }
    else
    {
        int last = -1;
        a = analyseRider (v, [&] (double x) { const int p = (int) (x * 95); if (p != last) { last = p; std::fprintf (stderr, "PROGRESS %d\n", p); } return true; });
    }
    if (a.notes.empty()) return failWith (dir, "no sung notes were found in the vocal");
    {   // manual gains: "idx:db,idx:db"
        std::stringstream ss (manual); std::string tok;
        while (std::getline (ss, tok, ','))
        {
            const auto c = tok.find (':');
            if (c == std::string::npos) continue;
            const long idx = std::atol (tok.substr (0, c).c_str());
            const std::string val = tok.substr (c + 1);
            if (idx < 0 || idx >= (long) a.notes.size()) continue;
            a.notes[(size_t) idx].manualGainDb = (val == "nan" || val.empty()) ? std::numeric_limits<double>::quiet_NaN() : std::clamp (std::atof (val.c_str()), -12.0, 12.0);
        }
    }
    decideRider (a, s);
    const auto out = renderRider (chans, a, s);
    std::fprintf (stderr, "PROGRESS 97\n");
    Signal mono = out[0];
    if (out.size() > 1) for (size_t i = 0; i < mono.samples.size(); ++i) { float x = 0; for (auto& c : out) x += c.samples[i]; mono.samples[i] = x / (float) out.size(); }
    const auto st = measureRider (a, mono);
    if (! writeWavChannels (dir + "/dynamic.wav", out, 24)) return failWith (dir, "could not write dynamic.wav");

    writePeaks (dir + "/peaks.json", { { "vocal", &v }, { "dynamic", &mono } });
    const auto gain = riderGainDb (a, s);
    json notes = json::array();
    for (auto& n : a.notes)
        notes.push_back ({ r3 (n.t0), r3 (n.t1), r1 (n.levelDb), r1 (n.targetDb), r1 (n.gainDb()), std::isnan (n.manualGainDb) ? json (nullptr) : json (r1 (n.manualGainDb)), n.rideable ? 1 : 0 });
    // the level before / after and the gain, every 10 ms (two hops)
    const auto after = prepareRider (mono, {}, a.hopSeconds);
    json lb = json::array(), la = json::array(), gj = json::array();
    for (size_t k = 0; k < a.levelDb.size(); k += 2) { lb.push_back (r1 (a.levelDb[k])); la.push_back (r1 (after.levelDb[std::min (k, after.levelDb.size() - 1)])); gj.push_back (r1 (gain[k])); }
    json j = { { "ok", true }, { "hop", a.hopSeconds }, { "step", a.hopSeconds * 2 }, { "noiseFloorDb", r1 (a.noiseFloorDb) }, { "globalDb", r1 (a.globalDb) },
               { "settings", { { "amount", s.amount }, { "max", s.maxGainDb }, { "keep", s.keepPhrases } } },
               { "notes", notes }, { "levelBefore", lb }, { "levelAfter", la }, { "gain", gj } };
    std::ofstream (dir + "/dyn.json") << j.dump() << "\n";
    json rep = { { "ok", true }, { "notes", st.notes }, { "rideable", st.rideable }, { "moved", st.moved },
                 { "spread_before_db", r3 (st.spreadBeforeDb) }, { "spread_after_db", r3 (st.spreadAfterDb) },
                 { "mean_abs_gain_db", r3 (st.meanAbsGainDb) }, { "max_abs_gain_db", r3 (st.maxAbsGainDb) }, { "duration", r3 (v.durationSeconds()) } };
    std::ofstream (dir + "/report.json") << rep.dump() << "\n";
    std::fprintf (stderr, "PROGRESS 100\n");
    return 0;
}
