#include "maxdsp/vocal/PitchShifter.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include "pocketfft_hdronly.h"

namespace maxdsp::vocal
{
    namespace
    {
        constexpr double pi = 3.141592653589793;

        // a per-hop value at time t (seconds), linear between hops; the edge values outside
        double hopValue (const std::vector<double>& v, double hop, double t, double fallback = 0.0)
        {
            if (v.empty() || hop <= 0) return fallback;
            const double k = std::max (0.0, t / hop);
            const size_t k0 = std::min (v.size() - 1, (size_t) k), k1 = std::min (v.size() - 1, k0 + 1);
            const double x = std::clamp (k - (double) k0, 0.0, 1.0);
            return v[k0] + (v[k1] - v[k0]) * x;
        }

        // the analysed F0 at time t: between two voiced hops linear, next to an unvoiced one the nearer hop decides
        double hzAt (const PitchEdit& e, double t)
        {
            if (e.sourceHz.empty() || e.hopSeconds <= 0) return 0.0;
            const double k = std::max (0.0, t / e.hopSeconds);
            const size_t k0 = std::min (e.sourceHz.size() - 1, (size_t) k), k1 = std::min (e.sourceHz.size() - 1, k0 + 1);
            const double x = k - (double) k0, h0 = e.sourceHz[k0], h1 = e.sourceHz[k1];
            if (h0 > 0 && h1 > 0) return h0 + (h1 - h0) * std::clamp (x, 0.0, 1.0);
            if (h0 > 0 && x < 0.5) return h0;
            if (h1 > 0 && x >= 0.5) return h1;
            return 0.0;
        }

        bool protectedAt (const PitchEdit& e, double t)
        {
            if (e.protect.empty() || e.hopSeconds <= 0) return false;
            return e.protect[std::min (e.protect.size() - 1, (size_t) std::lround (std::max (0.0, t / e.hopSeconds)))];
        }

        // zero-phase low-pass (a biquad run forwards and backwards), so the pulses do not move in time
        std::vector<float> smooth (const std::vector<float>& x, double sr, double hz)
        {
            const double w0 = 2.0 * pi * std::min (hz, sr * 0.45) / sr, q = 0.7071;
            const double alpha = std::sin (w0) / (2.0 * q), cw = std::cos (w0);
            const double a0 = 1 + alpha;
            const double b0 = (1 - cw) / 2 / a0, b1 = (1 - cw) / a0, b2 = b0, a1 = -2 * cw / a0, a2 = (1 - alpha) / a0;
            std::vector<float> y (x.size());
            auto run = [&] (auto get, auto put, size_t n)
            {
                double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
                for (size_t i = 0; i < n; ++i)
                {
                    const double in = get (i), out = b0 * in + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
                    x2 = x1; x1 = in; y2 = y1; y1 = out; put (i, out);
                }
            };
            const size_t n = x.size();
            run ([&] (size_t i) { return (double) x[i]; }, [&] (size_t i, double v) { y[i] = (float) v; }, n);
            run ([&] (size_t i) { return (double) y[n - 1 - i]; }, [&] (size_t i, double v) { y[n - 1 - i] = (float) v; }, n);
            return y;
        }

        // 4-point cubic (Catmull-Rom) read of x at a fractional position
        float readAt (const std::vector<float>& x, double pos)
        {
            const long n = (long) x.size();
            const long i = (long) std::floor (pos);
            const double f = pos - (double) i;
            auto at = [&] (long k) { return k < 0 || k >= n ? 0.0f : x[(size_t) k]; };
            if (f < 1e-9) return at (i);
            const double p0 = at (i - 1), p1 = at (i), p2 = at (i + 1), p3 = at (i + 2);
            return (float) (p1 + 0.5 * f * (p2 - p0 + f * (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3 + f * (3.0 * (p1 - p2) + p3 - p0))));
        }

        // a formant shift on one grain: its spectral envelope (the line through the harmonic peaks, in dB) is moved up
        // or down by `factor`; the harmonics themselves stay where they are (the pitch does not change)
        void warpEnvelope (std::vector<double>& g, double factor, double period)
        {
            size_t N = 512;
            while (N < g.size() * 4) N *= 2;
            const size_t bins = N / 2 + 1;
            std::vector<double> x (N, 0.0);
            std::copy (g.begin(), g.end(), x.begin());
            std::vector<std::complex<double>> X (bins);
            const pocketfft::shape_t shape { N };
            const pocketfft::stride_t sr { sizeof (double) }, sc { sizeof (std::complex<double>) };
            pocketfft::r2c (shape, sr, sc, 0, pocketfft::FORWARD, x.data(), X.data(), 1.0);
            // the peaks of the harmonics (one per f0 band)
            const double hb = (double) N / std::max (2.0, period);
            std::vector<double> pb, pv;
            for (int k = 1; k * hb < (double) bins - 1; ++k)
            {
                const long lo = std::max (1L, (long) std::lround ((k - 0.5) * hb)), hi = std::min ((long) bins - 1, (long) std::lround ((k + 0.5) * hb));
                long best = lo; double bv = -1;
                for (long q = lo; q <= hi; ++q) if (std::abs (X[(size_t) q]) > bv) { bv = std::abs (X[(size_t) q]); best = q; }
                pb.push_back ((double) best); pv.push_back (std::log (bv + 1e-12));
            }
            if (pb.size() < 2) return;
            auto env = [&] (double b)
            {
                if (b <= pb.front()) return pv.front();
                if (b >= pb.back()) return pv.back();
                const size_t i = (size_t) (std::upper_bound (pb.begin(), pb.end(), b) - pb.begin());
                const double f = (b - pb[i - 1]) / std::max (1e-9, pb[i] - pb[i - 1]);
                return pv[i - 1] + (pv[i] - pv[i - 1]) * f;
            };
            for (size_t q = 0; q < bins; ++q)
                X[q] *= std::exp (std::clamp (env ((double) q / factor) - env ((double) q), -6.0, 6.0));
            pocketfft::c2r (shape, sc, sr, 0, pocketfft::BACKWARD, X.data(), x.data(), 1.0 / (double) N);
            std::copy (x.begin(), x.begin() + (long) g.size(), g.begin());
        }

        struct Marks { std::vector<double> pos; std::vector<bool> voiced; };

        Marks findMarks (const Signal& g, const PitchEdit& e, const PsolaShifter::Params& p)
        {
            Marks m;
            const long n = (long) g.samples.size();
            if (n == 0) return m;
            const double sr = g.sampleRate;
            const auto y = smooth (g.samples, sr, p.lowpassHz);
            auto voicedAt = [&] (long s)
            {
                const double t = (double) s / sr, hz = hzAt (e, t);
                return hz >= p.minHz && hz <= p.maxHz && ! protectedAt (e, t);
            };
            // voiced segments (hop resolution) and the polarity of their pulses (the sign of the skew)
            std::vector<std::pair<long, long>> seg;
            std::vector<double> pol;
            // (hop k starts at k * hop exactly: no rounding drift over a long file)
            const double hopS = e.hopSeconds * sr;
            const long hops = (long) std::ceil ((double) n / std::max (1.0, hopS));
            for (long k = 0; k < hops; ++k)
            {
                const long s0 = (long) std::lround ((double) k * hopS), s1 = std::min (n - 1, (long) std::lround ((double) (k + 1) * hopS) - 1);
                if (s0 >= n || ! voicedAt (s0)) continue;
                if (! seg.empty() && seg.back().second >= s0 - 1) seg.back().second = s1;
                else seg.push_back ({ s0, s1 });
            }
            for (auto& sg : seg)
            {
                double s3 = 0;
                for (long i = sg.first; i <= sg.second; ++i) s3 += (double) y[(size_t) i] * y[(size_t) i] * y[(size_t) i];
                pol.push_back (s3 >= 0 ? 1.0 : -1.0);
            }
            auto segOf = [&] (long s) -> int
            {
                auto it = std::upper_bound (seg.begin(), seg.end(), s, [] (long v, auto& sg) { return v < sg.first; });
                if (it == seg.begin()) return -1;
                --it;
                return s <= it->second ? (int) (it - seg.begin()) : -1;
            };
            auto nextSegStart = [&] (long s) -> long
            {
                auto it = std::upper_bound (seg.begin(), seg.end(), s, [] (long v, auto& sg) { return v < sg.first; });
                return it == seg.end() ? n : it->first;
            };

            const long uStep = std::max (1L, (long) std::lround (p.unvoicedStepSeconds * sr));
            long last = 0; bool lastV = false;
            m.pos.push_back (0); m.voiced.push_back (false);
            while (last < n - 1)
            {
                const int si = segOf (last);
                long mark = -1;
                const double hzHere = si >= 0 ? hzAt (e, (double) last / sr) : 0.0;
                if (si >= 0 && hzHere < p.minHz)
                    mark = seg[(size_t) si].second + 1;      // the last hop of the segment ends unvoiced: step out of it
                else if (si >= 0)
                {
                    const double T = sr / hzHere;
                    const double sgn = pol[(size_t) si];
                    long lo, hi;
                    if (! lastV) { lo = last + 1; hi = last + (long) std::ceil (T); }
                    else
                    {
                        const double pred = (double) last + T;
                        lo = std::max (last + (long) std::ceil (0.5 * T), (long) std::floor (pred - p.searchShare * T));
                        hi = (long) std::ceil (pred + p.searchShare * T);
                    }
                    hi = std::min (hi, seg[(size_t) si].second);
                    bool byShape = false;
                    if (lo <= hi && lastV && p.followShape)
                    {   // 2026-12-14 (user: "piq piq piq" everywhere on a voice with two similar peaks per period): the
                        // loudest peak can jump between the two, a grain then sits half a period off and the new period
                        // breaks. The next mark is where the waveform best repeats the last period (normalised
                        // correlation of one period around each), so every mark keeps the same point of the cycle.
                        const long W = std::max (8L, (long) std::lround (0.5 * T));
                        if (last - W >= 0 && hi + W < n)
                        {
                            double aa = 0;
                            for (long j = -W; j < W; j += 2) aa += (double) y[(size_t) (last + j)] * y[(size_t) (last + j)];
                            double best = -2.0; std::vector<double> cs ((size_t) (hi - lo + 1), -2.0);
                            for (long i = lo; i <= hi; ++i)
                            {
                                double ab = 0, bb = 0;
                                for (long j = -W; j < W; j += 2)
                                {
                                    const double u = y[(size_t) (last + j)], v = y[(size_t) (i + j)];
                                    ab += u * v; bb += v * v;
                                }
                                const double c = ab / std::sqrt (aa * bb + 1e-20);
                                cs[(size_t) (i - lo)] = c;
                                if (c > best) { best = c; mark = i; }
                            }
                            if (best > p.shapeMinCorr)
                            {
                                byShape = true;
                                double frac = 0.0;
                                const long k = mark - lo;
                                if (k > 0 && k + 1 < (long) cs.size())
                                {
                                    const double cm = cs[(size_t) k - 1], c0 = cs[(size_t) k], cp = cs[(size_t) k + 1], den = cm - 2.0 * c0 + cp;
                                    if (den < -1e-12) frac = std::clamp (0.5 * (cm - cp) / den, -0.5, 0.5);
                                }
                                // the lag (mark - last + frac) is between the two windows' centres; the new mark is the
                                // last one (with its fraction) plus that lag, and the next search starts from it rounded -
                                // (2026-12-14 06:2x: the first version added the fractions up from mark to mark; over a
                                // long note they drifted hundreds of samples off the pulses and the voice became a buzz)
                                const double np = m.pos.back() + (double) (mark - last) + frac;
                                m.pos.push_back (np); m.voiced.push_back (true); last = std::max (last + 1, (long) std::lround (np)); lastV = true; continue;
                            }
                            mark = -1;
                        }
                    }
                    if (lo <= hi && ! byShape)
                    {
                        double best = -1e30;
                        for (long i = lo; i <= hi; ++i) if (sgn * y[(size_t) i] > best) { best = sgn * y[(size_t) i]; mark = i; }
                    }
                    if (mark > last)
                    {   // the peak between samples (a parabola through the three around it): the grains then line up
                        // to a fraction of a sample, so the new periods do not jitter
                        double frac = 0.0;
                        if (mark > 0 && mark + 1 < n)
                        {
                            const double ym = sgn * y[(size_t) mark - 1], y0 = sgn * y[(size_t) mark], yp = sgn * y[(size_t) mark + 1];
                            const double den = ym - 2.0 * y0 + yp;
                            if (den < -1e-12) frac = std::clamp (0.5 * (ym - yp) / den, -0.5, 0.5);
                        }
                        m.pos.push_back ((double) mark + frac); m.voiced.push_back (true); last = mark; lastV = true; continue;
                    }
                    // the segment ends before another period fits: step out of it
                    mark = seg[(size_t) si].second + 1;
                }
                else
                {
                    mark = last + uStep;
                    const long ns = nextSegStart (last);
                    if (ns > last && ns < mark) mark = ns;           // start a voiced part on time
                }
                mark = std::min (mark, n - 1);
                if (mark <= last) break;
                m.pos.push_back ((double) mark); m.voiced.push_back (false);
                last = mark; lastV = false;
            }
            if (m.pos.back() < (double) (n - 1)) { m.pos.push_back ((double) (n - 1)); m.voiced.push_back (false); }
            return m;
        }
    }

    bool PitchEdit::isIdentity() const
    {
        for (double v : shiftCents) if (std::abs (v) > 1e-9) return false;
        for (double v : formantCents) if (std::abs (v) > 1e-9) return false;
        for (double v : gainDb) if (std::abs (v) > 1e-9) return false;
        if (timbre != nullptr) for (float m : timbre->mix) if (m > 0.0f) return false;
        return true;
    }

    float TimbreTrack::correctionDb (size_t k, double hz) const
    {
        if (k >= mix.size() || k >= db.size() || mix[k] <= 0.0f || db[k].empty()) return 0.0f;
        const auto& d = db[k];
        const double pos = std::clamp (hz / gridHz, 0.0, (double) d.size() - 1.0);
        const size_t i = std::min ((size_t) pos, d.size() - 1), j = std::min (i + 1, d.size() - 1);
        return mix[k] * (float) (d[i] + (d[j] - d[i]) * (pos - (double) i));
    }

    std::vector<double> PsolaShifter::pitchMarks (const Signal& guide, const PitchEdit& edit) const
    {
        return findMarks (guide, edit, params).pos;
    }

    Signal PsolaShifter::render (const Signal& input, const PitchEdit& edit)
    {
        auto m = findMarks (input, edit, params);
        return renderWithMarks (input, m.pos, m.voiced, edit);
    }

    std::vector<Signal> PsolaShifter::renderChannels (const Signal& guide, const std::vector<Signal>& channels, const PitchEdit& edit)
    {
        auto m = findMarks (guide, edit, params);
        std::vector<Signal> out;
        for (auto& c : channels) out.push_back (renderWithMarks (c, m.pos, m.voiced, edit));
        return out;
    }

    Signal PsolaShifter::renderWithMarks (const Signal& in, const std::vector<double>& pos, const std::vector<bool>& vm, const PitchEdit& e) const
    {
        Signal out;
        out.sampleRate = in.sampleRate;
        const long n = (long) in.samples.size();
        out.samples.assign ((size_t) n, 0.0f);
        if (n == 0 || pos.size() < 2) { out.samples = in.samples; return out; }
        if (e.isIdentity()) { out.samples = in.samples; return out; }
        const double sr = in.sampleRate;
        const size_t M = pos.size();
        std::vector<double> acc ((size_t) n, 0.0), wsum ((size_t) n, 0.0);
        std::vector<char> moved ((size_t) n, 0), kept ((size_t) n, 0);   // a moved / an unchanged grain reaches this sample

        // A voiced stretch (a run of voiced marks) is either all PSOLA or all left bit for bit. Before 2026-12-11 the
        // switch was per grain: inside one sung phrase a note left as sung (shift exactly 0) next to a moved one made
        // the grains jump between "read at the mark" and "read at the output time" - two copies up to half a period
        // apart overlapping for one grain: a 20 ms rough blip the user heard as crackling on song 3 (~30 per minute,
        // most of them where the shift returns to 0 inside a phrase). Now a stretch with any move is PSOLA all
        // through (r = 1 where unchanged), and the bit-exact path only meets PSOLA at unvoiced marks.
        std::vector<char> segMoved (M, 0);
        for (size_t q = 0; q < M;)
        {
            if (! vm[q]) { ++q; continue; }
            size_t q1 = q; bool any = false;
            while (q1 < M && vm[q1])
            {
                const double tq = pos[q1] / sr;
                if (std::abs (hopValue (e.shiftCents, e.hopSeconds, tq)) > 1e-3 || std::abs (hopValue (e.formantCents, e.hopSeconds, tq)) > 1e-3) any = true;
                ++q1;
            }
            for (size_t j = q; j < q1; ++j) segMoved[j] = any;
            q = q1;
        }
        std::vector<double> grain, weight;
        double ts = 0.0;
        size_t k = 0;
        for (;;)
        {
            while (k + 1 < M && std::abs (pos[k + 1] - ts) <= std::abs (pos[k] - ts)) ++k;
            const double a = pos[k];
            const double R = k + 1 < M ? pos[k + 1] - a : a - pos[k - 1];
            const double L = k > 0 ? a - pos[k - 1] : R;
            const double t = ts / sr;
            double r = 1.0, fr = 1.0;
            if (vm[k])
            {
                r = std::pow (2.0, std::clamp (hopValue (e.shiftCents, e.hopSeconds, t), -2400.0, 2400.0) / 1200.0);
                fr = std::pow (2.0, std::clamp (hopValue (e.formantCents, e.hopSeconds, t), -1200.0, 1200.0) / 1200.0);
            }
            const bool same = ! (vm[k] && segMoved[k]);
            // a lower pitch places the grains further apart: they are made longer so they still overlap
            const double widen = std::clamp (1.0 / r, 1.0, params.lowerWiden) * (r < 1.0 ? std::pow (r, params.lowerShrinkPower) : 1.0);
            const double hl = L * widen, hr = R * widen;
            const long n0 = std::max (0L, (long) std::ceil (ts - hl)), n1 = std::min (n - 1, (long) std::floor (ts + hr));
            grain.clear(); weight.clear();
            for (long i = n0; i <= n1; ++i)
            {
                const double tau = (double) i - ts;
                const double w = tau < 0 ? 0.5 + 0.5 * std::cos (pi * tau / hl) : 0.5 + 0.5 * std::cos (pi * tau / hr);
                // unchanged here: read the input at the output time itself (no shift in time at a voicing edge)
                grain.push_back (w * readAt (in.samples, (same ? ts : a) + tau));
                weight.push_back (w);
            }
            if (std::abs (fr - 1.0) > 1e-6) warpEnvelope (grain, fr, 0.5 * (L + R));
            for (long i = n0; i <= n1; ++i)
            {
                acc[(size_t) i] += grain[(size_t) (i - n0)]; wsum[(size_t) i] += weight[(size_t) (i - n0)];
                if (weight[(size_t) (i - n0)] > 1e-6) (same ? kept : moved)[(size_t) i] = 1;
            }
            if (ts >= (double) (n - 1)) break;          // the grain on the last sample is placed: done
            if (same)
            {   // unchanged here: the next grain sits exactly on the next mark, so the grains sum back to the input
                double next = (double) (n - 1);
                for (size_t q = k; q < M; ++q) if (pos[q] > ts + 0.5) { next = pos[q]; break; }
                ts = next;
            }
            else
            {
                // the new period from the analysed F0 (smooth), not from the mark distances (they move by fractions)
                const double hz = hzAt (e, a / sr);
                const double period = hz > 0 ? std::clamp (sr / hz, 0.5 * std::min (L, R), 2.0 * std::max (L, R)) : 0.5 * (L + R);
                double next = ts + period / r;
                // the moved part ends (an unvoiced / protected mark comes): land on that mark exactly, so nothing
                // after it is left half covered
                for (size_t q = k; q < M; ++q)
                    if (pos[q] > ts + 0.5) { if (! vm[q]) next = std::min (next, (double) pos[q]); break; }
                ts = std::min ((double) (n - 1), next);
            }
        }
        for (long i = 0; i < n; ++i) acc[(size_t) i] /= std::max (wsum[(size_t) i], 0.25);
        // short holes between moved grains (a lowered pitch spaces them apart) belong to the moved part
        {
            const long maxHole = (long) (0.03 * sr);
            long lastMoved = -1;
            for (long i = 0; i < n; ++i)
                if (moved[(size_t) i])
                {
                    if (lastMoved >= 0 && i - lastMoved > 1 && i - lastMoved <= maxHole)
                        for (long j = lastMoved + 1; j < i; ++j) if (! kept[(size_t) j]) moved[(size_t) j] = 1;
                    lastMoved = i;
                }
        }
        // level: overlap-add changes the loudness with the grain density (higher = more grains per second); where the
        // pitch was moved, the short-time level (20 ms RMS) is brought back to the input's, then the asked gain applied
        {
            const long win = std::max (8L, (long) std::lround (0.02 * sr));
            std::vector<double> ci ((size_t) n + 1, 0.0), co ((size_t) n + 1, 0.0);
            for (long i = 0; i < n; ++i)
            {
                ci[(size_t) i + 1] = ci[(size_t) i] + (double) in.samples[(size_t) i] * in.samples[(size_t) i];
                co[(size_t) i + 1] = co[(size_t) i] + acc[(size_t) i] * acc[(size_t) i];
            }
            // the correction where moved grains reach (smoothed forwards and backwards, 3 ms); exactly 1 elsewhere,
            // so what was not moved (unvoiced, sibilants, untouched notes) stays bit for bit
            std::vector<double> gain ((size_t) n, 1.0);
            for (long i = 0; i < n; ++i)
            {
                if (! moved[(size_t) i]) continue;
                const long a = std::max (0L, i - win / 2), b = std::min (n, i + win / 2);
                const double ei = ci[(size_t) b] - ci[(size_t) a], eo = co[(size_t) b] - co[(size_t) a];
                if (eo > 1e-12 && ei > 1e-12) gain[(size_t) i] = std::clamp (std::sqrt (ei / eo), 0.25, 4.0);
            }
            const double coef = std::exp (-1.0 / (0.003 * sr));
            for (int pass = 0; pass < 2; ++pass)
            {
                double gs = 1.0;
                for (long j = 0; j < n; ++j)
                {
                    const long i = pass == 0 ? j : n - 1 - j;
                    if (! moved[(size_t) i]) { gs = 1.0; continue; }
                    gs = gain[(size_t) i] + (gs - gain[(size_t) i]) * coef;
                    gain[(size_t) i] = gs;
                }
            }
            // Edges (2026-12-11): where a moved stretch meets an unchanged one (the end of a voiced part, a note left as
            // sung), the last moved grain and the first unchanged one overlap with up to half a period between their
            // waveforms - the click the check found at every voicing end of the user's excerpt (5 of 5). There the
            // output now crossfades over 6 ms from the moved grains to the input itself, and the overlap zone is the
            // input: only "pure" moved samples (reached by moved grains and no unchanged one) carry the PSOLA output.
            std::vector<char> pure ((size_t) n, 0);
            for (long i = 0; i < n; ++i) pure[(size_t) i] = moved[(size_t) i] && ! kept[(size_t) i];
            const long F = std::max (8L, (long) std::lround (params.edgeFadeSeconds * sr));
            std::vector<long> dl ((size_t) n, 0), dr ((size_t) n, 0);
            { long last = -(1L << 40); for (long i = 0; i < n; ++i) { if (! pure[(size_t) i]) last = i; dl[(size_t) i] = i - last; } }
            { long nxt = (1L << 40); for (long i = n - 1; i >= 0; --i) { if (! pure[(size_t) i]) nxt = i; dr[(size_t) i] = nxt - i; } }
            for (long i = 0; i < n; ++i)
            {
                double m = 0.0;
                if (pure[(size_t) i])
                {
                    const double q = std::min (1.0, (double) std::min (dl[(size_t) i], dr[(size_t) i]) / (double) F);
                    m = q * q * (3.0 - 2.0 * q);
                }
                const double gdb = hopValue (e.gainDb, e.hopSeconds, (double) i / sr);
                const double v = m >= 1.0 ? acc[(size_t) i] * gain[(size_t) i]
                               : m <= 0.0 ? (double) in.samples[(size_t) i]
                               : m * acc[(size_t) i] * gain[(size_t) i] + (1.0 - m) * (double) in.samples[(size_t) i];
                out.samples[(size_t) i] = (float) (v * (std::abs (gdb) > 1e-9 ? std::pow (10.0, gdb / 20.0) : 1.0));
            }
        }
        return out;
    }
}
