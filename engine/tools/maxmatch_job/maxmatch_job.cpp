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
#include "../learned.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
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
    if (argc < 4) { std::fprintf (stderr, "usage: maxmatch_job <vocal.wav> <reference.wav> <outdir> [--timing] [--natural] [--refkey] [--exact]   (reference - = none)\n"); return 2; }
    const std::string vocalPath = argv[1], refPath = argv[2], dir = argv[3];
    bool timing = false, natural = false, refKey = false, exact = false;   // --refkey: a vocal sung in another key is moved into the reference's
    const bool noRef = refPath == "-";                       // reference "-": none - the vocal is cleaned by its own key       // --natural: without Follow (the singer's own way stays where it differs)
    for (int i = 4; i < argc; ++i) { const std::string x = argv[i]; if (x == "--timing") timing = true; else if (x == "--natural") natural = true; else if (x == "--refkey") refKey = true; else if (x == "--exact") exact = true; }
    const auto t0 = std::chrono::steady_clock::now();
    { std::error_code ec; std::filesystem::create_directories (dir, ec); }      // (QA 2026-12-12: a missing folder failed only after the whole job)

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
    // no reference: the grid is the standard A=440 (his Melodyne versions of three songs all sit on it; the vocal's own average
    // tuning was up to 26 c away: user's pairs 2026-12-11), the key stays the vocal's own (confidence 0 = no key from the song)
    MatchExtras extras;
    if (noRef && ! std::getenv ("MM_OWN_TUNING")) { extras.song.valid = true; extras.song.tuningCents = 0.0; extras.song.confidence = 0.0; extras.song.assumed = true; }
    // (research, user 2026-12-12 07:29) MM_RMVPE_VOCAL / MM_RMVPE_REF: float32 files of Hz per 10 ms (0 = unvoiced) from
    // RMVPE - they replace our tracker completely (pitch and voicing)
    std::vector<double> rmV, rmR;
    auto readHz = [] (const char* path, std::vector<double>& out) { std::ifstream f (path, std::ios::binary); float x; while (f.read ((char*) &x, 4)) out.push_back (x); };
    // (user 2026-12-12 07:35: "RMVPE tabiiy ancha") the server writes <name>_hz.f32 next to each WAV (rmvpe_hz.py); when
    // both are there RMVPE does all of the hearing. A vocal without its file: our tracker for both, as before.
    auto hzPath = [] (const std::string& wav) { const auto d = wav.rfind ('.'); return (d == std::string::npos ? wav : wav.substr (0, d)) + "_hz.f32"; };
    const char* pv = std::getenv ("MM_RMVPE_VOCAL"); const char* pr = std::getenv ("MM_RMVPE_REF");
    readHz (pv ? pv : hzPath (vocalPath).c_str(), rmV);
    if (! noRef) readHz (pr ? pr : hzPath (refPath).c_str(), rmR);
    if (! rmV.empty() && (noRef || ! rmR.empty()))
    {
        extras.vocalNeuralHz = &rmV; extras.neuralReplaces = true;
        if (! noRef) extras.referenceNeuralHz = &rmR;
    }
    const bool usedRmvpe = extras.neuralReplaces;
    extras.neuralHopSeconds = 0.01;
    auto a = analyseMatch (v, r, [&] (double x) { const int p = (int) (x * 90); if (p != lastPct) { lastPct = p; std::fprintf (stderr, "PROGRESS %d\n", p); } return true; }, extras);
    a.refStartInVocal = 0.0;
    MatchSettings s;
    s.toReferenceKey = refKey;
    s.expression = 0.0;            // the level of every note stays the singer's own (the DAW's Expression laid the reference's dynamics
    s.expressionPitch = 0.3;       // over it: on the user's third song 4 % of the 100 ms blocks moved over 3 dB); the pitch part stays
    s.leaveCents = 12.0;
    // (2026-12-14 18:41, the user: "100% moslashtirish kerak referensga" - a place he does not like he puts back to the
    // original in the editor.) Exact is the standard now; --natural keeps the singer's own way as before.
    if (exact || ! natural) { s.exact = true; s.leaveCents = 0.0; }
    s.centreNotes = true;
    // (no-reference strength: the MatchSettings defaults, picked on the user's Melodyne songs)
    s.engine = 0;   // PSOLA (user 2026-12-11: "do not damage the voice"): on his three songs it kept the voice nearer the untouched one than his own Melodyne did and than the harmonic engine (softened pulses 1-3 % vs 3 % vs 7 %; timbre 0.7-0.9 dB vs 0.9-1.0 vs 1.2-1.4)
    if (const char* x = std::getenv ("MM_ENGINE")) s.engine = std::atoi (x);   // research: 0 PSOLA (default), 2 harmonic           // what is good as sung is not touched at all (user 2026-12-10: "why are the places the singer sang well
                                   // spoilt too?"); 12 c: at 15 the check's own off-the-scale count on his excerpt went 1 -> 8
    s.follow = natural ? 0.0 : 1.0;                // the online service: all the way to the reference's line (user 2026-12-10: "maksimal ... tozalik, melizmalar")
    decideMatch (a, s);
    if (a.notes.empty()) return failWith (dir, "no sung notes were found in the vocal");
    // what the user taught in the editor (learned.txt from the server, see tools/learned.h): the notes' features as they
    // were decided (written as "notes_x", so the server can keep the user's next corrections as cases), then the cases
    std::vector<std::array<double, 6>> notesX;
    for (int i = 0; i < (int) a.notes.size(); ++i) notesX.push_back (maxlearn::features (a, i));
    auto lpath = [] (const std::string& wav) { const auto sl = wav.find_last_of ("/\\"); return (sl == std::string::npos ? std::string() : wav.substr (0, sl + 1)) + "learned.txt"; };
    const auto learnedNotes = maxlearn::apply (a, s, maxlearn::load (lpath (vocalPath)));
    std::vector<char> isLearned (a.notes.size(), 0);
    for (int i : learnedNotes) isLearned[(size_t) i] = 1;

    std::map<std::string, int> count;
    for (auto& n : a.notes) ++count[decisionName (n.decision)];

    // the pitch first, on the vocal's own timeline: everything is checked, fixed and measured on that render; the
    // timing (when asked for) is laid over it at the very end
    const bool timingOn = timing && ! noRef;
    s.timing = 0;
    auto out = renderMatchChannels (v, chans, a, s);
    if (out.empty()) return failWith (dir, "the render failed");
    std::fprintf (stderr, "PROGRESS 95\n");

    // The check, and what it found fixed by the engine itself (as the DAW does, 2026-11-23): a held stretch off the
    // scale is moved onto it, the shift is smoothed around a crackle; rendered and checked again - two rounds at most
    // and only while it helps. The render with the fewest of the two is the one kept.
    auto monoOf = [] (const std::vector<Signal>& o)
    {
        Signal m = o[0];
        if (o.size() > 1) for (size_t i = 0; i < m.samples.size(); ++i) { float x = 0; for (auto& c : o) x += c.samples[i]; m.samples[i] = x / (float) o.size(); }
        return m;
    };
    // (a crackle counts from 12 x the residual around it: under that it is one of the voice's own pulses having crossed
    // the check's 9 x line - MatchCheck.h)
    auto tidy = [] (MatchCheck c)
    {
        std::vector<CheckMark> keep;
        for (auto& m : c.marks) if (! (m.kind == CheckMark::crackle && m.other < 12.0)) keep.push_back (m);
        c.marks = std::move (keep); c.crackles = c.strongCrackles;
        return c;
    };
    auto ck = tidy (checkMatch (v, monoOf (out), a.tuningCents, {}, &a.user));
    const int found = ck.falshStretches + ck.crackles;
    int rounds = 0;
    std::vector<MatchSettings::Patch> patches;
    {
        auto cur = ck;
        for (int round = 1; round <= 2 && cur.ok && cur.falshStretches + cur.crackles > 0; ++round)
        {
            std::fprintf (stderr, "PROGRESS %d\n", 95 + round);
            for (auto& m : cur.marks)
            {
                if (m.kind == CheckMark::falsh) patches.push_back ({ m.time, m.time + 0.2, -m.value, 0 });
                else if (m.kind == CheckMark::crackle) patches.push_back ({ m.time - 0.05, m.time + 0.05, 0.0, 1 });
            }
            auto s2 = s; s2.patches = &patches;
            auto out2 = renderMatchChannels (v, chans, a, s2);
            if (out2.empty()) break;
            const auto ck2 = tidy (checkMatch (v, monoOf (out2), a.tuningCents, {}, &a.user));
            if (! ck2.ok || ck2.falshStretches + ck2.crackles >= ck.falshStretches + ck.crackles) break;      // no better: the earlier render stays
            ck = ck2; cur = ck2; rounds = round;
            out = std::move (out2);
        }
    }
    {
        // the render's own pitch with the tracker's stray frames out (as the analysis does for both voices)
        F0Track rt; rt.hopSeconds = a.user.hopSeconds; rt.frames.resize (ck.renderCents.size());
        for (size_t k = 0; k < rt.frames.size(); ++k) { auto& f = rt.frames[k]; f.time = k * rt.hopSeconds; f.voiced = ck.renderCents[k] > 0; f.cents = ck.renderCents[k]; f.confidence = f.voiced ? 1.0 : 0.0; }
        repairTrack (rt);
        for (size_t k = 0; k < rt.frames.size(); ++k) ck.renderCents[k] = rt.frames[k].voiced ? rt.frames[k].cents : 0.0;
    }
    // what stayed as sung: the hops of the pitch render whose samples are the vocal's own, bit for bit - at the place
    // they were or up to half a period of the lowest voice (60 Hz) away, which is where the engine leaves them after a
    // moved stretch (measured on the samples, not taken from the plan)
    std::vector<char> asSung (a.user.frames.size(), 0);
    size_t sungHops = 0, voicedHops = 0;
    {
        const double hs = a.user.hopSeconds * v.sampleRate;
        const auto& x = chans[0].samples; const auto& y = out[0].samples;
        const long maxLag = std::lround (v.sampleRate / 120.0), N = (long) std::min (x.size(), y.size());
        long last = 0;
        for (size_t k = 0; k < asSung.size(); ++k)
        {
            const long i0 = (long) std::max (0.0, ((double) k - 0.5) * hs), i1 = std::min (N, (long) (((double) k + 0.5) * hs));
            auto sameAt = [&] (long lag)
            {
                if (i1 <= i0 || i0 + lag < 0 || i1 + lag > N) return false;
                bool any = false;
                for (long i = i0; i < i1; ++i) { if (y[(size_t) i] != x[(size_t) (i + lag)]) return false; any = any || y[(size_t) i] != 0.0f; }
                return any;
            };
            bool same = sameAt (last);
            for (long lag = -maxLag; ! same && lag <= maxLag; ++lag) if (sameAt (lag)) { same = true; last = lag; }
            asSung[k] = same ? 1 : 0;
            if (a.user.frames[k].voiced) { ++voicedHops; if (same) ++sungHops; }
        }
    }
    const int left = ck.falshStretches + ck.crackles;
    const int robotsFound = ck.robots;
    dropReferenceSteps (ck, a);          // a fast step that is the reference's own is no fault
    const auto acc = noRef ? MatchAccuracy {} : matchAccuracy (a, ck.renderCents);
    // Timing (gentle: note starts half way to the reference's), then the file
    int timingAnchors = 0, timingMoved = 0; double timingMaxMs = 0.0;
    if (timingOn)
    {
        auto st = s; st.timing = 1; st.timingLocal = true;      // two files: no common clock
        const auto noteAnchors = matchTiming (a, st, v.durationSeconds());
        const auto anchors = keepConsonants (a, noteAnchors);
        timingAnchors = (int) noteAnchors.size();
        for (auto& an : noteAnchors) { const double ms = std::abs (an.to - an.from) * 1000.0; if (ms >= 1.0) ++timingMoved; timingMaxMs = std::max (timingMaxMs, ms); }
        if (! anchors.empty()) out = timeWarp (monoOf (out), out, anchors, &a.user);
    }
    if (! writeWavChannels (dir + "/tuned.wav", out, 24)) return failWith (dir, "could not write tuned.wav");
    // peaks.json: the two waveforms for the page (min / max per column in thousandths of full scale), so the browser
    // need not fetch and decode whole files for a picture (on the user's PC that decode failed, 2026-12-10)
    {
        const int cols = 4000;
        std::ofstream pk (dir + "/peaks.json");
        auto put = [&] (const char* name, const Signal& sig, bool last)
        {
            pk << "  \"" << name << "\": [";
            const double per = (double) sig.samples.size() / cols;
            for (int c = 0; c < cols; ++c)
            {
                float lo = 0, hi = 0;
                const size_t i0 = (size_t) (c * per), i1 = std::min (sig.samples.size(), (size_t) ((c + 1) * per) + 1);
                for (size_t i = i0; i < i1; ++i) { lo = std::min (lo, sig.samples[i]); hi = std::max (hi, sig.samples[i]); }
                pk << (c ? "," : "") << (int) std::lround (std::clamp (lo, -1.0f, 1.0f) * 1000.0f) << "," << (int) std::lround (std::clamp (hi, -1.0f, 1.0f) * 1000.0f);
            }
            pk << "]" << (last ? "\n" : ",\n");
        };
        pk << "{\n  \"columns\": " << cols << ", \"seconds\": " << v.durationSeconds() << ",\n";
        put ("vocal", v, false);
        put ("tuned", monoOf (out), true);
        pk << "}\n";
    }
    std::fprintf (stderr, "PROGRESS 100\n");

    // curves.json: the three pitch lines every 10 ms for the page's pitch lane (cents, 0 = no voice): the vocal, the
    // reference at the lined-up time in the vocal's octave and key, and the render's own pitch as the check tracked
    // it (before Timing, on the vocal's own timeline); and the notes with what was decided for each.
    {
        std::ofstream c (dir + "/curves.json");
        const size_t n = a.user.frames.size();
        auto line = [&] (const char* name, const std::function<double (size_t)>& at, bool last)
        {
            c << "  \"" << name << "\": [";
            for (size_t k = 0; k < n; k += 2) c << (k ? "," : "") << (long) std::lround (at (k));
            c << "]" << (last ? "\n" : ",\n");
        };
        c << "{\n  \"hop\": " << 2.0 * a.user.hopSeconds << ", \"tuning_cents\": " << a.tuningCents << ",\n";
        line ("vocal", [&] (size_t k) { return a.user.frames[k].voiced ? a.user.frames[k].cents : 0.0; }, false);
        line ("reference", [&] (size_t k)
        {
            if (noRef || k >= a.refFrameOfUser.size()) return 0.0;
            const long rk = std::lround (a.refFrameOfUser[k]);
            return (rk >= 0 && rk < (long) a.ref.frames.size() && a.ref.frames[(size_t) rk].voiced) ? a.ref.frames[(size_t) rk].cents + a.octaveCents : 0.0;
        }, false);
        line ("tuned", [&] (size_t k) { return k < ck.renderCents.size() ? ck.renderCents[k] : 0.0; }, false);
        // the voice's level at each of those times (RMS of 20 ms, thousandths of the loudest): the notes' shapes
        {
            std::vector<double> lv; double top = 1e-9;
            const long half = std::lround (0.01 * v.sampleRate);
            for (size_t k = 0; k < n; k += 2)
            {
                const long c0 = std::lround ((double) k * a.user.hopSeconds * v.sampleRate);
                double e2 = 0; long cnt = 0;
                for (long i = std::max (0L, c0 - half); i < std::min ((long) v.samples.size(), c0 + half); ++i) { e2 += (double) v.samples[(size_t) i] * v.samples[(size_t) i]; ++cnt; }
                lv.push_back (cnt ? std::sqrt (e2 / cnt) : 0.0); top = std::max (top, lv.back());
            }
            c << "  \"level\": [";
            for (size_t i = 0; i < lv.size(); ++i) c << (i ? "," : "") << (long) std::lround (1000.0 * lv[i] / top);
            c << "],\n";
        }
        c << "  \"notes\": [";
        for (size_t i = 0; i < a.notes.size(); ++i)
        {
            const auto& m = a.notes[i];
            c << (i ? "," : "") << "[" << m.note.start << "," << m.note.end << ",\"" << decisionName (m.decision) << "\"," << (long) std::lround (m.userCents) << "," << (long) std::lround (m.targetCents);
            // (the sixth: 1 = the note stayed as sung - two thirds and more of its voiced hops are the vocal's own samples;
            // the rest is the 5 ms at each end where it meets what was moved)
            int vo = 0, sm = 0;
            for (int k = std::max (0, m.note.firstFrame); k <= m.note.lastFrame && k < (int) asSung.size(); ++k) if (a.user.frames[(size_t) k].voiced) { ++vo; sm += asSung[(size_t) k]; }
            c << "," << (vo > 0 && 3 * sm >= 2 * vo ? 1 : 0) << "," << (int) isLearned[i] << "]";     // (the seventh: 1 = set by what was learned)
        }
        c << "],\n  \"notes_x\": [";
        for (size_t i = 0; i < notesX.size(); ++i)
        {
            c << (i ? "," : "") << "[";
            for (size_t q = 0; q < 6; ++q) c << (q ? "," : "") << std::round (notesX[i][q] * 1000.0) / 1000.0;
            c << "]";
        }
        c << "]\n}\n";
    }
    const double secs = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
    std::ofstream j (dir + "/report.json");
    j << "{\n  \"ok\": true, \"strength\": \"" << (natural ? "natural" : "strong") << "\",\n  \"seconds_vocal\": " << v.durationSeconds() << ", \"seconds_reference\": " << (noRef ? 0.0 : r.durationSeconds())
      << ",\n  \"seconds_taken\": " << secs << ",\n  \"key\": \"" << esc (a.keyName()) << "\", \"tuning_cents\": " << a.tuningCents
      << ", \"octave_cents\": " << a.octaveCents << ", \"key_shift_cents\": " << a.keyShiftCents
      << ", \"to_reference_key\": " << (refKey ? "true" : "false") << ", \"pitch_tracker\": \"" << (usedRmvpe ? "rmvpe" : "own") << "\"" << ", \"learned_notes\": " << learnedNotes.size() << ", \"timing\": " << (timingOn ? "true" : "false") << ", \"no_reference\": " << (noRef ? "true" : "false") << ", \"align_cost\": " << a.alignCost << ", \"realigned_seconds\": " << a.realignedSeconds << ", \"unsure_seconds\": " << a.unsureSeconds
      << ",\n  \"notes\": { \"total\": " << a.notes.size();
    for (auto& kv : count) j << ", \"" << esc (kv.first) << "\": " << kv.second;
    j << " },\n  \"check\": { \"steady_stretches\": " << ck.steadyStretches << ", \"off_grid_stretches\": " << ck.falshStretches << ", \"off_grid_share\": " << ck.falshShare
      << ", \"crackles\": " << ck.crackles << ", \"steps\": " << ck.steps << ", \"robot_steps\": " << ck.robots << ", \"robot_steps_before_sorting\": " << robotsFound << " },\n"
      << "  \"timing_moves\": { \"note_starts\": " << timingAnchors << ", \"moved\": " << timingMoved << ", \"largest_ms\": " << timingMaxMs << " },\n"
      << "  \"self_repair\": { \"found\": " << found << ", \"left\": " << left << ", \"rounds\": " << rounds << " },\n"
      << "  \"as_sung\": { \"share\": " << (voicedHops ? (double) sungHops / (double) voicedHops : 0.0) << ", \"voiced_hops\": " << voicedHops << ", \"tolerance_cents\": " << s.leaveCents << " },\n"
      << "  \"accuracy\": { \"within_cents\": 25, \"before\": " << acc.before << ", \"after\": " << acc.after << ", \"hops\": " << acc.hops << " },\n  \"places_to_listen\": [";
    for (size_t i = 0; i < ck.marks.size(); ++i)
    {
        const auto& m = ck.marks[i];
        j << (i ? ", " : "") << "\n    { \"time\": " << m.time << ", \"kind\": \"" << (m.kind == CheckMark::falsh ? "off_grid" : m.kind == CheckMark::crackle ? "crackle" : "robot") << "\", \"value\": " << m.value << " }";
    }
    j << "\n  ],\n  \"files\": [\"tuned.wav\"" << ", \"curves.json\", \"peaks.json\"]\n}\n";
    std::printf ("done in %.0f s: %s, %zu notes, tuned.wav + report.json in %s\n", secs, a.keyName().c_str(), a.notes.size(), dir.c_str());
    return 0;
}
