// Path C: harmonic + residual (see PitchShifter.h). Our own code from the published methods:
//   R. McAulay, T. Quatieri, "Speech analysis/synthesis based on a sinusoidal representation", IEEE TASSP 34, 1986
//   X. Serra, "A system for sound analysis/transformation/synthesis based on a deterministic plus stochastic
//   decomposition", PhD thesis, Stanford 1989;  Y. Stylianou, "Harmonic plus noise models for speech", 1996
#include "maxdsp/vocal/PitchShifter.h"
#include "pocketfft_hdronly.h"
#include <limits>
#include <algorithm>
#include <cmath>
#include <complex>

namespace maxdsp::vocal
{
    namespace
    {
        constexpr double pi = 3.141592653589793, twoPi = 2.0 * pi;

        struct Frame
        {
            double f0 = 0.0;                        // refined (0 = unvoiced)
            std::vector<double> amp, phase;         // harmonic h at index h-1 (phase at the frame centre)
        };

        // the harmonics of one frame at f0: amplitude and phase (Hann window, `periods` long, centred on `centre`)
        void measure (const std::vector<float>& x, double sr, long centre, double f0, double periods, double maxHz,
                      std::vector<double>& amp, std::vector<double>& phase)
        {
            const int half = std::max (8, (int) std::lround (0.5 * periods * sr / f0));
            const int N = 2 * half + 1;
            const int H = std::max (1, (int) std::floor (std::min (maxHz, 0.47 * sr) / f0));
            amp.assign ((size_t) H, 0.0); phase.assign ((size_t) H, 0.0);
            std::vector<double> w ((size_t) N), seg ((size_t) N);
            double sw = 0;
            for (int n = 0; n < N; ++n)
            {
                w[(size_t) n] = 0.5 + 0.5 * std::cos (pi * (n - half) / (half + 1));
                const long i = centre + n - half;
                seg[(size_t) n] = (i >= 0 && i < (long) x.size()) ? x[(size_t) i] * w[(size_t) n] : 0.0;
                sw += w[(size_t) n];
            }
            for (int h = 1; h <= H; ++h)
            {
                const double om = twoPi * h * f0 / sr;
                // sum seg[n] e^{-j om (n - half)} by a rotating phasor
                std::complex<double> acc (0, 0), rot (std::cos (-om), std::sin (-om)), z (std::cos (om * half), std::sin (om * half));
                for (int n = 0; n < N; ++n) { acc += seg[(size_t) n] * z; z *= rot; }
                amp[(size_t) h - 1] = 2.0 * std::abs (acc) / sw;
                phase[(size_t) h - 1] = std::arg (acc);
            }
        }

        // the F0 that the first ten harmonics like best, within +-range of the given one
        double refine (const std::vector<float>& x, double sr, long centre, double f0, double periods, double range)
        {
            auto energy = [&] (double f)
            {
                std::vector<double> a, p;
                measure (x, sr, centre, f, periods, std::min (10.5 * f, 0.47 * sr), a, p);
                double e = 0; for (double v : a) e += v * v; return e;
            };
            double best = f0, be = energy (f0);
            const int steps = 6;
            for (int i = -steps; i <= steps; ++i)
            {
                if (i == 0) continue;
                const double f = f0 * (1.0 + range * i / steps);
                if (const double e = energy (f); e > be) { be = e; best = f; }
            }
            // a parabola through the best step and its neighbours
            const double d = f0 * range / steps;
            const double em = energy (best - d), ep = energy (best + d), den = em - 2 * be + ep;
            // (never further than one step: on silence the curve is flat and the parabola's top is anywhere)
            if (den < 0) best += std::clamp (0.5 * d * (em - ep) / den, -d, d);
            return best;
        }

        double envelopeAt (const Frame& fr, double hz)
        {
            // the measured harmonics' levels between them (flat beyond the ends)
            const int H = (int) fr.amp.size();
            if (H == 0 || fr.f0 <= 0) return 0.0;
            const double pos = hz / fr.f0;
            if (pos <= 1.0) return fr.amp[0];
            if (pos >= H) return fr.amp[(size_t) H - 1];
            const int i = (int) std::floor (pos);
            const double t = pos - i;
            // linear in power: the harmonics' levels are jagged (formant peaks, noise), and an average in log-amplitude
            // loses energy (measured: -1 dB above 1 kHz at +30 c); in power the level is kept
            const double a = fr.amp[(size_t) i - 1], b = fr.amp[(size_t) i];
            return std::sqrt (a * a + (b * b - a * a) * t);
        }

        // the phase a minimum-phase filter with the frame's envelope has, on a grid of `bins` + 1 points up to sr / 2
        // (the folded cepstrum; quefrencies from 0.6 of a period up are left out, so the ripple between the harmonics
        // does not count). The vocal tract is close to minimum phase; a harmonic moved along the envelope takes the
        // phase of the place it comes to (Quatieri & McAulay, "Shape invariant time-scale and pitch modification of
        // speech", IEEE TSP 40, 1992).
        constexpr size_t tractBins = 1024;
        void tractPhase (const Frame& fr, double sr, std::vector<double>& phi)
        {
            const size_t B = tractBins, N = 2 * B;
            static thread_local std::vector<double> la, c;
            static thread_local std::vector<std::complex<double>> X;
            la.resize (N); c.resize (N); X.resize (B + 1); phi.assign (B + 1, 0.0);
            double top = 0; for (double a : fr.amp) top = std::max (top, a);
            if (top <= 0) return;
            const pocketfft::shape_t shape { N };
            const pocketfft::stride_t sd { sizeof (double) }, sc { sizeof (std::complex<double>) };
            for (size_t b = 0; b <= B; ++b) X[b] = std::log (std::max (envelopeAt (fr, (double) b * 0.5 * sr / (double) B), 1e-5 * top));
            pocketfft::c2r (shape, sc, sd, 0, pocketfft::BACKWARD, X.data(), c.data(), 1.0 / (double) N);
            const size_t cut = std::min (B, (size_t) std::max (8.0, 0.6 * sr / fr.f0));
            for (size_t n = 1; n < N; ++n) c[n] = n < cut ? 2.0 * c[n] : 0.0;
            pocketfft::r2c (shape, sd, sc, 0, pocketfft::FORWARD, c.data(), X.data(), 1.0);
            for (size_t b = 0; b <= B; ++b) phi[b] = X[b].imag();
        }
        double phaseAt (const std::vector<double>& phi, double sr, double hz)
        {
            const double pos = std::clamp (hz / (0.5 * sr) * (double) tractBins, 0.0, (double) tractBins - 1e-9);
            const size_t i = (size_t) pos;
            return phi[i] + (phi[i + 1] - phi[i]) * (pos - (double) i);
        }

        double hopValue (const std::vector<double>& v, size_t k) { return v.empty() ? 0.0 : v[std::min (k, v.size() - 1)]; }

        struct Model
        {
            std::vector<Frame> frames;
            std::vector<long> centre;
            std::vector<double> weight;             // how much of the change is applied at each frame: 1 inside the voice,
                                                    // falling over the frames added past its edges, 0 elsewhere
        };

        // how much of the sound around `centre` its harmonics at f0 explain (0..1; up to 5 kHz)
        double harmonicShare (const std::vector<float>& x, double sr, long centre, double f0, double periods)
        {
            std::vector<double> a, p;
            measure (x, sr, centre, f0, periods, 5000.0, a, p);
            const int half = std::max (8, (int) std::lround (0.5 * periods * sr / f0));
            double sw2 = 0, sx2 = 0;
            for (int n = -half; n <= half; ++n)
            {
                const double w = 0.5 + 0.5 * std::cos (pi * n / (half + 1));
                const long i = centre + n;
                const double v = (i >= 0 && i < (long) x.size()) ? x[(size_t) i] * w : 0.0;
                sw2 += w * w; sx2 += v * v;
            }
            double eh = 0; for (double v : a) eh += 0.5 * v * v;
            const double px = sx2 / std::max (sw2, 1e-12);
            return px > 1e-12 ? std::min (1.0, eh / px) : 0.0;
        }

        // the tracked pitch made safe for the engine (v14 research: on the user's two songs 1 of 20 new impulses sat on
        // a tracker slip; measured WORSE with this on - 10 and 15 new impulses against 4 and 6 - so it is off): inside a voiced stretch a step of more than 150 c between
        // neighbouring hops splits it; a piece shorter than 40 ms is not moved at all (unvoiced for the engine), and at
        // a step between two long pieces one hop is left out, so no partial is drawn across the step
        PitchEdit sanitised (const PitchEdit& in)
        {
            PitchEdit e = in;
            const size_t K = e.sourceHz.size();
            const size_t minRun = (size_t) std::max (1L, std::lround (0.04 / e.hopSeconds));
            auto step = [&] (size_t k) { return std::abs (1200.0 * std::log2 (in.sourceHz[k] / in.sourceHz[k - 1])) > 150.0; };
            size_t k = 0;
            while (k < K)
            {
                if (in.sourceHz[k] <= 0.0) { ++k; continue; }
                size_t end = k + 1;                                   // the stretch [k, end)
                while (end < K && in.sourceHz[end] > 0.0) ++end;
                bool anyStep = false;
                for (size_t i = k + 1; i < end; ++i) anyStep = anyStep || step (i);
                if (anyStep)
                {
                    size_t a = k;
                    for (size_t i = k + 1; i <= end; ++i)
                        if (i == end || step (i))
                        {
                            if (i - a < minRun) for (size_t j = a; j < i; ++j) e.sourceHz[j] = 0.0;
                            else if (i < end) e.sourceHz[i - 1] = 0.0;
                            a = i;
                        }
                }
                k = end;
            }
            return e;
        }

        Model analyse (const Signal& guide, const PitchEdit& e, const HarmonicShifter::Params& p)
        {
            Model m;
            const double sr = guide.sampleRate;
            const size_t K = e.sourceHz.size();
            m.frames.resize (K); m.centre.resize (K); m.weight.assign (K, 0.0);
            for (size_t k = 0; k < K; ++k)
            {
                m.centre[k] = std::lround (k * e.hopSeconds * sr);
                const double f0 = e.sourceHz[k];
                if (f0 <= 40.0) continue;
                m.frames[k].f0 = refine (guide.samples, sr, m.centre[k], f0, p.periods, p.refine);
                m.weight[k] = 1.0;
            }
            // past each edge of the voice (v14). The tracker's voicing ends a little before or after the voice's own
            // harmonics do; ending the change there in one hop left a step (12 of 20 new impulses on the user's two songs
            // sat on such an edge; with this and the edge fade 4 are left). Up to `edgeHops` more frames follow the edge's F0 while the harmonics still explain
            // half of the sound, and the change fades out over them.
            const int E = std::max (0, p.edgeHops);
            std::vector<double> core (K);
            for (size_t k = 0; k < K; ++k) core[k] = m.frames[k].f0;
            for (int dir : { +1, -1 })
                for (long k = 0; k < (long) K; ++k)
                {
                    if (core[(size_t) k] <= 0.0) continue;
                    const long nb = k + dir;
                    if (nb < 0 || nb >= (long) K || core[(size_t) nb] > 0.0) continue;     // k is an edge frame on this side
                    double f0 = core[(size_t) k];
                    for (int d = 1; d <= E; ++d)
                    {
                        const long j = k + dir * d;
                        if (j < 0 || j >= (long) K || core[(size_t) j] > 0.0) break;
                        const double f = refine (guide.samples, sr, m.centre[(size_t) j], f0, p.periods, 2.0 * p.refine);
                        if (harmonicShare (guide.samples, sr, m.centre[(size_t) j], f, p.periods) < 0.5) break;
                        const double w = 1.0 - (double) d / (double) (E + 1);
                        if (w > m.weight[(size_t) j]) { m.frames[(size_t) j].f0 = f; m.weight[(size_t) j] = w; }
                        f0 = f;
                    }
                }
            return m;
        }

        // one channel: x + (moved harmonics - measured harmonics)
        constexpr long noLag = std::numeric_limits<long>::min();
        Signal renderOne (const Signal& x, const Model& m, const PitchEdit& e, const HarmonicShifter::Params& p, Signal* movedOnly = nullptr,
                          std::vector<long>* lagOut = nullptr)
        {
            Signal out = x;
            if (movedOnly != nullptr) { movedOnly->sampleRate = x.sampleRate; movedOnly->samples.assign (x.samples.size(), 0.0f); }
            const double sr = x.sampleRate;
            const size_t K = m.frames.size();
            std::vector<Frame> fr (K), moved (K);
            for (size_t k = 0; k < K; ++k)
                if (m.frames[k].f0 > 0) { fr[k].f0 = m.frames[k].f0; measure (x.samples, sr, m.centre[k], fr[k].f0, p.periods, p.maxHz, fr[k].amp, fr[k].phase); }
            // the moved frames: the new F0, the envelope's amplitudes there, phases = measured + h * D (D: the phase the
            // moved fundamental has gained over the measured one, carried along the voiced stretch, let go when unmoved)
            // As sung (2026-12-10): an unmoved frame after a moved one used to let D go by 15 % a frame. That is a pitch
            // slide of its own (D = pi at 200 Hz: +125 c over the first 5 ms, falling), and the output did not become
            // the input again for 0.3 s - on the user's excerpt, with a tenth of the voice left unmoved on purpose,
            // 2.7 % of the voiced hops came out as the input's own samples. Now D holds through an unmoved run as a
            // delay of whole samples (D = 2 pi f0 lag / sr: the input itself, `lag` samples on), and asSungCopy() below
            // puts the input's own samples there. Nothing slides, nothing is built again.
            double D = 0.0;
            long lag = 0; bool holding = false;
            if (lagOut != nullptr) lagOut->assign (K, noLag);
            std::vector<char> same (K, 1);
            std::vector<double> phi;
            for (size_t k = 0; k < K; ++k)
            {
                if (fr[k].f0 <= 0) { D = 0.0; holding = false; continue; }
                const double sh = hopValue (e.shiftCents, k), fm = hopValue (e.formantCents, k);
                const double f0n = fr[k].f0 * std::exp2 (sh / 1200.0);
                if (k > 0 && fr[k - 1].f0 > 0)
                {
                    const double L = (double) (m.centre[k] - m.centre[k - 1]);
                    const double dw0 = twoPi * (moved[k - 1].f0 - fr[k - 1].f0) / sr, dw1 = twoPi * (f0n - fr[k].f0) / sr;
                    D += 0.5 * (dw0 + dw1) * L;
                }
                {
                    const bool rebuiltHere = e.timbre != nullptr && k < e.timbre->mix.size() && e.timbre->mix[k] > 0.0f;
                    const bool unmoved = std::abs (sh) < 1e-9 && std::abs (fm) < 1e-9 && ! rebuiltHere;
                    if (! p.asSung) { if (std::abs (sh) < 1e-9) { D *= 0.85; if (std::abs (D) < 1e-4) D = 0.0; } }     // (as before)
                    else if (unmoved && D != 0.0)
                    {
                        if (! holding) { lag = std::lround (std::remainder (D, twoPi) * sr / (twoPi * fr[k].f0)); holding = true; }
                        D = twoPi * fr[k].f0 * (double) lag / sr;
                        if (lagOut != nullptr) (*lagOut)[k] = lag;
                    }
                    if (! unmoved) holding = false;
                }
                D = std::remainder (D, twoPi);
                moved[k].f0 = f0n;
                const int H = std::max (1, (int) std::floor (std::min (p.maxHz, 0.47 * sr) / f0n));
                moved[k].amp.assign ((size_t) H, 0.0); moved[k].phase.assign ((size_t) H, 0.0);
                const bool rebuilt = e.timbre != nullptr && k < e.timbre->mix.size() && e.timbre->mix[k] > 0.0f;
                const bool identity = std::abs (sh) < 1e-9 && std::abs (fm) < 1e-9 && D == 0.0 && ! rebuilt;
                const bool tract = p.tractPhase && ! identity && (std::abs (sh) > 1e-9 || std::abs (fm) > 1e-9);
                if (tract) tractPhase (fr[k], sr, phi);
                const double tract1 = tract ? phaseAt (phi, sr, f0n * std::exp2 (-fm / 1200.0)) - phaseAt (phi, sr, fr[k].f0) : 0.0;
                for (int h = 1; h <= H; ++h)
                {
                    const double hz = h * f0n;
                    moved[k].amp[(size_t) h - 1] = identity && h <= (int) fr[k].amp.size() ? fr[k].amp[(size_t) h - 1]
                                                 : envelopeAt (fr[k], hz * std::exp2 (-fm / 1200.0));
                    if (rebuilt) moved[k].amp[(size_t) h - 1] *= std::pow (10.0, e.timbre->correctionDb (k, hz) / 20.0);
                    // the pulse shape: each harmonic's phase relative to h x the fundamental's, as measured
                    const int hm = std::min (h, (int) fr[k].phase.size());
                    double rel = h <= (int) fr[k].phase.size() ? fr[k].phase[(size_t) h - 1] - h * fr[k].phase[0]
                                                               : fr[k].phase[(size_t) hm - 1] - hm * fr[k].phase[0];
                    // Max Voice: toward the other voice's pulse shape, as far as its neighbours agree (and by the mix)
                    if (rebuilt && k < e.timbre->pulse.size() && 2 * (size_t) h <= e.timbre->pulse[k].size())
                    {
                        const double mx = e.timbre->mix[k];
                        const double re = e.timbre->pulse[k][2 * (size_t) h - 2], im = e.timbre->pulse[k][2 * (size_t) h - 1];
                        const double R = std::min (1.0, std::hypot (re, im));
                        const double vr = (1.0 - mx * R) * std::cos (rel) + mx * re, vi = (1.0 - mx * R) * std::sin (rel) + mx * im;
                        if (vr * vr + vi * vi > 1e-12) rel = std::atan2 (vi, vr);
                    }
                    // the tract's phase at the place the harmonic comes to, less at the place it was measured (and the
                    // same for the fundamental, which the pulse's position is counted from)
                    if (tract) rel += phaseAt (phi, sr, hz * std::exp2 (-fm / 1200.0)) - phaseAt (phi, sr, hm * fr[k].f0) - h * tract1;
                    moved[k].phase[(size_t) h - 1] = h * (fr[k].phase[0] + D) + rel;
                }
                same[k] = identity ? 1 : 0;
            }
            // synthesis between frame centres: cubic phase (McAulay-Quatieri), linear amplitude; births and deaths fade
            auto synth = [&] (const std::vector<Frame>& F, size_t k, std::vector<double>& buf)
            {
                const long c0 = m.centre[k], c1 = m.centre[k + 1];
                const int L = (int) (c1 - c0);
                buf.assign ((size_t) L, 0.0);
                const Frame& a = F[k]; const Frame& b = F[k + 1];
                const int Ha = a.f0 > 0 ? (int) a.amp.size() : 0, Hb = b.f0 > 0 ? (int) b.amp.size() : 0;
                for (int h = 1; h <= std::max (Ha, Hb); ++h)
                {
                    const bool inA = h <= Ha, inB = h <= Hb;
                    const double A0 = inA ? a.amp[(size_t) h - 1] : 0.0, A1 = inB ? b.amp[(size_t) h - 1] : 0.0;
                    if (A0 < 1e-7 && A1 < 1e-7) continue;
                    if (inA && inB)
                    {
                        const double p0 = a.phase[(size_t) h - 1], p1 = b.phase[(size_t) h - 1];
                        const double w0 = twoPi * h * a.f0 / sr, w1 = twoPi * h * b.f0 / sr;
                        const double M = std::round (((p0 + w0 * L - p1) + (w1 - w0) * L / 2.0) / twoPi);
                        const double d = p1 - p0 - w0 * L + twoPi * M;
                        const double al = 3.0 / (L * (double) L) * d - (w1 - w0) / L;
                        const double be = -2.0 / ((double) L * L * L) * d + (w1 - w0) / ((double) L * L);
                        for (int t = 0; t < L; ++t)
                        {
                            const double ph = p0 + w0 * t + al * t * t + be * (double) t * t * t;
                            buf[(size_t) t] += (A0 + (A1 - A0) * t / L) * std::cos (ph);
                        }
                    }
                    else if (inA)
                    {
                        const double p0 = a.phase[(size_t) h - 1], w0 = twoPi * h * a.f0 / sr;
                        for (int t = 0; t < L; ++t) buf[(size_t) t] += A0 * (1.0 - (double) t / L) * std::cos (p0 + w0 * t);
                    }
                    else
                    {
                        const double p1 = b.phase[(size_t) h - 1], w1 = twoPi * h * b.f0 / sr;
                        for (int t = 0; t < L; ++t) buf[(size_t) t] += A1 * ((double) t / L) * std::cos (p1 - w1 * (L - t));
                    }
                }
            };
            std::vector<double> h0, h1;
            for (size_t k = 0; k + 1 < K; ++k)
            {
                if (fr[k].f0 <= 0 && fr[k + 1].f0 <= 0) continue;
                if (same[k] && same[k + 1]) continue;                 // unmoved: the input as it is
                const double w0 = m.weight[k], w1 = m.weight[k + 1];
                if (w0 <= 0.0 && w1 <= 0.0) continue;
                synth (fr, k, h0);
                synth (moved, k, h1);
                const long c0 = m.centre[k];
                for (size_t t = 0; t < h0.size(); ++t)
                {
                    const long i = c0 + (long) t;
                    if (i < 0 || i >= (long) out.samples.size()) continue;
                    const double w = p.edgeHops <= 0 ? 1.0 : w0 + (w1 - w0) * (double) t / (double) h0.size();   // (0: as v13)
                    // (the residual is the input less ALL of the measured harmonics, also where the change fades: a
                    // residual with part of the voice left in it is not something the PSOLA can move cleanly - measured
                    // in the unit test; the harmonics put back are the moved ones fading into the measured ones)
                    if (movedOnly != nullptr) { out.samples[(size_t) i] -= (float) h0[t]; movedOnly->samples[(size_t) i] += (float) (w * h1[t] + (1.0 - w) * h0[t]); }
                    else out.samples[(size_t) i] += (float) (w * (h1[t] - h0[t]));
                }
            }
            return out;
        }
    }

    namespace
    {
        // x - measured harmonics (the residual) moved by PSOLA, plus the moved harmonics. Where nothing moves the
        // residual is left alone, so those parts stay the input bit for bit.
        // Max Voice: the residual coloured by the timbre track (STFT, 1024-point Hann at 48 kHz scaled to the rate, 75 %
        // overlap; per bin the correction at that hop, x residualDb, held to -24..+18 dB). Unvoiced hops (mix 0) pass.
        void colourResidual (Signal& r, const TimbreTrack& t, double hopSeconds)
        {
            const double sr = r.sampleRate;
            size_t N = 1024; while ((double) N < 1024.0 * sr / 48000.0 * 0.75) N *= 2;
            const size_t S = N / 4, B = N / 2 + 1, L = r.samples.size();
            if (L == 0) return;
            std::vector<double> win (N), buf (N), out (L + N, 0.0), norm (L + N, 0.0);
            std::vector<char> col (L, 0);
            for (size_t i = 0; i < N; ++i) win[i] = 0.5 - 0.5 * std::cos (twoPi * (double) i / (double) N);
            std::vector<std::complex<double>> X (B);
            std::vector<double> g (B);
            const pocketfft::shape_t shape { N };
            const pocketfft::stride_t sd { sizeof (double) }, sc { sizeof (std::complex<double>) };
            for (long s0 = -(long) N; s0 < (long) L; s0 += (long) S)
            {
                const double centre = ((double) s0 + 0.5 * (double) N) / sr;
                const size_t k = (size_t) std::max (0L, std::lround (centre / hopSeconds));
                bool any = false;
                for (size_t b = 0; b < B; ++b)
                {
                    const double hz = (double) b * sr / (double) N;
                    const float mx = k < t.mix.size() ? t.mix[k] : 0.0f;
                    const double db = mx > 0.0f ? (double) t.correctionDb (k, hz) + mx * (t.residualDb + (k < t.residualHopDb.size() ? t.residualHopDb[k] : 0.0f)) : 0.0;
                    g[b] = std::pow (10.0, std::clamp (db, -24.0, 18.0) / 20.0);
                    any = any || std::abs (db) > 1e-6;
                }
                for (size_t i = 0; i < N; ++i)
                {
                    const long j = s0 + (long) i;
                    buf[i] = j >= 0 && j < (long) L ? r.samples[(size_t) j] * win[i] : 0.0;
                }
                if (any)
                {
                    pocketfft::r2c (shape, sd, sc, 0, pocketfft::FORWARD, buf.data(), X.data(), 1.0);
                    for (size_t b = 0; b < B; ++b) X[b] *= g[b];
                    pocketfft::c2r (shape, sc, sd, 0, pocketfft::BACKWARD, X.data(), buf.data(), 1.0 / (double) N);
                }
                for (size_t i = 0; i < N; ++i)
                {
                    const long j = s0 + (long) i;
                    if (j >= 0 && j < (long) L) { out[(size_t) j] += buf[i] * win[i]; norm[(size_t) j] += win[i] * win[i]; if (any) col[(size_t) j] = 1; }
                }
            }
            for (size_t i = 0; i < L; ++i) if (col[i] && norm[i] > 1e-9) r.samples[i] = (float) (out[i] / norm[i]);   // the rest bit for bit
        }

        // As sung: over every run of frames that hold one delay (renderOne), the input's own samples at that delay, met
        // by the built signal through a fade of 5 ms at each end (a quarter of the run at most). Runs under 30 ms stay
        // built; so does a run where the built signal and the delayed input do not agree (correlation under 0.5 over the
        // first fade - not seen on the user's songs, a guard).
        void asSungCopy (Signal& out, const Signal& x, const Model& m, const std::vector<long>& lagOf)
        {
            const size_t K = std::min (lagOf.size(), m.centre.size());
            const long N = (long) std::min (out.samples.size(), x.samples.size());
            for (size_t k = 0; k < K;)
            {
                if (lagOf[k] == noLag) { ++k; continue; }
                size_t q = k;
                while (q + 1 < K && lagOf[q + 1] == lagOf[k]) ++q;
                const long lag = lagOf[k], i0 = m.centre[k], i1 = m.centre[q];
                const long F = std::min (std::lround (0.005 * x.sampleRate), (i1 - i0) / 4);
                k = q + 1;
                if (i1 - i0 < std::lround (0.03 * x.sampleRate) || F < 8 || i0 + std::min (0L, lag) < 0 || i1 + std::max (0L, lag) >= N) continue;
                double sxy = 0, sxx = 0, syy = 0;
                for (long i = i0; i < i0 + 2 * F; ++i) { const double a = out.samples[(size_t) i], b = x.samples[(size_t) (i + lag)]; sxy += a * b; sxx += a * a; syy += b * b; }
                if (sxy < 0.5 * std::sqrt (sxx * syy)) continue;
                for (long i = i0; i < i1; ++i)
                {
                    const float src = x.samples[(size_t) (i + lag)];
                    const long d = std::min (i - i0, i1 - 1 - i);
                    if (d >= F) { out.samples[(size_t) i] = src; continue; }
                    const float w = (float) (0.5 - 0.5 * std::cos (3.14159265358979 * ((double) d + 0.5) / (double) F));
                    out.samples[(size_t) i] += w * (src - out.samples[(size_t) i]);
                }
            }
        }

        Signal renderShiftedResidual (const Signal& x, const Model& m, const PitchEdit& e, const HarmonicShifter::Params& p, std::vector<long>* lagOut = nullptr)
        {
            Signal h1;
            Signal resid = renderOne (x, m, e, p, &h1, lagOut);
            const bool coloured = e.timbre != nullptr && e.timbre->residualToo;
            if (coloured) colourResidual (resid, *e.timbre, e.hopSeconds);
            PsolaShifter psola;
            // a coloured residual: its pitch marks from the voice itself (276: marks found on the quieter residual left
            // holes - zeros - in it at voicing edges, heard as clicks)
            Signal moved = coloured ? psola.renderChannels (x, { resid }, e).front() : psola.render (resid, e);
            Signal out = x;
            const size_t L = out.samples.size();
            // near a voicing edge the moved residual gives way to the residual as it is (v14: the PSOLA's first and last
            // grains of a voiced stretch were the three strong impulses left on the user's second song; without the
            // residual's move none of them is there). Over the first / last `edgeHops` voiced hops, 0 in unvoiced ones.
            if (p.edgeHops > 0 && ! coloured)
            {
                const size_t K = e.sourceHz.size();
                std::vector<float> v (K, 0.0f);
                int run = 0;
                for (size_t k = 0; k < K; ++k) { run = e.sourceHz[k] > 0.0 ? run + 1 : 0; v[k] = (float) std::min (1.0, (double) run / (double) p.edgeHops); }
                run = 0;
                for (size_t k = K; k-- > 0;) { run = e.sourceHz[k] > 0.0 ? run + 1 : 0; v[k] = std::min (v[k], (float) std::min (1.0, (double) run / (double) p.edgeHops)); }
                const double hop = e.hopSeconds * x.sampleRate;
                for (size_t i = 0; i < L && i < moved.samples.size(); ++i)
                {
                    const double pos = (double) i / hop;
                    const size_t k0 = std::min (K - 1, (size_t) pos), k1 = std::min (K - 1, k0 + 1);
                    const float g = K == 0 ? 1.0f : v[k0] + (v[k1] - v[k0]) * (float) (pos - (double) k0);
                    if (g < 1.0f) moved.samples[i] = resid.samples[i] + g * (moved.samples[i] - resid.samples[i]);
                }
            }
            std::vector<float> f (L, 0.0f);
            for (size_t i = 0; i < L; ++i) f[i] = h1.samples[i] != 0.0f || resid.samples[i] != x.samples[i] ? 1.0f : 0.0f;
            // the edges of a touched stretch faded over 2 ms (276: a coloured residual met the untouched input with a
            // step there; v14: so did the moved residual at every voicing edge); inside and outside the stretches nothing
            // changes - outside the input bit for bit
            if (p.fadeEdges || (e.timbre != nullptr && e.timbre->residualToo))
            {
                const long R = std::max (1L, std::lround (0.001 * x.sampleRate));
                std::vector<float> g = f;
                for (size_t i = 0; i + 1 < L; ++i)
                {
                    if (f[i] == f[i + 1]) continue;
                    const bool rise = f[i + 1] > f[i];
                    // rise: the ramp goes over the R samples after the edge; fall: over the R samples before it
                    for (long d = 0; d < R; ++d)
                    {
                        const long j = rise ? (long) i + 1 + d : (long) i - d;
                        if (j < 0 || j >= (long) L || f[(size_t) j] == 0.0f) break;
                        const float w = (float) (0.5 - 0.5 * std::cos (3.14159265358979 * (double) (d + 1) / (double) (R + 1)));
                        g[(size_t) j] = std::min (g[(size_t) j], w);
                    }
                }
                f = std::move (g);
            }
            for (size_t i = 0; i < L; ++i)
                if (f[i] > 0.0f)
                {
                    const float y = (i < moved.samples.size() ? moved.samples[i] : resid.samples[i]) + h1.samples[i];
                    out.samples[i] = f[i] >= 1.0f ? y : x.samples[i] + f[i] * (y - x.samples[i]);
                }
            return out;
        }
    }

    Signal HarmonicShifter::render (const Signal& input, const PitchEdit& editIn)
    {
        if (editIn.isIdentity()) return input;
        const PitchEdit safe = params.splitSteps ? sanitised (editIn) : PitchEdit();
        const PitchEdit& edit = params.splitSteps ? safe : editIn;
        const auto m = analyse (input, edit, params);
        const bool sep = params.shiftResidual || (edit.timbre != nullptr && edit.timbre->residualToo);
        std::vector<long> lagOf;
        Signal out = sep ? renderShiftedResidual (input, m, edit, params, &lagOf) : renderOne (input, m, edit, params, nullptr, &lagOf);
        if (params.asSung) asSungCopy (out, input, m, lagOf);
        return out;
    }

    std::vector<Signal> HarmonicShifter::renderChannels (const Signal& guide, const std::vector<Signal>& channels, const PitchEdit& editIn)
    {
        if (editIn.isIdentity()) return channels;
        const PitchEdit safe = params.splitSteps ? sanitised (editIn) : PitchEdit();
        const PitchEdit& edit = params.splitSteps ? safe : editIn;
        const auto m = analyse (guide, edit, params);          // one F0 for all channels (they stay together)
        std::vector<Signal> out;
        for (size_t i = 0; i < channels.size(); ++i)
        {
            // a channel the same as the one before (dual mono): rendered once
            if (i > 0 && channels[i].samples == channels[i - 1].samples) { out.push_back (out.back()); continue; }
            const bool sep = params.shiftResidual || (edit.timbre != nullptr && edit.timbre->residualToo);
            std::vector<long> lagOf;
            out.push_back (sep ? renderShiftedResidual (channels[i], m, edit, params, &lagOf) : renderOne (channels[i], m, edit, params, nullptr, &lagOf));
            if (params.asSung) asSungCopy (out.back(), channels[i], m, lagOf);
        }
        return out;
    }

    double HarmonicShifter::residualDb (const Signal& input, const PitchEdit& edit)
    {
        const auto m = analyse (input, edit, params);
        const double sr = input.sampleRate;
        double ex = 0, er = 0;
        std::vector<double> a, p;
        for (size_t k = 0; k + 1 < m.frames.size(); ++k)
        {
            if (m.frames[k].f0 <= 0 || m.frames[k + 1].f0 <= 0) continue;
            // the frame's harmonics, rebuilt over +-hop/2 at constant parameters, against the input
            measure (input.samples, sr, m.centre[k], m.frames[k].f0, params.periods, params.maxHz, a, p);
            const long half = (m.centre[k + 1] - m.centre[k]) / 2;
            for (long t = -half; t < half; ++t)
            {
                const long i = m.centre[k] + t;
                if (i < 0 || i >= (long) input.samples.size()) continue;
                double s = 0;
                for (size_t h = 0; h < a.size(); ++h) s += a[h] * std::cos (p[h] + twoPi * (h + 1) * m.frames[k].f0 / sr * t);
                const double x = input.samples[(size_t) i];
                ex += x * x; er += (x - s) * (x - s);
            }
        }
        return 10.0 * std::log10 ((er + 1e-20) / (ex + 1e-20));
    }
}

#include "maxdsp/vocal/Rebuild.h"
namespace maxdsp::vocal
{
    std::vector<double> harmonicAmplitudes (const std::vector<float>& x, double sampleRate, long centre, double f0, double periods, double maxHz)
    {
        std::vector<double> amp, phase;
        if (f0 > 0.0) measure (x, sampleRate, centre, f0, periods, maxHz, amp, phase);
        return amp;
    }
    void harmonicFrame (const std::vector<float>& x, double sampleRate, long centre, double f0, double periods, double maxHz,
                        std::vector<double>& amp, std::vector<double>& phase)
    {
        amp.clear(); phase.clear();
        if (f0 > 0.0) measure (x, sampleRate, centre, f0, periods, maxHz, amp, phase);
    }
}
