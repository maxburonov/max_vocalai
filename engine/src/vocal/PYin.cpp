#include "maxdsp/vocal/PYin.h"
#include "maxdsp/vocal/Units.h"
#include "pocketfft_hdronly.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <array>
#include <limits>

namespace maxdsp::vocal
{
    namespace
    {
        struct Setup
        {
            int W = 1024, tauMin = 2, tauMax = 800, frameLen = 2048, fftLen = 4096;
            std::vector<double> thresholds, prior;
        };

        Setup makeSetup (const PYinParams& p, double sr)
        {
            Setup s;
            s.W = std::max (64, (int) std::lround (p.windowSeconds * sr));
            s.tauMin = std::max (2, (int) std::floor (sr / p.fmaxHz));
            s.tauMax = std::max (s.tauMin + 2, (int) std::ceil (sr / p.fminHz));
            s.frameLen = s.W + s.tauMax + 2;
            s.fftLen = 1;
            while (s.fftLen < s.frameLen + s.W) s.fftLen <<= 1;
            // 100 thresholds 0.01 .. 1.00 with a beta(a, b) prior (normalised over the grid)
            double sum = 0.0;
            for (int i = 1; i <= 100; ++i)
            {
                const double x = i / 100.0;
                const double w = std::pow (x, p.betaA - 1.0) * std::pow (std::max (0.0, 1.0 - x), p.betaB - 1.0);
                s.thresholds.push_back (x); s.prior.push_back (w); sum += w;
            }
            for (auto& w : s.prior) w /= std::max (1e-300, sum);
            return s;
        }

        // the cumulative mean normalised difference d'(tau), tau = 0 .. tauMax+1 (FFT-based difference function)
        void cmndf (const float* x, const Setup& s, std::vector<double>& out, std::vector<double>& a, std::vector<double>& b,
                    std::vector<std::complex<double>>& A, std::vector<std::complex<double>>& B)
        {
            const int n = s.fftLen;
            std::fill (a.begin(), a.end(), 0.0); std::fill (b.begin(), b.end(), 0.0);
            for (int i = 0; i < s.W; ++i) a[(size_t) i] = x[i];
            for (int i = 0; i < s.frameLen; ++i) b[(size_t) i] = x[i];
            const pocketfft::shape_t shape { (size_t) n };
            const pocketfft::stride_t sr { sizeof (double) }, sc { sizeof (std::complex<double>) };
            pocketfft::r2c (shape, sr, sc, 0, pocketfft::FORWARD, a.data(), A.data(), 1.0);
            pocketfft::r2c (shape, sr, sc, 0, pocketfft::FORWARD, b.data(), B.data(), 1.0);
            for (size_t k = 0; k < A.size(); ++k) A[k] = std::conj (A[k]) * B[k];
            pocketfft::c2r (shape, sc, sr, 0, pocketfft::BACKWARD, A.data(), a.data(), 1.0 / n);   // a = r(tau)
            // energies: e0 = sum x[0..W), e(tau) = sum x[tau .. tau+W)
            double e0 = 0.0;
            for (int i = 0; i < s.W; ++i) e0 += (double) x[i] * x[i];
            double et = e0;
            const int T = s.tauMax + 1;
            out.assign ((size_t) T + 1, 1.0);
            double running = 0.0;
            out[0] = 1.0;
            for (int tau = 1; tau <= T; ++tau)
            {
                et += (double) x[tau + s.W - 1] * x[tau + s.W - 1] - (double) x[tau - 1] * x[tau - 1];
                const double d = std::max (0.0, e0 + et - 2.0 * a[(size_t) tau]);
                running += d;
                out[(size_t) tau] = running > 0.0 ? d * tau / running : 1.0;
            }
        }

        // the period of a trough at tau, to a fraction of a sample
        double refine (const std::vector<double>& d, int tau)
        {
            if (tau <= 0 || tau + 1 >= (int) d.size()) return tau;
            const double y0 = d[(size_t) tau - 1], y1 = d[(size_t) tau], y2 = d[(size_t) tau + 1];
            const double den = y0 - 2.0 * y1 + y2;
            if (std::abs (den) < 1e-12) return tau;
            return tau + std::clamp (0.5 * (y0 - y2) / den, -0.5, 0.5);
        }

        std::vector<F0Candidate> candidates (const std::vector<double>& d, const Setup& s, double sr, double absW, double* deepest = nullptr)
        {
            // troughs between tauMin and tauMax
            std::vector<int> troughs;
            for (int tau = s.tauMin; tau < s.tauMax; ++tau)
                if (d[(size_t) tau] < d[(size_t) tau - 1] && d[(size_t) tau] <= d[(size_t) tau + 1]) troughs.push_back (tau);
            std::vector<double> prob (troughs.size(), 0.0);
            int globalMin = -1;
            for (int i = 0; i < (int) troughs.size(); ++i)
                if (globalMin < 0 || d[(size_t) troughs[(size_t) i]] < d[(size_t) troughs[(size_t) globalMin]]) globalMin = i;
            for (size_t k = 0; k < s.thresholds.size(); ++k)
            {
                // the first trough under the threshold (the one YIN with this threshold would take)
                int pick = -1;
                for (int i = 0; i < (int) troughs.size(); ++i) if (d[(size_t) troughs[(size_t) i]] < s.thresholds[k]) { pick = i; break; }
                if (pick >= 0) prob[(size_t) pick] += s.prior[k];
                else if (globalMin >= 0) prob[(size_t) globalMin] += s.prior[k] * absW;
            }
            if (deepest != nullptr) *deepest = globalMin >= 0 ? d[(size_t) troughs[(size_t) globalMin]] : 1.0;
            std::vector<F0Candidate> out;
            for (size_t i = 0; i < troughs.size(); ++i)
                if (prob[i] > 1e-6)
                {
                    F0Candidate c;
                    c.hz = sr / refine (d, troughs[i]);
                    c.cents = hzToCents (c.hz);
                    c.prob = std::min (1.0, prob[i]);
                    out.push_back (c);
                }
            return out;
        }
    }

    std::vector<F0Candidate> PYin::candidatesAt (const Signal& sig, long start) const
    {
        const auto s = makeSetup (params, sig.sampleRate);
        std::vector<float> frame ((size_t) s.frameLen, 0.0f);
        for (int i = 0; i < s.frameLen; ++i)
        {
            const long k = start + i;
            if (k >= 0 && k < (long) sig.samples.size() && std::isfinite (sig.samples[(size_t) k])) frame[(size_t) i] = sig.samples[(size_t) k];
        }
        std::vector<double> d, a ((size_t) s.fftLen), b ((size_t) s.fftLen);
        std::vector<std::complex<double>> A ((size_t) s.fftLen / 2 + 1), B ((size_t) s.fftLen / 2 + 1);
        cmndf (frame.data(), s, d, a, b, A, B);
        return candidates (d, s, sig.sampleRate, params.absMinWeight);
    }

    F0Track PYin::analyse (const Signal& sig, const std::function<bool (double)>& progress) const
    {
        F0Track track;
        track.hopSeconds = params.hopSeconds;
        track.sampleRate = sig.sampleRate;
        if (sig.empty() || sig.sampleRate <= 0) return track;
        const auto s = makeSetup (params, sig.sampleRate);
        const double hop = params.hopSeconds * sig.sampleRate;
        const size_t nFrames = (size_t) std::floor ((double) sig.samples.size() / hop) + 1;

        std::vector<std::vector<F0Candidate>> cands (nFrames);
        std::vector<double> rms (nFrames, 0.0), deepest (nFrames, 1.0);
        std::vector<float> frame ((size_t) s.frameLen, 0.0f);
        std::vector<double> d, a ((size_t) s.fftLen), b ((size_t) s.fftLen);
        std::vector<std::complex<double>> A ((size_t) s.fftLen / 2 + 1), B ((size_t) s.fftLen / 2 + 1);
        double maxRms = 1e-12;
        double lastTau = 0.0;     // the period found in the frame before (samples; 0 = none)
        for (size_t f = 0; f < nFrames; ++f)
        {
            // the frame is centred on its time. The difference function compares x[j] with x[j + tau], so what it
            // measures sits tau/2 after the window's centre: the window starts W/2 + tau/2 before the frame's time
            // (tau taken from the frame before - a pitch moves little in one hop), else the F0 came half a period late
            const long start = (long) std::lround ((double) f * hop - 0.5 * lastTau) - s.W / 2;
            double e = 0.0;
            for (int i = 0; i < s.frameLen; ++i)
            {
                const long k = start + i;
                float v = (k >= 0 && k < (long) sig.samples.size()) ? sig.samples[(size_t) k] : 0.0f;
                if (! std::isfinite (v)) v = 0.0f;      // (one inf sample made the loudest-frame level infinite: every frame unvoiced)
                frame[(size_t) i] = v;
                if (i < s.W) e += (double) v * v;
            }
            rms[f] = std::sqrt (e / s.W);
            maxRms = std::max (maxRms, rms[f]);
            if (rms[f] > 1e-7)
            {
                cmndf (frame.data(), s, d, a, b, A, B);
                cands[f] = candidates (d, s, sig.sampleRate, params.absMinWeight, &deepest[f]);
            }
            {
                const F0Candidate* best = nullptr;
                for (auto& c : cands[f]) if (best == nullptr || c.prob > best->prob) best = &c;
                lastTau = best != nullptr && best->hz > 0 ? sig.sampleRate / best->hz : 0.0;
            }
            if (progress && (f & 255) == 0 && ! progress (0.9 * (double) f / (double) nFrames)) return {};
        }

        // ---- voicing: a two-state HMM over the candidate probability, gated by the energy
        std::vector<double> pv (nFrames, 0.0);
        const double absGate = std::pow (10.0, params.silenceDb / 20.0), relGate = maxRms * std::pow (10.0, params.relativeSilenceDb / 20.0);
        for (size_t f = 0; f < nFrames; ++f)
        {
            double sum = 0.0;
            for (auto& c : cands[f]) sum += c.prob;
            const double gate = std::max (absGate, relGate);
            const double soft = std::clamp (std::log10 (std::max (1e-12, rms[f] / gate)) * 2.0 + 0.5, 0.0, 1.0);   // 0 under the gate, 1 at +5 dB
            // the threshold prior alone under-rates a voice in noise (its troughs sit at 0.2 - 0.4): the depth of the
            // deepest trough (periodicity) counts too. White noise stays near 1.
            const double periodic = std::clamp ((0.62 - deepest[f]) / 0.3, 0.0, 1.0);
            pv[f] = std::max (std::clamp (sum, 0.0, 1.0), periodic) * soft;
        }
        std::vector<char> voiced (nFrames, 0);
        {
            const double ls = std::log (params.voicingSwitch), lk = std::log (1.0 - params.voicingSwitch);
            std::vector<std::array<double, 2>> score (nFrames);
            std::vector<std::array<char, 2>> back (nFrames);
            auto obs = [&] (size_t f, int v) { return std::log (std::clamp (v ? pv[f] : 1.0 - pv[f], 1e-9, 1.0)); };
            score[0] = { obs (0, 0), obs (0, 1) };
            for (size_t f = 1; f < nFrames; ++f)
                for (int v = 0; v < 2; ++v)
                {
                    const double stay = score[f - 1][(size_t) v] + lk, sw = score[f - 1][(size_t) (1 - v)] + ls;
                    back[f][(size_t) v] = stay >= sw ? (char) v : (char) (1 - v);
                    score[f][(size_t) v] = std::max (stay, sw) + obs (f, v);
                }
            int v = score[nFrames - 1][1] > score[nFrames - 1][0] ? 1 : 0;
            for (size_t f = nFrames; f-- > 0;) { voiced[f] = (char) (v && ! cands[f].empty()); if (f > 0) v = back[f][(size_t) v]; }
        }

        // ---- pitch: a sparse Viterbi over the candidates in each voiced run
        std::vector<int> choice (nFrames, -1);
        for (size_t f = 0; f < nFrames;)
        {
            if (! voiced[f]) { ++f; continue; }
            size_t e = f;
            while (e < nFrames && voiced[e]) ++e;
            std::vector<std::vector<double>> sc (e - f);
            std::vector<std::vector<int>> bk (e - f);
            for (size_t i = f; i < e; ++i)
            {
                const auto& cs = cands[i];
                auto& row = sc[i - f]; auto& br = bk[i - f];
                row.assign (cs.size(), -std::numeric_limits<double>::infinity()); br.assign (cs.size(), -1);
                for (size_t j = 0; j < cs.size(); ++j)
                {
                    const double o = std::log (cs[j].prob + 1e-4);
                    if (i == f) { row[j] = o; continue; }
                    const auto& prev = cands[i - 1];
                    for (size_t k = 0; k < prev.size(); ++k)
                    {
                        const double v = sc[i - f - 1][k] - params.jumpCostPerCent * std::abs (cs[j].cents - prev[k].cents) + o;
                        if (v > row[j]) { row[j] = v; br[j] = (int) k; }
                    }
                }
            }
            int best = 0;
            const auto& last = sc.back();
            for (size_t j = 1; j < last.size(); ++j) if (last[j] > last[(size_t) best]) best = (int) j;
            for (size_t i = e; i-- > f;)
            {
                choice[i] = best;
                if (i > f) best = std::max (0, bk[i - f][(size_t) best]);
            }
            f = e;
        }

        track.frames.resize (nFrames);
        for (size_t f = 0; f < nFrames; ++f)
        {
            auto& fr = track.frames[f];
            fr.time = (double) f * params.hopSeconds;
            fr.rmsDb = 20.0 * std::log10 (std::max (1e-10, rms[f]));
            fr.voicedProb = pv[f];
            if (voiced[f] && choice[f] >= 0)
            {
                const auto& c = cands[f][(size_t) choice[f]];
                double sum = 0.0;
                for (auto& x : cands[f]) sum += x.prob;
                fr.voiced = true; fr.hz = c.hz; fr.cents = c.cents;
                fr.confidence = std::clamp (pv[f] * (sum > 0 ? c.prob / sum : 0.0), 0.0, 1.0);
            }
        }
        if (progress) progress (1.0);
        return track;
    }
}
