#include <fstream>
#include <iterator>
#include <chrono>
#include <cstdlib>
// maxmatch_edit <jobdir> [--natural] [--refkey]
//   The hand editor's worker for the online service (user 2026-12-10: an editor like Oner's "pencil over a piece,
//   redone", in our own look). It opens a finished job once, analyses the pair (the slow part, done a single time),
//   renders the pitch render as the baseline, then stays alive and reads one edit command per line on stdin, re-renders
//   ONLY the touched note's region (renderMatchRegion splices without a seam), writes the new tuned.wav, and prints one
//   line of result on stdout. So dragging a note is heard at once and the rest of the song is not touched.
//   Timing is not applied here (renderMatchRegion is pitch only); the editor works on the pitch render.
//
//   Commands (whitespace tokens, one per line):
//     note <index> <cents>   move note <index> so its centre sits at <cents> (absolute, A=440)
//     toggle <index>         switch the note tuned <-> left as sung
//     clear <index>          drop the hand edit on the note (back to the automatic decision)
//     reset                  all notes back to the automatic decisions
//     quit                   stop
//   Each command prints one line of JSON: {"ok":true,"index":N,"t0":sec,"t1":sec,"notes":[[start,end,"decision",
//   userCents,targetCents,asSung],...],"tuned":[cents every 2 hops over t0..t1]}  (tuned 0 = no voice). On a bad
//   command: {"ok":false,"error":"..."}.
#include "maxdsp/vocal/VocalMatch.h"
#include "maxdsp/vocal/WavIO.h"
#include "../learned.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

using namespace maxdsp::vocal;

namespace
{
    std::string esc (const std::string& s)
    {
        std::string o;
        for (char c : s) { if (c == '"' || c == '\\') { o += '\\'; o += c; } else if ((unsigned char) c < 0x20) o += ' '; else o += c; }
        return o;
    }
    void fail (const std::string& msg) { std::printf ("{\"ok\":false,\"error\":\"%s\"}\n", esc (msg).c_str()); std::fflush (stdout); }
}

int main (int argc, char** argv)
{
    if (argc < 2) { std::fprintf (stderr, "usage: maxmatch_edit <jobdir> [--natural] [--refkey]\n"); return 2; }
    const std::string dir = argv[1];
    bool natural = false, refKey = false;
    for (int i = 2; i < argc; ++i) { const std::string x = argv[i]; if (x == "--natural") natural = true; else if (x == "--refkey") refKey = true; }

    Signal v, r;
    std::string err;
    if (! readWav (dir + "/vocal.wav", v, -1, &err)) { fail ("vocal.wav: " + err); return 1; }
    const bool noRef = ! readWav (dir + "/reference.wav", r, -1, nullptr);
    if (noRef) { r.sampleRate = v.sampleRate; r.samples.assign (v.samples.size(), 0.0f); }

    std::vector<Signal> chans;
    for (int ch = 0; ch < std::min (2, wavChannelCount (dir + "/vocal.wav")); ++ch) { Signal c; if (readWav (dir + "/vocal.wav", c, ch, nullptr)) chans.push_back (c); }
    if (chans.empty()) chans.push_back (v);

    const auto tStart = std::chrono::steady_clock::now();
    auto since = [&] { return std::chrono::duration<double> (std::chrono::steady_clock::now() - tStart).count(); };
    MatchExtras extras;
    if (noRef && ! std::getenv ("MM_OWN_TUNING")) { extras.song.valid = true; extras.song.tuningCents = 0.0; extras.song.confidence = 0.0; extras.song.assumed = true; }   // see maxmatch_job
    // the same hearing as the job (RMVPE when the server wrote vocal_hz.f32 / reference_hz.f32, see maxmatch_job)
    std::vector<double> rmV, rmR;
    auto readHz = [] (const std::string& path, std::vector<double>& out) { std::ifstream f (path, std::ios::binary); float x; while (f.read ((char*) &x, 4)) out.push_back (x); };
    readHz (dir + "/vocal_hz.f32", rmV);
    if (! noRef) readHz (dir + "/reference_hz.f32", rmR);
    if (! rmV.empty() && (noRef || ! rmR.empty()))
    {
        extras.vocalNeuralHz = &rmV; extras.neuralReplaces = true; extras.neuralHopSeconds = 0.01;
        if (! noRef) extras.referenceNeuralHz = &rmR;
    }
    auto a = analyseMatch (v, r, {}, extras);
    if (std::getenv ("MM_PROFILE")) std::fprintf (stderr, "analyse %.2f s\n", since());
    a.refStartInVocal = 0.0;
    MatchSettings s;
    s.toReferenceKey = refKey;
    s.expression = 0.0;
    s.expressionPitch = 0.3;
    s.leaveCents = 12.0;
    if (! natural) { s.exact = true; s.leaveCents = 0.0; }   // as maxmatch_job (2026-12-14: exact is the standard)
    s.centreNotes = true;
    s.engine = 0;   // PSOLA, as maxmatch_job (the editor must render with the engine the job used)
    if (const char* x = std::getenv ("MM_ENGINE")) s.engine = std::atoi (x);
    // (no-reference strength: the MatchSettings defaults, picked on the user's Melodyne songs)
    s.follow = natural ? 0.0 : 1.0;
    s.timing = 0;                       // the editor works on the pitch render; Timing is not applied here
    decideMatch (a, s);
    if (a.notes.empty()) { fail ("no sung notes were found"); return 1; }
    const auto learnedCases = maxlearn::load (dir + "/learned.txt");      // what the job applied (tools/learned.h): the same here
    maxlearn::apply (a, s, learnedCases);

    // the baseline pitch render, the buffer edits splice into
    if (std::getenv ("MM_PROFILE")) std::fprintf (stderr, "decide %.2f s\n", since());
    // The job's own tuned.wav is that render already (plus its self-repairs) when it ran without Timing: read it instead
    // of rendering the song again (user 2026-12-11 "make editing faster": the editor opened in 25 s on a 63 s excerpt,
    // 11.5 s of it this render). With Timing the file is moved in time, so the pitch render is made here as before.
    std::vector<Signal> cur;
    bool timed = false;
    {
        std::ifstream rep (dir + "/report.json");
        const std::string rj ((std::istreambuf_iterator<char> (rep)), std::istreambuf_iterator<char>());
        timed = rj.find ("\"timing\": true") != std::string::npos && ! noRef;
        if (rj.find ("\"timing\": false") != std::string::npos)
        {
            const int nc = wavChannelCount (dir + "/tuned.wav");
            if (nc == (int) chans.size())
                for (int ch = 0; ch < nc; ++ch)
                {
                    Signal c;
                    if (! readWav (dir + "/tuned.wav", c, ch, nullptr) || c.samples.size() != chans[0].samples.size()) { cur.clear(); break; }
                    cur.push_back (std::move (c));
                }
        }
    }
    if (cur.empty()) cur = renderMatchChannels (v, chans, a, s);
    if (std::getenv ("MM_PROFILE")) std::fprintf (stderr, "baseline %.2f s\n", since());
    if (cur.empty()) { fail ("the render failed"); return 1; }
    // Timing (2026-12-14, the user: "tonlar qo'lda o'zgartirilsa so'zlar uzilib qolyapti", in the editor and in the
    // downloaded file): a job with Timing has its tuned.wav moved in time (up to 75 ms per note start), and an edit used
    // to paste a stretch of the UNMOVED pitch render into it - at both ends of the stretch the words jumped back or
    // forward. Now the same note-start anchors as the job's are laid over the whole pitch render after every edit, and
    // the file stays moved in time as the user had it.
    std::vector<TimingAnchor> anchors;
    if (timed)
    {
        auto st = s; st.timing = 1; st.timingLocal = true;          // as maxmatch_job
        anchors = keepConsonants (a, matchTiming (a, st, v.durationSeconds()));
        if (anchors.empty()) timed = false;
    }
    auto monoOf = [] (const std::vector<Signal>& o)
    {
        Signal m = o[0];
        if (o.size() > 1) for (size_t i = 0; i < m.samples.size(); ++i) { float x = 0; for (auto& c : o) x += c.samples[i]; m.samples[i] = x / (float) o.size(); }
        return m;
    };
    // vocal time -> time in the moved file (linear between the anchors, as timeWarp lays them)
    auto movedTime = [&] (double t)
    {
        if (! timed) return t;
        std::vector<std::pair<double, double>> pts { { 0.0, 0.0 } };
        for (auto& an : anchors) pts.push_back ({ an.from, an.to });
        pts.push_back ({ v.durationSeconds(), v.durationSeconds() });
        std::sort (pts.begin(), pts.end());
        for (size_t i = 1; i < pts.size(); ++i)
            if (t <= pts[i].first)
            {
                const double d = pts[i].first - pts[i - 1].first;
                return d <= 0 ? pts[i].second : pts[i - 1].second + (pts[i].second - pts[i - 1].second) * (t - pts[i - 1].first) / d;
            }
        return t;
    };
    auto writeOut = [&] { writeWavChannels (dir + "/tuned.wav", timed ? timeWarp (monoOf (cur), cur, anchors, &a.user) : cur, 24); };
    // an edit rewrites only its own stretch of the file (the whole file only if it is not ours, or moved in time)
    auto writeSpan = [&] (size_t s0, size_t s1) { if (timed || ! patchWavChannels (dir + "/tuned.wav", cur, s0, s1)) writeOut(); };
    // (opening the editor does not touch tuned.wav: the user's result - with Timing, if it had it - stays as it is
    // until the first edit; the editor works on the pitch render from then on)

    const double sr = v.sampleRate, hop = a.user.hopSeconds;

    // the new target line (vocal + shift) over t0..t1, every 2 hops (to match curves.json)
    auto tunedLine = [&] (std::string& out, double t0, double t1, const PitchEdit* pe = nullptr)
    {
        const auto e = pe ? *pe : matchEdit (a, s);
        const size_t k0 = (size_t) std::max (0.0, std::floor (t0 / hop)), k1 = std::min (e.sourceHz.size(), (size_t) std::ceil (t1 / hop) + 1);
        out = "[";
        for (size_t k = k0 - k0 % 2; k < k1; k += 2)
        {
            const bool voiced = k < a.user.frames.size() && a.user.frames[k].voiced;
            const double c = voiced ? a.user.frames[k].cents + (k < e.shiftCents.size() ? e.shiftCents[k] : 0.0) : 0.0;
            out += (k > k0 - k0 % 2 ? "," : "") + std::to_string ((long) std::lround (c));
        }
        out += "]";
    };

    // the whole note list (small): colours, targets, and whether each note stayed as sung after the edit
    auto notesJson = [&] (std::string& out, const PitchEdit* pe = nullptr)
    {
        // one edit line for all notes (it was worked out again for every note: 129 times per reply on a 63 s excerpt)
        const auto e = pe ? *pe : matchEdit (a, s);
        std::ostringstream o; o << "[";
        for (size_t i = 0; i < a.notes.size(); ++i)
        {
            const auto& m = a.notes[i];
            // as sung: nothing was asked of the note (shift ~0 in its middle) - it is the voice itself
            double mid = 0; int c = 0;
            for (int k = m.note.firstFrame; k <= m.note.lastFrame && k < (int) e.shiftCents.size(); ++k) if (k >= 0 && a.user.frames[(size_t) k].voiced) { mid += std::abs (e.shiftCents[(size_t) k]); ++c; }
            const int asSung = c > 0 && mid / c < 1.0 ? 1 : 0;
            o << (i ? "," : "") << "[" << m.note.start << "," << m.note.end << ",\"" << decisionName (m.decision) << "\","
              << (long) std::lround (m.userCents) << "," << (long) std::lround (m.targetCents) << "," << asSung
              << "," << m.vibrato << "," << (long) std::lround (m.formantShift) << "," << m.gain << "," << m.drift << "]";
        }
        o << "]"; out = o.str();
    };

    auto emitSpan = [&] (int index, double a0, double a1)
    {
        double from = 0.0;
        const auto part = renderMatchRegion (v, chans, a, s, a0, a1, &from);
        const size_t s0 = (size_t) std::lround (from * sr);
        for (size_t c = 0; c < cur.size() && c < part.size(); ++c)
            for (size_t i = 0; i < part[c].samples.size() && s0 + i < cur[c].samples.size(); ++i)
                cur[c].samples[s0 + i] = part[c].samples[i];
        writeSpan (s0, s0 + (part.empty() ? 0 : part[0].samples.size()));
        const double t1 = part.empty() ? a1 : from + (double) part[0].samples.size() / sr;
        const auto ed = matchEdit (a, s);
        std::string tn, nn; tunedLine (tn, from, t1, &ed); notesJson (nn, &ed);
        // j0: where "tuned" starts in curves.json's every-2nd-frame line (the page placed it from t0 rounded, one point
        // off on some edits - a gliding note's block then read its middle 10 ms late)
        const long kf = (long) std::max (0.0, std::floor (from / hop)), j0 = (kf - kf % 2) / 2;
        // a0 / a1: where the change is in the file (moved in time with Timing; 0.15 s more each side for the warp's reach)
        const double a0m = timed ? std::max (0.0, movedTime (from) - 0.15) : from, a1m = timed ? std::min (v.durationSeconds(), movedTime (t1) + 0.15) : t1;
        std::printf ("{\"ok\":true,\"index\":%d,\"t0\":%.3f,\"t1\":%.3f,\"a0\":%.3f,\"a1\":%.3f,\"j0\":%ld,\"notes\":%s,\"tuned\":%s}\n", index, from, t1, a0m, a1m, j0, nn.c_str(), tn.c_str());
        std::fflush (stdout);
    };
    auto rerender = [&] (int index)
    {
        if (index < 0 || index >= (int) a.notes.size()) { fail ("bad note index"); return; }
        emitSpan (index, a.notes[(size_t) index].note.start, a.notes[(size_t) index].note.end);
    };

    // ready: hand the editor the note list and the geometry
    { std::string nn; notesJson (nn); std::printf ("{\"ok\":true,\"ready\":true,\"hop\":%g,\"tuning_cents\":%g,\"duration\":%g,\"notes\":%s}\n", 2.0 * hop, a.tuningCents, v.durationSeconds(), nn.c_str()); std::fflush (stdout); }

    std::string line;
    while (std::getline (std::cin, line))
    {
        std::istringstream in (line);
        std::string cmd; in >> cmd;
        if (cmd.empty()) continue;
        if (cmd == "quit") break;
        if (cmd == "reset")
        {
            for (size_t i = 0; i < a.notes.size(); ++i) { a.notes[i].manualCents = std::numeric_limits<double>::quiet_NaN(); a.notes[i].userChoice = false; a.notes[i].vibrato = 1.0; a.notes[i].drift = 1.0; a.notes[i].formantShift = 0.0; a.notes[i].gain = 0.0; }
            a.manualRegions.clear();
            decideMatch (a, s);
            maxlearn::apply (a, s, learnedCases);
            cur = renderMatchChannels (v, chans, a, s); writeOut();
            std::string nn; notesJson (nn);
            std::printf ("{\"ok\":true,\"reset\":true,\"notes\":%s}\n", nn.c_str()); std::fflush (stdout);
            continue;
        }
        int index = -1;
        if (cmd == "note")   { double cents = 0; if (! (in >> index >> cents)) { fail ("note <index> <cents>"); continue; } setMatchNoteTarget (a, index, cents, s); rerender (index); }
        else if (cmd == "own")    { if (! (in >> index)) { fail ("own <index>"); continue; } setMatchNoteOwn (a, index, s); rerender (index); }
        else if (cmd == "toggle") { if (! (in >> index)) { fail ("toggle <index>"); continue; } toggleMatchNote (a, index, s); rerender (index); }
        else if (cmd == "clear")  { if (! (in >> index)) { fail ("clear <index>"); continue; } if (index >= 0 && index < (int) a.notes.size()) { setMatchNoteVibrato (a, index, 1.0); setMatchNoteDrift (a, index, 1.0); setMatchNoteFormant (a, index, 0.0); setMatchNoteGain (a, index, 0.0); } clearMatchNoteTarget (a, index, s); rerender (index); }
        else if (cmd == "vibrato") { double x = 1; if (! (in >> index >> x)) { fail ("vibrato <index> <keep 0..1>"); continue; } setMatchNoteVibrato (a, index, x); rerender (index); }
        else if (cmd == "drift")   { double x = 1; if (! (in >> index >> x)) { fail ("drift <index> <keep 0..1>"); continue; } setMatchNoteDrift (a, index, x); rerender (index); }
        else if (cmd == "formant") { double x = 0; if (! (in >> index >> x)) { fail ("formant <index> <cents>"); continue; } setMatchNoteFormant (a, index, x); rerender (index); }
        else if (cmd == "gain")    { double x = 0; if (! (in >> index >> x)) { fail ("gain <index> <db>"); continue; } setMatchNoteGain (a, index, x); rerender (index); }
        else if (cmd == "region")  { double t0 = 0, t1 = 0, cents = 0; if (! (in >> t0 >> t1 >> cents)) { fail ("region <t0> <t1> <cents>"); continue; } setMatchRegion (a, t0, t1, cents, false); emitSpan (-1, t0, t1); }
        else if (cmd == "regionclear") { double t0 = 0, t1 = 0; if (! (in >> t0 >> t1)) { fail ("regionclear <t0> <t1>"); continue; } setMatchRegion (a, t0, t1, 0.0, true); emitSpan (-1, t0, t1); }
        else if (cmd == "multi")
        {   // several notes in one go (the editor's multi-select): multi <k> then k x "<op> <index> <value>"
            // (op: note cents / clear 0 / vibrato keep / drift keep / formant cents / gain db); one render over them all
            int k = 0; if (! (in >> k) || k <= 0 || k > 5000) { fail ("multi <k> <op> <index> <value> ..."); continue; }
            double t0 = 1e18, t1 = -1.0; bool bad = false;
            for (int q = 0; q < k; ++q)
            {
                std::string op; int i = -1; double x = 0;
                if (! (in >> op >> i >> x) || i < 0 || i >= (int) a.notes.size()) { bad = true; break; }
                if (op == "note") setMatchNoteTarget (a, i, x, s);
                else if (op == "own") setMatchNoteOwn (a, i, s);
                else if (op == "clear") { setMatchNoteVibrato (a, i, 1.0); setMatchNoteDrift (a, i, 1.0); setMatchNoteFormant (a, i, 0.0); setMatchNoteGain (a, i, 0.0); clearMatchNoteTarget (a, i, s); }
                else if (op == "vibrato") setMatchNoteVibrato (a, i, x);
                else if (op == "drift") setMatchNoteDrift (a, i, x);
                else if (op == "formant") setMatchNoteFormant (a, i, x);
                else if (op == "gain") setMatchNoteGain (a, i, x);
                else { bad = true; break; }
                t0 = std::min (t0, a.notes[(size_t) i].note.start); t1 = std::max (t1, a.notes[(size_t) i].note.end);
            }
            if (bad) { fail ("multi: bad item"); continue; }
            emitSpan (-1, t0, t1);
        }
        else fail ("unknown command: " + cmd);
    }
    return 0;
}
