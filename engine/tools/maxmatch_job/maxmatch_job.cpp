// maxmatch_job <vocal.wav> <reference.wav> <outdir> [--timing]
//   The worker of the planned online service (and a handy command by itself): the customer's separated vocal and the
//   reference vocal go in; out come  <outdir>/tuned.wav  (the vocal tuned toward the reference: same channels as the
//   input, 24 bit) and  <outdir>/report.json  (what was found, what was checked, the places to listen to).
//   The same engine as Match to Reference in the DAW (maxdsp/vocal), default settings plus Follow (the render goes all
//   the way onto the reference's line; report.json "accuracy": the share of the sung hops within 25 c of the
//   reference's line, before and after). Progress goes to stderr as
//   "PROGRESS <0..100>" lines. Both files: same sample rate, both start together (the vocal is placed at the start of the reference).
//   --timing: the gentle timing mode of the engine as well (writes tuned_timing.wav too).
// Exit code 0 = done, 1 = failed (report.json then holds {"ok": false, "error": ...}).
#include "maxdsp/vocal/MatchCheck.h"
#include "maxdsp/vocal/VocalMatch.h"
#include "maxdsp/vocal/WavIO.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>

using namespace maxdsp::vocal;

namespace
{
    std::string esc (const std::string& s)
    {
        std::string o;
        for (char c : s) { if (c == '"' || c == '\\') { o += '\\'; o += c; } else if ((unsigned char) c < 0x20) o += ' '; else o += c; }
        return o;
    }
    int failWith (const std::string& dir, const std::string& msg)
    {
        std::fprintf (stderr, "error: %s\n", msg.c_str());
        std::ofstream (dir + "/report.json") << "{\"ok\": false, \"error\": \"" << esc (msg) << "\"}\n";
        return 1;
    }
}

int main (int argc, char** argv)
{
    if (argc < 4) { std::fprintf (stderr, "usage: maxmatch_job <vocal.wav> <reference.wav> <outdir> [--timing] [--natural] [--refkey]   (reference - = none)\n"); return 2; }
    const std::string vocalPath = argv[1], refPath = argv[2], dir = argv[3];
    bool timing = false, natural = false, refKey = false;   // --refkey: a vocal sung in another key is moved into the reference's
    const bool noRef = refPath == "-";                       // reference "-": none - the vocal is cleaned by its own key       // --natural: without Follow (the singer's own way stays where it differs)
    for (int i = 4; i < argc; ++i) { const std::string x = argv[i]; if (x == "--timing") timing = true; else if (x == "--natural") natural = true; else if (x == "--refkey") refKey = true; }
    const auto t0 = std::chrono::steady_clock::now();

    Signal v, r;
    std::string err;
    if (! readWav (vocalPath, v, -1, &err)) return failWith (dir, "vocal file: " + err);
    if (noRef) { r.sampleRate = v.sampleRate; r.samples.assign (v.samples.size(), 0.0f); }
    else if (! readWav (refPath, r, -1, &err)) return failWith (dir, "reference file: " + err);
    if (v.sampleRate != r.sampleRate) return failWith (dir, "the two files must have the same sample rate (vocal " + std::to_string ((int) v.sampleRate) + " Hz, reference " + std::to_string ((int) r.sampleRate) + " Hz)");
    if (v.durationSeconds() < 3.0 || r.durationSeconds() < 3.0) return failWith (dir, "a file is shorter than 3 seconds");

    std::vector<Signal> chans;     // every channel of the vocal (as the DAW does; a mono file stays mono), the mono mix is the guide
    for (int ch = 0; ch < std::min (2, wavChannelCount (vocalPath)); ++ch) { Signal c; if (readWav (vocalPath, c, ch, nullptr)) chans.push_back (c); }
    if (chans.empty()) chans.push_back (v);

    int lastPct = -1;
    auto a = analyseMatch (v, r, [&] (double x) { const int p = (int) (x * 90); if (p != lastPct) { lastPct = p; std::fprintf (stderr, "PROGRESS %d\n", p); } return true; });
    a.refStartInVocal = 0.0;
    MatchSettings s;
    s.toReferenceKey = refKey;
    s.follow = natural ? 0.0 : 1.0;                // the online service: all the way to the reference's line (user 2026-12-10: "maksimal ... tozalik, melizmalar")
    decideMatch (a, s);
    if (a.notes.empty()) return failWith (dir, "no sung notes were found in the vocal");

    std::map<std::string, int> count;
    for (auto& n : a.notes) ++count[decisionName (n.decision)];

    s.timing = (timing && ! noRef) ? 1 : 0;       // gentle: note starts half way to the reference's
    const auto out = renderMatchChannels (v, chans, a, s);
    if (out.empty() || ! writeWavChannels (dir + "/tuned.wav", out, 24)) return failWith (dir, "could not write tuned.wav");
    std::fprintf (stderr, "PROGRESS 95\n");

    Signal mono = out[0];          // the check listens to the mono mix of the render
    if (out.size() > 1) for (size_t i = 0; i < mono.samples.size(); ++i) { float m = 0; for (auto& c : out) m += c.samples[i]; mono.samples[i] = m / (float) out.size(); }
    const auto ck = checkMatch (v, mono, a.tuningCents);
    const auto acc = (s.timing == 0 && ! noRef) ? matchAccuracy (a, ck.renderCents) : MatchAccuracy {};      // how close to the reference's line, before and after
    std::fprintf (stderr, "PROGRESS 100\n");

    const double secs = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
    std::ofstream j (dir + "/report.json");
    j << "{\n  \"ok\": true, \"strength\": \"" << (natural ? "natural" : "strong") << "\",\n  \"seconds_vocal\": " << v.durationSeconds() << ", \"seconds_reference\": " << r.durationSeconds()
      << ",\n  \"seconds_taken\": " << secs << ",\n  \"key\": \"" << esc (a.keyName()) << "\", \"tuning_cents\": " << a.tuningCents
      << ", \"octave_cents\": " << a.octaveCents << ", \"key_shift_cents\": " << a.keyShiftCents
      << ", \"to_reference_key\": " << (refKey ? "true" : "false") << ", \"timing\": " << (s.timing ? "true" : "false") << ", \"no_reference\": " << (noRef ? "true" : "false") << ", \"align_cost\": " << a.alignCost
      << ",\n  \"notes\": { \"total\": " << a.notes.size();
    for (auto& kv : count) j << ", \"" << esc (kv.first) << "\": " << kv.second;
    j << " },\n  \"check\": { \"steady_stretches\": " << ck.steadyStretches << ", \"off_grid_stretches\": " << ck.falshStretches << ", \"off_grid_share\": " << ck.falshShare
      << ", \"crackles\": " << ck.crackles << ", \"steps\": " << ck.steps << ", \"robot_steps\": " << ck.robots << " },\n"
      << "  \"accuracy\": { \"within_cents\": 25, \"before\": " << acc.before << ", \"after\": " << acc.after << ", \"hops\": " << acc.hops << " },\n  \"places_to_listen\": [";
    for (size_t i = 0; i < ck.marks.size(); ++i)
    {
        const auto& m = ck.marks[i];
        j << (i ? ", " : "") << "\n    { \"time\": " << m.time << ", \"kind\": \"" << (m.kind == CheckMark::falsh ? "off_grid" : m.kind == CheckMark::crackle ? "crackle" : "robot") << "\", \"value\": " << m.value << " }";
    }
    j << "\n  ],\n  \"files\": [\"tuned.wav\"]\n}\n";
    std::printf ("done in %.0f s: %s, %zu notes, tuned.wav + report.json in %s\n", secs, a.keyName().c_str(), a.notes.size(), dir.c_str());
    return 0;
}
