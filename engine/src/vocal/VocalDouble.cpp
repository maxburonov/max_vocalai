#include "maxdsp/vocal/VocalDouble.h"
#include "maxdsp/vocal/Notes.h"
#include "maxdsp/vocal/PitchShifter.h"
#include "maxdsp/vocal/Units.h"
#include "maxdsp/vocal/VocalMatch.h"
#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>

namespace maxdsp::vocal
{
    DoubleAnalysis analyseDouble (const Signal& guide, const std::function<bool (double)>& progress)
    {
        DoubleAnalysis a;
        a.guide = guide;
        if (guide.samples.empty()) return a;
        PYin pyin;
        a.track = pyin.analyse (guide, progress);
        repairTrack (a.track);
        a.hz.assign (a.track.frames.size(), 0.0);
        for (size_t k = 0; k < a.hz.size(); ++k) if (a.track.frames[k].voiced) a.hz[k] = centsToHz (a.track.frames[k].cents);
        for (auto& n : splitNotes (a.track)) a.notes.push_back ({ n.firstFrame, n.lastFrame, n.start, n.end });
        return a;
    }

    double doublePan (int copies, int index)
    {
        static const double p1[] = { 1.0 };
        static const double p2[] = { -1.0, 1.0 };
        static const double p3[] = { -1.0, 1.0, 0.0 };
        return copies <= 1 ? p1[0] : copies == 2 ? p2[std::clamp (index, 0, 1)] : p3[std::clamp (index, 0, 2)];
    }

    Signal makeDoubleCopy (const DoubleAnalysis& a, const DoubleSettings& s, int index)
    {
        Signal out = a.guide;
        if (a.notes.empty()) return out;
        std::mt19937 rng (s.seed * 7919u + (unsigned) index * 104729u + 13u);
        std::normal_distribution<double> N01 (0.0, 1.0);
        auto draw = [&] (double range, double bias = 0.0) { return std::clamp (bias + 0.5 * range * N01 (rng), -range, range); };
        const double hop = a.track.hopSeconds;
        const size_t n = a.track.frames.size();
        const double side = (index % 2 == 0 ? -1.0 : 1.0);      // the copies lean to opposite sides of the main voice (pitch, timing)

        PitchEdit e;
        e.hopSeconds = hop;
        e.sourceHz = a.hz;
        e.shiftCents.assign (n, 0.0); e.formantCents.assign (n, 0.0); e.gainDb.assign (n, 0.0); e.protect.assign (n, false);
        const double f1 = 0.31 + 0.1 * (std::uniform_real_distribution<double> (0, 1) (rng)), f2 = 0.77 + 0.2 * (std::uniform_real_distribution<double> (0, 1) (rng));
        const double ph1 = 6.2831853 * std::uniform_real_distribution<double> (0, 1) (rng), ph2 = 6.2831853 * std::uniform_real_distribution<double> (0, 1) (rng);
        const int rmp = 4;
        std::vector<double> d0;        // each note's timing offset (seconds)
        for (auto& nt : a.notes)
        {
            const double pc = draw (s.pitchCents, side * 0.3 * s.pitchCents), fm = draw (s.formantCents), gd = draw (s.levelDb);
            d0.push_back (draw (s.timingMs, side * 0.35 * s.timingMs) / 1000.0);
            const int k0 = std::max (0, nt.first), k1 = std::min (nt.last, (int) n - 1);
            for (int k = k0; k <= k1; ++k)
            {
                const double w = std::min ({ 1.0, (double) (k - k0 + 1) / rmp, (double) (k1 - k + 1) / rmp });
                const double t = k * hop;
                const double wander = 0.25 * s.pitchCents * 0.5 * (std::sin (6.2831853 * f1 * t + ph1) + std::sin (6.2831853 * f2 * t + ph2));
                e.shiftCents[(size_t) k] = w * std::clamp (pc + wander, -s.pitchCents, s.pitchCents);
                e.formantCents[(size_t) k] = w * fm;
                e.gainDb[(size_t) k] = w * gd;
            }
        }
        // pitch, formants, level: the PSOLA shifter (unvoiced stretches pass as they are)
        PsolaShifter psola;
        if (! e.isIdentity()) out = psola.render (a.guide, e);

        // timing: the note starts moved (the time warp stretches the stretches between them, at most 0.8x..1.25x)
        std::vector<TimingAnchor> anchors;
        double pf = 0.0, pt = 0.0;
        for (size_t i = 0; i < a.notes.size(); ++i)
        {
            const double from = a.notes[i].start;
            if (from - pf < 0.05) continue;                      // a start right after the last one (a glide) rides with it
            double to = from + d0[i];
            const double dd = from - pf;
            to = std::clamp (to, pt + 0.8 * dd, pt + 1.25 * dd);
            anchors.push_back ({ from, to, 0.0, (int) i });
            pf = from; pt = to;
        }
        if (! anchors.empty()) out = timeWarp (out, { out }, anchors)[0];
        return out;
    }

    DoubleMix mixDouble (const std::vector<Signal>& main, const std::vector<Signal>& copies, const DoubleSettings& s)
    {
        DoubleMix m;
        const size_t len = main.empty() ? 0 : main[0].samples.size();
        const double sr = main.empty() ? 44100.0 : main[0].sampleRate;
        Signal L, R, cL, cR;
        for (auto* x : { &L, &R, &cL, &cR }) { x->sampleRate = sr; x->samples.assign (len, 0.0f); }
        for (size_t i = 0; i < len; ++i)
        {
            L.samples[i] = main[0].samples[i];
            R.samples[i] = main.size() > 1 ? main[1].samples[i] : main[0].samples[i];
        }
        const double g = std::pow (10.0, s.copyLevelDb / 20.0);
        for (size_t c = 0; c < copies.size(); ++c)
        {
            const double pan = std::clamp (doublePan ((int) copies.size(), (int) c) * s.width, -1.0, 1.0);
            const double th = (pan + 1.0) * M_PI / 4.0;
            // equal power; a copy in the middle (3rd of three) a little lower
            const double lv = g * (copies.size() == 3 && c == 2 ? 0.7 : 1.0);
            const double gl = lv * std::cos (th) * std::sqrt (2.0), gr = lv * std::sin (th) * std::sqrt (2.0);
            const size_t m2 = std::min (len, copies[c].samples.size());
            for (size_t i = 0; i < m2; ++i) { cL.samples[i] += (float) (gl * copies[c].samples[i] * 0.7071); cR.samples[i] += (float) (gr * copies[c].samples[i] * 0.7071); }
        }
        for (size_t i = 0; i < len; ++i) { L.samples[i] += cL.samples[i]; R.samples[i] += cR.samples[i]; }
        m.withMain = { L, R };
        m.copiesOnly = { cL, cR };
        return m;
    }

    DoubleStats measureDouble (const DoubleAnalysis& a, const Signal& copy)
    {
        DoubleStats st;
        const auto& x = a.guide.samples; const auto& y = copy.samples;
        const double sr = a.guide.sampleRate;
        const size_t m = std::min (x.size(), y.size());
        // correlation of the whole signals
        { double xy = 0, xx = 0, yy = 0; for (size_t i = 0; i < m; ++i) { xy += (double) x[i] * y[i]; xx += (double) x[i] * x[i]; yy += (double) y[i] * y[i]; } st.correlation = xy / std::sqrt (xx * yy + 1e-30); }
        // the copy's pitch track, note by note (median of the voiced frames inside the main voice's note)
        auto envelope = [&] (const std::vector<float>& z)
        {
            const long blk = (long) std::lround (sr * 0.001), sm = 5;      // 1 ms steps, 5 ms smoothing
            std::vector<double> raw ((m / (size_t) blk) + 1, 0.0), out (raw.size(), 0.0);
            for (size_t i = 0; i < m; ++i) raw[i / (size_t) blk] += std::abs (z[i]);
            for (size_t k = 0; k < raw.size(); ++k) { double acc = 0; int c = 0; for (long q = (long) k - sm / 2; q <= (long) k + sm / 2; ++q) if (q >= 0 && q < (long) raw.size()) { acc += raw[(size_t) q]; ++c; } out[k] = acc / c; }
            return out;
        };
        const auto env_x = envelope (x), env_y = envelope (y);
        PYin pyin; auto tr = pyin.analyse (copy); repairTrack (tr);
        double sumT = 0, sumP = 0;
        for (auto& nt : a.notes)
        {
            if (nt.end - nt.start < 0.25) continue;
            // timing: the lag (+-40 ms) at which the copy's 1 ms envelope best follows the main voice's, over the note and 30 ms around it
            // (the signal itself repeats every period and would give a lag modulo the period)
            const long e0 = std::max<long> (0, (long) ((nt.start - 0.03) * 1000.0)), e1 = std::min<long> ((long) (nt.end * 1000.0) + 30, (long) env_x.size() - 41);
            if (e1 - e0 < 100 || e0 < 41) continue;
            double best = -1e30; long bl = 0;
            for (long lag = -40; lag <= 40; ++lag)
            {
                double mx = 0, my = 0; const long cnt = e1 - e0;
                for (long i = e0; i < e1; ++i) { mx += env_x[(size_t) i]; my += env_y[(size_t) (i + lag)]; }
                mx /= cnt; my /= cnt;
                double c = 0, vx = 0, vy = 0;
                for (long i = e0; i < e1; ++i) { const double dx = env_x[(size_t) i] - mx, dy = env_y[(size_t) (i + lag)] - my; c += dx * dy; vx += dx * dx; vy += dy * dy; }
                c /= std::sqrt (vx * vy + 1e-30);
                if (c > best) { best = c; bl = lag; }
            }
            // pitch
            std::vector<double> pa, pb;
            for (int k = nt.first + 6; k <= nt.last - 6 && k < (int) a.track.frames.size() && k < (int) tr.frames.size(); ++k)
                if (a.track.frames[(size_t) k].voiced && tr.frames[(size_t) k].voiced) { pa.push_back (a.track.frames[(size_t) k].cents); pb.push_back (tr.frames[(size_t) k].cents); }
            if (pa.size() < 10) continue;
            std::vector<double> d; for (size_t i = 0; i < pa.size(); ++i) d.push_back (pb[i] - pa[i]);
            std::sort (d.begin(), d.end());
            const double dc = d[d.size() / 2];
            const double dt = (double) bl;
            st.maxTimingMs = std::max (st.maxTimingMs, std::abs (dt)); sumT += std::abs (dt);
            st.maxPitchCents = std::max (st.maxPitchCents, std::abs (dc)); sumP += std::abs (dc);
            ++st.notesMeasured;
        }
        if (st.notesMeasured) { st.meanAbsTimingMs = sumT / st.notesMeasured; st.meanAbsPitchCents = sumP / st.notesMeasured; }
        return st;
    }
}
