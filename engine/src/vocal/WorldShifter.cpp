// Path A: a WORLD-type vocoder (see PitchShifter.h). Our own code, written from the published descriptions:
//   M. Morise, "CheapTrick, a spectral envelope estimator for high-quality speech synthesis", Speech Communication 67, 2015
//   M. Morise, "D4C, a band-aperiodicity estimator for high-quality speech synthesis", Speech Communication 84, 2016
//   M. Morise, F. Yokomori, K. Ozawa, "WORLD: a vocoder-based high-quality speech synthesis system", IEICE 2016
// The aperiodicity here is a simpler estimate than D4C (harmonic peaks against the valleys between them, per 1 kHz
// band, with a Blackman window six periods long whose zeros fall exactly half way between harmonics).
#include "maxdsp/vocal/PitchShifter.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <map>
#include <random>
#include "pocketfft_hdronly.h"

namespace maxdsp::vocal
{
    namespace
    {
        constexpr double pi = 3.141592653589793;
        using cd = std::complex<double>;

        struct Fft
        {
            explicit Fft (size_t n) : N (n), K (n / 2 + 1) {}
            size_t N, K;
            void forward (const std::vector<double>& x, std::vector<cd>& X) const
            {
                X.resize (K);
                pocketfft::r2c (pocketfft::shape_t { N }, pocketfft::stride_t { sizeof (double) }, pocketfft::stride_t { sizeof (cd) }, 0,
                                pocketfft::FORWARD, x.data(), X.data(), 1.0);
            }
            void inverse (const std::vector<cd>& X, std::vector<double>& x) const
            {
                x.resize (N);
                pocketfft::c2r (pocketfft::shape_t { N }, pocketfft::stride_t { sizeof (cd) }, pocketfft::stride_t { sizeof (double) }, 0,
                                pocketfft::BACKWARD, X.data(), x.data(), 1.0 / (double) N);
            }
        };

        size_t pow2AtLeast (double v) { size_t n = 64; while ((double) n < v) n <<= 1; return n; }

        double hopValue (const std::vector<double>& v, double hop, double t, double fallback = 0.0)
        {
            if (v.empty() || hop <= 0) return fallback;
            const double k = std::max (0.0, t / hop);
            const size_t k0 = std::min (v.size() - 1, (size_t) k), k1 = std::min (v.size() - 1, k0 + 1);
            const double x = std::clamp (k - (double) k0, 0.0, 1.0);
            return v[k0] + (v[k1] - v[k0]) * x;
        }
        double interpBin (const std::vector<double>& v, double k)
        {
            if (k <= 0) return v.front();
            const size_t k0 = (size_t) k;
            if (k0 + 1 >= v.size()) return v.back();
            const double x = k - (double) k0;
            return v[k0] + (v[k0 + 1] - v[k0]) * x;
        }

        // ---- CheapTrick-style spectral envelope (power, K bins of an N-point FFT) at sample `centre`
        std::vector<double> envelopeAt (const std::vector<float>& x, long centre, double f0, double sr, const Fft& fft, double q1)
        {
            const size_t N = fft.N, K = fft.K;
            const long n = (long) x.size();
            // the window never grows past the FFT (a very low F0 - under ~35 Hz at 48 kHz - wrote outside the buffer)
            const int half = std::clamp ((int) std::lround (1.5 * sr / std::max (1.0, f0)), 2, (int) N / 2 - 1);
            std::vector<double> buf (N, 0.0);
            double w2 = 0.0;
            for (int i = -half; i <= half; ++i)
            {
                const double w = 0.5 + 0.5 * std::cos (pi * (double) i / (double) (half + 1));
                const long idx = centre + i;
                const double v = idx >= 0 && idx < n ? (double) x[(size_t) idx] : 0.0;
                buf[(size_t) ((i + (long) N) % (long) N)] = v * w;
                w2 += w * w;
            }
            std::vector<cd> X;
            fft.forward (buf, X);
            std::vector<double> P (K);
            for (size_t k = 0; k < K; ++k) P[k] = std::norm (X[k]) / w2;
            const double df = sr / (double) N;
            // below F0 the window's spectrum folds back over DC: add the mirror (as CheapTrick does)
            {
                auto Q = P;
                for (size_t k = 0; (double) k * df < f0 && k < K; ++k) Q[k] += interpBin (P, (f0 - (double) k * df) / df);
                P.swap (Q);
            }
            // smoothing over 2/3 of a harmonic spacing (a running mean; the spectrum mirrored at both ends)
            {
                const double w = std::max (1.0, (2.0 / 3.0) * f0 / df);
                const long M = (long) std::ceil (w) + 2;
                std::vector<double> c ((size_t) (K + 2 * M) + 1, 0.0);          // cumulative sum, c[j] = sum of ext[0 .. j-1]
                auto ext = [&] (long j) { long k = j - M; if (k < 0) k = -k; if (k >= (long) K) k = 2 * ((long) K - 1) - k; return P[(size_t) std::clamp (k, 0L, (long) K - 1)]; };
                for (long j = 0; j < (long) K + 2 * M; ++j) c[(size_t) j + 1] = c[(size_t) j] + ext (j);
                auto C = [&] (double pos) { pos = std::clamp (pos, 0.0, (double) (c.size() - 1)); const size_t i0 = (size_t) pos; const size_t i1 = std::min (c.size() - 1, i0 + 1); return c[i0] + (c[i1] - c[i0]) * (pos - (double) i0); };
                std::vector<double> S (K);
                for (size_t k = 0; k < K; ++k)
                {
                    const double centreJ = (double) k + (double) M + 0.5;
                    S[k] = std::max (1e-20, (C (centreJ + w * 0.5) - C (centreJ - w * 0.5)) / w);
                }
                P.swap (S);
            }
            // cepstral liftering: smoothing (sinc over one period) and the compensation lifter
            std::vector<cd> L (K);
            for (size_t k = 0; k < K; ++k) L[k] = cd (std::log (P[k]), 0.0);
            std::vector<double> cep;
            fft.inverse (L, cep);
            for (size_t i = 0; i < N; ++i)
            {
                const double q = (double) (i <= N / 2 ? i : N - i) / sr;
                const double a = pi * f0 * q;
                const double smooth = q == 0.0 ? 1.0 : std::sin (a) / a;
                const double comp = (1.0 - 2.0 * q1) + 2.0 * q1 * std::cos (2.0 * pi * f0 * q);
                cep[i] *= smooth * comp;
            }
            fft.forward (cep, X);
            std::vector<double> out (K);
            for (size_t k = 0; k < K; ++k) out[k] = std::exp (X[k].real());
            return out;
        }

        // ---- band aperiodicity (power share of noise per bin, 0.001 .. 1)
        std::vector<double> aperiodicityAt (const std::vector<float>& x, long centre, double f0, double sr, size_t K, size_t N)
        {
            std::vector<double> out (K, 1.0);
            if (f0 <= 0) return out;
            const long n = (long) x.size();
            const int L = std::max (16, (int) std::lround (6.0 * sr / f0));
            const size_t N2 = pow2AtLeast ((double) L * 2.0);
            std::vector<double> buf (N2, 0.0);
            for (int i = 0; i < L; ++i)
            {
                const double ph = 2.0 * pi * (double) i / (double) (L - 1);
                const double w = 0.42 - 0.5 * std::cos (ph) + 0.08 * std::cos (2.0 * ph);         // Blackman
                const long idx = centre - L / 2 + i;
                buf[(size_t) i] = (idx >= 0 && idx < n ? (double) x[(size_t) idx] : 0.0) * w;
            }
            Fft f2 (N2);
            std::vector<cd> X;
            f2.forward (buf, X);
            const double df2 = sr / (double) N2;
            auto Q = [&] (double hz) { const long k = std::lround (hz / df2); return k >= 0 && k < (long) X.size() ? std::norm (X[(size_t) k]) : 0.0; };
            auto maxAround = [&] (double hz, double span) { double m = 0; for (double h = hz - span; h <= hz + span; h += df2) m = std::max (m, Q (h)); return m; };
            auto minAround = [&] (double hz, double span) { double m = 1e300; for (double h = hz - span; h <= hz + span; h += df2) m = std::min (m, Q (h)); return m; };
            const double bandHz = 1000.0, nyq = sr * 0.5;
            std::vector<double> centres, apDb;
            for (double bc = bandHz * 0.5; bc < nyq - bandHz * 0.25; bc += bandHz)
            {
                double peak = 0, valley = 0;
                int count = 0;
                for (double h = std::max (1.0, std::floor ((bc - bandHz * 0.5) / f0)); h * f0 < bc + bandHz * 0.5; h += 1.0)
                {
                    if (h * f0 < bc - bandHz * 0.5) continue;
                    peak += maxAround (h * f0, 0.25 * f0);
                    valley += minAround ((h + 0.5) * f0, 0.12 * f0);
                    ++count;
                }
                if (count == 0 || peak <= 1e-30) continue;          // (a high voice: no harmonic in this band - its neighbours decide)
                const double r = std::clamp (valley / peak, 1e-6, 1.0);
                centres.push_back (bc);
                apDb.push_back (10.0 * std::log10 (r));
            }
            if (centres.empty()) return out;
            const double df = sr / (double) N;
            for (size_t k = 0; k < K; ++k)
            {
                const double hz = (double) k * df;
                double db;
                if (hz <= centres.front()) db = apDb.front();
                else if (hz >= centres.back()) db = apDb.back();
                else
                {
                    size_t b = 0; while (b + 1 < centres.size() && centres[b + 1] < hz) ++b;
                    const double t = (hz - centres[b]) / (centres[b + 1] - centres[b]);
                    db = apDb[b] + (apDb[b + 1] - apDb[b]) * t;
                }
                out[k] = std::clamp (std::pow (10.0, db / 10.0), 1e-5, 1.0);
            }
            return out;
        }

        // ---- a minimum-phase spectrum with the given magnitude (K bins), optionally delayed by `frac` samples
        void minimumPhase (const std::vector<double>& mag, double frac, const Fft& fft, std::vector<double>& h)
        {
            const size_t N = fft.N, K = fft.K;
            std::vector<cd> L (K);
            for (size_t k = 0; k < K; ++k) L[k] = cd (std::log (std::max (mag[k], 1e-12)), 0.0);
            std::vector<double> c;
            fft.inverse (L, c);
            for (size_t i = 1; i < N / 2; ++i) c[i] *= 2.0;
            for (size_t i = N / 2 + 1; i < N; ++i) c[i] = 0.0;
            std::vector<cd> X;
            fft.forward (c, X);
            for (size_t k = 0; k < K; ++k)
            {
                X[k] = std::exp (X[k]);
                if (frac != 0.0) X[k] *= std::polar (1.0, -2.0 * pi * (double) k * frac / (double) N);
            }
            fft.inverse (X, h);
        }
    }

    WorldShifter::Frame WorldShifter::analyseFrame (const Signal& input, long centre, double hz) const
    {
        const double sr = input.sampleRate;
        const size_t N = pow2AtLeast (3.0 * sr / params.floorHz + 2.0);
        Fft fft (N);
        Frame f;
        f.fftSize = N;
        if (! std::isfinite (hz) || hz < 1.0) hz = 0;
        f.envelope = envelopeAt (input.samples, centre, hz > 0 ? hz : params.unvoicedHz, sr, fft, params.q1);
        f.aperiodicity = hz > 0 ? aperiodicityAt (input.samples, centre, hz, sr, fft.K, N) : std::vector<double> (fft.K, 1.0);
        return f;
    }

    Signal WorldShifter::render (const Signal& input, const PitchEdit& edit)
    {
        if (edit.isIdentity() || input.samples.empty()) return input;
        if (! (edit.hopSeconds > 1.0e-5 && edit.hopSeconds < 1.0) || ! (input.sampleRate > 1000.0)) return input;   // nothing sane to follow
        // a clean copy of the edit: an F0 that is not a number (or not above 0) counts as unvoiced,
        // a shift that is not a number counts as no change, shifts stay within +-2 octaves
        PitchEdit e = edit;
        for (auto& h : e.sourceHz) if (! std::isfinite (h) || h < 1.0) h = 0.0;
        for (auto* v : { &e.shiftCents, &e.formantCents })
            for (auto& c : *v) c = std::isfinite (c) ? std::clamp (c, -2400.0, 2400.0) : 0.0;
        const double sr = input.sampleRate, hop = e.hopSeconds;
        const long n = (long) input.samples.size();
        const auto& x = input.samples;
        const size_t frames = std::max<size_t> (e.sourceHz.size(), (size_t) std::ceil ((double) n / sr / hop) + 1);

        auto at = [] (const std::vector<double>& v, size_t k) { return k < v.size() ? v[k] : 0.0; };
        auto voicedAt = [&] (size_t k) { return k < e.sourceHz.size() && e.sourceHz[k] > 0 && ! (k < e.protect.size() && e.protect[k]); };

        // which frames get rebuilt: voiced, not protected, moved (pitch or formant) - widened by the margin
        std::vector<char> movedF (frames, 0), rebuildF (frames, 0);
        for (size_t k = 0; k < frames; ++k)
            movedF[k] = voicedAt (k) && (std::abs (at (e.shiftCents, k)) > 0.5 || std::abs (at (e.formantCents, k)) > 0.5);
        const long marginF = (long) std::ceil (params.marginSeconds / hop);
        for (long k = 0; k < (long) frames; ++k)
            if (movedF[(size_t) k])
                for (long j = std::max (0L, k - marginF); j <= std::min ((long) frames - 1, k + marginF); ++j)
                    if (voicedAt ((size_t) j)) rebuildF[(size_t) j] = 1;

        // the F0 the pulses follow: the analysed one, short gaps (< 30 ms, a dropout of the tracker inside a note)
        // bridged, and lightly smoothed (5 hops, in cents) so the tracker's own frame-to-frame jitter is not rebuilt
        std::vector<double> f0s (frames, 0.0);
        for (size_t k = 0; k < frames; ++k) f0s[k] = voicedAt (k) || (k < e.sourceHz.size() && e.sourceHz[k] > 0) ? at (e.sourceHz, k) : 0.0;
        {
            const long maxGap = (long) std::ceil (0.03 / hop);
            long last = -1;
            for (long k = 0; k < (long) frames; ++k)
            {
                if (f0s[(size_t) k] <= 0) continue;
                if (last >= 0 && k - last > 1 && k - last <= maxGap)
                    for (long j = last + 1; j < k; ++j)
                    {
                        const double a = std::log2 (f0s[(size_t) last]), b = std::log2 (f0s[(size_t) k]);
                        f0s[(size_t) j] = std::pow (2.0, a + (b - a) * (double) (j - last) / (double) (k - last));
                    }
                last = k;
            }
            auto sm = f0s;
            for (long k = 2; k + 2 < (long) frames; ++k)
            {
                double acc = 0; bool all = true;
                for (long j = k - 2; j <= k + 2; ++j) { if (f0s[(size_t) j] <= 0) { all = false; break; } acc += std::log2 (f0s[(size_t) j]); }
                if (all) sm[(size_t) k] = std::pow (2.0, acc / 5.0);
            }
            f0s.swap (sm);
        }
        auto f0At = [&] (double t)
        {
            const double kf = std::max (0.0, t / hop);
            const size_t k0 = std::min (frames - 1, (size_t) kf), k1 = std::min (frames - 1, k0 + 1);
            const double xk = kf - (double) k0, h0 = f0s[k0], h1 = f0s[k1];
            if (h0 > 0 && h1 > 0) return h0 + (h1 - h0) * std::clamp (xk, 0.0, 1.0);
            if (h0 > 0 && xk < 0.5) return h0;
            if (h1 > 0 && xk >= 0.5) return h1;
            return 0.0;
        };

        Signal out = input;
        std::vector<double> mix ((size_t) n, 0.0);
        bool any = false;
        for (long i = 0; i < n; ++i)
        {
            const size_t k = std::min (frames - 1, (size_t) std::lround ((double) i / sr / hop));
            mix[(size_t) i] = rebuildF[k] ? 1.0 : 0.0;
            any = any || rebuildF[k];
        }

        if (any)
        {
            // the crossfades: a raised-cosine-ish ramp (a running mean of the 0 / 1 mask, twice)
            {
                const long w = std::max (2L, (long) std::lround (params.fadeSeconds * sr * 0.5));
                for (int pass = 0; pass < 2; ++pass)
                {
                    std::vector<double> c ((size_t) n + 1, 0.0);
                    for (long i = 0; i < n; ++i) c[(size_t) i + 1] = c[(size_t) i] + mix[(size_t) i];
                    for (long i = 0; i < n; ++i)
                    {
                        const long a = std::max (0L, i - w / 2), b = std::min (n, i + w / 2 + 1);
                        mix[(size_t) i] = (c[(size_t) b] - c[(size_t) a]) / (double) (b - a);
                    }
                }
                // the ramps kept inside the rebuilt part (0 at its edge): what is not rebuilt (unvoiced, protected,
                // untouched) stays the input exactly
                for (long i = 0; i < n; ++i) mix[(size_t) i] = std::clamp ((mix[(size_t) i] - 0.5) * 2.0, 0.0, 1.0);
            }

            const size_t N = pow2AtLeast (3.0 * sr / params.floorHz + 2.0);
            Fft fft (N);
            const size_t K = fft.K;
            std::map<size_t, std::pair<std::vector<double>, std::vector<double>>> cache;     // frame -> envelope, aperiodicity
            auto frameData = [&] (size_t k) -> const std::pair<std::vector<double>, std::vector<double>>&
            {
                auto it = cache.find (k);
                if (it != cache.end()) return it->second;
                const double src = at (e.sourceHz, k);
                const double f0 = src > 0 ? src : params.unvoicedHz;
                const long c = (long) std::lround ((double) k * hop * sr);
                auto env = envelopeAt (x, c, f0, sr, fft, params.q1);
                auto ap = src > 0 ? aperiodicityAt (x, c, src, sr, K, N) : std::vector<double> (K, 1.0);
                return cache.emplace (k, std::make_pair (std::move (env), std::move (ap))).first->second;
            };

            std::vector<double> y ((size_t) n + N, 0.0);
            std::mt19937 rng (params.seed);
            std::normal_distribution<double> gauss (0.0, 1.0);
            std::vector<double> S (K), A (K), magH (K), magG (K), h, g, noiseBuf (N);
            std::vector<cd> NX, GX;

            // spans to rebuild: where the mix is above 0, a little wider
            long i = 0;
            while (i < n)
            {
                if (mix[(size_t) i] <= 0.0) { ++i; continue; }
                long a = i; while (i < n && mix[(size_t) i] > 0.0) ++i;
                long b = i;
                a = std::max (0L, a - (long) (0.01 * sr)); b = std::min (n, b + (long) (0.01 * sr));
                double t = (double) a / sr;
                while (t * sr < (double) b)
                {
                    const double src = f0At (t);
                    const double cents = hopValue (e.shiftCents, hop, t);
                    const double fr = std::pow (2.0, std::clamp (hopValue (e.formantCents, hop, t), -1200.0, 1200.0) / 1200.0);
                    const bool voiced = src > 0;
                    const double f0 = voiced ? src * std::pow (2.0, cents / 1200.0) : 0.0;
                    const double T = voiced ? sr / f0 : 0.005 * sr;
                    // the envelope and aperiodicity at t (linear between frames), the formants moved by fr
                    {
                        const double kf = t / hop;
                        const size_t k0 = std::min (frames - 1, (size_t) kf), k1 = std::min (frames - 1, k0 + 1);
                        const double xk = std::clamp (kf - (double) k0, 0.0, 1.0);
                        const auto& d0 = frameData (k0);
                        const auto& d1 = frameData (k1);
                        for (size_t k = 0; k < K; ++k)
                        {
                            const double kk = (double) k / fr;
                            const double s0 = interpBin (d0.first, kk), s1 = interpBin (d1.first, kk);
                            const double a0 = interpBin (d0.second, kk), a1 = interpBin (d1.second, kk);
                            S[k] = s0 + (s1 - s0) * xk;
                            A[k] = voiced ? std::clamp ((a0 + (a1 - a0) * xk) * params.noise, 0.0, 1.0) : 1.0;
                        }
                    }
                    // a floor 60 dB under the envelope's peak: where the input has (almost) nothing (above a low-pass,
                    // digital silence) the envelope is numerical dust that changes from frame to frame, and through the
                    // minimum phase that dust moved the phase of the whole pulse - every period came out different
                    {
                        double peak = 0; for (size_t k = 0; k < K; ++k) peak = std::max (peak, S[k]);
                        const double fl = peak * 1e-6;
                        for (size_t k = 0; k < K; ++k) S[k] = std::max (S[k], fl);
                    }
                    const double p = t * sr;
                    const long p0 = (long) std::floor (p);
                    const double frac = p - (double) p0;
                    // the periodic part: one minimum-phase pulse (its energy = one period's worth of the envelope)
                    if (voiced)
                    {
                        for (size_t k = 0; k < K; ++k) magH[k] = std::sqrt (T * S[k] * (1.0 - A[k]));
                        minimumPhase (magH, frac, fft, h);
                        // (the fractional delay spreads a little before the pulse: that part wrapped round to the end of
                        // the buffer and belongs just before p0, not N samples later - it made every period different)
                        for (size_t j = 0; j < N; ++j)
                        {
                            const long pos = p0 + (j < N - N / 8 ? (long) j : (long) j - (long) N);
                            if (pos >= 0 && pos < (long) y.size()) y[(size_t) pos] += h[j];
                        }
                    }
                    // the noise part: white noise for this period, shaped by the envelope x aperiodicity
                    {
                        const long len = std::max (1L, std::min ((long) N / 2, (long) std::lround (T)));
                        for (size_t k = 0; k < K; ++k) magG[k] = std::sqrt (S[k] * A[k]);
                        minimumPhase (magG, 0.0, fft, g);
                        // the response kept to N/2 (tapered), so the convolution never wraps
                        for (size_t j = N / 2; j < N; ++j) g[j] = 0.0;
                        for (size_t j = N / 4; j < N / 2; ++j) g[j] *= 0.5 + 0.5 * std::cos (pi * (double) (j - N / 4) / (double) (N / 4));
                        std::fill (noiseBuf.begin(), noiseBuf.end(), 0.0);
                        for (long j = 0; j < len; ++j) noiseBuf[(size_t) j] = gauss (rng);
                        fft.forward (noiseBuf, NX);
                        fft.forward (g, GX);
                        for (size_t k = 0; k < K; ++k) NX[k] *= GX[k];
                        fft.inverse (NX, noiseBuf);
                        for (size_t j = 0; j < N; ++j)
                            if (p0 + (long) j >= 0 && p0 + (long) j < (long) y.size()) y[(size_t) (p0 + (long) j)] += noiseBuf[j];
                    }
                    t += T / sr;
                }
            }

            // the level: the rebuilt part brought to the input's level, over 60 ms (several periods even for a low
            // voice: over a window of one or two periods the energy of the input and of the rebuilt pulses rise and
            // fall at different moments, and the gain then wobbled at the pitch - measured: HNR 34 -> 16 dB)
            {
                const long win = std::max (8L, (long) std::lround (0.06 * sr));
                std::vector<double> ci ((size_t) n + 1, 0.0), co ((size_t) n + 1, 0.0);
                for (long j = 0; j < n; ++j)
                {
                    ci[(size_t) j + 1] = ci[(size_t) j] + (double) x[(size_t) j] * x[(size_t) j];
                    co[(size_t) j + 1] = co[(size_t) j] + y[(size_t) j] * y[(size_t) j];
                }
                std::vector<double> gain ((size_t) n, 1.0);
                for (long j = 0; j < n; ++j)
                {
                    if (mix[(size_t) j] <= 0.0) continue;
                    const long a = std::max (0L, j - win / 2), b = std::min (n, j + win / 2);
                    const double ei = ci[(size_t) b] - ci[(size_t) a], eo = co[(size_t) b] - co[(size_t) a];
                    gain[(size_t) j] = eo > 1e-14 && ei > 1e-14 ? std::clamp (std::sqrt (ei / eo), 0.05, 20.0) : 1.0;
                }
                const double coef = std::exp (-1.0 / (0.02 * sr));
                for (int pass = 0; pass < 2; ++pass)
                {
                    double gs = -1.0;
                    for (long jj = 0; jj < n; ++jj)
                    {
                        const long j = pass == 0 ? jj : n - 1 - jj;
                        if (mix[(size_t) j] <= 0.0) { gs = -1.0; continue; }
                        gs = gs < 0 ? gain[(size_t) j] : gain[(size_t) j] + (gs - gain[(size_t) j]) * coef;
                        gain[(size_t) j] = gs;
                    }
                }
                for (long j = 0; j < n; ++j)
                {
                    const double m = mix[(size_t) j];
                    if (m <= 0.0) continue;
                    out.samples[(size_t) j] = (float) ((double) x[(size_t) j] * (1.0 - m) + y[(size_t) j] * gain[(size_t) j] * m);
                }
            }
        }

        // the asked gain (everywhere)
        bool anyGain = false;
        for (double v : e.gainDb) if (std::abs (v) > 1e-9) { anyGain = true; break; }
        if (anyGain)
            for (long j = 0; j < n; ++j)
            {
                const double gdb = hopValue (e.gainDb, hop, (double) j / sr);
                if (std::abs (gdb) > 1e-9) out.samples[(size_t) j] = (float) (out.samples[(size_t) j] * std::pow (10.0, gdb / 20.0));
            }
        return out;
    }
}
