#include "maxdsp/vocal/VocalMatch.h"
#include "maxdsp/vocal/HarmonicNet.h"
#include "maxdsp/vocal/MatchCheck.h"
#include "maxdsp/vocal/Units.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numeric>
#include "pocketfft_hdronly.h"

namespace
{
    // research switches (environment variables) exist only in the research build (maxdsp/CMakeLists.txt defines
    // MAXVOCAL_RESEARCH for the tools); the app always uses the measured defaults
    const char* researchEnv (const char* name)
    {
#ifdef MAXVOCAL_RESEARCH
        return std::getenv (name);
#else
        (void) name; return nullptr;
#endif
    }

    // the pitch a stretch of a note is heard at (v14 part 2, after the published finding that a note's heard pitch is
    // set by its steady part, not by its average or median - docs/match_reference_study.md): the slow curve (the mean
    // over +-80 ms, one vibrato period) weighted by how steady it is - half weight where it moves 100 c a second.
    // NaN for stretches under 160 ms (the caller keeps its median).
    double steadyCentre (const std::vector<double>& cents, double hopSeconds)
    {
        const int L = (int) cents.size();
        const int h = std::max (1, (int) std::lround (0.08 / hopSeconds));
        if (L < 2 * h) return std::nan ("");
        std::vector<double> slow ((size_t) L);
        for (int i = 0; i < L; ++i)
        {
            double sum = 0; int c = 0;
            for (int j = std::max (0, i - h); j <= std::min (L - 1, i + h); ++j) { sum += cents[(size_t) j]; ++c; }
            slow[(size_t) i] = sum / c;
        }
        double sw = 0, sc = 0;
        for (int i = 0; i < L; ++i)
        {
            const int i0 = std::max (0, i - 1), i1 = std::min (L - 1, i + 1);
            const double slope = (slow[(size_t) i1] - slow[(size_t) i0]) / ((i1 - i0) * hopSeconds) / 100.0;
            const double w = 1.0 / (1.0 + slope * slope);
            sw += w; sc += w * slow[(size_t) i];
        }
        return sc / sw;
    }
}

namespace maxdsp::vocal
{
    namespace
    {
        constexpr double pi = 3.141592653589793;
        #include "VocalMatchWeights.inc"     // the trained note model (tools/vocalmatch/train.py writes it)

        // ---------------------------------------------------------------- features for the alignment (10 ms)
        struct AlignFrames
        {
            static constexpr int nCep = 12;
            int n = 0;
            std::vector<float> cep;          // [n x nCep], each coefficient mean 0 / std 1 over the take
            std::vector<float> onset;        // rise of the level (dB per frame, >= 0, scaled)
            std::vector<float> cents;        // 0 = unvoiced
            std::vector<float> move;         // the pitch's movement over 60 ms (cents; 0 where unvoiced): a melody's shape,
                                             // the same in a harmony line or another octave
            int embDim = 0;                  // content features (what is sung, not who sings it), unit length per frame
            std::vector<float> emb;          // [n x embDim]; empty = not available
        };

        // content features onto the 10 ms frames (nearest row), each frame unit length; silence frames stay zero
        void attachContent (AlignFrames& a, const ContentFeatures* cf)
        {
            if (cf == nullptr || cf->dim <= 0 || cf->rows() == 0) return;
            a.embDim = cf->dim;
            a.emb.assign ((size_t) a.n * (size_t) cf->dim, 0.0f);
            for (int f = 0; f < a.n; ++f)
            {
                const int r = std::min (cf->rows() - 1, (int) std::floor (f * 0.010 / cf->frameSeconds));
                const float* src = cf->data.data() + (size_t) r * (size_t) cf->dim;
                double nn = 0; for (int d = 0; d < cf->dim; ++d) nn += (double) src[d] * src[d];
                const float g = nn > 1e-12 ? (float) (1.0 / std::sqrt (nn)) : 0.0f;
                float* dst = a.emb.data() + (size_t) f * (size_t) cf->dim;
                for (int d = 0; d < cf->dim; ++d) dst[d] = src[d] * g;
            }
        }

        AlignFrames alignFrames (const Signal& s, const F0Track& t)
        {
            constexpr int nCep = AlignFrames::nCep;
            AlignFrames a;
            const double sr = s.sampleRate;
            const int hop = std::max (1, (int) std::lround (sr * 0.010));
            int win = 512; while (win < sr * 0.025) win *= 2;
            a.n = (int) (s.samples.size() / (size_t) hop) + 1;
            const int bins = win / 2 + 1, nMel = 26;
            // the mel filter bank 80 Hz .. 7.6 kHz
            auto mel = [] (double hz) { return 2595.0 * std::log10 (1.0 + hz / 700.0); };
            auto imel = [] (double m) { return 700.0 * (std::pow (10.0, m / 2595.0) - 1.0); };
            const double m0 = mel (80.0), m1 = mel (std::min (7600.0, sr * 0.45));
            std::vector<double> edges (nMel + 2);
            for (int i = 0; i < nMel + 2; ++i) edges[(size_t) i] = imel (m0 + (m1 - m0) * i / (nMel + 1)) * win / sr;
            std::vector<double> window ((size_t) win);
            for (int i = 0; i < win; ++i) window[(size_t) i] = 0.5 - 0.5 * std::cos (2 * pi * i / win);
            std::vector<double> buf ((size_t) win);
            std::vector<std::complex<double>> spec ((size_t) bins);
            std::vector<double> logMel ((size_t) nMel), energy ((size_t) a.n);
            a.cep.assign ((size_t) a.n * nCep, 0.0f);
            for (int f = 0; f < a.n; ++f)
            {
                const long c = (long) f * hop;
                double e = 0;
                for (int i = 0; i < win; ++i)
                {
                    const long k = c - win / 2 + i;
                    const double x = (k >= 0 && k < (long) s.samples.size()) ? s.samples[(size_t) k] : 0.0;
                    buf[(size_t) i] = x * window[(size_t) i];
                    e += x * x;
                }
                energy[(size_t) f] = 10.0 * std::log10 (e / win + 1e-10);
                pocketfft::r2c<double> ({ (size_t) win }, { sizeof (double) }, { sizeof (std::complex<double>) }, 0, true, buf.data(), spec.data(), 1.0);
                for (int m = 0; m < nMel; ++m)
                {
                    const double lo = edges[(size_t) m], mid = edges[(size_t) m + 1], hi = edges[(size_t) m + 2];
                    double sum = 0;
                    for (int b = std::max (0, (int) lo); b <= std::min (bins - 1, (int) hi + 1); ++b)
                    {
                        const double w = b < mid ? (b - lo) / std::max (1e-9, mid - lo) : (hi - b) / std::max (1e-9, hi - mid);
                        if (w > 0) sum += w * std::norm (spec[(size_t) b]);
                    }
                    logMel[(size_t) m] = std::log (sum + 1e-9);
                }
                for (int k = 1; k <= nCep; ++k)
                {
                    double v = 0;
                    for (int m = 0; m < nMel; ++m) v += logMel[(size_t) m] * std::cos (pi * k * (m + 0.5) / nMel);
                    a.cep[(size_t) f * nCep + (size_t) k - 1] = (float) v;
                }
            }
            // mean / variance normalised per take (another singer, another microphone)
            const double top = *std::max_element (energy.begin(), energy.end());
            for (int k = 0; k < nCep; ++k)
            {
                double m = 0, v = 0; int cnt = 0;
                for (int f = 0; f < a.n; ++f) if (energy[(size_t) f] > top - 45) { m += a.cep[(size_t) f * nCep + (size_t) k]; ++cnt; }
                m /= std::max (1, cnt);
                for (int f = 0; f < a.n; ++f) if (energy[(size_t) f] > top - 45) { const double d = a.cep[(size_t) f * nCep + (size_t) k] - m; v += d * d; }
                const double sd = std::sqrt (v / std::max (1, cnt)) + 1e-6;
                for (int f = 0; f < a.n; ++f)
                {
                    auto& x = a.cep[(size_t) f * nCep + (size_t) k];
                    x = energy[(size_t) f] > top - 45 ? (float) ((x - m) / sd) : 0.0f;    // silence: all zero (alike)
                }
            }
            a.onset.assign ((size_t) a.n, 0.0f);
            for (int f = 2; f < a.n; ++f) a.onset[(size_t) f] = (float) std::clamp ((energy[(size_t) f] - energy[(size_t) f - 2]) / 12.0, 0.0, 1.5);
            a.cents.assign ((size_t) a.n, 0.0f);
            for (int f = 0; f < a.n; ++f)
            {
                const size_t k = (size_t) std::lround (f * 0.010 / t.hopSeconds);
                if (k < t.frames.size() && t.frames[k].voiced) a.cents[(size_t) f] = (float) t.frames[k].cents;
            }
            a.move.assign ((size_t) a.n, 0.0f);
            for (int f = 3; f + 3 < a.n; ++f)
                if (a.cents[(size_t) f - 3] > 0 && a.cents[(size_t) f + 3] > 0)
                    a.move[(size_t) f] = std::clamp (a.cents[(size_t) f + 3] - a.cents[(size_t) f - 3], -600.0f, 600.0f);
            return a;
        }

        // the weights of the frame distance (measured on the synthetic pairs: tools/vocalmatch, docs/match_reference.md)
        // content: the weight of the content features' distance when both takes have them; cepWithContent: the cepstra's
        // weight is multiplied by this then (the content features carry the words better, across two voices)
        struct CostWeights { double cep = 0.5, onset = 0.5, voicing = 0.8, pitchClass = 0.15, move = 0.6, content = 1.0, cepWithContent = 0.3; };
        CostWeights costWeights()
        {
            CostWeights w;
            if (const char* e = researchEnv ("MAXVOCAL_ALIGN_W"))        // research only
                std::sscanf (e, "%lf,%lf,%lf,%lf,%lf,%lf,%lf", &w.cep, &w.onset, &w.voicing, &w.pitchClass, &w.move, &w.content, &w.cepWithContent);
            return w;
        }

        double frameCost (const AlignFrames& u, int i, const AlignFrames& r, int j)
        {
            static const CostWeights w = costWeights();
            const float* a = u.cep.data() + (size_t) i * AlignFrames::nCep;
            const float* b = r.cep.data() + (size_t) j * AlignFrames::nCep;
            double ab = 0, aa = 0, bb = 0;
            for (int k = 0; k < AlignFrames::nCep; ++k) { ab += a[k] * b[k]; aa += a[k] * a[k]; bb += b[k] * b[k]; }
            const bool sa = aa < 1e-9, sb = bb < 1e-9;        // silence
            const double cosDist = (sa || sb) ? (sa == sb ? 0.0 : 1.0) : 1.0 - ab / std::sqrt (aa * bb);
            double c;
            if (u.embDim > 0 && u.embDim == r.embDim)
            {
                const float* x = u.emb.data() + (size_t) i * (size_t) u.embDim;
                const float* y = r.emb.data() + (size_t) j * (size_t) r.embDim;
                float dot = 0, xx = 0, yy = 0;
                for (int d = 0; d < u.embDim; ++d) { dot += x[d] * y[d]; xx += x[d] * x[d]; yy += y[d] * y[d]; }
                const double ed = (xx < 1e-6f || yy < 1e-6f) ? ((xx < 1e-6f) == (yy < 1e-6f) ? 0.0 : 1.0) : 1.0 - dot / std::sqrt ((double) xx * yy);
                c = w.cep * w.cepWithContent * cosDist + w.content * std::clamp (ed, 0.0, 1.0);
            }
            else c = w.cep * cosDist;
            c += w.onset * std::abs (u.onset[(size_t) i] - r.onset[(size_t) j]);
            const bool vu = u.cents[(size_t) i] > 0, vr = r.cents[(size_t) j] > 0;
            if (vu != vr) c += w.voicing;
            else if (vu)
            {
                c += w.pitchClass * std::abs (wrapCents (u.cents[(size_t) i] - r.cents[(size_t) j], 1200.0)) / 600.0;
                c += w.move * std::min (1.0, std::abs (u.move[(size_t) i] - r.move[(size_t) j]) / 300.0);
            }
            return c;
        }

        // DTW where row i may use the columns lo[i] .. hi[i]; the start and the end on the reference side are open.
        // The steps keep the local tempo between 1/2 and 2 (one take may be slower, but never stands still):
        // (i-1, j-1), (i-1, j-2) and (i-2, j-1).
        std::vector<double> bandDtw (int n, const std::vector<int>& lo, const std::vector<int>& hi,
                                     const std::function<double (int, int)>& cost, double* meanCost)
        {
            constexpr double inf = std::numeric_limits<double>::infinity();
            constexpr double bend = 0.15;                   // a non-diagonal step costs this extra
            std::vector<std::vector<double>> D ((size_t) n), C ((size_t) n);
            std::vector<std::vector<unsigned char>> from ((size_t) n);
            auto at = [&] (const std::vector<std::vector<double>>& M, int i, int j) {
                if (i < 0) return inf;
                const int x = j - lo[(size_t) i];
                return (x >= 0 && x < (int) M[(size_t) i].size()) ? M[(size_t) i][(size_t) x] : inf;
            };
            for (int i = 0; i < n; ++i)
            {
                const int w = std::max (0, hi[(size_t) i] - lo[(size_t) i] + 1);
                D[(size_t) i].assign ((size_t) w, inf);
                C[(size_t) i].assign ((size_t) w, 0.0);
                from[(size_t) i].assign ((size_t) w, 0);
                for (int x = 0; x < w; ++x) C[(size_t) i][(size_t) x] = cost (i, lo[(size_t) i] + x);
                for (int x = 0; x < w; ++x)
                {
                    const int j = lo[(size_t) i] + x;
                    const double c = C[(size_t) i][(size_t) x];
                    if (i == 0) { D[0][(size_t) x] = c; from[0][(size_t) x] = 3; continue; }
                    double best = at (D, i - 1, j - 1); unsigned char how = 0;
                    if (const double v = at (D, i - 1, j - 2) + at (C, i, j - 1) + bend; v < best) { best = v; how = 1; }
                    if (const double v = at (D, i - 2, j - 1) + at (C, i - 1, j) + bend; v < best) { best = v; how = 2; }
                    if (i == 1 && best == inf) { best = 0; how = 3; }       // open start (row 1 may begin too)
                    D[(size_t) i][(size_t) x] = best + c;
                    from[(size_t) i][(size_t) x] = how;
                }
            }
            // the end: the best column of the last row that was reached (else the row before ...)
            int i = n - 1, x = -1;
            for (; i >= 0 && x < 0; --i)
            {
                double best = inf;
                for (int k = 0; k < (int) D[(size_t) i].size(); ++k) if (D[(size_t) i][(size_t) k] < best) { best = D[(size_t) i][(size_t) k]; x = k; }
                if (x >= 0) break;
            }
            std::vector<double> path ((size_t) n, -1.0);
            if (x < 0) return {};
            const double total = D[(size_t) i][(size_t) x];
            int steps = 0;
            while (i >= 0)
            {
                const int j = lo[(size_t) i] + x;
                path[(size_t) i] = j; ++steps;
                const unsigned char how = from[(size_t) i][(size_t) x];
                if (how == 3) break;
                int pi = i - 1, pj = j - 1;
                if (how == 1) { pj = j - 2; path[(size_t) i] = j - 0.5; }
                if (how == 2) { pi = i - 2; if (i - 1 >= 0) path[(size_t) i - 1] = j - 0.5; }
                i = pi; x = pj - lo[(size_t) i];
                if (x < 0 || x >= (int) D[(size_t) i].size()) break;
            }
            int firstSet = -1;
            for (int k = 0; k < n; ++k) if (path[(size_t) k] >= 0) { firstSet = k; break; }
            if (firstSet < 0) return {};
            for (int k = firstSet - 1; k >= 0; --k) path[(size_t) k] = std::max (0.0, path[(size_t) k + 1] - 1.0);
            for (int k = firstSet + 1; k < n; ++k) if (path[(size_t) k] < 0) path[(size_t) k] = path[(size_t) k - 1] + 1.0;
            if (meanCost) *meanCost = steps > 0 ? total / steps : 0.0;
            return path;
        }

        AlignFrames coarse (const AlignFrames& a, int f)
        {
            AlignFrames c; c.n = (a.n + f - 1) / f;
            c.cep.assign ((size_t) c.n * AlignFrames::nCep, 0.0f); c.onset.assign ((size_t) c.n, 0.0f); c.cents.assign ((size_t) c.n, 0.0f);
            c.move.assign ((size_t) c.n, 0.0f);
            for (int i = 0; i < c.n; ++i)
            {
                int cnt = 0, vc = 0; double cs = 0;
                for (int k = i * f; k < std::min (a.n, (i + 1) * f); ++k, ++cnt)
                {
                    for (int q = 0; q < AlignFrames::nCep; ++q) c.cep[(size_t) i * AlignFrames::nCep + (size_t) q] += a.cep[(size_t) k * AlignFrames::nCep + (size_t) q];
                    c.onset[(size_t) i] = std::max (c.onset[(size_t) i], a.onset[(size_t) k]);
                    if (std::abs (a.move[(size_t) k]) > std::abs (c.move[(size_t) i])) c.move[(size_t) i] = a.move[(size_t) k];
                    if (a.cents[(size_t) k] > 0) { cs += a.cents[(size_t) k]; ++vc; }
                }
                for (int q = 0; q < AlignFrames::nCep; ++q) c.cep[(size_t) i * AlignFrames::nCep + (size_t) q] /= (float) std::max (1, cnt);
                if (vc * 2 >= cnt && vc > 0) c.cents[(size_t) i] = (float) (cs / vc);
            }
            if (a.embDim > 0)
            {
                c.embDim = a.embDim;
                c.emb.assign ((size_t) c.n * (size_t) a.embDim, 0.0f);
                for (int i = 0; i < c.n; ++i)
                {
                    float* dst = c.emb.data() + (size_t) i * (size_t) a.embDim;
                    for (int k = i * f; k < std::min (a.n, (i + 1) * f); ++k)
                    {
                        const float* src = a.emb.data() + (size_t) k * (size_t) a.embDim;
                        for (int d = 0; d < a.embDim; ++d) dst[d] += src[d];
                    }
                    double nn = 0; for (int d = 0; d < a.embDim; ++d) nn += (double) dst[d] * dst[d];
                    if (nn > 1e-12) { const float g = (float) (1.0 / std::sqrt (nn)); for (int d = 0; d < a.embDim; ++d) dst[d] *= g; }
                }
            }
            return c;
        }

        double median (std::vector<double> v)
        {
            if (v.empty()) return 0.0;
            const size_t m = v.size() / 2;
            std::nth_element (v.begin(), v.begin() + (long) m, v.end());
            return v[m];
        }

        const HarmonicNet& net()
        {
            static HarmonicNet n = [] { HarmonicNet h; h.loadBuiltIn(); return h; }();
            return n;
        }

        // the reference frame lined up with user frame k (5 ms frames, fractional)
        double refFrameAt (const MatchAnalysis& a, int k)
        {
            if (a.refFrameOfUser.empty()) return k;
            return a.refFrameOfUser[(size_t) std::clamp (k, 0, (int) a.refFrameOfUser.size() - 1)];
        }

        // Realignment (2026-12-14, the user: "qayta moslanadi"; on his song the alignment read the reference 1.4 s away at
        // 108 s and 4.7 s away at 204 s - other notes of the song were put on the voice). When the two takes share one
        // timeline (the same song over the same backing: most of the alignment within 0.5 s of one constant offset), a
        // stretch that strays more than 0.35 s from that offset is lined up again: the best constant lag within
        // +-0.35 s of the offset by the two pitch lines (octave folded). If even that leaves them over 60 c apart, the
        // stretch is not trusted: alignUnsure, and the render leaves it as sung.
        void realignSharedTimeline (MatchAnalysis& a)
        {
            const long n = (long) a.refFrameOfUser.size(), nr = (long) a.ref.frames.size();
            a.alignUnsure.assign ((size_t) n, 0);
            if (n < 200 || nr < 200) return;
            const double hop = a.user.hopSeconds;
            std::vector<double> dev;
            for (long k = 0; k < n; ++k) if (a.user.frames[(size_t) k].voiced) dev.push_back (a.refFrameOfUser[(size_t) k] - (double) k);
            if (dev.size() < 200) return;
            std::vector<double> sd = dev; std::nth_element (sd.begin(), sd.begin() + (long) sd.size() / 2, sd.end());
            const double off = sd[sd.size() / 2];
            const double half = 0.5 / hop, W = 0.35 / hop;
            size_t near = 0; for (double d : dev) if (std::abs (d - off) <= half) ++near;
            if ((double) near < 0.7 * (double) dev.size()) return;                    // not one timeline: as aligned
            a.sharedTimeline = true; a.sharedOffsetFrames = off;
            auto pc = [] (double d) { d = std::fmod (d, 1200.0); if (d > 600.0) d -= 1200.0; if (d < -600.0) d += 1200.0; return std::abs (d); };
            std::vector<char> bad ((size_t) n, 0);
            for (long k = 0; k < n; ++k) bad[(size_t) k] = std::abs (a.refFrameOfUser[(size_t) k] - (double) k - off) > W ? 1 : 0;
            const long grow = (long) std::lround (0.2 / hop), edge = (long) std::lround (0.1 / hop);
            long k = 0; int realigned = 0, unsure = 0;
            while (k < n)
            {
                if (! bad[(size_t) k]) { ++k; continue; }
                long e = k; while (e + 1 < n && bad[(size_t) (e + 1)]) ++e;
                const long s0 = std::max (0L, k - grow), e0 = std::min (n - 1, e + grow);
                double best = 1e18, bestLag = off; int bestN = 0, voiced = 0;
                for (long q = s0; q <= e0; ++q) if (a.user.frames[(size_t) q].voiced) ++voiced;
                std::vector<double> ds;
                for (long L = (long) std::lround (off - W); L <= (long) std::lround (off + W); L += 2)
                {
                    ds.clear();
                    for (long q = s0; q <= e0; ++q)
                    {
                        if (! a.user.frames[(size_t) q].voiced) continue;
                        const long r = q + L;
                        if (r < 0 || r >= nr || ! a.ref.frames[(size_t) r].voiced) continue;
                        ds.push_back (pc (a.user.frames[(size_t) q].cents - a.ref.frames[(size_t) r].cents));
                    }
                    if ((int) ds.size() < std::max (8, voiced / 3)) continue;
                    std::nth_element (ds.begin(), ds.begin() + (long) ds.size() / 2, ds.end());
                    const double c = ds[ds.size() / 2] + 0.01 * std::abs ((double) L - off);     // ties: nearer the offset
                    if (c < best) { best = c; bestLag = (double) L; bestN = (int) ds.size(); }
                }
                const bool ok = bestN > 0 && best <= 60.0;
                for (long q = s0; q <= e0; ++q)
                {
                    const double target = (double) q + (ok ? bestLag : off);
                    // blended in over 100 ms at the stretch's ends (inside the grown margin)
                    const double w = std::min ({ 1.0, (double) (q - s0 + 1) / edge, (double) (e0 - q + 1) / edge });
                    a.refFrameOfUser[(size_t) q] = (1.0 - w) * a.refFrameOfUser[(size_t) q] + w * target;
                    if (! ok && q >= k && q <= e) a.alignUnsure[(size_t) q] = 1;
                }
                if (ok) realigned += (int) (e0 - s0 + 1); else unsure += (int) (e - k + 1);
                k = e0 + 1;
            }
            a.realignedSeconds = realigned * hop; a.unsureSeconds = unsure * hop;
            // (19:24, the user: "1:51 dan keyin ham juda falsh": at 110.9-111.6 s the singer holds one note where the
            // reference sings a fast run; with nothing in the voice to hold it, the frame-by-frame alignment wandered
            // 0.1-0.2 s inside the note and the run was laid on out of step.) On one timeline the two takes drift apart
            // only slowly (a phrase early or late): the alignment's distance from the clock is smoothed - its running
            // median over 0.6 s, then a 0.2 s average - and the pitch refinement after this lines up the fine detail.
            {
                std::vector<double> d ((size_t) n), m ((size_t) n);
                for (long q = 0; q < n; ++q) d[(size_t) q] = a.refFrameOfUser[(size_t) q] - (double) q;
                const long hm = (long) std::lround (0.3 / hop), hb = (long) std::lround (0.1 / hop);
                std::vector<double> win;
                for (long q = 0; q < n; ++q)
                {
                    win.assign (d.begin() + std::max (0L, q - hm), d.begin() + std::min (n, q + hm + 1));
                    std::nth_element (win.begin(), win.begin() + (long) win.size() / 2, win.end());
                    m[(size_t) q] = win[win.size() / 2];
                }
                std::vector<double> cum ((size_t) n + 1, 0.0);
                for (long q = 0; q < n; ++q) cum[(size_t) q + 1] = cum[(size_t) q] + m[(size_t) q];
                for (long q = 0; q < n; ++q)
                {
                    const long q0 = std::max (0L, q - hb), q1 = std::min (n - 1, q + hb);
                    a.refFrameOfUser[(size_t) q] = (double) q + (cum[(size_t) q1 + 1] - cum[(size_t) q0]) / (double) (q1 - q0 + 1);
                }
            }
        }

        // the nearest degree of the song's scale (cents): the learned degrees, else the key's notes on the tuning
        double nearestScaleCents (const MatchAnalysis& a, double cents)
        {
            double best = cents, bd = 1e18;
            if (a.scaleLearned && ! a.degrees.empty())
            {
                const double oct = std::floor (cents / 1200.0) * 1200.0;
                for (int o = -1; o <= 1; ++o)
                    for (double d : a.degrees)
                        if (const double c = oct + o * 1200.0 + d; std::abs (c - cents) < bd) { bd = std::abs (c - cents); best = c; }
                return best;
            }
            const int c0 = (int) std::lround ((cents - a.tuningCents) / 100.0);
            for (int k = c0 - 2; k <= c0 + 2; ++k)
                if (a.scale[(size_t) (((k % 12) + 12) % 12)])
                    if (const double c = k * 100.0 + a.tuningCents; std::abs (c - cents) < bd) { bd = std::abs (c - cents); best = c; }
            return bd < 1e17 ? best : std::lround ((cents - a.tuningCents) / 100.0) * 100.0 + a.tuningCents;
        }

        // a note sung its own way, put in tune: the song's degree when one is within 35 c; else its semitone when the
        // singer is clearly on it (within 30 c: a chromatic note meant as one); else the nearest degree (measured on the
        // user's song, 2026-11-10: v10 put 5 kept notes on G / A / D, notes the song never has)
        double ownTargetCents (const MatchAnalysis& a, double cents)
        {
            const double deg = nearestScaleCents (a, cents);
            if (std::abs (deg - cents) <= 35.0) return deg;
            const double semi = std::lround ((cents - a.tuningCents) / 100.0) * 100.0 + a.tuningCents;
            if (std::abs (semi - cents) <= 30.0) return semi;
            // never moved further than a semitone to reach a degree (a sparse scale - pentatonic - has gaps of 300 c;
            // found by the independent test, 2026-11-10): else its own semitone
            return std::abs (deg - cents) <= 100.0 ? deg : semi;
        }
    }

    const char* decisionName (MatchDecision d)
    {
        switch (d)
        {
            case MatchDecision::tuned: return "tuned";
            case MatchDecision::kept: return "kept";
            case MatchDecision::harmony: return "harmony";
            case MatchDecision::inTune: return "in tune";
            case MatchDecision::noReference: return "no reference";
        }
        return "";
    }

    const char* NoteFeatures::name (int i)
    {
        static const char* n[count] = { "off_semitones", "off_fraction", "off_whole_steps", "phrase_offset", "phrase_disagree",
                                        "interval_disagree", "in_key", "ref_notes", "duration", "wobble", "ref_voiced" };
        return i >= 0 && i < count ? n[i] : "";
    }

    std::string MatchAnalysis::keyName() const
    {
        static const char* names[12] = { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" };
        // (the vocal's key: the reference's moved by the key shift)
        const int root = ((keyRoot + (int) std::lround (keyShiftCents / 100.0)) % 12 + 12) % 12;
        return std::string (names[root]) + (keyMinor ? " minor" : " major");
    }

    std::vector<double> alignTakes (const Signal& vocal, const F0Track& vt, const Signal& reference, const F0Track& rt, double* meanCost,
                                    const ContentFeatures* vocalContent, const ContentFeatures* referenceContent)
    {
        AlignFrames u = alignFrames (vocal, vt), r = alignFrames (reference, rt);
        if (vocalContent != nullptr && referenceContent != nullptr && vocalContent->dim == referenceContent->dim)
        {
            attachContent (u, vocalContent);
            attachContent (r, referenceContent);
        }
        if (u.n == 0 || r.n == 0) return {};
        // 1. coarse: the whole plane at 50 ms (or coarser when long)
        int f = 5;
        while ((double) (u.n / f) * (double) (r.n / f) > 6.0e6) f *= 2;
        const AlignFrames uc = coarse (u, f), rc = coarse (r, f);
        std::vector<int> lo ((size_t) uc.n, 0), hi ((size_t) uc.n, rc.n - 1);
        auto cpath = bandDtw (uc.n, lo, hi, [&] (int i, int j) { return frameCost (uc, i, rc, j); }, nullptr);
        if ((int) cpath.size() != uc.n) { cpath.resize ((size_t) uc.n); for (int i = 0; i < uc.n; ++i) cpath[(size_t) i] = (double) i * rc.n / uc.n; }
        // 2. fine: 10 ms, in a band of +-0.3 s around the coarse path
        const int band = 30;
        lo.assign ((size_t) u.n, 0); hi.assign ((size_t) u.n, 0);
        for (int i = 0; i < u.n; ++i)
        {
            const double ci = std::min ((double) uc.n - 1, (double) i / f);
            const int i0 = (int) ci, i1 = std::min (uc.n - 1, i0 + 1);
            const double j = (cpath[(size_t) i0] + (cpath[(size_t) i1] - cpath[(size_t) i0]) * (ci - i0)) * f + f / 2.0;
            lo[(size_t) i] = std::clamp ((int) j - band, 0, r.n - 1);
            hi[(size_t) i] = std::clamp ((int) j + band, 0, r.n - 1);
        }
        for (int i = 1; i < u.n; ++i)        // every row reachable from the one before
        {
            hi[(size_t) i] = std::max (hi[(size_t) i], lo[(size_t) i - 1]);
            lo[(size_t) i] = std::min (lo[(size_t) i], hi[(size_t) i - 1] + 1);
            lo[(size_t) i] = std::min (lo[(size_t) i], hi[(size_t) i]);
        }
        auto fpath = bandDtw (u.n, lo, hi, [&] (int i, int j) { return frameCost (u, i, r, j); }, meanCost);
        if ((int) fpath.size() != u.n)
        {
            fpath.resize ((size_t) u.n);
            for (int i = 0; i < u.n; ++i) fpath[(size_t) i] = (lo[(size_t) i] + hi[(size_t) i]) * 0.5;
        }
        // 3. per 5 ms pitch frame of the vocal: the reference's pitch frame
        std::vector<double> out (vt.frames.size(), 0.0);
        for (size_t k = 0; k < out.size(); ++k)
        {
            const double fi = k * vt.hopSeconds / 0.010;
            const int i0 = std::min (u.n - 1, (int) fi), i1 = std::min (u.n - 1, i0 + 1);
            const double j = fpath[(size_t) i0] + (fpath[(size_t) i1] - fpath[(size_t) i0]) * (fi - i0);
            out[k] = j * 0.010 / rt.hopSeconds;
        }
        return out;
    }

    NoteFeatures noteFeatures (const MatchAnalysis& a, int index)
    {
        NoteFeatures f;
        const auto& n = a.notes[(size_t) index];
        const double d = n.userCents - n.refCents;
        auto clip = [] (double x, double hi) { return std::clamp (x, 0.0, hi); };
        f.v[0] = clip (std::abs (d) / 100.0, 8.0);
        f.v[1] = std::abs (d / 100.0 - std::round (d / 100.0));
        f.v[2] = clip (std::round (std::abs (d) / 100.0), 6.0);
        // the phrase: neighbours closer than 0.35 s (up to 4 each side) that have a reference
        std::vector<double> nd;
        for (int dir : { -1, 1 })
        {
            double edge = dir < 0 ? n.note.start : n.note.end;
            for (int k = index + dir, c = 0; k >= 0 && k < (int) a.notes.size() && c < 4; k += dir, ++c)
            {
                const auto& m = a.notes[(size_t) k];
                const double gap = dir < 0 ? edge - m.note.end : m.note.start - edge;
                if (gap > 0.35) break;
                edge = dir < 0 ? m.note.start : m.note.end;
                if (m.refVoiced >= 0.5) nd.push_back (m.userCents - m.refCents);
            }
        }
        if (! nd.empty())
        {
            const double md = median (nd);
            f.v[3] = clip (std::abs (md) / 100.0, 8.0);
            f.v[4] = clip (std::abs (d - md) / 100.0, 8.0);
        }
        else { f.v[3] = 0.0; f.v[4] = f.v[0]; }
        // the interval from the previous note against the reference's interval
        f.v[5] = f.v[0];
        if (index > 0)
        {
            const auto& p = a.notes[(size_t) index - 1];
            if (n.note.start - p.note.end < 0.35 && p.refVoiced >= 0.5)
                f.v[5] = clip (std::abs ((n.userCents - p.userCents) - (n.refCents - p.refCents)) / 100.0, 8.0);
        }
        {
            const double x = (n.userCents - a.tuningCents) / 100.0;
            const int pc = (((int) std::lround (x) % 12) + 12) % 12;
            f.v[6] = a.scaleLearned ? (std::abs (nearestScaleCents (a, n.userCents) - n.userCents) < 30.0 ? 1.0 : 0.0)
                                    : ((a.scale[(size_t) pc] && std::abs (x - std::round (x)) < 0.3) ? 1.0 : 0.0);
        }
        f.v[7] = clip (n.refNotes - 1.0, 4.0);
        f.v[8] = clip (n.note.end - n.note.start, 2.0);
        {
            // how unsteady the note's middle is: the median distance from its centre (scoops, slides and a stray
            // octave of the tracker at the edges do not count; real voices measured 2026-11-09)
            std::vector<double> d;
            const int len = n.note.lastFrame - n.note.firstFrame + 1;
            for (int k = n.note.firstFrame + len / 5; k <= n.note.lastFrame - len / 5; ++k)
                if (a.user.frames[(size_t) k].voiced) d.push_back (std::abs (a.user.frames[(size_t) k].cents - n.userCents));
            f.v[9] = clip (median (d) / 100.0, 1.0);
        }
        f.v[10] = n.refVoiced;
        return f;
    }

    std::array<double, 3> noteModel (const NoteFeatures& f)
    {
        // a small network: inputs standardised, one tanh layer, softmax over (mistake, on purpose, harmony)
        std::array<double, kMatchHidden> h {};
        for (int j = 0; j < kMatchHidden; ++j)
        {
            double s = kMatchB1[j];
            for (int i = 0; i < NoteFeatures::count; ++i) s += kMatchW1[j][i] * (f.v[(size_t) i] - kMatchMean[i]) / kMatchStd[i];
            h[(size_t) j] = std::tanh (s);
        }
        std::array<double, 3> z {};
        for (int c = 0; c < 3; ++c)
        {
            double s = kMatchB2[c];
            for (int j = 0; j < kMatchHidden; ++j) s += kMatchW2[c][j] * h[(size_t) j];
            z[(size_t) c] = s;
        }
        const double m = std::max ({ z[0], z[1], z[2] });
        double sum = 0;
        for (auto& x : z) { x = std::exp (x - m); sum += x; }
        for (auto& x : z) x /= sum;
        return z;
    }

    namespace
    {
        // a pitch curve with its short unvoiced gaps filled (linear), for the ornament alignment; 0 where too long
        std::vector<double> filled (const std::vector<double>& c, int maxGap)
        {
            std::vector<double> out = c;
            int last = -1;
            for (int i = 0; i < (int) c.size(); ++i)
            {
                if (c[(size_t) i] <= 0) continue;
                if (last >= 0 && i - last > 1 && i - last <= maxGap)
                    for (int k = last + 1; k < i; ++k) out[(size_t) k] = c[(size_t) last] + (c[(size_t) i] - c[(size_t) last]) * (k - last) / double (i - last);
                last = i;
            }
            return out;
        }

        std::vector<double> boxSmooth (const std::vector<double>& c, int half)
        {
            std::vector<double> out (c.size(), 0.0);
            for (int i = 0; i < (int) c.size(); ++i)
            {
                if (c[(size_t) i] <= 0) continue;
                double s = 0; int n = 0;
                for (int k = std::max (0, i - half); k <= std::min ((int) c.size() - 1, i + half); ++k) if (c[(size_t) k] > 0) { s += c[(size_t) k]; ++n; }
                out[(size_t) i] = s / std::max (1, n);
            }
            return out;
        }

        // the reference's ornaments: where its pitch moves fast (more than 60 c in 100 ms) - nola, melisma, trills.
        // In each stretch the two pitch curves are lined up again on their shape (DTW on pitch and its slope), so a
        // turn of the reference meets the same turn of the vocal; the reference's curve there becomes the target.
        // the vocal's pitch for the render (real voices, measured on the user's song: 87 frame-to-frame jumps over 300 c -
        // the tracker's octave slips - and voicing flicker; each one put the PSOLA grains a period off: a crackle):
        // a frame more than 200 c from the median of its 35 ms is replaced by that median, voiced islands up to 15 ms are
        // dropped, unvoiced gaps up to 15 ms inside the voice are bridged
        std::vector<double> cleanCents (const F0Track& t)
        {
            const int n = (int) t.frames.size();
            std::vector<double> c ((size_t) n, 0.0);
            for (int k = 0; k < n; ++k) if (t.frames[(size_t) k].voiced) c[(size_t) k] = t.frames[(size_t) k].cents;
            auto out = c;
            for (int k = 0; k < n; ++k)
            {
                if (c[(size_t) k] <= 0) continue;
                std::vector<double> w;
                for (int q = std::max (0, k - 3); q <= std::min (n - 1, k + 3); ++q) if (c[(size_t) q] > 0) w.push_back (c[(size_t) q]);
                const double m = median (w);
                if (std::abs (c[(size_t) k] - m) > 200.0) out[(size_t) k] = m;
            }
            for (int pass = 0; pass < 2; ++pass)
                for (int k = 0; k < n;)
                {
                    const bool v = out[(size_t) k] > 0;
                    int e = k;
                    while (e + 1 < n && (out[(size_t) (e + 1)] > 0) == v) ++e;
                    const int len = e - k + 1;
                    if (len <= 3 && k > 0 && e + 1 < n)
                    {
                        if (v && pass == 0) for (int q = k; q <= e; ++q) out[(size_t) q] = 0.0;
                        if (! v && pass == 1)
                            for (int q = k; q <= e; ++q) out[(size_t) q] = out[(size_t) (k - 1)] + (out[(size_t) (e + 1)] - out[(size_t) (k - 1)]) * (q - k + 1) / double (len + 1);
                    }
                    k = e + 1;
                }
            return out;
        }

        // the alignment made finer on the pitch itself: inside every sung stretch the vocal's pitch curve is lined up
        // with the reference's (DTW on pitch and its slope, within +-60 ms of the first alignment), so each note and
        // turn meets the reference's own (the first alignment, on the sound, is about 35 ms off on average)
        void refineByPitch (MatchAnalysis& a)
        {
            const int n = (int) a.user.frames.size();
            if (n == 0 || a.refFrameOfUser.empty()) return;
            std::vector<double> uc ((size_t) n, 0.0), rc (a.ref.frames.size(), 0.0);
            for (int k = 0; k < n; ++k) if (a.user.frames[(size_t) k].voiced) uc[(size_t) k] = a.user.frames[(size_t) k].cents;
            for (size_t k = 0; k < rc.size(); ++k) if (a.ref.frames[k].voiced) rc[k] = a.ref.frames[k].cents + a.octaveCents;
            const auto uf = filled (uc, 16), rf = filled (rc, 16);
            const int band = (int) std::lround (0.06 / a.user.hopSeconds);
            for (int s0 = 0; s0 < n;)
            {
                if (uf[(size_t) s0] <= 0) { ++s0; continue; }
                int e0 = s0;
                while (e0 + 1 < n && uf[(size_t) (e0 + 1)] > 0) ++e0;
                const int len = e0 - s0 + 1;
                if (len >= 8)
                {
                    const int r0 = std::max (0, (int) std::floor (refFrameAt (a, s0)) - band - 2);
                    const int r1 = std::min ((int) rf.size() - 1, (int) std::ceil (refFrameAt (a, e0)) + band + 2);
                    const int m = r1 - r0 + 1;
                    if (m >= 4)
                    {
                        auto slope = [] (const std::vector<double>& c, int i) { return (i - 2 >= 0 && i + 2 < (int) c.size() && c[(size_t) (i - 2)] > 0 && c[(size_t) (i + 2)] > 0) ? c[(size_t) (i + 2)] - c[(size_t) (i - 2)] : 0.0; };
                        auto cost = [&] (int i, int j)
                        {
                            const double u = uf[(size_t) (s0 + i)], r = rf[(size_t) (r0 + j)];
                            if (r <= 0) return 2.0;
                            // a whole-octave slip of either tracker costs little more than a semitone
                            const double d = std::abs (std::remainder (u - r, 1200.0));
                            const double first = std::abs ((r0 + j) - refFrameAt (a, s0 + i)) / band;   // stay near the first alignment
                            static const double pull = researchEnv ("VM_REFINE_PULL") ? std::atof (researchEnv ("VM_REFINE_PULL")) : 1.0;   // 1.0: measured (self-test with known answers + the user's song), 0.3 before
                            return std::min (3.0, d / 100.0) + std::min (2.0, std::abs (slope (uf, s0 + i) - slope (rf, r0 + j)) / 60.0) + pull * first;
                        };
                        std::vector<int> lo ((size_t) len), hi ((size_t) len);
                        for (int i = 0; i < len; ++i)
                        {
                            const int j0 = (int) std::lround (refFrameAt (a, s0 + i)) - r0;
                            lo[(size_t) i] = std::clamp (j0 - band, 0, m - 1);
                            hi[(size_t) i] = std::clamp (j0 + band, 0, m - 1);
                        }
                        for (int i = 1; i < len; ++i)
                        {
                            hi[(size_t) i] = std::max (hi[(size_t) i], lo[(size_t) i - 1]);
                            lo[(size_t) i] = std::min ({ lo[(size_t) i], hi[(size_t) i - 1] + 1, hi[(size_t) i] });
                        }
                        const auto path = bandDtw (len, lo, hi, cost, nullptr);
                        if ((int) path.size() == len)
                            for (int i = 0; i < len; ++i) a.refFrameOfUser[(size_t) (s0 + i)] = r0 + path[(size_t) i];
                    }
                }
                s0 = e0 + 1;
            }
        }

        // Runs sung earlier or later than the reference's (2026-12-10). Inside one vowel the first alignment has only the
        // pitch to go by, and the finer one looks +-60 ms: on the user's excerpt 9 of 58 of the reference's fast places
        // (2.1 s of 22.9 s) were sung 60-150 ms earlier or later than where the alignment put them. The reference's
        // curve was then laid over the wrong part of the singer's run (a descending run pulled 220 c down before the
        // singer left the note, then let back up).
        // For each place where the reference moves: the lag (within +-150 ms) at which the vocal's curve has the
        // reference's shape best (the median distance once the mean difference is taken off, so a flat run still
        // counts); taken only when it is clearly better (by 15 c and to 0.6 of the distance at no lag), and laid into
        // the alignment as a smooth bump (full over the place, fading over 150 ms or twice the lag each side).
        void refineRuns (MatchAnalysis& a)
        {
            const int n = (int) a.user.frames.size();
            if (n < 100 || a.refFrameOfUser.empty() || a.ref.frames.empty()) return;
            const double hop = a.user.hopSeconds;
            std::vector<double> uc ((size_t) n, 0.0), rc (a.ref.frames.size(), 0.0), ru ((size_t) n, 0.0);
            for (int k = 0; k < n; ++k) if (a.user.frames[(size_t) k].voiced) uc[(size_t) k] = a.user.frames[(size_t) k].cents;
            for (size_t k = 0; k < rc.size(); ++k) if (a.ref.frames[k].voiced) rc[k] = a.ref.frames[k].cents + a.octaveCents;
            const auto uf = filled (uc, 10), rf = filled (rc, 10);
            auto refAtFrac = [&] (double k) -> double       // the lined-up reference frame at a fractional vocal frame
            {
                const double kc = std::clamp (k, 0.0, (double) (n - 1));
                const int k0 = (int) std::floor (kc), k1 = std::min (n - 1, k0 + 1);
                return a.refFrameOfUser[(size_t) k0] + (a.refFrameOfUser[(size_t) k1] - a.refFrameOfUser[(size_t) k0]) * (kc - k0);
            };
            for (int k = 0; k < n; ++k)
            {
                const long rk = std::lround (refFrameAt (a, k));
                if (rk >= 0 && rk < (long) rf.size()) ru[(size_t) k] = rf[(size_t) rk];
            }
            const int w = std::max (1, (int) std::lround (0.05 / hop));
            std::vector<char> moving ((size_t) n, 0);
            for (int k = w; k + w < n; ++k)
                if (ru[(size_t) (k - w)] > 0 && ru[(size_t) (k + w)] > 0 && ru[(size_t) k] > 0 && std::abs (ru[(size_t) (k + w)] - ru[(size_t) (k - w)]) > 60.0) moving[(size_t) k] = 1;
            const int widen = (int) std::lround (0.04 / hop), join = (int) std::lround (0.08 / hop), minLen = (int) std::lround (0.1 / hop);
            const int maxLag = (int) std::lround (0.15 / hop);
            std::vector<double> lagField ((size_t) n, 0.0);
            std::vector<std::pair<int, int>> spans;
            for (int k = 0; k < n; ++k)
                if (moving[(size_t) k])
                {
                    const int s0 = std::max (0, k - widen);
                    int e0 = k;
                    while (e0 + 1 < n && moving[(size_t) (e0 + 1)]) ++e0;
                    const int next = e0;
                    e0 = std::min (n - 1, e0 + widen);
                    if (! spans.empty() && s0 - spans.back().second <= join) spans.back().second = e0;
                    else spans.push_back ({ s0, e0 });
                    k = next;
                }
            for (auto [s0, e0] : spans)
            {
                if (e0 - s0 + 1 < minLen) continue;
                auto cost = [&, s0 = s0, e0 = e0] (int lag) -> double
                {
                    std::vector<double> d;
                    for (int q = s0 + lag; q <= e0 + lag; ++q)
                    {
                        if (q < 0 || q >= n || uf[(size_t) q] <= 0) continue;
                        const long rk = std::lround (refAtFrac ((double) (q - lag)));
                        if (rk < 0 || rk >= (long) rf.size() || rf[(size_t) rk] <= 0) continue;
                        d.push_back (uf[(size_t) q] - rf[(size_t) rk]);
                    }
                    if ((int) d.size() < (e0 - s0 + 1) * 7 / 10) return 1e18;
                    const double m = median (d);
                    if (std::abs (m) > 150.0) return 1e18;
                    for (auto& x : d) x = std::min (300.0, std::abs (x - m));
                    return median (d);
                };
                const double c0 = cost (0);
                if (c0 >= 1e17) continue;
                double best = c0; int bl = 0;
                for (int lag = -maxLag; lag <= maxLag; ++lag)
                {
                    if (lag == 0) continue;
                    const double c = cost (lag);
                    if (c >= 1e17) continue;
                    const double pen = 0.1 * std::abs (lag) * hop * 1000.0;          // 15 c at 150 ms
                    if (c + pen < best) { best = c + pen; bl = lag; }
                }
                if (bl == 0) continue;
                const double cb = cost (bl);
                if (c0 - cb < 15.0 || cb > 0.6 * c0) continue;
                const int taper = std::max ((int) std::lround (0.15 / hop), 2 * std::abs (bl));
                for (int q = std::max (0, s0 + bl - taper); q <= std::min (n - 1, e0 + bl + taper); ++q)
                {
                    const double win = q < s0 + bl ? 1.0 - (double) (s0 + bl - q) / taper : q > e0 + bl ? 1.0 - (double) (q - (e0 + bl)) / taper : 1.0;
                    const double v = bl * std::max (0.0, win);
                    if (std::abs (v) > std::abs (lagField[(size_t) q])) lagField[(size_t) q] = v;
                }
            }
            bool any = false;
            for (double v : lagField) if (v != 0.0) { any = true; break; }
            if (! any) return;
            std::vector<double> out ((size_t) n);
            for (int k = 0; k < n; ++k) out[(size_t) k] = refAtFrac ((double) k - lagField[(size_t) k]);
            for (int k = 1; k < n; ++k) out[(size_t) k] = std::max (out[(size_t) k], out[(size_t) (k - 1)]);     // time never runs back
            a.refFrameOfUser = out;
        }

        void findOrnaments (MatchAnalysis& a)
        {
            const int n = (int) a.user.frames.size();
            a.ornament.assign ((size_t) n, std::numeric_limits<double>::quiet_NaN());
            a.ornamentSpans.clear();
            a.ornamentsKept = 0;
            if (n == 0 || a.ref.frames.empty() || a.refFrameOfUser.empty()) return;
            const double hop = a.user.hopSeconds;
            const int w = (int) std::lround (0.05 / hop);                 // +-50 ms
            std::vector<double> ru ((size_t) n, 0.0), uc ((size_t) n, 0.0);
            std::vector<double> rc (a.ref.frames.size(), 0.0);
            for (size_t k = 0; k < a.ref.frames.size(); ++k) if (a.ref.frames[k].voiced) rc[k] = a.ref.frames[k].cents + a.octaveCents;
            for (int k = 0; k < n; ++k)
            {
                if (a.user.frames[(size_t) k].voiced) uc[(size_t) k] = a.user.frames[(size_t) k].cents;
                const long rk = std::lround (refFrameAt (a, k));
                if (rk >= 0 && rk < (long) rc.size()) ru[(size_t) k] = rc[(size_t) rk];
            }
            // a held reference note's vibrato is not an ornament (the singer keeps their own vibrato): only movement in
            // short reference notes (under 250 ms: runs, turns) or within 60 ms of a note change counts
            std::vector<char> held (a.ref.frames.size(), 0);
            {
                const int edge = (int) std::lround (0.06 / hop);
                for (auto& rn : splitNotes (a.ref))
                    if (rn.end - rn.start >= 0.25)
                    {
                        // a trill or a turn on a long note is an ornament, vibrato is not: the note's middle moving more
                        // than 150 c (5th..95th percentile) is a trill (measured on the user's song: 42 of its 116
                        // melismas are trills, many on long notes that the earlier rule left out)
                        std::vector<double> mid;
                        for (int k = rn.firstFrame + edge; k <= rn.lastFrame - edge && k < (int) a.ref.frames.size(); ++k)
                            if (a.ref.frames[(size_t) k].voiced) mid.push_back (a.ref.frames[(size_t) k].cents);
                        if (mid.size() >= 8)
                        {
                            std::sort (mid.begin(), mid.end());
                            if (mid[mid.size() * 95 / 100] - mid[mid.size() * 5 / 100] > 150.0) continue;
                        }
                        for (int k = rn.firstFrame + edge; k <= rn.lastFrame - edge && k < (int) held.size(); ++k) held[(size_t) k] = 1;
                    }
            }
            std::vector<char> moving ((size_t) n, 0);
            for (int k = w; k + w < n; ++k)
                if (ru[(size_t) (k - w)] > 0 && ru[(size_t) (k + w)] > 0 && ru[(size_t) k] > 0 && std::abs (ru[(size_t) (k + w)] - ru[(size_t) (k - w)]) > 60.0)
                {
                    const long rk = std::lround (refFrameAt (a, k));
                    if (rk >= 0 && rk < (long) held.size() && held[(size_t) rk]) continue;
                    moving[(size_t) k] = 1;
                }
            // stretches: widened by 40 ms, joined across gaps under 80 ms, at least 100 ms long, the vocal singing
            const int widen = (int) std::lround (0.04 / hop), join = (int) std::lround (0.08 / hop), minLen = (int) std::lround (0.1 / hop);
            std::vector<std::pair<int, int>> spans;
            for (int k = 0; k < n; ++k)
                if (moving[(size_t) k])
                {
                    const int s0 = std::max (0, k - widen);
                    int e0 = k;
                    while (e0 + 1 < n && moving[(size_t) e0 + 1]) ++e0;
                    e0 = std::min (n - 1, e0 + widen);
                    if (! spans.empty() && s0 - spans.back().second <= join) spans.back().second = e0;
                    else spans.push_back ({ s0, e0 });
                    k = e0;
                }
            const auto uf = filled (uc, 10);
            const auto rf = filled (rc, 10);
            for (auto [s0, e0] : spans)
            {
                if (e0 - s0 + 1 < minLen) continue;
                int voiced = 0;
                for (int k = s0; k <= e0; ++k) if (uc[(size_t) k] > 0) ++voiced;
                if (voiced < (e0 - s0 + 1) * 0.6) continue;
                // the reference's part: where the first alignment puts it, 60 ms more on each side
                const int r0 = std::max (0, (int) std::floor (refFrameAt (a, s0)) - 12);
                const int r1 = std::min ((int) rf.size() - 1, (int) std::ceil (refFrameAt (a, e0)) + 12);
                if (r1 - r0 < 4) continue;
                const int len = e0 - s0 + 1, m = r1 - r0 + 1;
                auto cost = [&] (int i, int j)
                {
                    const double u = uf[(size_t) (s0 + i)], r = rf[(size_t) (r0 + j)];
                    if (u <= 0 || r <= 0) return 1.5;
                    const double du = (s0 + i + 2 < n && s0 + i - 2 >= 0 && uf[(size_t) (s0 + i + 2)] > 0 && uf[(size_t) (s0 + i - 2)] > 0) ? uf[(size_t) (s0 + i + 2)] - uf[(size_t) (s0 + i - 2)] : 0.0;
                    const double dr = (r0 + j + 2 < (int) rf.size() && r0 + j - 2 >= 0 && rf[(size_t) (r0 + j + 2)] > 0 && rf[(size_t) (r0 + j - 2)] > 0) ? rf[(size_t) (r0 + j + 2)] - rf[(size_t) (r0 + j - 2)] : 0.0;
                    return std::min (3.0, std::abs (u - r) / 100.0) + std::min (2.0, std::abs (du - dr) / 60.0);
                };
                // near the first alignment only (+-60 ms): a turn meets its own turn, not the neighbour's note
                std::vector<int> lo ((size_t) len, 0), hi ((size_t) len, m - 1);
                for (int i = 0; i < len; ++i)
                {
                    const int j0 = (int) std::lround (refFrameAt (a, s0 + i)) - r0;
                    lo[(size_t) i] = std::clamp (j0 - 12, 0, m - 1);
                    hi[(size_t) i] = std::clamp (j0 + 12, 0, m - 1);
                }
                for (int i = 1; i < len; ++i)
                {
                    hi[(size_t) i] = std::max (hi[(size_t) i], lo[(size_t) i - 1]);
                    lo[(size_t) i] = std::min (lo[(size_t) i], hi[(size_t) i - 1] + 1);
                    lo[(size_t) i] = std::min (lo[(size_t) i], hi[(size_t) i]);
                }
                static const int ornAlign = researchEnv ("VM_ORN_ALIGN") ? std::atoi (researchEnv ("VM_ORN_ALIGN")) : 0;   // 0: the ornament follows the alignment, not the vocal's (wrong) shape - measured; 1 = the old pitch DTW
                std::vector<double> path;
                if (ornAlign == 0)
                    for (int i = 0; i < len; ++i) path.push_back (refFrameAt (a, s0 + i) - r0);
                else path = bandDtw (len, lo, hi, cost, nullptr);
                if ((int) path.size() != len) continue;
                std::vector<double> target ((size_t) len, 0.0);
                std::vector<double> diff;
                for (int i = 0; i < len; ++i)
                {
                    const int j = std::clamp ((int) std::lround (path[(size_t) i]), 0, m - 1);
                    target[(size_t) i] = rf[(size_t) (r0 + j)];
                    if (target[(size_t) i] > 0 && uc[(size_t) (s0 + i)] > 0) diff.push_back (std::abs (target[(size_t) i] - uc[(size_t) (s0 + i)]));
                }
                // the vocal sings something else here (another line, more than 1.5 semitones away): left alone
                if (diff.size() < 4 || median (diff) > 150.0) { ++a.ornamentsKept; continue; }
                for (int i = 0; i < len; ++i) if (target[(size_t) i] > 0) a.ornament[(size_t) (s0 + i)] = target[(size_t) i];
                a.ornamentSpans.push_back ({ s0, e0 });
            }
        }
    }

    // The tracker's stray frames taken out of a track (2026-12-10, the online service - no neural pitch there; the user's
    // 62 s excerpt: about 60 short pieces in the vocal's track and 50 in the reference's, 1.2-1.3 s each, mostly at
    // a note's first or last frames and mostly near the tracker's floor, 55-70 Hz, some of them with full confidence).
    // What they did: a reference slip became an ornament's target (the render pulled 350 c down at a note's start),
    // the 150 ms average of Expression took one in (a note's end moved 110-140 c up), Steady's 200 ms average took
    // the vocal's own in (a note's start moved 120 c up), and each became a "note" of its own.
    //   - the track is cut where the pitch steps more than 120 c between two hops (no voice does);
    //   - the voice's range is read from the pieces of 100 ms and more (5th..95th percentile, a fifth more each side);
    //   - a piece outside the range goes an octave (or two, or an octave and a fifth) back where that puts it in the
    //     range and right at its neighbour's edge (within 200 c); else it is taken out;
    //   - a piece under 40 ms inside the range stays only when it meets a neighbour within 400 c;
    //   - a hole made this way inside the voice (60 ms at most, its two edges within 300 c) is bridged, so a note is
    //     not cut in two; at a note's start or end the frames are simply unvoiced.
    // Returns the number of frames changed.
    int repairTrack (F0Track& t)
    {
        const int n = (int) t.frames.size();
        const double hop = t.hopSeconds;
        if (n < 40 || hop <= 0) return 0;
        auto fr = [&] (double sec) { return std::max (1, (int) std::lround (sec / hop)); };
        std::vector<double> c ((size_t) n, 0.0);
        for (int k = 0; k < n; ++k) if (t.frames[(size_t) k].voiced && t.frames[(size_t) k].cents > 0) c[(size_t) k] = t.frames[(size_t) k].cents;
        struct Seg { int a = 0, b = 0; bool inRange = true, keep = true; double shift = 0.0; };
        std::vector<Seg> segs;
        const double jump = 120.0 * hop / 0.005;
        for (int k = 0; k < n;)
        {
            if (c[(size_t) k] <= 0) { ++k; continue; }
            int e = k;
            while (e + 1 < n && c[(size_t) (e + 1)] > 0 && std::abs (c[(size_t) (e + 1)] - c[(size_t) e]) <= jump) ++e;
            Seg sg; sg.a = k; sg.b = e;
            segs.push_back (sg);
            k = e + 1;
        }
        std::vector<double> body;
        for (auto& sg : segs)
            if (sg.b - sg.a + 1 >= fr (0.1))
                for (int k = sg.a; k <= sg.b; ++k) body.push_back (c[(size_t) k]);
        if (body.size() < 200) return 0;                      // under a second of sure voice: nothing to judge by
        std::sort (body.begin(), body.end());
        const double lo = body[body.size() * 5 / 100] - 700.0, hi = body[body.size() * 95 / 100] + 700.0;
        auto med = [&] (const Seg& sg) { std::vector<double> v (c.begin() + sg.a, c.begin() + sg.b + 1); return median (v); };
        for (auto& sg : segs) { const double m = med (sg); sg.inRange = m >= lo && m <= hi; }
        const int near = fr (0.03);
        // a neighbour's edge next to piece i (the piece before: its last frame; after: its first), NaN when there is
        // none close by or it is out of the range itself
        auto edge = [&] (size_t i, int dir) -> double
        {
            const long j = (long) i + dir;
            if (j < 0 || j >= (long) segs.size()) return std::numeric_limits<double>::quiet_NaN();
            const auto& o = segs[(size_t) j];
            if (! o.inRange || ! o.keep) return std::numeric_limits<double>::quiet_NaN();
            const int gap = dir < 0 ? segs[i].a - o.b : o.a - segs[i].b;
            if (gap > near) return std::numeric_limits<double>::quiet_NaN();
            return dir < 0 ? c[(size_t) o.b] : c[(size_t) o.a];
        };
        for (size_t i = 0; i < segs.size(); ++i)
        {
            auto& sg = segs[i];
            if (sg.inRange) continue;
            sg.keep = false;
            const double m = med (sg);
            const double before = edge (i, -1), after = edge (i, 1);
            double best = 1e18;
            for (double o : { 1200.0, -1200.0, 2400.0, -2400.0, 1902.0, -1902.0 })
            {
                if (m + o < lo + 700.0 - 200.0 || m + o > hi - 700.0 + 200.0) continue;     // into the sung range itself
                double d = 1e18;
                if (! std::isnan (before)) d = std::min (d, std::abs (c[(size_t) sg.a] + o - before));
                if (! std::isnan (after)) d = std::min (d, std::abs (c[(size_t) sg.b] + o - after));
                if (d <= 200.0 && d < best) { best = d; sg.shift = o; sg.keep = true; }
            }
        }
        for (size_t i = 0; i < segs.size(); ++i)
        {
            auto& sg = segs[i];
            if (! sg.inRange || sg.b - sg.a + 1 >= fr (0.04)) continue;
            const double before = edge (i, -1), after = edge (i, 1);
            const bool lone = (i == 0 || sg.a - segs[i - 1].b > near) && (i + 1 >= segs.size() || segs[i + 1].a - sg.b > near);
            if (lone) { if (sg.b - sg.a + 1 <= 3) sg.keep = false; continue; }
            const bool meets = (! std::isnan (before) && std::abs (c[(size_t) sg.a] - before) <= 400.0)
                            || (! std::isnan (after) && std::abs (c[(size_t) sg.b] - after) <= 400.0);
            if (! meets) sg.keep = false;
        }
        int changed = 0;
        std::vector<char> removed ((size_t) n, 0);
        for (auto& sg : segs)
            for (int k = sg.a; k <= sg.b; ++k)
            {
                if (! sg.keep) { c[(size_t) k] = 0.0; removed[(size_t) k] = 1; ++changed; }
                else if (sg.shift != 0.0) { c[(size_t) k] += sg.shift; ++changed; }
            }
        // holes made inside the voice: bridged when short and the two sides meet
        for (int k = 0; k < n;)
        {
            if (! removed[(size_t) k]) { ++k; continue; }
            int e = k;
            while (e + 1 < n && removed[(size_t) (e + 1)]) ++e;
            if (k > 0 && e + 1 < n && c[(size_t) (k - 1)] > 0 && c[(size_t) (e + 1)] > 0 && e - k + 1 <= fr (0.06)
                && std::abs (c[(size_t) (k - 1)] - c[(size_t) (e + 1)]) <= 300.0)
                for (int q = k; q <= e; ++q)
                    c[(size_t) q] = c[(size_t) (k - 1)] + (c[(size_t) (e + 1)] - c[(size_t) (k - 1)]) * (q - k + 1) / double (e - k + 2);
            k = e + 1;
        }
        if (changed == 0) return 0;
        for (int k = 0; k < n; ++k)
        {
            auto& f = t.frames[(size_t) k];
            const double was = f.voiced ? f.cents : 0.0;
            if (c[(size_t) k] == was) continue;
            if (c[(size_t) k] <= 0) { f.voiced = false; f.cents = 0.0; f.hz = 0.0; f.confidence = 0.0; }
            else { f.voiced = true; f.cents = c[(size_t) k]; f.hz = centsToHz (c[(size_t) k]); f.confidence = std::min (f.confidence, 0.3); }
        }
        return changed;
    }

    F0Track withNeuralPitch (const F0Track& ours, const std::vector<double>& hz, double hop, int* changedFrames)
    {
        F0Track t = ours;
        int changed = 0;
        if (hz.empty() || hop <= 0) return t;
        for (auto& fr : t.frames)
        {
            if (! fr.voiced) continue;
            const double x = fr.time / hop;
            const size_t i0 = std::min (hz.size() - 1, (size_t) std::max (0.0, std::floor (x))), i1 = std::min (hz.size() - 1, i0 + 1);
            double v = 0;
            if (hz[i0] > 0 && hz[i1] > 0) v = std::exp (std::log (hz[i0]) + (std::log (hz[i1]) - std::log (hz[i0])) * (x - (double) i0));
            else v = hz[i0] > 0 ? hz[i0] : hz[i1];
            if (v <= 0) continue;
            double cents = hzToCents (v);
            // a neural octave jump on a note ours is sure of is rare but loud: ours stays there; so does ours on any other
            // large disagreement (a fifth, two octaves) where ours is very sure
            if (std::abs (std::abs (cents - fr.cents) - 1200.0) < 80.0 && fr.confidence > 0.8) continue;
            if (std::abs (cents - fr.cents) > 150.0 && fr.confidence > 0.9) continue;
            if (std::abs (cents - fr.cents) > 20.0) ++changed;
            fr.cents = cents; fr.hz = v;
        }
        if (changedFrames != nullptr) *changedFrames = changed;
        return t;
    }

    // the neural track takes over completely: pitch and voicing, frame by frame (see MatchExtras::neuralReplaces)
    static F0Track neuralOnly (const F0Track& ours, const std::vector<double>& hz, double hop)
    {
        F0Track t = ours;
        if (hz.empty() || hop <= 0) return t;
        for (auto& fr : t.frames)
        {
            const double x = fr.time / hop;
            const size_t i0 = std::min (hz.size() - 1, (size_t) std::max (0.0, std::floor (x))), i1 = std::min (hz.size() - 1, i0 + 1);
            double v = 0;
            if (hz[i0] > 0 && hz[i1] > 0) v = std::exp (std::log (hz[i0]) + (std::log (hz[i1]) - std::log (hz[i0])) * (x - (double) i0));
            else v = (x - (double) i0 < 0.5 ? hz[i0] : hz[i1]);
            if (v > 0) { fr.voiced = true; fr.hz = v; fr.cents = hzToCents (v); fr.voicedProb = 1.0; fr.confidence = 1.0; }
            else { fr.voiced = false; fr.hz = 0.0; fr.cents = 0.0; fr.voicedProb = 0.0; fr.confidence = 0.0; }
        }
        return t;
    }

    MatchAnalysis analyseMatch (const Signal& vocal, const Signal& reference, const std::function<bool (double)>& progress, const MatchExtras& extras)
    {
        MatchAnalysis a;
        auto report = [&] (double x) { return ! progress || progress (x); };
        a.user = neuralTrack (vocal, PYin().analyse (vocal), net(), NeuralMode::hybrid, net().voicingAssist,
                              [&] (double x) { return report (0.35 * x); });
        if (extras.vocalNeuralHz != nullptr) a.user = extras.neuralReplaces ? neuralOnly (a.user, *extras.vocalNeuralHz, extras.neuralHopSeconds) : withNeuralPitch (a.user, *extras.vocalNeuralHz, extras.neuralHopSeconds);
        static const bool noRepair = researchEnv ("VM_NO_REPAIR") != nullptr;      // (research switch)
        if (! noRepair) repairTrack (a.user);
        if (extras.vocalFillHz != nullptr && ! extras.vocalFillHz->empty() && extras.neuralHopSeconds > 0)
        {
            const auto& hz = *extras.vocalFillHz;
            a.userFillHz.assign (a.user.frames.size(), 0.0);
            for (size_t k = 0; k < a.user.frames.size(); ++k)
                if (! a.user.frames[k].voiced)
                {
                    const size_t i = std::min (hz.size() - 1, (size_t) std::lround (a.user.frames[k].time / extras.neuralHopSeconds));
                    a.userFillHz[k] = hz[i] > 0 ? hz[i] : 0.0;
                }
        }
        if (! report (0.35)) return a;
        a.ref = neuralTrack (reference, PYin().analyse (reference), net(), NeuralMode::hybrid, net().voicingAssist,
                             [&] (double x) { return report (0.35 + 0.35 * x); });
        if (extras.referenceNeuralHz != nullptr) a.ref = extras.neuralReplaces ? neuralOnly (a.ref, *extras.referenceNeuralHz, extras.neuralHopSeconds) : withNeuralPitch (a.ref, *extras.referenceNeuralHz, extras.neuralHopSeconds);
        if (! noRepair) repairTrack (a.ref);
        if (! report (0.70)) return a;
        a.refFrameOfUser = alignTakes (vocal, a.user, reference, a.ref, &a.alignCost, extras.vocalContent, extras.referenceContent);
        if (! report (0.95)) return a;
        realignSharedTimeline (a);

        // the octave between the singers, the reference's tuning and key
        auto refAt = [&] (double rf) -> const F0Frame* {
            const long k = std::lround (rf);
            return (k >= 0 && k < (long) a.ref.frames.size() && a.ref.frames[(size_t) k].voiced) ? &a.ref.frames[(size_t) k] : nullptr;
        };
        {
            // the distance between the two voices over the lined-up time, in 10 c bins over +-4 octaves: an octave apart
            // (a man and a woman), and also another key - the vocal sung a semitone or more below or above the reference
            // the whole song long (2026-11-10, the user's second pair: 100 c below; version 12 knew only octaves, moved
            // some notes a semitone up and kept the others: two keys at once)
            const int nb = 961;                                   // -4800 .. +4800
            std::vector<double> hist ((size_t) nb, 0.0), hs ((size_t) nb, 0.0);
            std::vector<double> diffs;
            for (size_t k = 0; k < a.user.frames.size(); ++k)
                if (a.user.frames[k].voiced)
                    if (auto* r = refAt (refFrameAt (a, (int) k)))
                    {
                        const double d = a.user.frames[k].cents - r->cents;
                        if (std::abs (d) > 4800.0) continue;
                        hist[(size_t) std::lround ((d + 4800.0) / 10.0)] += 1;
                        diffs.push_back (d);
                    }
            for (int i = 0; i < nb; ++i)
                for (int j = -3; j <= 3; ++j)
                    if (i + j >= 0 && i + j < nb) hs[(size_t) i] += hist[(size_t) (i + j)] * std::exp (-0.5 * (j / 1.5) * (j / 1.5));
            const double peak = (double) (std::max_element (hs.begin(), hs.end()) - hs.begin()) * 10.0 - 4800.0;
            const double octave = 1200.0 * std::round (peak / 1200.0);
            const double semis = 100.0 * std::round (peak / 100.0);
            a.keyShiftCents = 0.0;
            if (semis != octave && std::abs (peak - semis) <= 20.0 && diffs.size() >= 400)
            {
                // believed only when (independent test, 2026-11-10):
                // - the voices sit clearly nearer that distance than the octave: a singer who is just flat (up to about
                //   75 c) stays in the reference's key, and the notes are tuned up;
                // - it is one distance, not a harmony line: a third above is 300 c on some notes and 400 c on others, a
                //   whole other key is the same distance everywhere (the user's second song: 40 % of the time at -100 c,
                //   16-18 % at -200 c or 0 c; a harmony stem on 80 % of the notes split between +300 and +400);
                // - it holds all song long: in at least three of its four quarters
                auto nearIn = [] (const std::vector<double>& v, size_t a0, size_t a1, double c)
                { return (double) std::count_if (v.begin() + (long) a0, v.begin() + (long) a1, [&] (double d) { return std::abs (d - c) <= 50.0; }); };
                const size_t N = diffs.size();
                const double atSemis = nearIn (diffs, 0, N, semis), atOct = nearIn (diffs, 0, N, octave);
                const double side = std::max (nearIn (diffs, 0, N, semis - 100.0), nearIn (diffs, 0, N, semis + 100.0));
                int quarters = 0;
                for (int q = 0; q < 4; ++q)
                {
                    const size_t a0 = N * (size_t) q / 4, a1 = N * (size_t) (q + 1) / 4;
                    if (nearIn (diffs, a0, a1, semis) >= 1.5 * nearIn (diffs, a0, a1, octave)) ++quarters;
                }
                if (atSemis >= 1.5 * atOct && atSemis >= 0.2 * (double) N && atSemis >= 2.0 * side && quarters >= 3)
                    a.keyShiftCents = semis - octave;
            }
            a.octaveCents = octave + a.keyShiftCents;
            // where the song's key is read: the reference - or, when it has under 5 s of voice (no reference to speak of,
            // or one that is silent), the vocal itself (v14: cleaning by the song's key alone; user 2026-11-23)
            {
                double refVoiced = 0, userVoiced = 0;
                for (auto& fr : a.ref.frames) if (fr.voiced) refVoiced += a.ref.hopSeconds;
                for (auto& fr : a.user.frames) if (fr.voiced) userVoiced += a.user.hopSeconds;
                a.keyFromVocal = refVoiced < 5.0 && userVoiced > refVoiced;
            }
            const F0Track& keySrc = a.keyFromVocal ? a.user : a.ref;
            double sx = 0, sy = 0;
            std::array<double, 12> pcs {};
            for (auto& fr : keySrc.frames) if (fr.voiced) { const double ph = 2 * pi * fr.cents / 100.0; sx += std::cos (ph); sy += std::sin (ph); }
            a.tuningCents = (sx == 0 && sy == 0) ? 0.0 : std::atan2 (sy, sx) / (2 * pi) * 100.0;
            for (auto& fr : keySrc.frames)
                if (fr.voiced) pcs[(size_t) ((((int) std::lround ((fr.cents - a.tuningCents) / 100.0)) % 12 + 12) % 12)] += 1;
            // Krumhansl-Kessler key profiles (published 1982 listening data)
            static const double maj[12] = { 6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88 };
            static const double mnr[12] = { 6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17 };
            auto corr = [&] (const double* p, int root) {
                double mx = 0, my = 0;
                for (int i = 0; i < 12; ++i) { mx += pcs[(size_t) ((i + root) % 12)]; my += p[i]; }
                mx /= 12; my /= 12;
                double sxy = 0, sxx = 0, syy = 0;
                for (int i = 0; i < 12; ++i) { const double x = pcs[(size_t) ((i + root) % 12)] - mx, y = p[i] - my; sxy += x * y; sxx += x * x; syy += y * y; }
                return sxy / std::sqrt (sxx * syy + 1e-12);
            };
            double best = -2;
            for (int root = 0; root < 12; ++root)
                for (int minor = 0; minor < 2; ++minor)
                    if (const double c = corr (minor ? mnr : maj, root); c > best) { best = c; a.keyRoot = root; a.keyMinor = minor; }
            static const int majSteps[7] = { 0, 2, 4, 5, 7, 9, 11 }, minSteps[7] = { 0, 2, 3, 5, 7, 8, 10 };
            a.scale.fill (false);
            for (int s : (a.keyMinor ? minSteps : majSteps)) a.scale[(size_t) ((a.keyRoot + s) % 12)] = true;

            // the song's own scale, learned from the reference's held notes (>= 120 ms): its degrees in cents over the octave,
            // not 12 fixed classes, so any mode works - major / minor, Phrygian or Hijaz colours, borrowed notes, and
            // degrees between the semitones (a maqom's neutral second / third). Measured on the user's song: 7 degrees,
            // 99.7 % of the time, each within 1.5 c of 12-TET. Needs 8 s of held notes, else the key profile above stays.
            const auto held = splitNotes (keySrc);
            std::vector<std::pair<double, double>> hn;          // (centre, seconds)
            double total = 0;
            for (auto& rn : held) if (rn.end - rn.start >= 0.12) { hn.push_back ({ rn.centreCents, rn.end - rn.start }); total += rn.end - rn.start; }
            // tuning from note centres (not slides), twice: the second time only notes near the first grid, so a
            // degree between the semitones does not pull it
            auto circ = [&] (double centre0, bool near) {
                double x = 0, y = 0;
                for (auto [c, d] : hn)
                {
                    const double off = std::remainder (c - centre0, 100.0);
                    if (near && std::abs (off) > 25.0) continue;
                    const double ph = 2 * pi * c / 100.0; x += d * std::cos (ph); y += d * std::sin (ph);
                }
                return (x == 0 && y == 0) ? centre0 : std::atan2 (y, x) / (2 * pi) * 100.0;
            };
            const double keyTuning = a.tuningCents;      // the key above was found on this tuning
            if (! hn.empty()) { a.tuningCents = circ (0.0, false); a.tuningCents = circ (a.tuningCents, true); }
            a.degrees.clear();
            a.scaleLearned = false;
            if (total >= 8.0)
            {
                // held time over the octave in 5 c bins, smoothed (12 c), peaks with >= 1.5 % of the time within +-40 c,
                // at least 60 c apart; each degree = the time-weighted circular mean of the notes within 40 c
                const int nb = 240;
                std::vector<double> h ((size_t) nb, 0.0), hs ((size_t) nb, 0.0);
                for (auto [c, d] : hn) h[(size_t) (((int) std::floor (std::fmod (std::fmod (c, 1200.0) + 1200.0, 1200.0) / 5.0)) % nb)] += d;
                for (int i = 0; i < nb; ++i)
                    for (int j = -7; j <= 7; ++j) hs[(size_t) i] += h[(size_t) ((i + j + nb) % nb)] * std::exp (-0.5 * (j * 5.0 / 12.0) * (j * 5.0 / 12.0));
                std::vector<std::pair<double, double>> peaks;   // (weight, cents)
                for (int i = 0; i < nb; ++i)
                {
                    if (hs[(size_t) i] < hs[(size_t) ((i + 1) % nb)] || hs[(size_t) i] < hs[(size_t) ((i - 1 + nb) % nb)]) continue;
                    const double c0 = i * 5.0 + 2.5;
                    // the degree = the time-weighted median of the notes within 40 c (a few flat notes do not pull it);
                    // it needs 1.5 % of the held time, at least 0.25 s and two notes (one passing note is not a degree)
                    double w = 0; int cnt = 0;
                    std::vector<std::pair<double, double>> near;
                    for (auto [c, d] : hn)
                    {
                        const double off = std::remainder (c - c0, 1200.0);
                        if (std::abs (off) > 40.0) continue;
                        w += d; ++cnt; near.push_back ({ off, d });
                    }
                    if (w < std::max (0.015 * total, 0.25) || cnt < 2) continue;
                    std::sort (near.begin(), near.end());
                    auto quant = [&] (double q) { double acc = 0; for (auto [off, d] : near) { acc += d; if (acc >= q * w) return off; } return near.back().first; };
                    const double med = quant (0.5), spread = quant (0.75) - quant (0.25);
                    double deg = std::fmod (c0 + med + 1200.0, 1200.0);
                    // off the semitone grid (more than 25 c): a real degree between the semitones is sung tightly and
                    // often; a loose cluster there is a sloppy singer, not a degree. On the grid: a loose cluster is the
                    // grid's note (an imprecise reference does not move the targets); a tight one keeps its intonation.
                    const double offGrid = std::remainder (deg - a.tuningCents, 100.0);
                    if (std::abs (offGrid) > 25.0)
                    {
                        if (w < 0.04 * total || cnt < 3 || spread > 30.0) continue;
                    }
                    else if (spread > 20.0) deg = std::fmod (deg - offGrid + 1200.0, 1200.0);
                    peaks.push_back ({ w, deg });
                }
                std::sort (peaks.begin(), peaks.end(), [] (auto& p, auto& q) { return p.first > q.first; });
                for (auto [w, c] : peaks)
                {
                    bool close = false;
                    for (double d : a.degrees) if (std::abs (std::remainder (d - c, 1200.0)) < 60.0) close = true;
                    if (! close) a.degrees.push_back (c);
                }
                std::sort (a.degrees.begin(), a.degrees.end());
                if (a.degrees.size() >= 5)
                {
                    a.scaleLearned = true;
                    a.scale.fill (false);
                    for (double d : a.degrees) a.scale[(size_t) (((int) std::lround ((d - a.tuningCents) / 100.0) % 12 + 12) % 12)] = true;
                }
                else a.degrees.clear();
            }
            // without a learned scale the key's notes stay on the tuning the key was found on (a reference with few
            // held notes near +-50 c could flip the tuning by a semitone - found by the independent test)
            if (! a.scaleLearned) a.tuningCents = keyTuning;
            // no reference, and the backing track's key is known (Max Guide): the track's tuning is the grid - the
            // degrees learned on the vocal that sit within 25 c of it move onto it (one further off is a degree
            // between the semitones and stays); the track's key replaces the vocal's own when the finder is sure
            a.keyFromSong = false;
            a.placeShiftCents = 0.0;
            if (a.keyFromVocal && extras.song.valid && extras.song.assumed)
                a.placeShiftCents = std::remainder (extras.song.tuningCents - a.tuningCents, 100.0);
            else if (a.keyFromVocal && extras.song.valid)
            {
                const double grid = std::remainder (extras.song.tuningCents, 100.0);
                for (double& d : a.degrees)
                {
                    const double off = std::remainder (d - grid, 100.0);
                    if (std::abs (off) <= 25.0) d = std::fmod (d - off + 1200.0, 1200.0);
                }
                a.tuningCents = grid;
                if (extras.song.confidence >= 0.15)
                {
                    a.keyRoot = ((extras.song.root % 12) + 12) % 12; a.keyMinor = extras.song.minor; a.keyFromSong = true;
                    if (! a.scaleLearned)
                    {
                        a.scale.fill (false);
                        for (int s : (a.keyMinor ? minSteps : majSteps)) a.scale[(size_t) ((a.keyRoot + s) % 12)] = true;
                    }
                }
            }
            // a reference within 15 c of A=440 (the usual case: the three reference songs measured +0.5, +0.3, -2.4 c) puts
            // the vocal exactly on A=440 (user 2026-12-11 23:10); further off it keeps following the reference. The degrees
            // sitting on the semitone grid move with it; degrees between the semitones stay (a maqom's neutral note)
            if (! a.keyFromVocal && std::abs (std::remainder (a.tuningCents, 100.0)) < 15.0 && std::abs (std::remainder (a.tuningCents, 100.0)) > 0.0)
            {
                const double delta = -std::remainder (a.tuningCents, 100.0);
                for (double& d : a.degrees)
                    if (std::abs (std::remainder (d - a.tuningCents, 100.0)) <= 25.0) d = std::fmod (std::fmod (d + delta, 1200.0) + 1200.0, 1200.0);
                a.tuningCents += delta;
            }
            // all of it in the vocal's key: the reference's degrees and tuning moved by the key shift (the key's pitch
            // classes stay the reference's; they are read through the moved tuning)
            if (a.keyShiftCents != 0.0)
            {
                a.tuningCents += a.keyShiftCents;
                for (auto& d : a.degrees) d = std::fmod (std::fmod (d + a.keyShiftCents, 1200.0) + 1200.0, 1200.0);
                std::sort (a.degrees.begin(), a.degrees.end());
            }
        }

        if (! researchEnv ("VM_NOREFINE")) refineByPitch (a);   // (research switch)
        if (! researchEnv ("VM_NO_RUNLAG")) refineRuns (a);      // (research switch)
        // (19:24, 1:51 of the user's song) inside a note the singer HOLDS (its line within 40 c) the pitch refinement has
        // nothing to hold on to and lays the reference's run over it a frame or twenty out of step; on one timeline the
        // smoothed clock alignment is used there instead - the run comes as the reference sings it, in time
        if (a.sharedTimeline)
        {
            const long n = (long) a.refFrameOfUser.size();
            const double hop = a.user.hopSeconds;
            std::vector<double> d ((size_t) n), m ((size_t) n), cum ((size_t) n + 1, 0.0), win;
            for (long q = 0; q < n; ++q) d[(size_t) q] = a.refFrameOfUser[(size_t) q] - (double) q;
            const long hm = (long) std::lround (0.3 / hop), hb = (long) std::lround (0.1 / hop);
            for (long q = 0; q < n; ++q)
            {
                win.assign (d.begin() + std::max (0L, q - hm), d.begin() + std::min (n, q + hm + 1));
                std::nth_element (win.begin(), win.begin() + (long) win.size() / 2, win.end());
                m[(size_t) q] = win[win.size() / 2];
            }
            for (long q = 0; q < n; ++q) cum[(size_t) q + 1] = cum[(size_t) q] + m[(size_t) q];
            for (const auto& nt : splitNotes (a.user))
            {
                if (nt.end - nt.start < 0.3) continue;
                std::vector<double> v;
                for (int q = nt.firstFrame; q <= nt.lastFrame && q < n; ++q) if (a.user.frames[(size_t) q].voiced) v.push_back (a.user.frames[(size_t) q].cents);
                if (v.size() < 10) continue;
                std::sort (v.begin(), v.end());
                if (v[v.size() * 9 / 10] - v[v.size() / 10] > 40.0) continue;          // not held: the refinement stays
                for (long q = std::max (0, nt.firstFrame); q <= std::min ((long) nt.lastFrame, n - 1); ++q)
                {
                    const long q0 = std::max (0L, q - hb), q1 = std::min (n - 1, q + hb);
                    a.refFrameOfUser[(size_t) q] = (double) q + (cum[(size_t) q1 + 1] - cum[(size_t) q0]) / (double) (q1 - q0 + 1);
                }
            }
        }

        // the notes and what the reference sings over each one
        const auto refNotes = splitNotes (a.ref);
        for (const auto& n : splitNotes (a.user))
        {
            MatchNote m;
            m.note = n;
            m.userCents = n.centreCents;
            {
                // the centre of the note's sustain (its middle 60 %): the way in (a scoop) and out pull the whole-note
                // median off by 10..20 c on a real voice (measured on the user's song, 2026-11-09)
                std::vector<double> mid;
                const int len = n.lastFrame - n.firstFrame + 1;
                for (int k = n.firstFrame + len / 5; k <= n.lastFrame - len / 5; ++k)
                    if (a.user.frames[(size_t) k].voiced) mid.push_back (a.user.frames[(size_t) k].cents);
                if (mid.size() >= 4) m.userCents = median (mid);
            }
            {
                // how unsteady the note is: the spread of its line, 40 ms in from each end (the edges are the way in / out)
                std::vector<double> sp;
                const int e = (int) std::lround (0.04 / a.user.hopSeconds);
                for (int k = n.firstFrame + e; k <= n.lastFrame - e; ++k) if (a.user.frames[(size_t) k].voiced) sp.push_back (a.user.frames[(size_t) k].cents);
                if (sp.size() >= 4)
                {
                    double mean = 0; for (double v : sp) mean += v; mean /= (double) sp.size();
                    double ss = 0; for (double v : sp) ss += (v - mean) * (v - mean);
                    m.spreadCents = std::sqrt (ss / (double) sp.size());
                }
            }
            static const bool weighted = researchEnv ("VM_WCENTRE") != nullptr;      // (research switch, v14 part 2)
            if (weighted)
            {
                std::vector<double> all;
                for (int k = n.firstFrame; k <= n.lastFrame; ++k) if (a.user.frames[(size_t) k].voiced) all.push_back (a.user.frames[(size_t) k].cents);
                if (const double c = steadyCentre (all, a.user.hopSeconds); ! std::isnan (c)) m.userCents = c;
            }
            const int len = n.lastFrame - n.firstFrame + 1;
            const int k0 = n.firstFrame + len / 5, k1 = n.lastFrame - len / 5;     // the middle: leave the way in / out
            std::vector<double> rc;
            int total = 0;
            double rlo = 1e18, rhi = -1e18;
            for (int k = k0; k <= std::max (k0, k1); ++k)
            {
                ++total;
                const double rf = refFrameAt (a, k);
                rlo = std::min (rlo, rf); rhi = std::max (rhi, rf);
                if (auto* r = refAt (rf)) rc.push_back (r->cents + a.octaveCents);
            }
            m.refVoiced = total > 0 ? (double) rc.size() / total : 0.0;
            m.refCents = rc.empty() ? m.userCents : median (rc);
            if (weighted && ! rc.empty())
                if (const double c = steadyCentre (rc, a.user.hopSeconds); ! std::isnan (c)) m.refCents = c;
            // the pitch the reference holds longest there (the peak of its pitch over the note, 5 c bins smoothed to
            // 20 c, the mean within 25 c of it): a median falls between two notes when the lined-up time takes in a
            // slide or a bend (the user's second song: a held note's median 40 c between two degrees)
            // (research only: measured worse on the user's second song - melismas 27.6 -> 32.5 c, off the scale over
            // 15 c 11.3 -> 15.1 % - so the median stays)
            if (rc.size() >= 8 && n.end - n.start >= 0.25 && researchEnv ("VM_MODE_REF"))
            {
                const double lo = *std::min_element (rc.begin(), rc.end()), hi = *std::max_element (rc.begin(), rc.end());
                const int nb = (int) ((hi - lo) / 5.0) + 1;
                if (nb > 1 && nb < 2000)
                {
                    std::vector<double> h ((size_t) nb, 0.0), hs ((size_t) nb, 0.0);
                    for (double x : rc) h[(size_t) std::min (nb - 1, (int) ((x - lo) / 5.0))] += 1.0;
                    for (int i = 0; i < nb; ++i)
                        for (int j = -4; j <= 4; ++j)
                            if (i + j >= 0 && i + j < nb) hs[(size_t) i] += h[(size_t) (i + j)] * std::exp (-0.5 * (j / 2.0) * (j / 2.0));
                    const double peak = lo + 5.0 * (double) (std::max_element (hs.begin(), hs.end()) - hs.begin()) + 2.5;
                    double sum = 0; int cnt = 0;
                    for (double x : rc) if (std::abs (x - peak) <= 25.0) { sum += x; ++cnt; }
                    if (cnt >= 4) m.refCents = sum / cnt;
                }
            }
            // one sung note over two or more of the reference's (v14 part 3). The median over the lined-up time then falls
            // between them or on the other one, and a note the singer had right was moved a semitone away (the user's
            // second song: 12 held notes, 8.8 s). When the reference holds two or more pitches there (each steady for
            // 80 ms within 25 c, at least 80 c apart) and the singer is within 45 c of one of them, that one is the
            // reference's note for this note.
            if (! researchEnv ("VM_NO_PLATEAU") && n.end - n.start >= 0.2)
            {
                struct Plateau { double cents; int frames; };
                std::vector<Plateau> pl;
                std::vector<double> run;
                auto close = [&] { if ((int) run.size() >= (int) std::lround (0.08 / a.user.hopSeconds)) pl.push_back ({ median (run), (int) run.size() }); run.clear(); };
                for (int k = n.firstFrame; k <= n.lastFrame; ++k)
                {
                    const auto* r = refAt (refFrameAt (a, k));
                    if (r == nullptr) { close(); continue; }
                    const double c = r->cents + a.octaveCents;
                    if (! run.empty() && std::abs (c - median (run)) > 25.0) close();
                    run.push_back (c);
                }
                close();
                if (pl.size() >= 2)
                {
                    double lo = 1e18, hi = -1e18;
                    const Plateau* near = nullptr;
                    for (auto& q : pl)
                    {
                        lo = std::min (lo, q.cents); hi = std::max (hi, q.cents);
                        if (near == nullptr || std::abs (q.cents - m.userCents) < std::abs (near->cents - m.userCents)) near = &q;
                    }
                    // (... and only when it explains the note clearly better than the median does - by 25 c: on the
                    // user's first song two long notes 10 c from the median were handed a plateau 15 c away, and the
                    // reference's slow line, counted from it, pulled them 10 c off the scale)
                    if (hi - lo >= 80.0 && std::abs (near->cents - m.userCents) <= 45.0
                        && std::abs (near->cents - m.userCents) + 25.0 < std::abs (m.refCents - m.userCents)) m.refCents = near->cents;
                }
            }
            {
                const double deg = nearestScaleCents (a, m.refCents);
                static const double snap = researchEnv ("VM_SNAP") ? std::atof (researchEnv ("VM_SNAP")) : 40.0;   // (research switch)
                // within 40 c of a degree: that degree (a wider rule - 70 c when the nearest semitone is not in the song -
                // moved notes both voices sing to a semitone neither sings: independent test, 2026-11-10; dropped)
                // else onto the nearest semitone of the song's tuning when within 35 c (a chromatic note the reference
                // sings: in tune, never moved a semitone)
                const double semi = std::round ((m.refCents - a.tuningCents) / 100.0) * 100.0 + a.tuningCents;
                // between two semitones (35-65 c from both: a centre smeared over a slide), the one the singer is nearer
                const double lo = std::floor ((m.refCents - a.tuningCents) / 100.0) * 100.0 + a.tuningCents, hi = lo + 100.0;
                const double between = std::abs (m.userCents - lo) <= std::abs (m.userCents - hi) ? lo : hi;
                m.refDegreeCents = std::abs (deg - m.refCents) <= snap ? deg : std::abs (semi - m.refCents) <= 35.0 ? semi : between;
            }
            for (auto& rn : refNotes)
                if (rn.lastFrame >= rlo && rn.firstFrame <= rhi) ++m.refNotes;
            m.harmonyCents = nearestScaleCents (a, m.userCents) + a.placeShiftCents;
            m.ownCents = ownTargetCents (a, m.userCents) + a.placeShiftCents;
            a.notes.push_back (m);
        }
        for (int i = 0; i < (int) a.notes.size(); ++i)
        {
            auto& m = a.notes[(size_t) i];
            m.features = noteFeatures (a, i);
            m.prob = noteModel (m.features);
            // a harmony is a line, not one note: a note whose phrase keeps another distance is not one
            if (m.features.v[4] > 1.5) { m.prob[1] += m.prob[2]; m.prob[2] = 0.0; }
        }
        findOrnaments (a);
        decideMatch (a, {});
        report (1.0);
        return a;
    }

    namespace
    {
        // how far a note cleaned by the key alone moves: steady notes noRefStrength, sliding / wobbling ones down to noRefUnsteadyStrength
        double noRefStrengthFor (const MatchNote& m, const MatchSettings& s)
        {
            const double span = std::max (1.0, s.noRefUnsteadyAboveCents - s.noRefSteadyBelowCents);
            const double f = std::clamp ((m.spreadCents - s.noRefSteadyBelowCents) / span, 0.0, 1.0);
            return s.noRefStrength + f * (s.noRefUnsteadyStrength - s.noRefStrength);
        }

        void setTarget (MatchNote& m, const MatchSettings& s, double placeShift)
        {
            if (! std::isnan (m.manualCents)) { m.targetCents = m.manualCents; return; }     // by hand: exactly there
            switch (m.decision)
            {
                case MatchDecision::tuned: m.targetCents = m.userCents + s.amount * ((s.onScale ? m.refDegreeCents : m.refCents) - m.userCents); break;
                case MatchDecision::harmony: m.targetCents = m.userCents + s.amount * (m.harmonyCents - m.userCents); break;
                case MatchDecision::kept:
                    // sung another way on purpose: that note stays, in tune (a note kept by hand stays as sung)
                    m.targetCents = (s.tuneOwnNotes && ! m.userChoice && std::abs (m.ownCents - m.userCents) >= s.inTuneCents)
                                  ? m.userCents + s.amount * (m.ownCents - m.userCents) : m.userCents;
                    break;
                case MatchDecision::inTune:
                    // already with the reference: stays as sung (snapping these moved notes that match the reference by
                    // 10-69 c when the reference itself is off its scale: independent test, 2026-11-10)
                    m.targetCents = m.userCents;
                    // ... unless it is a held note that sits off the song's scale by more than a listener lets pass
                    // (v14 part 2: on the user's first song 10 of the 12 steady stretches still over 15 c off the scale
                    // were in notes counted "in tune" - with the reference's measured centre, which takes in its slides).
                    // Only up to scaleCapCents (35 in v14, 45 now): further away the degree found may be the wrong one.
                    if (s.onScale && s.scaleToleranceCents > 0.0 && m.note.end - m.note.start >= 0.2)
                    {
                        const double d = m.refDegreeCents - m.userCents;
                        if (std::abs (d) > s.scaleToleranceCents && std::abs (d) <= s.scaleCapCents) m.targetCents = m.userCents + s.amount * d;
                    }
                    break;
                case MatchDecision::noReference:
                    // the reference is silent here: the note is cleaned by the song's key alone (v14; user 2026-11-23) -
                    // onto the song's degree or its own semitone as a note sung its own way is, never more than 50 c
                    m.targetCents = m.userCents;
                    if (s.tuneByKey)
                    {
                        const double d = m.ownCents - m.userCents;
                        if (std::abs (d) >= s.inTuneCents && std::abs (d) <= 50.0 + std::abs (placeShift)) m.targetCents = m.userCents + s.amount * noRefStrengthFor (m, s) * d;
                    }
                    break;
                default: m.targetCents = m.userCents; break;
            }
        }
    }

    void decideMatch (MatchAnalysis& a, const MatchSettings& s)
    {
        // ownWay 0.5 = the model as trained; higher = a difference counts as on purpose sooner
        const double w = std::exp ((s.ownWay - 0.5) * 4.0);
        for (auto& m : a.notes)
        {
            if (m.userChoice) { setTarget (m, s, a.placeShiftCents); continue; }
            if (m.refVoiced < 0.4) m.decision = MatchDecision::noReference;
            else
            {
                const double pm = m.prob[0], po = m.prob[1] * w, ph = m.prob[2] * w;
                // a slip of the voice is small: further than this from the reference's note is never "fixed" on its
                // own (1.5 semitones at Balanced, 2.5 at Strict, 0.5 at Loose); a blip under 80 ms (a scoop, a slide,
                // a tracker's stray frame) moves at most a semitone (both measured on the user's song, 2026-11-09)
                const double off = std::abs (m.refCents - m.userCents);
                const double limit = 150.0 + (0.5 - s.ownWay) * 200.0;
                const bool blip = m.note.end - m.note.start < 0.08;
                if (pm >= po && pm >= ph && (off > limit || (blip && off > 100.0)))
                    m.decision = MatchDecision::kept;
                else if (pm >= po && pm >= ph)
                    m.decision = off < s.inTuneCents ? MatchDecision::inTune : MatchDecision::tuned;
                else if (ph > po && s.tuneHarmonies)
                    m.decision = MatchDecision::harmony;
                else
                {
                    // "on purpose" within 1.5 semitones of the reference's note is believed only for a held, steady note
                    // of the key; otherwise it is the reference's note sung off (the user's song: 27 such notes were
                    // put on the semitone next to the reference's - heard as wrong notes)
                    const double off = std::abs (m.refCents - m.userCents);
                    const bool held = m.note.end - m.note.start >= 0.35 && m.features.v[6] > 0.5 && m.features.v[9] < 0.3;
                    const bool slipLimitOk = off <= 150.0 + (0.5 - s.ownWay) * 200.0;
                    // (user, 2026-12-12: he put back 2 of the engine's moves by hand in his own song - notes sung dead on a degree of the key,
                    // 1 and 9 c from it, the model 96-99 % "on purpose", while the reference sings the NEXT degree 94-105 c away: the
                    // singer's own degree, not a slip.) Sung within 10 c of a degree that is not the reference's degree, and not a blip (0.18 s and more: a 0.12 s one with the same look, he accepted): it stays.
                    const bool ownDegree = m.prob[1] >= 0.9 && m.note.end - m.note.start >= 0.18 && std::abs (m.ownCents - m.userCents) <= 10.0 && std::abs (m.refDegreeCents - m.ownCents) > 50.0;
                    m.decision = (off < 150.0 && ! held && ! ownDegree && slipLimitOk && ! (m.note.end - m.note.start < 0.08 && off > 100.0))
                               ? (off < s.inTuneCents ? MatchDecision::inTune : MatchDecision::tuned) : MatchDecision::kept;
                    // (2026-12-14 17:50, the user: "falsh notalar bor baribir. Reference toza" - on his song the notes left
                    // off a clean, steady reference note were kept / harmony ones, 98-400 c off.) Takes on one timeline (the
                    // same song): where the reference sings ONE note over the whole lined-up time and the note is not a
                    // blip, the reference's note is taken - except the singer's own degree (ownDegree, the user's rule of
                    // 2026-12-12).
                    if (a.sharedTimeline && m.refNotes == 1 && m.refVoiced >= 0.8 && m.note.end - m.note.start >= 0.12 && ! ownDegree && off <= 250.0)
                        m.decision = off < s.inTuneCents ? MatchDecision::inTune : MatchDecision::tuned;
                }
                if (a.sharedTimeline && (m.decision == MatchDecision::kept || m.decision == MatchDecision::harmony)
                    && m.refNotes == 1 && m.refVoiced >= 0.8 && m.note.end - m.note.start >= 0.12
                    && std::abs (m.refCents - m.userCents) <= 250.0     // a figure a third or more away stays the singer's (2026-12-10)
                    && ! (m.prob[1] >= 0.9 && std::abs (m.ownCents - m.userCents) <= 10.0 && std::abs (m.refDegreeCents - m.ownCents) > 50.0))
                    m.decision = std::abs (m.refCents - m.userCents) < s.inTuneCents ? MatchDecision::inTune : MatchDecision::tuned;
                // (19:06, the user: "ba'zi xato tonlar ketyapti" - on his song two long notes were sung 4.2 semitones under the
                // reference and stayed: up to a fifth now)
                // (19:16, the user: "3-4-5 sekundlarda falsh ko'p": a 0.18 s note at 3.8 s, sung where the reference rests,
                // was read against the reference's next note and moved 600 c. A move over 250 c only for a held note (0.3 s
                // and more) over which the reference sings (70 % of the lined-up time).)
                const double far = std::abs (m.refCents - m.userCents);
                if (s.exact && m.refVoiced >= 0.5 && far <= 700.0 && (far <= 250.0 || (m.refVoiced >= 0.7 && m.note.end - m.note.start >= 0.3)))
                    m.decision = std::abs (m.refCents - m.userCents) < s.inTuneCents ? MatchDecision::inTune : MatchDecision::tuned;
            }
            setTarget (m, s, a.placeShiftCents);
        }
    }

    MatchAccuracy matchAccuracy (const MatchAnalysis& a, const std::vector<double>& takeCents, double withinCents)
    {
        MatchAccuracy r;
        int before = 0, after = 0;
        const size_t n = std::min (a.user.frames.size(), takeCents.size());
        auto dist = [] (double x) { const double y = std::remainder (x, 1200.0); return std::abs (y) <= 30.0 ? std::abs (y) : std::abs (x); };
        for (size_t k = 0; k < n; ++k)
        {
            if (! a.user.frames[k].voiced || takeCents[k] <= 0) continue;
            const long rk = std::lround (refFrameAt (a, (int) k));
            if (rk < 0 || rk >= (long) a.ref.frames.size() || ! a.ref.frames[(size_t) rk].voiced) continue;
            const double ref = a.ref.frames[(size_t) rk].cents + a.octaveCents;
            ++r.hops;
            if (dist (a.user.frames[k].cents - ref) <= withinCents) ++before;
            if (dist (takeCents[k] - ref) <= withinCents) ++after;
        }
        if (r.hops > 0) { r.before = (double) before / r.hops; r.after = (double) after / r.hops; }
        return r;
    }

    int dropReferenceSteps (MatchCheck& check, const MatchAnalysis& a)
    {
        if (a.ref.frames.empty() || a.refFrameOfUser.empty() || a.user.frames.empty()) return 0;
        const auto steps = pitchSteps (a.ref);
        const double hop = a.user.hopSeconds, rhop = a.ref.hopSeconds;
        const int n = (int) a.user.frames.size(), w = std::max (1, (int) std::lround (0.1 / hop));
        int dropped = 0;
        std::vector<CheckMark> keep;
        for (auto& m : check.marks)
        {
            bool natural = false;
            if (m.kind == CheckMark::robot)
            {
                const int k = std::clamp ((int) std::lround (m.time / hop), 0, n - 1);
                const double tr = refFrameAt (a, k) * rhop;
                // how fast the reference's time runs against the vocal's around there
                const int k0 = std::max (0, k - w), k1 = std::min (n - 1, k + w);
                const double tempo = std::clamp ((refFrameAt (a, k1) - refFrameAt (a, k0)) * rhop / std::max (1e-9, (k1 - k0) * hop), 0.5, 2.0);
                const PitchStep* best = nullptr;
                for (auto& st : steps) if (std::abs (st.time - tr) <= 0.2 && (best == nullptr || std::abs (st.time - tr) < std::abs (best->time - tr))) best = &st;
                if (best != nullptr && m.value >= 0.6 * best->ms / tempo - 4.0) natural = true;
            }
            if (natural) { ++dropped; --check.robots; } else keep.push_back (m);
        }
        check.marks = std::move (keep);
        return dropped;
    }

    void toggleMatchNote (MatchAnalysis& a, int index, const MatchSettings& s)
    {
        if (index < 0 || index >= (int) a.notes.size()) return;
        auto& m = a.notes[(size_t) index];
        const bool moving = m.decision == MatchDecision::tuned || m.decision == MatchDecision::harmony;
        m.decision = moving ? MatchDecision::kept : MatchDecision::tuned;
        m.userChoice = true;
        setTarget (m, s, a.placeShiftCents);
    }

    void setMatchNoteTarget (MatchAnalysis& a, int index, double cents, const MatchSettings& s)
    {
        if (index < 0 || index >= (int) a.notes.size()) return;
        auto& m = a.notes[(size_t) index];
        m.manualCents = cents;
        m.userChoice = true;
        if (m.decision == MatchDecision::noReference || m.decision == MatchDecision::inTune) m.decision = MatchDecision::tuned;
        setTarget (m, s, a.placeShiftCents);
    }

    void clearMatchNoteTarget (MatchAnalysis& a, int index, const MatchSettings& s)
    {
        if (index < 0 || index >= (int) a.notes.size()) return;
        auto& m = a.notes[(size_t) index];
        m.manualCents = std::numeric_limits<double>::quiet_NaN();
        m.userChoice = false;
        decideMatch (a, s);
    }

    void setMatchNoteOwn (MatchAnalysis& a, int index, const MatchSettings& s)
    {
        if (index < 0 || index >= (int) a.notes.size()) return;
        auto& m = a.notes[(size_t) index];
        m.decision = MatchDecision::kept;      // a kept note chosen by hand: Follow and Steady leave it as sung
        m.userChoice = true;
        m.manualCents = m.ownCents;            // ... and the centre pass puts its middle on the nearest semitone
        setTarget (m, s, a.placeShiftCents);
    }

    void setMatchNoteVibrato (MatchAnalysis& a, int index, double keep)
    {
        if (index >= 0 && index < (int) a.notes.size()) a.notes[(size_t) index].vibrato = std::clamp (keep, 0.0, 1.0);
    }
    void setMatchNoteDrift (MatchAnalysis& a, int index, double keep)
    {
        if (index >= 0 && index < (int) a.notes.size()) a.notes[(size_t) index].drift = std::clamp (keep, 0.0, 1.0);
    }
    void setMatchNoteFormant (MatchAnalysis& a, int index, double cents)
    {
        if (index >= 0 && index < (int) a.notes.size()) a.notes[(size_t) index].formantShift = std::clamp (cents, -1200.0, 1200.0);
    }
    void setMatchNoteGain (MatchAnalysis& a, int index, double db)
    {
        if (index >= 0 && index < (int) a.notes.size()) a.notes[(size_t) index].gain = std::clamp (db, -24.0, 12.0);
    }
    void setMatchRegion (MatchAnalysis& a, double t0, double t1, double cents, bool clear)
    {
        if (t1 <= t0) return;
        for (size_t i = 0; i < a.manualRegions.size(); ++i)
            if (std::abs (a.manualRegions[i].t0 - t0) < 0.02 && std::abs (a.manualRegions[i].t1 - t1) < 0.02)
            {
                if (clear || cents == 0.0) a.manualRegions.erase (a.manualRegions.begin() + (long) i);
                else a.manualRegions[i].cents = cents;
                return;
            }
        if (! clear && cents != 0.0) a.manualRegions.push_back ({ t0, t1, cents });
    }

    PitchEdit matchEdit (const MatchAnalysis& a, const MatchSettings& s)
    {
        PitchEdit e;
        const size_t n = a.user.frames.size();
        e.hopSeconds = a.user.hopSeconds;
        e.sourceHz.resize (n);
        const auto clean = cleanCents (a.user);
        for (size_t k = 0; k < n; ++k) e.sourceHz[k] = clean[k] > 0 ? centsToHz (clean[k]) : 0.0;
        std::vector<double> raw (n, 0.0);
        for (auto& m : a.notes)
            for (int k = m.note.firstFrame; k <= m.note.lastFrame && k < (int) n; ++k) raw[(size_t) k] = m.shiftCents();
        // Steady: the note's slow wander (a 200 ms average of its curve minus its centre - one vibrato cycle and more,
        // so the vibrato stays) taken out, after the first 60 ms (the way in) and before the last 40 ms (the way out)
        if (s.steady > 0.0)
            for (auto& m : a.notes)
            {
                if ((m.decision == MatchDecision::noReference && ! s.tuneByKey) || (m.userChoice && m.decision == MatchDecision::kept)) continue;
                const int k0 = m.note.firstFrame, k1 = std::min (m.note.lastFrame, (int) n - 1);
                const int in = (int) std::lround (0.06 / e.hopSeconds), out = (int) std::lround (0.04 / e.hopSeconds);
                const int half = (int) std::lround (0.1 / e.hopSeconds), ramp = (int) std::lround (0.03 / e.hopSeconds);
                if (k1 - k0 < in + out + 2 * ramp) continue;
                for (int k = k0 + in; k <= k1 - out; ++k)
                {
                    double sum = 0; int c = 0;
                    // (a frame over 70 c from the note's centre is not wander: the singer touches the next note - a turn, a
                    // grace note. Counted in, it pulled the average up and the turn came out halved, between two notes:
                    // the user's excerpt at 25.8 s, a touch of Db on a held C left 40-60 c sharp. 2026-12-10)
                    for (int q = std::max (k0 + in, k - half); q <= std::min (k1 - out, k + half); ++q)
                        if (a.user.frames[(size_t) q].voiced && std::abs (a.user.frames[(size_t) q].cents - m.userCents) <= 70.0) { sum += a.user.frames[(size_t) q].cents; ++c; }
                    if (c < half || std::abs (a.user.frames[(size_t) k].cents - m.userCents) > 70.0) continue;
                    const double drift = sum / c - m.userCents;
                    // a note that follows the reference follows its slow line too (how the reference itself swells and
                    // settles inside the note; 200 ms average, so neither singer's vibrato counts); measured on the user's
                    // song: held notes were still 20 c+ from the reference's line in 15.6 % of their middle
                    double refDrift = 0.0;
                    if (m.decision == MatchDecision::tuned || m.decision == MatchDecision::inTune)
                    {
                        double rs = 0; int rn = 0;
                        for (int q = std::max (k0 + in, k - half); q <= std::min (k1 - out, k + half); ++q)
                        {
                            const long rk = std::lround (refFrameAt (a, q));
                            if (rk >= 0 && rk < (long) a.ref.frames.size() && a.ref.frames[(size_t) rk].voiced) { rs += a.ref.frames[(size_t) rk].cents + a.octaveCents; ++rn; }
                        }
                        // (at most 15 c: the reference's own swell inside a note is small; more is the alignment
                        // reaching into the next note)
                        static const double driftMax = researchEnv ("VM_DRIFT") ? std::atof (researchEnv ("VM_DRIFT")) : 15.0;   // (research switch)
                        if (rn >= half) refDrift = std::clamp (rs / rn - m.refCents, -driftMax, driftMax) * s.amount;
                    }
                    double fade = std::min ({ 1.0, (k - (k0 + in)) / (double) ramp, ((k1 - out) - k) / (double) ramp });
                    // (Leave: a wander inside +-leaveCents is the voice as it is - not touched; from 1.5 x on, as before)
                    if (s.leaveCents > 0.0)
                    {
                        const double g = std::clamp ((std::abs (drift - refDrift) - s.leaveCents) / (0.5 * s.leaveCents), 0.0, 1.0);
                        fade *= g * g * (3.0 - 2.0 * g);
                    }
                    raw[(size_t) k] -= s.steady * fade * std::clamp (drift - refDrift, -150.0, 150.0);
                    // what is left of the wander is held to about +-driftCap (v14 part 2: on the user's second song the
                    // steady stretches still over 15 c off the scale were mostly inside tuned notes whose centre was on its
                    // target - a long note sagging 20-30 c for part of its length). Small wander keeps its share: the
                    // curve is soft (tanh), 5 c stays 4.6 c, 10 c becomes 7.6 c, 30 c becomes 10 c.
                    if (s.driftCapCents > 0.0)
                    {
                        const double left = (1.0 - s.steady) * std::clamp (drift - refDrift, -150.0, 150.0);
                        raw[(size_t) k] -= fade * (left - s.driftCapCents * std::tanh (left / s.driftCapCents));
                    }
                }
            }
        // 35 ms ramps where the shift changes (inside a note the shift is constant: the vibrato stays)
        const int half = 3;
        e.shiftCents.assign (n, 0.0);
        for (size_t k = 0; k < n; ++k)
        {
            double sum = 0; int c = 0;
            for (int d = -half; d <= half; ++d)
            {
                const long q = (long) k + d;
                if (q >= 0 && q < (long) n) { sum += raw[(size_t) q]; ++c; }
            }
            e.shiftCents[k] = sum / std::max (1, c);
        }
        // Nola: in the reference's ornaments the shape is taken over. The slow part of the vocal's curve (12 ms average)
        // goes onto the reference's (12 ms average), so the voice's own fine movement stays on top; 30 ms fades at the
        // edges; never more than 2.5 semitones; notes kept by hand are left alone
        const std::vector<double> beforeMelody = e.shiftCents;      // the note-by-note tuning alone (see "another figure" below)
        if (s.nola > 0.0 && ! a.ornamentSpans.empty())
        {
            static const bool heldNotesAsNotes = researchEnv ("VM_HELD") != nullptr;      // (research switch)
            std::vector<double> uc (n, 0.0), tc (n, 0.0);
            for (size_t k = 0; k < n; ++k)
            {
                uc[k] = clean[k];
                if (! std::isnan (a.ornament[k])) tc[k] = a.ornament[k];
            }
            static const double boxMs = researchEnv ("VM_NOLA_BOX") ? std::atof (researchEnv ("VM_NOLA_BOX")) : 12.0;   // 12 ms: measured best on the user's song (25 ms before)
            const int h5 = std::max (1, (int) std::lround (boxMs * 0.0005 / e.hopSeconds));
            const auto us = boxSmooth (uc, h5), ts = boxSmooth (tc, h5);
            // left to the note-based tuning: kept notes, and a note the ornament only touches (under half of
            // it - a held note next to a turn stays a held note, measured on the user's song)
            std::vector<char> byHand (n, 0);
            for (auto& m : a.notes)
            {
                int inOrn = 0;
                for (int k = m.note.firstFrame; k <= m.note.lastFrame && k < (int) n; ++k) if (! std::isnan (a.ornament[(size_t) k])) ++inOrn;
                // (a held note - 250 ms and more - is tuned as a note: its centre to the reference's; the turns around it
                // are the ornament's; measured on the user's song: held notes inside ornaments went the wrong way)
                const bool partly = inOrn * 2 < m.note.lastFrame - m.note.firstFrame + 1 || (heldNotesAsNotes && m.note.end - m.note.start >= 0.25);
                // (a note sung another way on purpose keeps its own shape too)
                if (m.decision == MatchDecision::kept || partly)
                    for (int k = m.note.firstFrame; k <= m.note.lastFrame && k < (int) n; ++k) byHand[(size_t) k] = 1;
                // ... but where the singer sings the turn too, its shape is taken over also in a note the ornament only
                // partly covers (v14 part 4; the user's second song: 31 such pieces, 5.7 s, 45 c from the reference's
                // shape). A piece counts when it is 60 ms or longer, the singer's own curve moves 60 c or more over it
                // and moves the way the reference's does (the two slopes correlate over 0.3). A piece where the singer
                // holds the note stays a held note - a turn that was not sung is not forced onto it.
                if (partly && m.decision != MatchDecision::kept && s.partOrnaments)
                {
                    const int minLen = std::max (2, (int) std::lround (0.06 / e.hopSeconds));
                    int k = m.note.firstFrame;
                    const int last = std::min (m.note.lastFrame, (int) n - 1);
                    while (k <= last)
                    {
                        auto in = [&] (int q) { return ! std::isnan (a.ornament[(size_t) q]) && us[(size_t) q] > 0 && ts[(size_t) q] > 0; };
                        if (! in (k)) { ++k; continue; }
                        int k2 = k;
                        while (k2 + 1 <= last && in (k2 + 1)) ++k2;
                        if (k2 - k + 1 >= minLen)
                        {
                            double lo = 1e18, hi = -1e18, su = 0, st = 0, suu = 0, stt = 0, sut = 0;
                            const int c = k2 - k;
                            for (int q = k; q <= k2; ++q) { lo = std::min (lo, us[(size_t) q]); hi = std::max (hi, us[(size_t) q]); }
                            for (int q = k + 1; q <= k2; ++q)
                            {
                                const double du = us[(size_t) q] - us[(size_t) q - 1], dt = ts[(size_t) q] - ts[(size_t) q - 1];
                                su += du; st += dt; suu += du * du; stt += dt * dt; sut += du * dt;
                            }
                            const double vu = suu - su * su / c, vt = stt - st * st / c, cov = sut - su * st / c;
                            if (hi - lo >= 60.0 && vu > 0 && vt > 0 && cov / std::sqrt (vu * vt) > 0.3)
                                for (int q = k; q <= k2; ++q) byHand[(size_t) q] = 0;
                        }
                        k = k2 + 1;
                    }
                }
            }
            const int ramp = std::max (1, (int) std::lround (0.03 / e.hopSeconds));
            for (auto [s0, e0] : a.ornamentSpans)
                for (int k = s0; k <= e0 && k < (int) n; ++k)
                {
                    if (byHand[(size_t) k] || us[(size_t) k] <= 0 || ts[(size_t) k] <= 0) continue;
                    const double want = std::clamp (ts[(size_t) k] - us[(size_t) k], -600.0, 600.0);
                    // (30 ms fades also where a piece meets frames left to the note's tuning inside the span)
                    int near = ramp;
                    for (int q = 1; q < ramp && near == ramp; ++q)
                        if ((k - q >= s0 && byHand[(size_t) (k - q)]) || (k + q <= e0 && k + q < (int) n && byHand[(size_t) (k + q)])) near = q;
                    const double wgt = s.nola * std::min ({ 1.0, (k - s0 + 1) / (double) ramp, (e0 - k + 1) / (double) ramp, near / (double) ramp });
                    e.shiftCents[(size_t) k] = (1.0 - wgt) * e.shiftCents[(size_t) k] + wgt * want;
                }
        }
        // Expression: the reference's fine pitch movement inside the notes it is matched to. Each voice's detail is its
        // curve minus its own 150 ms average; the singer's detail is replaced by the reference's by `expression`.
        // Not in ornaments (Nola takes the whole shape there) nor in notes kept as sung; at most +-150 c.
        const double exPitch = s.expressionPitch >= 0.0 ? s.expressionPitch : s.expression;
        if (exPitch > 0.0)
        {
            std::vector<double> uc (n, 0.0), rc (n, 0.0);
            for (size_t k = 0; k < n; ++k)
            {
                uc[k] = clean[k];
                const long rk = std::lround (refFrameAt (a, (int) k));
                if (rk >= 0 && rk < (long) a.ref.frames.size() && a.ref.frames[(size_t) rk].voiced) rc[k] = a.ref.frames[(size_t) rk].cents + a.octaveCents;
            }
            const int h = std::max (1, (int) std::lround (0.075 / e.hopSeconds));
            const auto us = boxSmooth (uc, h), rs = boxSmooth (rc, h);
            const int ramp = std::max (1, (int) std::lround (0.03 / e.hopSeconds));
            // Reference vibrato (2026-12-14, the user: "vibratolarni ham reference dek qilish kerak, hozir qaltirashlar ko'p";
            // "professional aytilgandek"): on a note the reference holds, the singer's own wiggle is taken out IN FULL and
            // the reference's put in its place - not a 30 % blend of the two (two vibratos of different speed and phase
            // added together wobble: the "qaltirash"). The reference is read along a straight line from the note's lined-up
            // start to its end (the frame-by-frame alignment jitters by a frame or two, and a jittered vibrato is shaky -
            // what the full Expression of 2026-11-10 sounded like). Where the reference holds the note steady, the
            // singer's wobble simply goes. (VM_REFVIB=0: the blend as before - for A/B)
            static const bool refVib = ! (researchEnv ("VM_REFVIB") && std::atoi (researchEnv ("VM_REFVIB")) == 0);
            std::vector<double> rcR, rsR, rateR;
            if (refVib)
            {
                rcR.assign (a.ref.frames.size(), 0.0);
                for (size_t k = 0; k < rcR.size(); ++k) if (a.ref.frames[k].voiced) rcR[k] = a.ref.frames[k].cents + a.octaveCents;
                rsR = boxSmooth (rcR, h);
                // how fast the reference's wiggle goes, around each frame (sign changes of its detail over 300 ms):
                // (08:17, the user on C: "20-sekunddan keyin tez o'ynayapti juda, shunaqa tez vibratolarni olmasin") -
                // a singer's vibrato is 5-7 a second; a faster shake is not taken (from 7 a second it fades out, gone at 8)
                rateR.assign (rcR.size(), 0.0);
                const int hw = std::max (2, (int) std::lround (0.15 / e.hopSeconds));
                std::vector<int> sgn (rcR.size(), 0);
                for (size_t k = 0; k < rcR.size(); ++k) if (rcR[k] > 0 && rsR[k] > 0) { const double d = rcR[k] - rsR[k]; sgn[k] = d > 2.0 ? 1 : d < -2.0 ? -1 : 0; }
                for (int k = 0; k < (int) rcR.size(); ++k)
                {
                    int changes = 0, prev = 0, frames = 0;
                    for (int q = std::max (0, k - hw); q <= std::min ((int) rcR.size() - 1, k + hw); ++q)
                    {
                        ++frames;
                        if (sgn[(size_t) q] == 0) continue;
                        if (prev != 0 && sgn[(size_t) q] != prev) ++changes;
                        prev = sgn[(size_t) q];
                    }
                    rateR[(size_t) k] = 0.5 * changes / std::max (1e-9, frames * e.hopSeconds);
                }
            }
            auto refDetail = [&] (double rf) -> double      // the reference's detail at a fractional ref frame (NaN = none)
            {
                const long r0 = (long) std::floor (rf), r1 = r0 + 1;
                if (r0 < 0 || r1 >= (long) rcR.size() || rcR[(size_t) r0] <= 0 || rcR[(size_t) r1] <= 0 || rsR[(size_t) r0] <= 0 || rsR[(size_t) r1] <= 0)
                    return std::numeric_limits<double>::quiet_NaN();
                const double f = rf - (double) r0;
                return (1.0 - f) * (rcR[(size_t) r0] - rsR[(size_t) r0]) + f * (rcR[(size_t) r1] - rsR[(size_t) r1]);
            };
            const int held = std::max (1, (int) std::lround (0.06 / e.hopSeconds));
            for (auto& m : a.notes)
            {
                if (refVib && (m.decision == MatchDecision::tuned || m.decision == MatchDecision::inTune)
                    && m.vibrato >= 0.999 && std::isnan (m.manualCents)
                    && m.note.lastFrame - m.note.firstFrame >= 4 * held && m.refVoiced > 0.7)
                {
                    const int k0 = m.note.firstFrame, k1 = std::min (m.note.lastFrame, (int) n - 1);
                    const double rA = refFrameAt (a, k0 + held), rB = refFrameAt (a, k1 - held);
                    // the reference is read at its own speed, never faster: a longer reference note squeezed into a
                    // shorter sung one made its vibrato quicker (the second half of C). Slower by at most 20 %; where the
                    // reference note ends before ours, its wiggle fades out over 80 ms and the note is held steady.
                    const double span = std::max (1, (k1 - held) - (k0 + held));
                    const double speed = std::clamp ((rB - rA) / span, 0.8, 1.0);
                    const double rEnd = std::max (rA, rB);
                    const int fadeOut = std::max (1, (int) std::lround (0.08 / e.hopSeconds));
                    if (rB > rA)
                    {
                        for (int k = k0 + held; k <= k1 - held; ++k)
                        {
                            if (k < (int) a.ornament.size() && ! std::isnan (a.ornament[(size_t) k])) continue;
                            if (uc[(size_t) k] <= 0 || us[(size_t) k] <= 0) continue;
                            const double rf = rA + speed * (double) (k - (k0 + held));
                            double rd = refDetail (std::min (rf, rEnd));
                            if (std::isnan (rd)) rd = 0.0;                          // the reference silent there: held steady
                            if (rf > rEnd) rd *= std::max (0.0, 1.0 - (rf - rEnd) / fadeOut);
                            const long rr = std::clamp ((long) std::lround (std::min (rf, rEnd)), 0L, (long) rateR.size() - 1);
                            if (! rateR.empty()) rd *= std::clamp (8.0 - rateR[(size_t) rr], 0.0, 1.0);   // 7/s full, 8/s none
                            const double ud = uc[(size_t) k] - us[(size_t) k];
                            const double w = std::min ({ 1.0, (k - (k0 + held) + 1) / (double) ramp, ((k1 - held) - k + 1) / (double) ramp });
                            // (07:37, the user on B: "oxirida sal oshirib yuborilgan" - the reference's wiggle in full was too much: 70 %)
                            e.shiftCents[(size_t) k] += std::clamp (w * (std::clamp ((s.exact ? 1.0 : 0.7) * rd, -80.0, 80.0) - ud), -150.0, 150.0);
                        }
                        continue;       // the note's way in and out: the path below
                    }
                }
                // (also the notes kept as sung: they keep their note, and take the reference's way of singing it -
                // the user, 2026-11-10: "boshqacha aytilgan joylarni ham ozgina yaqinlashtir"; not the ones kept by hand)
                const bool keptAuto = m.decision == MatchDecision::kept && ! m.userChoice;
                if (m.decision != MatchDecision::tuned && m.decision != MatchDecision::inTune && ! keptAuto) continue;
                const int k0 = m.note.firstFrame, k1 = std::min (m.note.lastFrame, (int) n - 1);
                for (int k = k0; k <= k1; ++k)
                {
                    if (k < (int) a.ornament.size() && ! std::isnan (a.ornament[(size_t) k])) continue;
                    if (uc[(size_t) k] <= 0 || rc[(size_t) k] <= 0 || us[(size_t) k] <= 0 || rs[(size_t) k] <= 0) continue;
                    const double ud = uc[(size_t) k] - us[(size_t) k], rd = rc[(size_t) k] - rs[(size_t) k];
                    const double w = exPitch * std::min ({ 1.0, (k - k0 + 1) / (double) ramp, (k1 - k + 1) / (double) ramp });
                    e.shiftCents[(size_t) k] += std::clamp (w * (rd - ud), -150.0, 150.0);
                }
            }
            // the way from one note to the next (the last 60 ms of a note, the gap, the first 60 ms of the next): the
            // reference's own path there - its slide, its scoop - laid between the two targets
            const int edge = std::max (1, (int) std::lround (0.06 / e.hopSeconds));
            for (size_t i = 0; i + 1 < a.notes.size(); ++i)
            {
                const auto& A = a.notes[i]; const auto& B = a.notes[i + 1];
                auto moving = [] (const MatchNote& m) { return m.decision == MatchDecision::tuned || m.decision == MatchDecision::inTune; };
                if (! moving (A) || ! moving (B)) continue;
                if (B.note.start - A.note.end > 0.08) continue;                    // a rest between them: no slide
                const int k0 = std::max (A.note.firstFrame, A.note.lastFrame - edge), k1 = std::min (B.note.lastFrame, B.note.firstFrame + edge);
                if (k1 - k0 < 4 || k1 >= (int) n) continue;
                const double oA = A.targetCents - A.refCents, oB = B.targetCents - B.refCents;    // reference -> our targets
                for (int k = k0; k <= k1; ++k)
                {
                    if (uc[(size_t) k] <= 0 || rc[(size_t) k] <= 0) continue;
                    if (k < (int) a.ornament.size() && ! std::isnan (a.ornament[(size_t) k])) continue;
                    const double t = (double) (k - k0) / (double) (k1 - k0);
                    const double want = rc[(size_t) k] + oA + (oB - oA) * t;
                    // (the shift as it is now already holds the note's own correction; the path replaces it here)
                    const double w = exPitch * std::sin (3.141592653589793 * t);           // 0 at both ends
                    const double cur = e.shiftCents[(size_t) k];
                    const double path = std::clamp (want - uc[(size_t) k], cur - 200.0, cur + 200.0);
                    e.shiftCents[(size_t) k] = (1.0 - w) * cur + w * path;
                }
            }
        }
        // Follow (2026-12-10, the online service; the user after his first run there: "maksimal kuchaytir ... tozalik,
        // melizmalar"). After all of the above the line the render would sing is laid against the reference's line over
        // the lined-up time, hop by hop, and where it is still further away than a listener lets pass it goes onto the
        // reference's line. What the note-by-note tuning and the ornaments left on the user's 62 s excerpt (measured,
        // tools/vocalmatch/follow.py): 19.5 % of the frames over 25 c from the reference, 9.3 % over 50 c -
        //   - a short "note" inside a run kept as sung another way and put on its own semitone: the run went down with
        //     the reference, back up 200 c for 60 ms, and down again;
        //   - a grace note a semitone under the note, split into the same note and moved with it (50-70 c sharp for 100 ms);
        //   - a way into a note from 2-4 semitones off where the reference is on the note at once;
        //   - a turn the singer sang another way (down a third and back up where the reference steps down twice).
        // How:
        //   - the two lines are the 12 ms averages; inside a note that follows the reference the reference's line is
        //     counted from that note's target (reference centre -> our target: the song's degree), so the scale stays;
        //   - where the singer holds a note (the 150 ms average of his line moves under 30 c in 100 ms, outside the
        //     ornaments) it stays the note the tuning made of it, on the scale, with his own vibrato: only the
        //     150 ms averages are compared and only another pitch moves it (from 60 c, all of it from 85 c);
        //   - elsewhere under 12 c nothing moves, from 30 c on the whole difference goes (between: part of it); a
        //     difference that lasts under 25 ms is left (two lines crossing);
        //   - not followed: harmony notes, notes without a reference, a note held steadily another way for 150 ms or
        //     more (10..90 % of its curve within 80 c) or switched by hand, anything over 500 c away (another octave or
        //     line), and stretches where the two lines are over 120 c apart in the median of +-300 ms (another line, or
        //     the alignment is not to be trusted there).
        std::vector<char> followed (n, 0);
        if (s.follow > 0.0 && n > 40)
        {
            const double hop = e.hopSeconds;
            std::vector<double> uc (n, 0.0), rl (n, 0.0);
            for (size_t k = 0; k < n; ++k)
            {
                uc[k] = clean[k];
                const long rk = std::lround (refFrameAt (a, (int) k));
                if (rk >= 0 && rk < (long) a.ref.frames.size() && a.ref.frames[(size_t) rk].voiced) rl[k] = a.ref.frames[(size_t) rk].cents + a.octaveCents;
            }
            const int h12 = std::max (1, (int) std::lround (0.006 / hop)), h75 = std::max (1, (int) std::lround (0.075 / hop));
            const auto us = boxSmooth (uc, h12), rs = boxSmooth (rl, h12), usl = boxSmooth (uc, h75), rsl = boxSmooth (rl, h75);
            std::vector<double> shs (n, 0.0);
            {
                std::vector<double> cum (n + 1, 0.0);
                for (size_t k = 0; k < n; ++k) cum[k + 1] = cum[k] + e.shiftCents[k];
                for (long k = 0; k < (long) n; ++k)
                {
                    const long q0 = std::max (0L, k - h75), q1 = std::min ((long) n - 1, k + h75);
                    shs[(size_t) k] = (cum[(size_t) (q1 + 1)] - cum[(size_t) q0]) / (double) (q1 - q0 + 1);
                }
            }
            std::vector<char> can (n, 0), sameNote (n, 0);
            std::vector<double> off (n, 0.0);
            for (auto& m : a.notes)
            {
                if (m.userChoice && m.decision == MatchDecision::kept) continue;
                if (m.decision == MatchDecision::harmony || m.decision == MatchDecision::noReference) continue;
                if (! std::isnan (m.manualCents)) continue;     // a note set by hand is never pulled back (2026-12-14: with exact
                                                                // Follow it went back to the reference after every drag)
                const int k0 = m.note.firstFrame, k1 = std::min (m.note.lastFrame, (int) n - 1);
                const bool same = m.decision == MatchDecision::tuned || m.decision == MatchDecision::inTune;
                if (m.decision == MatchDecision::kept && m.note.end - m.note.start >= 0.2)
                {
                    std::vector<double> v;
                    for (int k = k0; k <= k1; ++k) if (uc[(size_t) k] > 0) v.push_back (uc[(size_t) k]);
                    if (v.size() >= 8)
                    {
                        std::sort (v.begin(), v.end());
                        if (v[v.size() * 9 / 10] - v[v.size() / 10] <= 80.0) continue;      // held steadily another way: stays
                    }
                }
                // the note's own target against the reference's centre (the song's degree): only where the reference
                // really holds one note there. Where its line swings (a slow trill between two notes counted as one
                // "note" - the user's excerpt at 34.0 s: Db and C, the centre between them put on C, and a passage
                // the singer had sung with the reference came out 40 c flat) the line itself is the target.
                double o = 0.0;
                if (same && std::isnan (m.manualCents))
                {
                    std::vector<double> v;
                    for (int k = k0; k <= k1; ++k) if (rs[(size_t) k] > 0) v.push_back (rs[(size_t) k]);
                    if (v.size() >= 6)
                    {
                        std::sort (v.begin(), v.end());
                        if (v[v.size() * 9 / 10] - v[v.size() / 10] <= 70.0) o = std::clamp (m.targetCents - m.refCents, -60.0, 60.0);
                    }
                }
                for (int k = k0; k <= k1; ++k)
                {
                    can[(size_t) k] = 1;
                    sameNote[(size_t) k] = same ? 1 : 0;
                    off[(size_t) k] = o;
                }
            }
            // where the two voices do not sing the same line at all (of the second each side under half of the frames
            // within 100 c of each other, or under 0.2 s to judge by): another line, or an alignment not to be trusted
            const int wide = std::max (1, (int) std::lround (1.0 / hop));
            std::vector<char> apart (n, 0);
            {
                std::vector<int> both (n + 1, 0), close (n + 1, 0);
                for (size_t k = 0; k < n; ++k)
                {
                    const bool b = us[k] > 0 && rs[k] > 0;
                    both[k + 1] = both[k] + (b ? 1 : 0);
                    // (exact, 19:06: where the singer sings other notes around, Follow was off and notes kept a target 100-250 c
                    // off the reference's line - with exact matching "close" is within 300 c)
                    close[k + 1] = close[k] + (b && std::abs (us[k] - rs[k]) <= (s.exact ? 300.0 : 100.0) ? 1 : 0);
                }
                const int need = std::max (1, (int) std::lround (0.2 / hop));
                for (long k = 0; k < (long) n; ++k)
                {
                    const long q0 = std::max (0L, k - wide), q1 = std::min ((long) n - 1, k + wide);
                    const int nb = both[(size_t) (q1 + 1)] - both[(size_t) q0], nc = close[(size_t) (q1 + 1)] - close[(size_t) q0];
                    apart[(size_t) k] = (nb < need || nc * 2 < nb) ? 1 : 0;
                }
            }
            const int w = std::max (1, (int) std::lround (0.05 / hop));
            // dev: how far the render's line is from the line it should be on; lo / hi: from where it starts to move and
            // from where the whole difference goes
            std::vector<double> dev (n, 0.0), lo (n, s.exact ? 3.0 : 12.0), hi (n, s.exact ? 10.0 : 30.0);
            if (s.followLineOut != nullptr) s.followLineOut->assign (n, 0.0);
            // first the plain difference of the two 12 ms lines, and where the singer holds a note
            std::vector<double> raw (n, 0.0);
            std::vector<char> valid (n, 0), heldAt (n, 0);
            for (long k = 0; k < (long) n; ++k)
            {
                if (! can[(size_t) k] || apart[(size_t) k] || us[(size_t) k] <= 0 || rs[(size_t) k] <= 0) continue;
                // (19:16: at 3.9 s of the user's song the singer sings where the reference rests, the alignment reached
                // 0.3 s on to its next note and Follow bent the voice 400 c - falsh.) Takes on one timeline: Follow only
                // where the reference itself sings within 0.1 s of the same moment.
                if (a.sharedTimeline)
                {
                    const long c0 = std::lround ((double) k + a.sharedOffsetFrames), wv = std::lround (0.1 / hop);
                    bool sings = false;
                    for (long q = std::max (0L, c0 - wv); q <= std::min ((long) a.ref.frames.size() - 1, c0 + wv) && ! sings; ++q) sings = a.ref.frames[(size_t) q].voiced;
                    if (! sings) continue;
                }
                const bool inOrn = k < (long) a.ornament.size() && ! std::isnan (a.ornament[(size_t) k]);
                const double o = inOrn ? 0.0 : off[(size_t) k];
                const double d = us[(size_t) k] + e.shiftCents[(size_t) k] - (rs[(size_t) k] + o);
                if (std::abs (d) > 500.0) continue;
                raw[(size_t) k] = d; valid[(size_t) k] = 1;
                // a note the singer holds (the 150 ms average of his own line moves under 30 c in 100 ms, outside the
                // ornaments, a note that follows the reference): it is a note, and the note-by-note tuning has put
                // it on the song's scale - the reference's own slow bends are not laid over it (the user's second
                // pair: the reference itself has 12 % of its steady 200 ms off the scale by 15 c and more, 6.5 % by
                // 25 c; following its slow line there took the render's from 0.6 % to 3.8 % over 25 c). Only the
                // 150 ms averages are compared, so the vibrato stays, and only a difference that is another pitch
                // moves it (from 60 c, all of it from 85 c): the reference went to the next note while he held. (35 / 55
                // first: a bend of 50 c in the reference was still laid over a note held 20 c from its degree.)
                heldAt[(size_t) k] = sameNote[(size_t) k] && ! inOrn && k - w >= 0 && k + w < (long) n
                                  && usl[(size_t) (k - w)] > 0 && usl[(size_t) (k + w)] > 0 && usl[(size_t) k] > 0 && rsl[(size_t) k] > 0
                                  && std::abs (usl[(size_t) (k + w)] - usl[(size_t) (k - w)]) < 30.0;
                if (s.followLineOut != nullptr) (*s.followLineOut)[(size_t) k] = rs[(size_t) k] + o;
            }
            // ... but a swing of 75 c and more off the reference's line is no vibrato (the user's excerpt at 25.8 s: inside
            // a held C one bump up to Db for 80 ms - its top stood still in the 150 ms average, so only the average was
            // corrected and the bump stayed half way between the two notes, 40-60 c sharp). The whole swing - from where
            // the lines part by 12 c to where they meet again - then follows the reference's line itself.
            for (long k = 0; k < (long) n;)
            {
                if (! valid[(size_t) k] || std::abs (raw[(size_t) k]) <= 12.0) { ++k; continue; }
                long q = k; double peak = std::abs (raw[(size_t) k]);
                while (q + 1 < (long) n && valid[(size_t) (q + 1)] && std::abs (raw[(size_t) (q + 1)]) > 12.0) { ++q; peak = std::max (peak, std::abs (raw[(size_t) q])); }
                if (peak >= 75.0) for (long j = k; j <= q; ++j) heldAt[(size_t) j] = 0;
                k = q + 1;
            }
            for (long k = 0; k < (long) n; ++k)
            {
                if (! valid[(size_t) k]) continue;
                double d = raw[(size_t) k];
                if (heldAt[(size_t) k])
                {
                    const bool inOrn = k < (long) a.ornament.size() && ! std::isnan (a.ornament[(size_t) k]);
                    d = usl[(size_t) k] + shs[(size_t) k] - (rsl[(size_t) k] + (inOrn ? 0.0 : off[(size_t) k]));
                    lo[(size_t) k] = s.exact ? 3.0 : 60.0; hi[(size_t) k] = s.exact ? 10.0 : 85.0;
                }
                dev[(size_t) k] = d;
            }
            // a difference that lasts under 25 ms is two lines crossing, not a place to move
            const int minRun = std::max (1, (int) std::lround (0.025 / hop));
            for (long k = 0; k < (long) n;)
            {
                if (std::abs (dev[(size_t) k]) <= lo[(size_t) k]) { dev[(size_t) k] = 0.0; ++k; continue; }
                long q = k;
                while (q + 1 < (long) n && std::abs (dev[(size_t) (q + 1)]) > lo[(size_t) (q + 1)]) ++q;
                if (q - k + 1 < minRun) for (long j = k; j <= q; ++j) dev[(size_t) j] = 0.0;
                k = q + 1;
            }
            std::vector<double> corr (n, 0.0);
            for (size_t k = 0; k < n; ++k)
            {
                const double ad = std::abs (dev[k]);
                if (ad <= lo[k]) continue;
                const double x = std::min (1.0, (ad - lo[k]) / (hi[k] - lo[k]));
                corr[k] = -s.follow * (x * x * (3.0 - 2.0 * x)) * dev[k];
            }
            const int sm = std::max (1, (int) std::lround (0.015 / hop));
            for (long k = 0; k < (long) n; ++k)
            {
                double sum = 0; int cnt = 0;
                for (long q = std::max (0L, k - sm); q <= std::min ((long) n - 1, k + sm); ++q) { sum += corr[(size_t) q]; ++cnt; }
                const double v = sum / cnt;
                if (std::abs (v) > 0.5 && uc[(size_t) k] > 0) { e.shiftCents[(size_t) k] += v; if (std::abs (v) > 3.0) followed[(size_t) k] = 1; }
            }
        }
        // Another figure stays the singer's own (2026-12-10 21:23, the user on the first Follow render: "0:56-0:57 wrong",
        // "it must clean keeping the most naturalness"). There the singer sang his own turn (down a third, back up, down)
        // where the reference steps down and holds; the ornament and Follow together laid the reference's line over it
        // with shifts of 220-390 c - a voice bent that far for a moment is no longer his. So: where the ornament and
        // Follow ask for more than 150 c on top of the note-by-note tuning for 40 ms or more, the whole place - out to
        // where they ask for under 30 c - goes back to the note-by-note tuning: his own figure, each note of it in tune.
        if (s.follow > 0.0 && n > 40 && ! s.exact)
        {
            const int need = std::max (1, (int) std::lround (0.04 / e.hopSeconds));
            // (there the tuning itself is taken as its 120 ms average: a slide of 60 ms counted as a "note" of its own had
            // its own semitone to go to and put a 60 c bump into the turn)
            std::vector<double> m (n), calm (n);
            {
                const long h = std::max (1L, std::lround (0.06 / e.hopSeconds));
                std::vector<double> cum (n + 1, 0.0);
                for (size_t k = 0; k < n; ++k) cum[k + 1] = cum[k] + beforeMelody[k];
                for (long k = 0; k < (long) n; ++k)
                {
                    const long q0 = std::max (0L, k - h), q1 = std::min ((long) n - 1, k + h);
                    calm[(size_t) k] = (cum[(size_t) (q1 + 1)] - cum[(size_t) q0]) / (double) (q1 - q0 + 1);
                }
            }
            for (size_t k = 0; k < n; ++k) m[k] = e.shiftCents[k] - beforeMelody[k];
            for (long k = 0; k < (long) n;)
            {
                if (std::abs (m[(size_t) k]) <= 150.0) { ++k; continue; }
                long q = k;
                while (q + 1 < (long) n && std::abs (m[(size_t) (q + 1)]) > 150.0) ++q;
                if (q - k + 1 >= need)
                {
                    long a0 = k, b0 = q;
                    while (a0 > 0 && std::abs (m[(size_t) (a0 - 1)]) >= 30.0) --a0;
                    while (b0 + 1 < (long) n && std::abs (m[(size_t) (b0 + 1)]) >= 30.0) ++b0;
                    for (long j = a0; j <= b0; ++j) { e.shiftCents[(size_t) j] = calm[(size_t) j]; followed[(size_t) j] = 0; m[(size_t) j] = 0.0; }
                    q = b0;
                }
                k = q + 1;
            }
        }
        // a note set by hand gets the note-by-note tuning the user gave it - no ornament, Follow or reference wiggle laid
        // over it (2026-12-14: with exact matching, a dragged note was pulled back toward the reference's line)
        for (const auto& m : a.notes)
            if (! std::isnan (m.manualCents))
                for (int k = std::max (0, m.note.firstFrame); k <= std::min (m.note.lastFrame, (int) n - 1); ++k)
                    if ((size_t) k < beforeMelody.size()) e.shiftCents[(size_t) k] = beforeMelody[(size_t) k];
        // where the alignment could not be trusted even after realignment (realignSharedTimeline) the voice stays as sung
        // (a note set by hand still goes where the user put it); the slew limit below eases it in and out
        // (exact, 2026-12-14 19:24, "1:51 dan keyin ham juda falsh": the 4 s of the user's song marked unsure were all
        // places the singer was out of tune - the clock-time reference there did not fit his line because his line was
        // wrong, and leaving it as sung left the falsh. Exact matching keeps the clock-time reference there: the takes
        // share one timeline, and a place he wants as sung goes back by hand in the editor.)
        if (! a.alignUnsure.empty() && ! (s.exact && a.sharedTimeline))
        {
            std::vector<char> byHand (n, 0);
            for (const auto& m : a.notes)
                if (! std::isnan (m.manualCents) || m.userChoice)
                    for (int k = std::max (0, m.note.firstFrame); k <= std::min (m.note.lastFrame, (int) n - 1); ++k) byHand[(size_t) k] = 1;
            for (size_t k = 0; k < n && k < a.alignUnsure.size(); ++k) if (a.alignUnsure[k] && ! byHand[k]) e.shiftCents[k] = 0.0;
        }
        // the shift never changes faster than 15 c per 5 ms (300 c in 100 ms - faster than any sung turn's correction):
        // a step in the shift is heard as a click
        // (inside an ornament twice as fast, v14 part 3: with the v14 engine it adds no impulse - 7 -> 6 on the user's
        // second song - and the frames still over 50 c from the reference's shape fall from 23.9 to 19.6 %; at 60 c:
        // 18.2 %, 6 impulses - 30 taken as the smaller step until it has been heard)
        static const double slewOrn = researchEnv ("VM_SLEW") ? std::atof (researchEnv ("VM_SLEW")) : 30.0;   // (research switch)
        // Vibrato (the editor): keep only `vibrato` of a note's own wiggle - the deviation from its ~150 ms line. At 1
        // nothing changes; at 0 the note is held flat on its line (the sung vibrato taken out). Ramped 30 ms at the edges.
        {
            const int win = std::max (1, (int) std::lround (0.075 / e.hopSeconds)), rmp = std::max (1, (int) std::lround (0.03 / e.hopSeconds));
            for (const auto& m : a.notes)
            {
                if (m.vibrato >= 0.999 && m.drift >= 0.999) continue;
                const int k0 = std::max (0, m.note.firstFrame), k1 = std::min (m.note.lastFrame, (int) n - 1);
                // Drift (the editor) is measured on the render's line as it stands (Steady has already taken some drift
                // out - counted from the raw voice it would be taken out twice): its 150 ms line off its own centre
                std::vector<double> rc ((size_t) (k1 - k0 + 1), 0.0); std::vector<char> rv ((size_t) (k1 - k0 + 1), 0);
                std::vector<double> cc;
                for (int k = k0; k <= k1; ++k) if (a.user.frames[(size_t) k].voiced)
                { rc[(size_t) (k - k0)] = a.user.frames[(size_t) k].cents + e.shiftCents[(size_t) k]; rv[(size_t) (k - k0)] = 1; cc.push_back (rc[(size_t) (k - k0)]); }
                if (cc.empty()) continue;
                std::nth_element (cc.begin(), cc.begin() + (long) cc.size() / 2, cc.end());
                const double centre = cc[cc.size() / 2];
                for (int k = k0; k <= k1; ++k)
                {
                    if (! a.user.frames[(size_t) k].voiced) continue;
                    double sum = 0, rsum = 0; int c = 0;
                    for (int q = std::max (k0, k - win); q <= std::min (k1, k + win); ++q)
                        if (a.user.frames[(size_t) q].voiced) { sum += a.user.frames[(size_t) q].cents; rsum += rc[(size_t) (q - k0)]; ++c; }
                    if (c < 2) continue;
                    const double rline = rsum / c, dev = rc[(size_t) (k - k0)] - rline;   // both act on the line the user sees (the render), as in the editor
                    const double w = std::min ({ 1.0, (double) (k - k0 + 1) / rmp, (double) (k1 - k + 1) / rmp });
                    e.shiftCents[(size_t) k] += w * ((m.vibrato - 1.0) * dev + (m.drift - 1.0) * (rline - centre));   // (1-vibrato) of the wiggle, (1-drift) of the slow wander
                }
            }
        }
        // (with Follow 20 c: more places move at the fast limit then, and on the user's first song the check found 10 new
        // crackles at 30 c against 5 at 20 c - the count of the engine before Follow; the frames over 25 c from the
        // reference's line 11.3 -> 11.9 %. Smoothing the shift instead, 25-35 ms, left 9-10. 2026-12-10)
        const double fastSlew = researchEnv ("VM_SLEW") ? slewOrn : (s.follow > 0.0 ? 20.0 : slewOrn);
        for (int pass = 0; pass < 2; ++pass)
        {
            const long from = pass == 0 ? 1 : (long) n - 2, to = pass == 0 ? (long) n : -1, dir = pass == 0 ? 1 : -1;
            for (long k = from; k != to; k += dir)
            {
                const double prev = e.shiftCents[(size_t) (k - dir)];
                const double lim = ((k < (long) a.ornament.size() && ! std::isnan (a.ornament[(size_t) k])) || followed[(size_t) k]) ? fastSlew : 15.0;
                e.shiftCents[(size_t) k] = std::clamp (e.shiftCents[(size_t) k], prev - lim, prev + lim);
            }
        }
        {
            static const int smoothHops = researchEnv ("VM_SHIFT_SMOOTH") ? std::atoi (researchEnv ("VM_SHIFT_SMOOTH")) : 0;   // (research switch)
            if (smoothHops > 0)
            {
                const auto src = e.shiftCents;
                for (long k = 0; k < (long) n; ++k)
                {
                    double sum = 0; int c = 0;
                    for (long q = std::max (0L, k - smoothHops); q <= std::min ((long) n - 1, k + smoothHops); ++q) { sum += src[(size_t) q]; ++c; }
                    e.shiftCents[(size_t) k] = sum / c;
                }
            }
        }
        // Glide: the pitch the render sings never changes faster than the singer's own did around that place (robot-like steps
        // in a melisma: the reference's step is faster than the voice's own); at 1 up to the singer's own rate, at 0 off
        {
            static const double envG = researchEnv ("VM_GLIDE") ? std::atof (researchEnv ("VM_GLIDE")) : -1.0;
            const double glide = envG >= 0.0 ? envG : s.glide;
            if (glide > 0.0 && n > 12)
            {
                const double scale = a.user.hopSeconds / 0.005;
                std::vector<double> uc (n, 0.0), own (n, 0.0);
                for (size_t k = 0; k < n && k < a.user.frames.size(); ++k) if (a.user.frames[k].voiced) uc[k] = a.user.frames[k].cents;
                for (size_t k = 1; k < n; ++k)
                    if (uc[k] > 0 && uc[k - 1] > 0) own[k] = std::abs (uc[k] - uc[k - 1]);
                std::vector<double> lim (n, 0.0);
                const long w = (long) std::lround (0.06 / a.user.hopSeconds);
                for (long k = 0; k < (long) n; ++k)
                {
                    double m = 0;
                    for (long j = std::max (0L, k - w); j <= std::min ((long) n - 1, k + w); ++j) m = std::max (m, own[(size_t) j]);
                    lim[(size_t) k] = std::max (12.0 * scale, m * (1.5 - 0.5 * glide));
                }
                for (int pass = 0; pass < 2; ++pass)
                {
                    const long from = pass == 0 ? 1 : (long) n - 2, to = pass == 0 ? (long) n : -1, dir = pass == 0 ? 1 : -1;
                    for (long k = from; k != to; k += dir)
                    {
                        if (uc[(size_t) k] <= 0 || uc[(size_t) (k - dir)] <= 0) continue;
                        const double tp = uc[(size_t) (k - dir)] + e.shiftCents[(size_t) (k - dir)];
                        const double tn = uc[(size_t) k] + e.shiftCents[(size_t) k];
                        const double l = lim[(size_t) k];
                        e.shiftCents[(size_t) k] = std::clamp (tn, tp - l, tp + l) - uc[(size_t) k];
                    }
                }
            }
        }
        // Leave (2026-12-10 22:57-23:40, the user: "why are the places the singer sang well spoilt too?" - "build that").
        // Measured before it: the shift was exactly 0 in 0.1-0.5 % of the voiced hops of three songs although under 8 c
        // was asked of 23 % of them - every note went through the engine, which takes the edge off the voice's own
        // pulses (the third song: 479 sharp pulses in the vocal, 211 in the render). What is good as sung is not
        // touched - shift 0, and the engine keeps those samples bit for bit:
        //   a whole note, when all that was asked of it (the note's tuning, Steady, the ornaments, Follow) has its
        //   middle within leaveCents and 90 % of its frames within twice that - not a note set by hand;
        //   a stretch of 60 ms and more that asks for less than half of leaveCents.
        // Next to such a place the shift comes in at 15 c a hop at most, counted from its edge - inside the neighbour.
        // Centre (user 2026-12-11 19:03, "the cleaned voice is not in the centre either"): Follow, the ornaments and the
        // slew limits left the middle of a tuned note off its target - on the user's three songs 23-25 % of the tuned
        // notes more than 15 c off (median 6-7 c, measured on the render's line, middle two thirds of each note).
        // Each note that is tuned (any decision but "kept", or set by hand) gets one constant on top, ramped 30 ms, so
        // the median of its line - what the editor draws as the block - sits on the target. Its shape stays.
        if (s.centreNotes)
        {
            const int rmp = std::max (1, (int) std::lround (0.03 / e.hopSeconds));
            std::vector<double> v;
            for (const auto& m : a.notes)
            {
                if (m.decision == MatchDecision::kept && std::isnan (m.manualCents)) continue;
                const int k0 = std::max (0, m.note.firstFrame), k1 = std::min (m.note.lastFrame, (int) n - 1);
                // the middle as the editor draws it: the median of the line between 40 ms in from each end (2026-12-11:
                // with the middle two thirds, notes moved by hand landed up to 35 c off their block in the page)
                const int e40 = std::max (1, (int) std::lround (0.04 / e.hopSeconds));
                int c0 = k0 + e40, c1 = k1 - e40;
                if (c1 - c0 < 4) { c0 = k0; c1 = k1; }
                v.clear();
                // every 2nd frame from an even one: the frames the editor draws (curves.json), so on a gliding note the
                // block and the engine agree on its middle (with every frame they were up to 19 c apart)
                for (int k = c0 + (c0 & 1); k <= c1; k += 2) if (a.user.frames[(size_t) k].voiced) v.push_back (a.user.frames[(size_t) k].cents + e.shiftCents[(size_t) k]);
                if (v.size() < 2) continue;
                // (2026-12-14 17:50, the user: "falsh notalar bor baribir"; at 55.45 s of his song a run sung within 30 c of
                // the reference was pushed 100 c sharp to its median here.) A note the engine decided is centred only when it
                // holds one pitch (10-90 % of its line within 60 c), and by 25 c at most; a note set by hand as before.
                const bool byHand = ! std::isnan (m.manualCents);
                std::sort (v.begin(), v.end());
                if (! byHand && v[v.size() * 9 / 10] - v[v.size() / 10] > 60.0) continue;
                const double lim = byHand ? 100.0 : 25.0;
                const double d = std::clamp (m.targetCents - v[v.size() / 2], -lim, lim);
                if (std::abs (d) < 0.5) continue;
                for (int k = k0; k <= k1; ++k)
                {
                    const double w = std::min ({ 1.0, (double) (k - k0 + 1) / rmp, (double) (k1 - k + 1) / rmp });
                    e.shiftCents[(size_t) k] += w * d;
                }
            }
        }
        if (s.leaveCents > 0.0)
        {
            std::vector<char> left (n, 0);
            std::vector<double> v;
            for (auto& m : a.notes)
            {
                if (! std::isnan (m.manualCents) || m.userChoice || m.vibrato < 0.999 || m.drift < 0.999) continue;
                const long k0 = std::max (0, m.note.firstFrame), k1 = std::min ((long) m.note.lastFrame, (long) n - 1);
                v.clear();
                for (long k = k0; k <= k1; ++k) if (e.sourceHz[(size_t) k] > 0.0) v.push_back (e.shiftCents[(size_t) k]);
                if (v.size() < 4) continue;
                std::sort (v.begin(), v.end());
                const double mid = v[v.size() / 2];
                for (auto& x : v) x = std::abs (x);
                std::sort (v.begin(), v.end());
                const double p90 = v[std::min (v.size() - 1, (size_t) (0.9 * (double) v.size()))];
                const double lc = s.centreNotes ? std::min (s.leaveCents, s.centreLeaveCents) : s.leaveCents;
                if (std::abs (mid) <= lc && p90 <= 2.0 * s.leaveCents)
                    for (long k = k0; k <= k1; ++k) left[(size_t) k] = 1;
            }
            const long minLen = std::max (1L, std::lround (0.06 / e.hopSeconds));
            for (long k = 0; k < (long) n;)
            {
                if (std::abs (e.shiftCents[(size_t) k]) >= 0.5 * s.leaveCents) { ++k; continue; }
                long q = k;
                while (q + 1 < (long) n && std::abs (e.shiftCents[(size_t) (q + 1)]) < 0.5 * s.leaveCents) ++q;
                if (q - k + 1 >= minLen) for (long j = k; j <= q; ++j) left[(size_t) j] = 1;
                k = q + 1;
            }
            double lim = 1e9;
            for (long k = 0; k < (long) n; ++k)
            {
                if (left[(size_t) k]) { e.shiftCents[(size_t) k] = 0.0; lim = 15.0; continue; }
                e.shiftCents[(size_t) k] = std::clamp (e.shiftCents[(size_t) k], -lim, lim); lim += 15.0;
            }
            lim = 1e9;
            for (long k = (long) n - 1; k >= 0; --k)
            {
                if (left[(size_t) k]) { lim = 15.0; continue; }
                e.shiftCents[(size_t) k] = std::clamp (e.shiftCents[(size_t) k], -lim, lim); lim += 15.0;
            }
        }
        // Notes set by hand land on their block: Leave's 15 c-a-hop limit next to an untouched neighbour could hold a
        // short note's middle up to ~35 c short of where the editor put it (2026-12-11, "C" on four notes: -13..+19 c).
        // The rest is added once more over the same middle, ramped 30 ms inside the note.
        if (s.centreNotes)
        {
            const int rmp = std::max (1, (int) std::lround (0.03 / e.hopSeconds)), e40 = std::max (1, (int) std::lround (0.04 / e.hopSeconds));
            std::vector<double> v;
            for (const auto& m : a.notes)
            {
                if (std::isnan (m.manualCents)) continue;
                const int k0 = std::max (0, m.note.firstFrame), k1 = std::min (m.note.lastFrame, (int) n - 1);
                int c0 = k0 + e40, c1 = k1 - e40;
                if (c1 - c0 < 4) { c0 = k0; c1 = k1; }
                v.clear();
                // every 2nd frame from an even one: the frames the editor draws (curves.json), so on a gliding note the
                // block and the engine agree on its middle (with every frame they were up to 19 c apart)
                for (int k = c0 + (c0 & 1); k <= c1; k += 2) if (a.user.frames[(size_t) k].voiced) v.push_back (a.user.frames[(size_t) k].cents + e.shiftCents[(size_t) k]);
                if (v.size() < 2) continue;
                std::nth_element (v.begin(), v.begin() + (long) v.size() / 2, v.end());
                const double d = std::clamp (m.targetCents - v[v.size() / 2], -100.0, 100.0);
                if (std::abs (d) < 1.0) continue;
                for (int k = k0; k <= k1; ++k)
                    e.shiftCents[(size_t) k] += d * std::min ({ 1.0, (double) (k - k0 + 1) / rmp, (double) (k1 - k + 1) / rmp });
            }
        }
        // Repair: the places the check found (MatchCheck.h), fixed on the shift
        if (s.patches != nullptr)
        {
            const double hop = a.user.hopSeconds;
            for (const auto& pt : *s.patches)
            {
                const long k0 = std::max (0L, (long) std::floor (pt.t0 / hop)), k1 = std::min ((long) n - 1, (long) std::ceil (pt.t1 / hop));
                if (k1 <= k0) continue;
                if (pt.kind == 0)
                {
                    const long ramp = std::max (1L, (long) std::lround (0.04 / hop));
                    for (long k = k0; k <= k1; ++k)
                    {
                        const double w = std::min ({ 1.0, (double) (k - k0 + 1) / (double) ramp, (double) (k1 - k + 1) / (double) ramp });
                        e.shiftCents[(size_t) k] += pt.cents * w;
                    }
                }
                else
                {
                    const std::vector<double> src (e.shiftCents.begin() + k0, e.shiftCents.begin() + k1 + 1);
                    const long hw = std::max (1L, (long) std::lround (0.03 / hop));
                    for (long k = k0; k <= k1; ++k)
                    {
                        double sum = 0; int c = 0;
                        for (long j = std::max (k0, k - hw); j <= std::min (k1, k + hw); ++j) { sum += src[(size_t) (j - k0)]; ++c; }
                        e.shiftCents[(size_t) k] = sum / c;
                    }
                }
            }
        }
        // the whole vocal into the reference's key (when it was sung in another key and that is asked for): one constant
        // shift on top, everywhere, so nothing ramps
        if (s.toReferenceKey && a.keyShiftCents != 0.0)
        {
            for (auto& x : e.shiftCents) x -= a.keyShiftCents;
            // the sung bits our tracker misses go too (their pitch from the neural track)
            for (size_t k = 0; k < n && k < a.userFillHz.size(); ++k)
                if (e.sourceHz[k] <= 0.0 && a.userFillHz[k] > 0.0) e.sourceHz[k] = a.userFillHz[k];
        }
        // the editor's region moves (a part cut out and nudged): cents on top of the shift over each region, ramped 25 ms
        {
            const double hop = a.user.hopSeconds;
            const int rmp = std::max (1, (int) std::lround (0.025 / hop));
            for (const auto& mr : a.manualRegions)
            {
                const int k0 = std::max (0, (int) std::lround (mr.t0 / hop)), k1 = std::min ((int) n - 1, (int) std::lround (mr.t1 / hop));
                if (k1 < k0) continue;
                // A moved piece stays where it was put (user 2026-12-11 18:41, "at this cut the tone must go up and stay
                // there"): its slow wander (the render's ~150 ms line off the piece's own centre) is taken out, the fast
                // wiggle kept, so the line holds on the block instead of falling out of it.
                const int win = std::max (1, (int) std::lround (0.035 / hop));
                std::vector<double> rc ((size_t) (k1 - k0 + 1), 0.0), cc, hold ((size_t) (k1 - k0 + 1), 0.0);
                for (int k = k0; k <= k1; ++k) if (a.user.frames[(size_t) k].voiced)
                { rc[(size_t) (k - k0)] = a.user.frames[(size_t) k].cents + e.shiftCents[(size_t) k]; cc.push_back (rc[(size_t) (k - k0)]); }
                if (! cc.empty())
                {
                    std::nth_element (cc.begin(), cc.begin() + (long) cc.size() / 2, cc.end());
                    const double centre = cc[cc.size() / 2];
                    for (int k = k0; k <= k1; ++k)
                    {
                        if (! a.user.frames[(size_t) k].voiced) continue;
                        double rsum = 0; int c = 0;
                        for (int q = std::max (k0, k - win); q <= std::min (k1, k + win); ++q)
                            if (a.user.frames[(size_t) q].voiced) { rsum += rc[(size_t) (q - k0)]; ++c; }
                        if (c >= 2) hold[(size_t) (k - k0)] = centre - rsum / c;
                    }
                }
                for (int k = k0; k <= k1; ++k)
                {
                    const double w = std::min ({ 1.0, (double) (k - k0 + 1) / rmp, (double) (k1 - k + 1) / rmp });
                    e.shiftCents[(size_t) k] += w * (mr.cents + hold[(size_t) (k - k0)]);
                }
            }
        }
        e.formantCents.assign (n, 0.0);
        if (! s.keepFormants) e.formantCents = e.shiftCents;
        e.gainDb.assign (n, 0.0);
        // the editor's per-note timbre (formant) and level moves, ramped 20 ms at the edges
        {
            const double hop = a.user.hopSeconds;
            const int rmp = std::max (1, (int) std::lround (0.02 / hop));
            for (const auto& m : a.notes)
            {
                if (m.formantShift == 0.0 && m.gain == 0.0) continue;
                const int k0 = std::max (0, m.note.firstFrame), k1 = std::min (m.note.lastFrame, (int) n - 1);
                for (int k = k0; k <= k1; ++k)
                {
                    const double w = std::min ({ 1.0, (double) (k - k0 + 1) / rmp, (double) (k1 - k + 1) / rmp });
                    e.formantCents[(size_t) k] += w * m.formantShift;
                    e.gainDb[(size_t) k] += w * m.gain;
                }
            }
        }
        e.protect.assign (n, false);
        e.timbre = s.timbre;
        return e;
    }

    std::vector<TimingAnchor> matchTiming (const MatchAnalysis& a, const MatchSettings& s, double length)
    {
        std::vector<TimingAnchor> out;
        if (! a.timingAvailable() || s.timing <= 0 || a.notes.empty()) return out;
        const bool tight = s.timing >= 2;
        // (two files with no common clock: only a start 40 ms and more off its neighbours' line is moved)
        const double factor = tight ? 1.0 : 0.5, minMove = s.timingLocal ? 0.04 : tight ? 0.008 : 0.02, maxMove = tight ? 0.3 : 0.15;
        const double hop = a.user.hopSeconds;
        const auto refNotes = splitNotes (a.ref);
        // each reference note start goes to the vocal note whose start lines up closest with it (a run inside one
        // reference note: only its first note is placed, the rest follow)
        std::vector<int> owner (refNotes.size(), -1);
        std::vector<double> ownerGap (refNotes.size(), 1e9);
        std::vector<int> refOf (a.notes.size(), -1);
        for (int i = 0; i < (int) a.notes.size(); ++i)
        {
            const auto& n = a.notes[(size_t) i];
            if (n.refVoiced < 0.4) continue;
            const double rt = refFrameAt (a, n.note.firstFrame) * hop;
            int best = -1; double bd = 0.12;
            for (int r = 0; r < (int) refNotes.size(); ++r)
                if (const double g = std::abs (refNotes[(size_t) r].start - rt); g < bd) { bd = g; best = r; }
            if (best >= 0 && bd < ownerGap[(size_t) best]) { ownerGap[(size_t) best] = bd; owner[(size_t) best] = i; }
        }
        for (int r = 0; r < (int) refNotes.size(); ++r) if (owner[(size_t) r] >= 0) refOf[(size_t) owner[(size_t) r]] = r;
        for (int i = 0; i < (int) a.notes.size(); ++i)
        {
            if (refOf[(size_t) i] < 0) continue;
            TimingAnchor an;
            an.note = i;
            an.from = a.notes[(size_t) i].note.start;
            an.refStart = refNotes[(size_t) refOf[(size_t) i]].start + a.refStartInVocal;
            out.push_back (an);
        }
        // Two files with no common timeline (the online service, 2026-12-10: the customer's vocal was sung to a backing
        // track, the reference comes from the original song - the two files start "together" only roughly, and may
        // drift). How late or early a note is counts then against the notes around it: the median of (reference's
        // start - sung start) over the notes within 5 s either side is where the two takes stand to each other there,
        // and only what a note differs from that is moved. (Without this the user's third pair had a quarter of its
        // seconds pushed 30-80 ms by the files' own offset.)
        std::vector<double> trend (out.size(), 0.0);
        if (s.timingLocal && out.size() >= 3)
        {
            std::vector<double> all;
            for (auto& an : out) all.push_back (an.refStart - an.from);
            const double whole = median (all);
            for (size_t i = 0; i < out.size(); ++i)
            {
                std::vector<double> near;
                for (auto& o : out) if (std::abs (o.from - out[i].from) <= 5.0) near.push_back (o.refStart - o.from);
                trend[i] = near.size() >= 5 ? median (near) : whole;
            }
        }
        for (size_t i = 0; i < out.size(); ++i)
        {
            auto& an = out[i];
            const double d = an.refStart - an.from - trend[i];
            an.to = std::abs (d) < minMove ? an.from : an.from + factor * std::clamp (d, -maxMove, maxMove);
        }
        // the local tempo stays between 1/2 and 2; the clip keeps its length
        std::sort (out.begin(), out.end(), [] (auto& x, auto& y) { return x.from < y.from; });
        // The speed of the voice between two note starts stays near the singer's own (user, 2026-12-12: "the smoothness is gone",
        // a vowel squeezed to 79 % because the note before it went 58 ms later and the next one 20 ms earlier; with his reference
        // the render at 2.0 s came out with a vowel 21 % too fast and its consonant cut short). Between two moved starts the
        // tempo may differ 15 % up / 12 % down at most; a pair beyond that gives up the same amount from both ends.
        for (int pass = 0; pass < 40; ++pass)
        {
            bool any = false;
            for (size_t i = 0; i + 1 < out.size(); ++i)
            {
                const double dd = out[i + 1].from - out[i].from, dt = out[i + 1].to - out[i].to;
                if (dd < 0.02) continue;
                const double lo = 0.87 * dd, hi = 1.15 * dd;
                if (dt < lo - 1e-6)      { const double e = (lo - dt) * 0.5; out[i].to -= e; out[i + 1].to += e; any = true; }
                else if (dt > hi + 1e-6) { const double e = (dt - hi) * 0.5; out[i].to += e; out[i + 1].to -= e; any = true; }
            }
            if (! any) break;
        }
        double pf = 0, pt = 0;
        for (auto& an : out)
        {
            const double dd = std::max (0.0, an.from - pf);
            an.to = std::clamp (an.to, pt + 0.5 * dd, pt + 2.0 * dd);
            pf = an.from; pt = an.to;
        }
        double nf = length, nt = length;
        for (int i = (int) out.size() - 1; i >= 0; --i)
        {
            auto& an = out[(size_t) i];
            const double dd = std::max (0.0, nf - an.from);
            an.to = std::clamp (an.to, nt - 2.0 * dd, nt - 0.5 * dd);
            nf = an.from; nt = an.to;
        }
        return out;
    }

    // A consonant goes with the vowel after it (user, 2026-12-12: "one letter was cut in two" - the timing moved a note
    // start 23 ms earlier and the 55 ms noise of the consonant before it came out 30 ms long, the vowel before it
    // untouched). The unvoiced stretch right before a moved note (15..150 ms) gets an anchor of its own that moves by
    // the same amount, so the consonant keeps its length and the time is taken from / given to the stretch before it.
    std::vector<TimingAnchor> keepConsonants (const MatchAnalysis& a, const std::vector<TimingAnchor>& anchors)
    {
        const double hop = a.user.hopSeconds;
        std::vector<TimingAnchor> all = anchors;
        for (auto& an : anchors)
        {
            const double d = an.to - an.from;
            if (an.note < 0 || an.note >= (int) a.notes.size() || std::abs (d) < 1e-4) continue;
            const int f0 = a.notes[(size_t) an.note].note.firstFrame, maxBack = (int) std::lround (0.15 / hop);
            int k = f0 - 1;
            while (k >= 0 && f0 - k <= maxBack && ! a.user.frames[(size_t) k].voiced) --k;
            const int cs = k + 1;
            if (f0 - cs < 3) continue;                           // under 15 ms: nothing to keep
            TimingAnchor c; c.from = cs * hop; c.to = c.from + d; c.refStart = 0.0; c.note = -1;
            all.push_back (c);
        }
        std::sort (all.begin(), all.end(), [] (auto& x, auto& y) { return x.from < y.from; });
        std::vector<TimingAnchor> out;
        for (auto& x : all)
        {
            if (! out.empty() && x.note < 0)                     // a consonant anchor that would break the order or the tempo limit goes
            {
                const auto& p = out.back();
                const double df = x.from - p.from, dt = x.to - p.to;
                if (df < 0.005 || dt < 0.5 * df || dt > 2.0 * df) continue;
            }
            if (! out.empty() && x.note >= 0 && out.back().note < 0)    // the note anchor after it: its stretch from the consonant is rigid
            {
                const auto& p = out.back();
                if (x.from - p.from < 0.005 || x.to - p.to < 0.5 * (x.from - p.from) || x.to - p.to > 2.0 * (x.from - p.from)) { out.pop_back(); }
            }
            out.push_back (x);
        }
        return out;
    }

    std::vector<Signal> timeWarp (const Signal& guide, const std::vector<Signal>& channels, const std::vector<TimingAnchor>& anchors, const F0Track* track)
    {
        bool moves = false;
        for (auto& an : anchors) if (std::abs (an.to - an.from) > 1e-6) moves = true;
        if (! moves || guide.samples.empty()) return channels;
        const double sr = guide.sampleRate;
        const long len = (long) guide.samples.size();
        // output sample -> input sample, linear through (0,0), the anchors, (end,end)
        std::vector<double> xo { 0.0 }, xi { 0.0 };
        {
            // Where the time goes (user, 2026-12-12: "even where it touches, it must not be noticed"). Between two anchors the
            // input is longer or shorter by D seconds; instead of spreading D evenly (every consonant squeezed a little) it
            // is taken from where a change cannot be heard: the steady part of a vowel first, a little from silence, almost
            // nothing from a consonant's noise or a voicing edge. Those stay the input's own samples, at speed 1.
            std::vector<double> ki { 0.0 }, ko { 0.0 };
            for (auto& an : anchors) { ki.push_back (an.from); ko.push_back (an.to); }
            ki.push_back ((double) len / sr); ko.push_back ((double) len / sr);
            const bool pureSoloist = true;      // test: Max Studio's Soloist exactly (even speed, search every piece)
            const double hop = ! pureSoloist && track && track->frames.size() > 2 ? track->hopSeconds : 0.0;
            auto weightAt = [&] (double t)
            {
                const long k = std::clamp ((long) std::lround (t / hop), 0L, (long) track->frames.size() - 1);
                const auto& f = track->frames[(size_t) k];
                if (f.rmsDb < -55.0) return 0.35;                         // silence
                if (! f.voiced) return 0.02;                              // a consonant
                double w = 1.0;
                const long reach = (long) std::lround (0.03 / hop);       // 30 ms from a voicing edge or a pitch step: little
                for (long d = -reach; d <= reach; d += 2)
                {
                    const long j = std::clamp (k + d, 0L, (long) track->frames.size() - 1);
                    const auto& g = track->frames[(size_t) j];
                    if (! g.voiced) { w = std::min (w, 0.15); break; }
                    if (f.cents != 0.0 && g.cents != 0.0 && std::abs (g.cents - f.cents) > 120.0) w = std::min (w, 0.3);
                }
                return w;
            };
            for (size_t i = 0; i + 1 < ki.size(); ++i)
            {
                const double Lin = ki[i + 1] - ki[i], Lout = ko[i + 1] - ko[i];
                if (! track || hop <= 0.0 || Lin < 0.03 || std::abs (Lout - Lin) < 1e-4)
                {
                    xo.push_back (ko[i + 1] * sr); xi.push_back (ki[i + 1] * sr);
                    continue;
                }
                // pieces of about one hop; the speed of a piece is 1 + k*weight, k found so the pieces add up to Lout
                struct Piece { double len, w; };
                std::vector<Piece> pc;
                for (double t = ki[i]; t < ki[i + 1] - 1e-9; t += hop) pc.push_back ({ std::min (hop, ki[i + 1] - t), weightAt (t + 0.5 * std::min (hop, ki[i + 1] - t)) });
                auto total = [&] (double k) { double sum = 0; for (auto& p : pc) sum += p.len * std::clamp (1.0 + k * p.w, 0.5, 2.0); return sum; };
                double lo = -50.0, hi = 50.0;
                for (int it = 0; it < 60; ++it) { const double mid = 0.5 * (lo + hi); (total (mid) < Lout ? lo : hi) = mid; }
                const double k = 0.5 * (lo + hi);
                double tin = ki[i], tout = ko[i];
                for (auto& p : pc)
                {
                    tin += p.len; tout += p.len * std::clamp (1.0 + k * p.w, 0.5, 2.0);
                    xo.push_back (tout * sr); xi.push_back (tin * sr);
                }
                xo.back() = ko[i + 1] * sr; xi.back() = ki[i + 1] * sr;
            }
        }
        auto map = [&] (double o)
        {
            if (o <= 0) return o;
            if (o >= xo.back()) return o;
            const auto it = std::upper_bound (xo.begin(), xo.end(), o);
            const size_t k = (size_t) (it - xo.begin());
            const double f = (o - xo[k - 1]) / std::max (1e-9, xo[k] - xo[k - 1]);
            return xi[k - 1] + f * (xi[k] - xi[k - 1]);
        };
        int N = (int) std::lround (sr * 0.030); N += N % 2;        // 30 ms pieces, 50 % overlap: Max Studio's Soloist
        const int H = N / 2;
        std::vector<double> w ((size_t) N);
        for (int n = 0; n < N; ++n) w[(size_t) n] = 0.5 - 0.5 * std::cos (2 * pi * n / N);
        auto g = [&] (long i) { return (i >= 0 && i < len) ? (double) guide.samples[(size_t) i] : 0.0; };
        std::vector<Signal> out (channels.size());
        for (size_t c = 0; c < channels.size(); ++c) { out[c].sampleRate = channels[c].sampleRate; out[c].samples.assign (channels[c].samples.size(), 0.0f); }
        // Attacks are not joined over (user, 2026-12-12 06:55 - the way the best stretchers keep a voice's letters: a "t", a
        // "d", a word's first instant is played as it was sung). An attack = the 2.5 ms energy jumping 9 dB or more over the
        // 10 ms before it (and above -50 dBFS); 5 ms before it to 20 ms after it no piece is joined - the input plays on.
        std::vector<char> attack ((size_t) len / 120 + 2, 0);
        {
            const int fr = 120;                                                 // 2.5 ms at 48 kHz
            const long nf = len / fr;
            std::vector<double> edb ((size_t) nf + 1, -120.0);
            for (long f = 0; f < nf; ++f)
            {
                double e2 = 0;
                for (int q = 0; q < fr; ++q) { const double v = g (f * fr + q); e2 += v * v; }
                edb[(size_t) f] = 10.0 * std::log10 (e2 / fr + 1e-12);
            }
            for (long f = 4; f < nf; ++f)
            {
                double prev = 0;
                for (int q = 1; q <= 4; ++q) prev += std::pow (10.0, edb[(size_t) (f - q)] / 10.0);
                const double pdb = 10.0 * std::log10 (prev / 4.0 + 1e-12);
                if (edb[(size_t) f] > -50.0 && edb[(size_t) f] - pdb >= 9.0)
                    for (long q = std::max (0L, f - 2); q <= std::min (nf, f + 8); ++q) attack[(size_t) q] = 1;
            }
        }
        auto nearAttack = [&] (long a0, long a1)
        {
            for (long f = std::max (0L, a0 / 120); f <= std::min ((long) attack.size() - 1, a1 / 120); ++f) if (attack[(size_t) f]) return true;
            return false;
        };
        long prevIn = -1000000000L;
        for (long os = -H; os < len; os += H)
        {
            long is = (long) std::lround (map (os + H) - H);
            if (prevIn > -1000000000L)
            {
                const long natural = prevIn + H;
                // (user, 2026-12-12: the same 1.8 s piece, the noise of a consonant had its bursts doubled and re-ordered.) While the
                // map is within 4 ms of the natural continuation the input is simply played on - untouched, no search; the
                // grain is only changed when the difference has grown past that, and then by one jump to the most similar spot.
                // (user, 2026-12-12 05:24: "it comes out when the time is moved" - RX bars at the note starts. A jump was made
                // wherever the drift passed 4 ms, ~12 per second, also right on a note start / consonant, where two grains
                // overlap with the attack at two places: a broadband bar. A jump is now made only inside the steady part of
                // a vowel; near a voicing edge, in a consonant or across an attack the input plays on, up to 25 ms behind.)
                long tol = (long) std::lround (sr * 0.004);
                if (track && track->frames.size() > 2 && std::abs (is - natural) < (long) std::lround (sr * 0.025))
                {
                    const double th = track->hopSeconds;
                    const long k0 = (long) std::floor ((double) natural / sr / th) - (long) std::lround (0.03 / th);
                    const long k1 = (long) std::ceil ((double) (natural + N) / sr / th) + (long) std::lround (0.03 / th);
                    bool steady = true;
                    for (long k = k0; k <= k1 && steady; ++k)
                    {
                        const auto& f = track->frames[(size_t) std::clamp (k, 0L, (long) track->frames.size() - 1)];
                        if (! f.voiced || f.rmsDb < -45.0) steady = false;
                    }
                    if (! steady) tol = (long) std::lround (sr * 0.025);
                }
                tol = -1;                                              // (user, 2026-12-12 05:33: "without making the wave jump") as Soloist: a small search every piece, never a held-then-jump
                if (nearAttack (natural, natural + N)) tol = (long) std::lround (sr * 0.025);   // across an attack: no join (see above)
                if (std::abs (is - natural) <= tol) is = natural;
                else
                {
                    // Max Studio's Soloist rules (WORKLOG 77, tuned against a reference stretcher in 308): the place whose NORMALISED
                    // waveform matches the natural continuation best (a plain dot product favoured the loudest grain - the bursts of a
                    // consonant's noise came out doubled); a place far from the map pays a little (0.1 x its distance / the search
                    // range); the map's own place wins unless another is clearly better; a silent continuation just keeps time.
                    const long ideal = is, tolS = (long) std::lround (sr * 0.0125);
                    const int len = H;
                    // (user, 2026-12-12, RX: broadband bars at the note starts that the stretching put there: the plain waveform
                    // match is led by the low harmonics, so a jump could land a few samples off in the high ones - a burst of
                    // 6-13 dB at 7 of 151 note starts. The match is now half on the waveform, half on its first difference
                    // (pre-emphasis), where the high harmonics count as much as the low ones.)
                    const bool plainSim = true;
                    auto sim = [&] (long pa, long pb, int step)
                    {
                        double ab = 0, aa = 0, bb = 0, db = 0, da = 0, dd = 0;
                        for (int n = 0; n < len; n += step)
                        {
                            const double x = g (pa + n), y = g (pb + n), xd = x - g (pa + n - 1), yd = y - g (pb + n - 1);
                            ab += x * y; aa += x * x; bb += y * y; db += xd * yd; da += xd * xd; dd += yd * yd;
                        }
                        const double r1 = aa * bb > 1.0e-12 ? ab / std::sqrt (aa * bb) : 0.0;
                        const double r2 = da * dd > 1.0e-16 ? db / std::sqrt (da * dd) : r1;
                        return plainSim ? r1 : 0.5 * (r1 + r2);
                    };
                    double ne = 0;
                    for (int n = 0; n < len; n += 4) { const double v = g (natural + n); ne += v * v; }
                    const bool quiet = ne / (len / 4) < 1.0e-8;
                    if (! quiet)
                    {
                        constexpr double margin = 1.0e-3, drift = 0.1;
                        auto pull = [&] (long p) { return drift * (double) std::abs (p - ideal) / (double) tolS; };
                        double best = sim (ideal, natural, 4);
                        long bestPos = ideal;
                        for (long p = ideal - tolS; p <= ideal + tolS; p += 4)
                            if (const double sc = sim (p, natural, 4) - pull (p); sc > best + margin) { best = sc; bestPos = p; }
                        best = sim (bestPos, natural, 1) - pull (bestPos);
                        const long centre = bestPos;
                        for (long p = centre - 4; p <= centre + 4; ++p)
                        {
                            const double sc = sim (p, natural, 1) - pull (p);
                            if (sc > best + margin || (sc >= best - margin && std::abs (p - ideal) < std::abs (bestPos - ideal) && sc >= best)) { best = sc; bestPos = p; }
                        }
                        is = bestPos;
                    }
                    if (std::getenv ("MM_WARPLOG")) std::fprintf (stderr, "JUMP out %.4f in %.4f d %ld\n", (os + H) / sr, (is + H) / sr, is - natural);
                }
            }
            for (size_t c = 0; c < channels.size(); ++c)
            {
                const auto& in = channels[c].samples;
                auto& o = out[c].samples;
                for (int n = 0; n < N; ++n)
                {
                    const long oi = os + n, ii = is + n;
                    if (oi < 0 || oi >= (long) o.size() || ii < 0 || ii >= (long) in.size()) continue;
                    o[(size_t) oi] += (float) (w[(size_t) n] * in[(size_t) ii]);
                }
            }
            prevIn = is;
        }
        return out;
    }

    std::vector<double> matchDynamics (const MatchAnalysis& a, const MatchSettings& s)
    {
        const size_t n = a.user.frames.size();
        std::vector<double> g (n, 0.0);
        if (s.expression <= 0.0 || n == 0) return g;
        // each voice's level (dB, voiced frames) against its own phrase level (a 1.5 s average over its voiced frames)
        auto rel = [] (const F0Track& t, double hop)
        {
            const size_t N = t.frames.size();
            std::vector<double> lv (N, 0.0), out (N, std::numeric_limits<double>::quiet_NaN());
            const int w = std::max (1, (int) std::lround (0.75 / hop));
            std::vector<double> cs (N + 1, 0.0), cn (N + 1, 0.0);
            for (size_t k = 0; k < N; ++k)
            {
                const bool v = t.frames[k].voiced && t.frames[k].rmsDb > -80.0;
                cs[k + 1] = cs[k] + (v ? t.frames[k].rmsDb : 0.0); cn[k + 1] = cn[k] + (v ? 1.0 : 0.0);
            }
            for (size_t k = 0; k < N; ++k)
            {
                if (! t.frames[k].voiced || t.frames[k].rmsDb <= -80.0) continue;
                const size_t a0 = k >= (size_t) w ? k - (size_t) w : 0, a1 = std::min (N, k + (size_t) w + 1);
                const double cnt = cn[a1] - cn[a0];
                if (cnt > 10) out[k] = t.frames[k].rmsDb - (cs[a1] - cs[a0]) / cnt;
            }
            return out;
        };
        const auto ur = rel (a.user, a.user.hopSeconds), rr = rel (a.ref, a.ref.hopSeconds);
        std::vector<double> raw (n, 0.0);
        std::vector<char> kept (n, 0);
        for (auto& m : a.notes)
            if ((m.decision == MatchDecision::kept && m.userChoice) || m.decision == MatchDecision::noReference)
                for (int k = m.note.firstFrame; k <= m.note.lastFrame && k < (int) n; ++k) kept[(size_t) k] = 1;
        for (size_t k = 0; k < n; ++k)
        {
            if (kept[k] || std::isnan (ur[k])) continue;
            const long rk = std::lround (refFrameAt (a, (int) k));
            if (rk < 0 || rk >= (long) rr.size() || std::isnan (rr[(size_t) rk])) continue;
            raw[k] = std::clamp (s.expression * (rr[(size_t) rk] - ur[k]), -6.0, 6.0);
        }
        // smoothed (30 ms): a level change, not a tremolo
        const int h = std::max (1, (int) std::lround (0.03 / a.user.hopSeconds));
        double sum = 0; int cnt = 0;
        std::vector<double> acc (n + 1, 0.0);
        for (size_t k = 0; k < n; ++k) acc[k + 1] = acc[k] + raw[k];
        (void) sum; (void) cnt;
        for (size_t k = 0; k < n; ++k)
        {
            const size_t a0 = k >= (size_t) h ? k - (size_t) h : 0, a1 = std::min (n, k + (size_t) h + 1);
            g[k] = (acc[a1] - acc[a0]) / (double) (a1 - a0);
        }
        return g;
    }

    std::vector<Signal> renderMatchChannels (const Signal& guide, const std::vector<Signal>& channels, const MatchAnalysis& a, const MatchSettings& s)
    {
        const auto e = matchEdit (a, s);
        std::vector<Signal> pitched = channels;
        if (! e.isIdentity())
        {
            PsolaShifter psola;
            WorldShifter world;
            HarmonicShifter::Params hp;
            if (researchEnv ("VM_NO_RESID_SHIFT")) hp.shiftResidual = false;          // (research switch)
            if (const char* x = researchEnv ("VM_EDGE_HOPS")) hp.edgeHops = std::atoi (x);
            if (researchEnv ("VM_NO_EDGE_FADE")) hp.fadeEdges = false;
            if (researchEnv ("VM_NO_ASSUNG")) hp.asSung = false;
            if (researchEnv ("VM_NO_TRACT")) hp.tractPhase = false;
            if (researchEnv ("VM_SPLIT")) hp.splitSteps = true;
            if (const char* x = researchEnv ("VM_PERIODS")) hp.periods = std::atof (x);
            HarmonicShifter harmonic (hp);
            PitchShifter& shifter = s.engine == 1 ? (PitchShifter&) world : s.engine == 2 ? (PitchShifter&) harmonic : (PitchShifter&) psola;
            pitched = channels.size() == 1 ? std::vector<Signal> { shifter.render (guide, e) } : shifter.renderChannels (guide, channels, e);
        }
        // Expression: the reference's dynamics on top (per sample, the frames' level change interpolated)
        if (s.expression > 0.0)
        {
            const auto gd = matchDynamics (a, s);
            const double hop = a.user.hopSeconds;
            for (auto& c : pitched)
                for (size_t i = 0; i < c.samples.size(); ++i)
                {
                    const double x = (double) i / c.sampleRate / hop;
                    const size_t k0 = std::min (gd.size() - 1, (size_t) x), k1 = std::min (gd.size() - 1, k0 + 1);
                    const double db = gd.empty() ? 0.0 : gd[k0] + (gd[k1] - gd[k0]) * (x - (double) k0);
                    if (db != 0.0) c.samples[i] = (float) (c.samples[i] * std::pow (10.0, db / 20.0));
                }
        }
        const auto anchors = keepConsonants (a, matchTiming (a, s, guide.durationSeconds()));
        if (anchors.empty()) return pitched;
        Signal g2; g2.sampleRate = guide.sampleRate;
        g2.samples.assign (pitched.empty() ? 0 : pitched[0].samples.size(), 0.0f);
        for (auto& c : pitched)
            for (size_t i = 0; i < std::min (g2.samples.size(), c.samples.size()); ++i) g2.samples[i] += c.samples[i] / (float) pitched.size();
        return timeWarp (g2, pitched, anchors, &a.user);
    }

    Signal renderMatch (const Signal& vocal, const MatchAnalysis& a, const MatchSettings& s)
    {
        return renderMatchChannels (vocal, { vocal }, a, s)[0];
    }

    std::vector<Signal> renderMatchRegion (const Signal& guide, const std::vector<Signal>& channels, const MatchAnalysis& a,
                                           const MatchSettings& s, double t0, double t1, double* from)
    {
        const auto e = matchEdit (a, s);
        const size_t K = e.sourceHz.size();
        const double hop = e.hopSeconds, sr = guide.sampleRate;
        if (K == 0 || guide.empty()) { if (from) *from = 0.0; return channels; }
        // widen to pauses: the first unvoiced (and unmoved) run of 30 ms before t0 / after t1, up to 2 s away
        auto quiet = [&] (long k) { return k < 0 || k >= (long) K || (e.sourceHz[(size_t) k] <= 0.0 && std::abs (e.shiftCents[(size_t) k]) < 1e-9); };
        const long need = (long) std::lround (0.03 / hop), reach = (long) std::lround (2.0 / hop);
        long k0 = std::clamp ((long) std::floor (t0 / hop), 0L, (long) K - 1), k1 = std::clamp ((long) std::ceil (t1 / hop), 0L, (long) K - 1);
        for (long d = 0; d < reach; ++d)
        {
            long run = 0; for (long q = k0 - d; q > k0 - d - need; --q) if (quiet (q)) ++run;
            if (run == need) { k0 = std::max (0L, k0 - d - need / 2); break; }
            if (d == reach - 1) k0 = std::max (0L, k0 - reach);
        }
        for (long d = 0; d < reach; ++d)
        {
            long run = 0; for (long q = k1 + d; q < k1 + d + need; ++q) if (quiet (q)) ++run;
            if (run == need) { k1 = std::min ((long) K - 1, k1 + d + need / 2); break; }
            if (d == reach - 1) k1 = std::min ((long) K - 1, k1 + reach);
        }
        const size_t s0 = (size_t) std::lround ((double) k0 * hop * sr), s1 = std::min (guide.samples.size(), (size_t) std::lround ((double) (k1 + 1) * hop * sr));
        if (from) *from = (double) s0 / sr;
        // the stretch: the signals and the edit cut to it (frame k0 is the stretch's frame 0: hop-aligned)
        auto cut = [&] (const Signal& x) { Signal y; y.sampleRate = x.sampleRate; y.samples.assign (x.samples.begin() + (long) std::min (s0, x.samples.size()), x.samples.begin() + (long) std::min (s1, x.samples.size())); return y; };
        const Signal g = cut (guide);
        std::vector<Signal> ch; for (auto& c : channels) ch.push_back (cut (c));
        PitchEdit sub; sub.hopSeconds = hop;
        auto part = [&] (const auto& v, auto& out) { if (! v.empty()) out.assign (v.begin() + std::min ((size_t) k0, v.size()), v.begin() + std::min ((size_t) k1 + 1, v.size())); };
        part (e.sourceHz, sub.sourceHz); part (e.shiftCents, sub.shiftCents); part (e.formantCents, sub.formantCents);
        part (e.gainDb, sub.gainDb); part (e.protect, sub.protect);
        TimbreTrack tsub;
        if (e.timbre != nullptr)
        {
            tsub.gridHz = e.timbre->gridHz; part (e.timbre->mix, tsub.mix); part (e.timbre->db, tsub.db);
            sub.timbre = &tsub;
        }
        std::vector<Signal> out = ch;
        if (! sub.isIdentity())
        {
            PsolaShifter psola;
            WorldShifter world;
            HarmonicShifter::Params hp;
            if (researchEnv ("VM_NO_RESID_SHIFT")) hp.shiftResidual = false;
            if (const char* x = researchEnv ("VM_EDGE_HOPS")) hp.edgeHops = std::atoi (x);
            if (researchEnv ("VM_NO_EDGE_FADE")) hp.fadeEdges = false;
            if (researchEnv ("VM_NO_TRACT")) hp.tractPhase = false;
            if (researchEnv ("VM_SPLIT")) hp.splitSteps = true;
            HarmonicShifter harmonic (hp);
            PitchShifter& shifter = s.engine == 1 ? (PitchShifter&) world : s.engine == 2 ? (PitchShifter&) harmonic : (PitchShifter&) psola;
            out = ch.size() == 1 ? std::vector<Signal> { shifter.render (g, sub) } : shifter.renderChannels (g, ch, sub);
        }
        if (s.expression > 0.0)
        {
            const auto gd = matchDynamics (a, s);
            for (auto& c : out)
                for (size_t i = 0; i < c.samples.size(); ++i)
                {
                    const double x = (double) (i + s0) / c.sampleRate / hop;
                    const size_t q0 = std::min (gd.size() - 1, (size_t) x), q1 = std::min (gd.size() - 1, q0 + 1);
                    const double db = gd.empty() ? 0.0 : gd[q0] + (gd[q1] - gd[q0]) * (x - (double) q0);
                    if (db != 0.0) c.samples[i] = (float) (c.samples[i] * std::pow (10.0, db / 20.0));
                }
        }
        return out;
    }
}
