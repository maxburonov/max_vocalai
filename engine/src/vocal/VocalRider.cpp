#include "maxdsp/vocal/VocalRider.h"
#include "maxdsp/vocal/Notes.h"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace maxdsp::vocal
{
    namespace
    {
        std::vector<float> levelsOf (const Signal& s, double hop, std::vector<float>* peaks)
        {
            const double sr = s.sampleRate;
            const size_t len = s.samples.size();
            const size_t n = (size_t) (len / (hop * sr)) + 1;
            std::vector<double> cum (len + 1, 0.0);
            for (size_t i = 0; i < len; ++i) cum[i + 1] = cum[i] + (double) s.samples[i] * s.samples[i];
            const long half = std::max<long> (1, std::lround (0.015 * sr));
            std::vector<float> out (n);
            if (peaks) peaks->assign (n, 0.0f);
            for (size_t k = 0; k < n; ++k)
            {
                const long c = std::lround ((double) k * hop * sr);
                const long i0 = std::max<long> (0, c - half), i1 = std::min<long> ((long) len, c + half);
                const double ms = i1 > i0 ? (cum[(size_t) i1] - cum[(size_t) i0]) / (double) (i1 - i0) : 0.0;
                out[k] = (float) (10.0 * std::log10 (ms + 1e-12));
                if (peaks)
                {
                    const long p0 = std::max<long> (0, c - (long) (hop * sr)), p1 = std::min<long> ((long) len, c + (long) (hop * sr) + 1);
                    float p = 0;
                    for (long i = p0; i < p1; ++i) p = std::max (p, std::abs (s.samples[(size_t) i]));
                    (*peaks)[k] = p;
                }
            }
            return out;
        }

        double medianOf (std::vector<double> v) { if (v.empty()) return -200.0; std::sort (v.begin(), v.end()); return v[v.size() / 2]; }

        double noteLevel (const std::vector<float>& lv, int k0, int k1, double hop)
        {
            const int cut = (int) std::lround (0.04 / hop);
            int a = k0, b = k1;
            if (k1 - k0 >= 2 * cut + 4) { a += cut; b -= cut; }
            std::vector<double> v;
            for (int k = std::max (0, a); k <= b && k < (int) lv.size(); ++k) v.push_back (lv[(size_t) k]);
            return medianOf (v);
        }

        // the median of values with weights
        double weightedMedian (std::vector<std::pair<double, double>> vw)
        {
            if (vw.empty()) return -200.0;
            std::sort (vw.begin(), vw.end());
            double tot = 0; for (auto& p : vw) tot += p.second;
            double acc = 0;
            for (auto& p : vw) { acc += p.second; if (acc >= tot * 0.5) return p.first; }
            return vw.back().first;
        }
    }

    RiderAnalysis prepareRider (const Signal& guide, const std::vector<RiderNote>& notes, double hopSeconds)
    {
        RiderAnalysis a;
        a.sampleRate = guide.sampleRate;
        a.lengthSeconds = guide.durationSeconds();
        a.hopSeconds = hopSeconds;
        if (guide.samples.empty()) return a;
        a.levelDb = levelsOf (guide, a.hopSeconds, &a.peak);
        { auto v = a.levelDb; std::sort (v.begin(), v.end()); a.noiseFloorDb = std::max (-100.0, (double) v[v.size() / 20]); }
        a.notes = notes;
        return a;
    }

    RiderAnalysis analyseRider (const Signal& guide, const std::function<bool (double)>& progress)
    {
        if (guide.samples.empty()) return {};
        PYin pyin;
        const auto track = pyin.analyse (guide, progress);
        auto a = prepareRider (guide, {}, track.hopSeconds);
        for (auto& n : splitNotes (track))
        {
            RiderNote r;
            r.t0 = n.start; r.t1 = n.end;
            r.levelDb = noteLevel (a.levelDb, n.firstFrame, n.lastFrame, a.hopSeconds);
            r.rideable = (n.end - n.start) >= RiderSettings{}.minNoteSeconds && r.levelDb > a.noiseFloorDb + 10.0;
            a.notes.push_back (r);
        }
        return a;
    }

    void decideRider (RiderAnalysis& a, const RiderSettings& s)
    {
        std::vector<std::pair<double, double>> all;
        for (auto& n : a.notes)
        {
            n.rideable = (n.t1 - n.t0) >= s.minNoteSeconds && n.levelDb > a.noiseFloorDb + 10.0;
            if (n.rideable) all.push_back ({ n.levelDb, n.t1 - n.t0 });
        }
        a.globalDb = weightedMedian (all);
        for (auto& n : a.notes)
        {
            n.targetDb = n.levelDb; n.autoGainDb = 0.0;
            if (! n.rideable) continue;
            const double c = 0.5 * (n.t0 + n.t1);
            std::vector<std::pair<double, double>> loc;
            for (auto& m : a.notes)
                if (m.rideable && std::abs (0.5 * (m.t0 + m.t1) - c) <= 0.5 * s.phraseSeconds) loc.push_back ({ m.levelDb, m.t1 - m.t0 });
            const double local = weightedMedian (loc);
            n.targetDb = (1.0 - s.keepPhrases) * a.globalDb + s.keepPhrases * local;
            n.autoGainDb = std::clamp (s.amount * (n.targetDb - n.levelDb), -s.maxGainDb, s.maxGainDb);
        }
    }

    std::vector<float> riderGainDb (const RiderAnalysis& a, const RiderSettings& s)
    {
        const size_t N = a.levelDb.size();
        std::vector<float> g (N, 0.0f);
        if (N == 0) return g;
        const double hop = a.hopSeconds;
        // the control points: (time, gain) - flat over each ridden note, linear through a short gap, back to 0 across a long pause
        std::vector<std::pair<double, double>> pts;
        std::vector<const RiderNote*> ns;
        for (auto& n : a.notes) if (n.rideable) ns.push_back (&n);
        if (ns.empty()) return g;
        auto limit = [] (double x) { return std::clamp (x, -12.0, 12.0); };
        pts.push_back ({ ns[0]->t0 - 0.16, 0.0 }); pts.push_back ({ ns[0]->t0 - 0.06, limit (ns[0]->gainDb()) });
        for (size_t i = 0; i < ns.size(); ++i)
        {
            const double gi = limit (ns[i]->gainDb());
            pts.push_back ({ ns[i]->t0, gi }); pts.push_back ({ ns[i]->t1, gi });
            if (i + 1 < ns.size())
            {
                const double gap = ns[i + 1]->t0 - ns[i]->t1, gj = limit (ns[i + 1]->gainDb());
                if (gap > 0.4) { pts.push_back ({ ns[i]->t1 + 0.06, gi }); pts.push_back ({ ns[i]->t1 + 0.16, 0.0 }); pts.push_back ({ ns[i + 1]->t0 - 0.16, 0.0 }); pts.push_back ({ ns[i + 1]->t0 - 0.06, gj }); }
            }
        }
        pts.push_back ({ ns.back()->t1 + 0.06, limit (ns.back()->gainDb()) }); pts.push_back ({ ns.back()->t1 + 0.16, 0.0 });
        std::vector<double> raw (N, 0.0);
        {
            size_t p = 0;
            for (size_t k = 0; k < N; ++k)
            {
                const double t = (double) k * hop;
                while (p + 1 < pts.size() && pts[p + 1].first <= t) ++p;
                if (t <= pts.front().first || p + 1 >= pts.size()) { raw[k] = 0.0; continue; }
                const double f = (t - pts[p].first) / std::max (1e-9, pts[p + 1].first - pts[p].first);
                raw[k] = pts[p].second + std::clamp (f, 0.0, 1.0) * (pts[p + 1].second - pts[p].second);
            }
        }
        // never raise what is not a ridden note's body: gaps, consonants, breaths (only lowered with the notes); quiet frames little by little
        std::vector<char> body (N, 0);
        for (auto* n : ns) for (long k = std::lround (n->t0 / hop); k <= std::lround (n->t1 / hop) && k < (long) N; ++k) if (k >= 0) body[(size_t) k] = 1;
        for (size_t k = 0; k < N; ++k)
        {
            if (raw[k] > 0.0)
            {
                if (! body[k]) raw[k] = 0.0;
                else raw[k] *= std::clamp ((a.levelDb[k] - (a.noiseFloorDb + 6.0)) / 10.0, 0.0, 1.0);
            }
        }
        // smoothing (Hann)
        const int L = std::max (1, (int) std::lround (s.smoothSeconds / hop / 2.0));
        std::vector<double> w ((size_t) (2 * L + 1));
        double ws = 0;
        for (int i = -L; i <= L; ++i) { w[(size_t) (i + L)] = 0.5 + 0.5 * std::cos (M_PI * i / (L + 1.0)); ws += w[(size_t) (i + L)]; }
        std::vector<double> sm (N, 0.0);
        for (size_t k = 0; k < N; ++k)
        {
            double acc = 0;
            for (int i = -L; i <= L; ++i) { const long q = std::clamp<long> ((long) k + i, 0, (long) N - 1); acc += w[(size_t) (i + L)] * raw[(size_t) q]; }
            sm[k] = acc / ws;
        }
        // no clipping: a boosted hop's peak stays under 0.99 (the smallest limit over +- 2 hops)
        for (size_t k = 0; k < N; ++k)
        {
            double lim = 1e9;
            for (long q = (long) k - 2; q <= (long) k + 2; ++q)
            {
                const size_t j = (size_t) std::clamp<long> (q, 0, (long) N - 1);
                if (a.peak[j] > 1e-4) lim = std::min (lim, 20.0 * std::log10 (0.99 / a.peak[j]));
            }
            g[k] = (float) std::min (sm[k], std::max (lim, 0.0));
        }
        return g;
    }

    std::vector<Signal> renderRider (const std::vector<Signal>& channels, const RiderAnalysis& a, const RiderSettings& s)
    {
        const auto g = riderGainDb (a, s);
        std::vector<Signal> out = channels;
        if (g.empty()) return out;
        std::vector<double> amp (g.size());
        for (size_t k = 0; k < g.size(); ++k) amp[k] = std::pow (10.0, g[k] / 20.0);
        for (auto& c : out)
        {
            const double per = a.hopSeconds * c.sampleRate;
            for (size_t i = 0; i < c.samples.size(); ++i)
            {
                const double x = (double) i / per;
                const size_t k0 = std::min (amp.size() - 1, (size_t) x), k1 = std::min (amp.size() - 1, k0 + 1);
                const double f = x - (double) k0;
                c.samples[i] = (float) (c.samples[i] * (amp[k0] + (amp[k1] - amp[k0]) * f));
            }
        }
        return out;
    }

    RiderStats measureRider (const RiderAnalysis& a, const Signal& rendered)
    {
        RiderStats st;
        st.notes = (int) a.notes.size();
        const auto lv = levelsOf (rendered, a.hopSeconds, nullptr);
        std::vector<double> before, after;
        double sumAbs = 0;
        for (auto& n : a.notes)
        {
            if (! n.rideable) continue;
            ++st.rideable;
            const double g = std::abs (n.gainDb());
            if (g >= 0.3) ++st.moved;
            sumAbs += g; st.maxAbsGainDb = std::max (st.maxAbsGainDb, g);
            before.push_back (n.levelDb);
            after.push_back (noteLevel (lv, (int) std::lround (n.t0 / a.hopSeconds), (int) std::lround (n.t1 / a.hopSeconds), a.hopSeconds));
        }
        auto sd = [] (const std::vector<double>& v)
        {
            if (v.size() < 2) return 0.0;
            const double m = std::accumulate (v.begin(), v.end(), 0.0) / v.size();
            double q = 0; for (double x : v) q += (x - m) * (x - m);
            return std::sqrt (q / v.size());
        };
        st.spreadBeforeDb = sd (before); st.spreadAfterDb = sd (after);
        st.meanAbsGainDb = st.rideable ? sumAbs / st.rideable : 0.0;
        return st;
    }
}
