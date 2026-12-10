#include "maxdsp/vocal/MatchCheck.h"
#include "maxdsp/vocal/HarmonicNet.h"
#include "maxdsp/vocal/PYin.h"
#include <algorithm>
#include <cmath>

namespace maxdsp::vocal
{
    namespace
    {
        // LPC residual of a whole signal (impulses.py: residual)
        std::vector<double> residual (const std::vector<float>& x, double sr)
        {
            const int order = 2 + (int) (sr / 1000.0);
            const int hop = (int) (0.02 * sr);
            const int n = (int) x.size();
            std::vector<double> win ((size_t) (2 * hop));
            for (int i = 0; i < 2 * hop; ++i) win[(size_t) i] = 0.5 - 0.5 * std::cos (2.0 * 3.14159265358979323846 * i / (2 * hop - 1));
            std::vector<double> pad ((size_t) (hop / 2 + order + n + 2 * hop), 0.0);
            for (int i = 0; i < n; ++i) pad[(size_t) (hop / 2 + order + i)] = x[(size_t) i];
            std::vector<double> out ((size_t) n, 0.0), blk ((size_t) (2 * hop)), r ((size_t) (order + 1)), a ((size_t) (order + 1)), t ((size_t) (order + 1));
            for (int s = 0; s < n; s += hop)
            {
                for (int i = 0; i < 2 * hop; ++i) blk[(size_t) i] = pad[(size_t) (s + order + i)] * win[(size_t) i];
                for (int l = 0; l <= order; ++l)
                {
                    double acc = 0; for (int i = l; i < 2 * hop; ++i) acc += blk[(size_t) i] * blk[(size_t) (i - l)];
                    r[(size_t) l] = acc;
                }
                if (r[0] < 1e-12) continue;
                r[0] *= 1.0001;
                std::fill (a.begin(), a.end(), 0.0); a[0] = 1.0;
                double err = r[0];
                for (int i = 1; i <= order; ++i)
                {
                    double acc = r[(size_t) i];
                    for (int j = 1; j < i; ++j) acc += a[(size_t) j] * r[(size_t) (i - j)];
                    const double k = -acc / err;
                    t = a;
                    for (int j = 1; j < i; ++j) a[(size_t) j] = t[(size_t) j] + k * t[(size_t) (i - j)];
                    a[(size_t) i] = k;
                    err *= 1.0 - k * k;
                }
                const int len = std::min (hop, n - s);
                const int base = s + hop / 2;               // pad index of the frame's first sample is base + order
                for (int m = 0; m < len; ++m)
                {
                    double acc = 0;
                    for (int k = 0; k <= order; ++k) acc += a[(size_t) k] * pad[(size_t) (base + order + m - k)];
                    out[(size_t) (s + m)] = acc;
                }
            }
            return out;
        }

        // events (impulses.py: events): the peaks of the residual over 9 x its surroundings; hits: every sample over
        std::vector<long> events (const std::vector<double>& res, double sr, std::vector<long>& hits, std::vector<double>* strength = nullptr)
        {
            const long n = (long) res.size();
            const long w = (long) (0.02 * sr), g = (long) (0.001 * sr);
            std::vector<double> c ((size_t) n + 1, 0.0);
            for (long i = 0; i < n; ++i) c[(size_t) i + 1] = c[(size_t) i] + res[(size_t) i] * res[(size_t) i];
            const double floorV = std::pow (10.0, -70.0 / 20.0);
            std::vector<long> ev; long lastHit = -1;
            std::vector<long> evEnd;
            for (long i = 0; i < n; ++i)
            {
                const long a = std::max (0L, i - w), b = std::min (n, i + w), ga = std::max (0L, i - g), gb = std::min (n, i + g);
                const double wide = c[(size_t) b] - c[(size_t) a], own = c[(size_t) gb] - c[(size_t) ga];
                const long cnt = (b - a) - (gb - ga);
                const double rms = std::sqrt (std::max (wide - own, 0.0) / (double) std::max (1L, cnt));
                if (std::abs (res[(size_t) i]) <= 9.0 * std::max (rms, floorV)) continue;
                hits.push_back (i);
                const double ratio = std::abs (res[(size_t) i]) / std::max (rms, floorV);
                if (! ev.empty() && i - lastHit < (long) (0.005 * sr))
                {
                    if (std::abs (res[(size_t) i]) > std::abs (res[(size_t) ev.back()])) { ev.back() = i; if (strength != nullptr) strength->back() = ratio; }
                }
                else { ev.push_back (i); if (strength != nullptr) strength->push_back (ratio); }
                lastHit = i;
            }
            return ev;
        }

        struct Step { double time, ms; };

        // rise.py: a step of >= 80 c within 250 ms between two voiced stretches of 60 ms; rise = time from 10 % to 90 %
        std::vector<Step> stepsOf (const F0Track& tr)
        {
            std::vector<Step> out;
            const size_t n = tr.frames.size();
            const double hop = tr.hopSeconds;
            const size_t w = (size_t) std::lround (0.06 / hop), k = (size_t) std::lround (0.25 / hop);
            auto med = [&] (size_t a, size_t len)
            {
                std::vector<double> v; for (size_t i = a; i < a + len; ++i) v.push_back (tr.frames[i].cents);
                std::nth_element (v.begin(), v.begin() + (long) v.size() / 2, v.end()); return v[v.size() / 2];
            };
            auto voiced = [&] (size_t a, size_t len) { for (size_t i = a; i < a + len; ++i) if (! tr.frames[i].voiced) return false; return true; };
            size_t i = 0;
            while (i + 2 * w + k < n)
            {
                if (voiced (i, w))
                {
                    const double a = med (i, w); const size_t j = i + w;
                    if (voiced (j, k) && std::abs (tr.frames[j + k - 1].cents - a) >= 80.0 && voiced (j + k - w, w) && std::abs (med (j + k - w, w) - a) >= 80.0)
                    {
                        const double b = med (j + k - w, w);
                        double pmax = -1e9; long i10 = -1, i90 = -1;
                        for (size_t q = 0; q < k; ++q)
                        {
                            const double p = (tr.frames[j + q].cents - a) / (b - a);
                            pmax = std::max (pmax, p);
                            if (i10 < 0 && p >= 0.1) i10 = (long) q;
                            if (i90 < 0 && p >= 0.9) i90 = (long) q;
                        }
                        if (pmax >= 0.9 && i10 >= 0 && i90 >= 0) out.push_back ({ tr.frames[j + (size_t) i10].time, (double) (i90 - i10) * hop * 1000.0 });
                        i = j + k; continue;
                    }
                }
                ++i;
            }
            return out;
        }
    }

    std::vector<PitchStep> pitchSteps (const F0Track& track)
    {
        std::vector<PitchStep> out;
        for (auto& st : stepsOf (track)) out.push_back ({ st.time, st.ms });
        return out;
    }

    MatchCheck checkMatch (const Signal& input, const Signal& render, double tuningCents, const std::function<bool (double)>& progress, const F0Track* inputTrack)
    {
        MatchCheck res;
        auto prog = [&] (double x) { return ! progress || progress (x); };
        if (input.samples.empty() || render.samples.empty() || input.sampleRate != render.sampleRate) return res;
        const double sr = render.sampleRate;
        const size_t n = std::min (input.samples.size(), render.samples.size());
        Signal x, y; x.sampleRate = y.sampleRate = sr;
        x.samples.assign (input.samples.begin(), input.samples.begin() + (long) n);
        y.samples.assign (render.samples.begin(), render.samples.begin() + (long) n);
        // the pitch of both, tracked as the engine's own measurements do (pYIN + the MaxF0 net, hybrid)
        PYin py;
        HarmonicNet net; net.loadBuiltIn();
        auto track = [&] (const Signal& s, double a, double b)
        {
            const auto p = py.analyse (s, [&] (double q) { return prog (a + 0.5 * (b - a) * q); });
            if (p.frames.empty()) return p;
            return neuralTrack (s, p, net, NeuralMode::hybrid, net.voicingAssist, {});
        };
        const auto tr = track (y, 0.0, 0.25);
        if (tr.frames.empty()) return res;
        res.renderCents.resize (tr.frames.size());
        for (size_t k = 0; k < tr.frames.size(); ++k) res.renderCents[k] = tr.frames[k].voiced ? tr.frames[k].cents : 0.0;
        if (! prog (0.25)) return res;
        // falsh
        {
            const size_t w = (size_t) std::lround (0.2 / tr.hopSeconds), step = std::max<size_t> (1, (size_t) std::lround (0.1 / tr.hopSeconds));
            for (size_t i = 0; i + w < tr.frames.size(); i += step)
            {
                double mean = 0, sq = 0; bool ok = true;
                for (size_t k = i; k < i + w; ++k) { if (! tr.frames[k].voiced || tr.frames[k].cents <= 0) { ok = false; break; } mean += tr.frames[k].cents; }
                if (! ok) continue;
                mean /= (double) w;
                for (size_t k = i; k < i + w; ++k) sq += (tr.frames[k].cents - mean) * (tr.frames[k].cents - mean);
                if (std::sqrt (sq / (double) w) > 15.0) continue;
                const double m = mean - tuningCents;
                const double off = m - 100.0 * std::round (m / 100.0);
                ++res.steadyStretches;
                if (std::abs (off) > 15.0) { ++res.falshStretches; res.marks.push_back ({ CheckMark::falsh, tr.frames[i].time, off, 0.0 }); }
            }
            res.falshShare = res.steadyStretches > 0 ? (double) res.falshStretches / (double) res.steadyStretches : 0.0;
        }
        // robot steps: the render's against the singer's own
        {
            const auto ti = inputTrack != nullptr ? *inputTrack : track (x, 0.25, 0.5);
            if (! prog (0.5)) return res;
            const auto sr1 = stepsOf (tr), si = stepsOf (ti);
            res.steps = (int) sr1.size();
            for (auto& s : sr1)
            {
                const Step* best = nullptr;
                for (auto& q : si) if (std::abs (q.time - s.time) <= 0.2 && (best == nullptr || std::abs (q.time - s.time) < std::abs (best->time - s.time))) best = &q;
                if (best != nullptr && s.ms < 0.5 * best->ms && best->ms - s.ms >= 8.0)
                { ++res.robots; res.marks.push_back ({ CheckMark::robot, s.time, s.ms, best->ms }); }
            }
        }
        // crackles
        {
            const auto rx = residual (x.samples, sr);
            if (! prog (0.65)) return res;
            const auto ry = residual (y.samples, sr);
            if (! prog (0.8)) return res;
            std::vector<long> hx, hy;
            events (rx, sr, hx);
            std::vector<double> strong;
            const auto ey = events (ry, sr, hy, &strong);
            const long g3 = (long) (0.003 * sr), g2 = (long) (0.002 * sr);
            for (size_t q = 0; q < ey.size(); ++q)
            {
                const long i = ey[q];
                auto it = std::lower_bound (hx.begin(), hx.end(), i);
                long dmin = 1L << 60;
                if (it != hx.end()) dmin = std::min (dmin, std::labs (*it - i));
                if (it != hx.begin()) dmin = std::min (dmin, std::labs (*(it - 1) - i));
                if (! hx.empty() && dmin <= g3) continue;
                double mx = 0;
                for (long k = std::max (0L, i - g2); k < std::min ((long) n, i + g2); ++k) mx = std::max (mx, (double) std::abs (y.samples[(size_t) k] - x.samples[(size_t) k]));
                if (mx <= 1e-4) continue;
                ++res.crackles; res.marks.push_back ({ CheckMark::crackle, (double) i / sr, 0.0, q < strong.size() ? strong[q] : 9.0 });
                if (q < strong.size() && strong[q] >= 12.0) ++res.strongCrackles;
            }
        }
        std::sort (res.marks.begin(), res.marks.end(), [] (const CheckMark& a, const CheckMark& b) { return a.time < b.time; });
        prog (1.0);
        res.ok = true;
        return res;
    }
}
