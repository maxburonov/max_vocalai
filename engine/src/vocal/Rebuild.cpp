// Max Rebuild: see Rebuild.h. The same steps as maxdsp/tools/vocalmatch/neural/rebuild.py.
#include "maxdsp/vocal/Rebuild.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <numeric>

namespace maxdsp::vocal
{
    namespace
    {
        double ramp (double v, double a, double b) { return std::clamp ((v - a) / (b - a), 0.0, 1.0); }

        // the engine's envelopeAt on the grid (linear in power between harmonics, flat beyond the ends), then a light
        // smoothing across frequency (7 grid points, in power): dB
        std::vector<float> envelopeDb (const std::vector<double>& amp, double f0, size_t G, double gridHz)
        {
            std::vector<double> p (G, 1e-14);
            const size_t H = amp.size();
            if (H == 0) return std::vector<float> (G, -140.0f);
            for (size_t g = 0; g < G; ++g)
            {
                const double pos = std::clamp (g * gridHz / f0, 1.0, (double) H);
                const size_t i = std::clamp ((size_t) std::floor (pos), (size_t) 1, H), j = std::min (i + 1, H);
                const double t = pos - (double) i, a = amp[i - 1] * amp[i - 1], b = amp[j - 1] * amp[j - 1];
                p[g] = a + (b - a) * t;
            }
            std::vector<float> out (G);
            const int w = 3;
            for (size_t g = 0; g < G; ++g)
            {
                double s = 0;
                for (int d = -w; d <= w; ++d) s += p[(size_t) std::clamp ((long) g + d, 0L, (long) G - 1)];
                out[g] = (float) (10.0 * std::log10 (s / (2 * w + 1) + 1e-14));
            }
            return out;
        }

        // the harmonics' power as the engine sums it (the envelope at the harmonic frequencies), dB
        double levelDb (const std::vector<float>& db, double f0, double gridHz, double maxHz)
        {
            double s = 0;
            const size_t G = db.size();
            for (double hz = f0; hz <= maxHz; hz += f0)
            {
                const double pos = std::min (hz / gridHz, (double) G - 1.0);
                const size_t i = (size_t) pos, j = std::min (i + 1, G - 1);
                s += std::pow (10.0, (db[i] + (db[j] - db[i]) * (pos - (double) i)) / 10.0);
            }
            return 10.0 * std::log10 (s + 1e-14);
        }

        // what the harmonics leave of one frame (dB under the frame, 3-period Hann) - the breath / noise in the tone
        double residualRatioDb (const Signal& x, long c, double f0, double maxHz)
        {
            std::vector<double> amp, ph;
            harmonicFrame (x.samples, x.sampleRate, c, f0, 3.0, maxHz, amp, ph);
            const long half = (long) (1.5 * x.sampleRate / f0);
            if (amp.empty() || c - half < 0 || c + half >= (long) x.samples.size()) return NAN;
            double e = 0, t = 0;
            for (long n = -half; n <= half; ++n)
            {
                const double w = 0.5 + 0.5 * std::cos (3.14159265358979 * (double) n / (double) (half + 1));
                double y = 0;
                for (size_t h = 0; h < amp.size(); ++h) y += amp[h] * std::cos (ph[h] + 2.0 * 3.14159265358979 * (double) (h + 1) * f0 / x.sampleRate * (double) n);
                const double v = x.samples[(size_t) (c + n)];
                e += (v - y) * (v - y) * w * w; t += v * v * w * w;
            }
            return t > 0 ? 10.0 * std::log10 (e / t + 1e-12) : NAN;
        }

        // the noise in the tone of one frame (dB under the frame): the frame less its measured harmonics, both under
        // 3 periods of Hann (the harmonics summed by rotating phasors)
        double noiseInToneDb (const Signal& x, long c, double f0, double maxHz)
        {
            std::vector<double> amp, ph;
            harmonicFrame (x.samples, x.sampleRate, c, f0, 3.0, maxHz, amp, ph);
            const long half = (long) (1.5 * x.sampleRate / f0);
            if (amp.empty() || c - half < 0 || c + half >= (long) x.samples.size()) return NAN;
            const size_t H = amp.size();
            std::vector<std::complex<double>> z (H), r (H);
            const double w0 = 2.0 * 3.14159265358979 * f0 / x.sampleRate;
            for (size_t h = 0; h < H; ++h)
            {
                z[h] = std::polar (amp[h], ph[h] - (double) (h + 1) * w0 * (double) half);
                r[h] = std::polar (1.0, (double) (h + 1) * w0);
            }
            double e = 0, t = 0;
            for (long n = -half; n <= half; ++n)
            {
                double y = 0;
                for (size_t h = 0; h < H; ++h) { y += z[h].real(); z[h] *= r[h]; }
                const double w = 0.5 + 0.5 * std::cos (3.14159265358979 * (double) n / (double) (half + 1));
                const double v = x.samples[(size_t) (c + n)];
                e += (v - y) * (v - y) * w * w; t += v * v * w * w;
            }
            return t > 1e-14 ? 10.0 * std::log10 (e / t + 1e-12) : NAN;
        }

        double median (std::vector<double> v)
        {
            if (v.empty()) return 0.0;
            std::nth_element (v.begin(), v.begin() + (long) (v.size() / 2), v.end());
            return v[v.size() / 2];
        }
    }

    TimbreTrack buildTimbre (const Signal& voice, const PitchEdit& edit, const std::vector<double>& confidence,
                             const ContentFeatures& content, const RebuildSettings& s, RebuildReport* report)
    {
        TimbreTrack track;
        track.gridHz = s.gridHz;
        const size_t K = edit.sourceHz.size(), C = (size_t) content.rows(), D = (size_t) std::max (1, content.dim);
        track.mix.assign (K, 0.0f); track.db.assign (K, {});
        if (K == 0 || C == 0 || voice.empty()) return track;
        const double hop = edit.hopSeconds, sr = voice.sampleRate;
        const size_t G = (size_t) (s.maxHz / s.gridHz) + 1;
        auto shiftAt = [&] (size_t k) { return k < edit.shiftCents.size() ? edit.shiftCents[k] : 0.0; };
        auto confAt = [&] (size_t k) { return confidence.empty() ? 1.0 : confidence[std::min (k, confidence.size() - 1)]; };
        auto voicedAt = [&] (size_t k) { return edit.sourceHz[k] > 40.0; };
        auto cvOf = [&] (size_t k) { return std::min (C - 1, (size_t) std::lround ((double) k * hop / content.frameSeconds)); };
        auto centreOf = [&] (size_t k) { return std::lround ((double) k * hop * sr); };

        // every voiced frame: its harmonics (the envelope) and the noise in its tone (276)
        std::vector<std::vector<double>> amps (K);
        std::vector<double> noise (K, NAN);
        for (size_t k = 0; k < K; ++k)
            if (voicedAt (k))
            {
                amps[k] = harmonicAmplitudes (voice.samples, sr, centreOf (k), edit.sourceHz[k], 3.0, s.maxHz);
                if (k % 2 == 0 || ! voicedAt (k - 1)) noise[k] = noiseInToneDb (voice, centreOf (k), edit.sourceHz[k], s.maxHz);
                else noise[k] = noise[k - 1];                                         // every 10 ms is enough
            }
        std::vector<double> sure;
        for (size_t k = 0; k < K; ++k) if (std::isfinite (noise[k]) && confAt (k) > s.poolConfidence) sure.push_back (noise[k]);
        const double noiseMedian = sure.empty() ? -30.0 : median (sure);
        auto roughCandidate = [&] (size_t k) { return std::isfinite (noise[k]) && noise[k] > noiseMedian + s.roughCandidateDb; };

        // the well sung frames (the pool): not moved far, the tracker sure, not rough
        std::vector<double> bad0 (K, 0.0);
        for (size_t k = 0; k < K; ++k)
            if (voicedAt (k))
                bad0[k] = std::max (ramp (std::abs (shiftAt (k)), s.moveFromCents, s.moveFullCents), ramp (s.unsureFrom - confAt (k), 0.0, s.unsureFrom - s.unsureFull));
        std::vector<size_t> pool;
        for (size_t k = 0; k < K; ++k)
            if (voicedAt (k) && bad0[k] < 0.05 && std::abs (shiftAt (k)) < s.poolMoveCents && confAt (k) > s.poolConfidence && ! roughCandidate (k))
                pool.push_back (k);
        if (report != nullptr) { report->poolFrames = pool.size(); report->rebuiltFrames = 0; report->roughFrames = 0; }
        if (pool.size() < (size_t) s.neighbours * 4) return track;

        std::vector<std::vector<float>> poolEnv (pool.size()), poolRel (pool.size());
        std::vector<double> poolSt (pool.size()), poolNoise (pool.size());
        for (size_t i = 0; i < pool.size(); ++i)
        {
            const size_t k = pool[i];
            poolEnv[i] = envelopeDb (amps[k], edit.sourceHz[k], G, s.gridHz);
            const double l = levelDb (poolEnv[i], edit.sourceHz[k], s.gridHz, s.maxHz);
            for (auto& v : poolEnv[i]) v = (float) (v - l);                          // each at 0 dB
            poolSt[i] = 12.0 * std::log2 (edit.sourceHz[k]);
            poolNoise[i] = noise[k];
            if (s.pulse)
            {
                std::vector<double> amp, ph;
                harmonicFrame (voice.samples, sr, centreOf (k), edit.sourceHz[k], 3.0, s.maxHz, amp, ph);
                poolRel[i].resize (ph.size());
                for (size_t h = 0; h < ph.size(); ++h) poolRel[i][h] = (float) std::remainder (ph[h] - (double) (h + 1) * ph[0], 2.0 * 3.14159265358979);
            }
        }

        // the content features: the take's mean taken off, unit length
        std::vector<double> mean (D, 0.0);
        for (size_t c = 0; c < C; ++c) for (size_t d = 0; d < D; ++d) mean[d] += content.data[c * D + d];
        for (auto& m : mean) m /= (double) C;
        std::vector<float> unit (C * D);
        for (size_t c = 0; c < C; ++c)
        {
            double n = 0;
            for (size_t d = 0; d < D; ++d) { const double v = content.data[c * D + d] - mean[d]; unit[c * D + d] = (float) v; n += v * v; }
            n = 1.0 / (std::sqrt (n) + 1e-9);
            for (size_t d = 0; d < D; ++d) unit[c * D + d] = (float) (unit[c * D + d] * n);
        }
        std::vector<size_t> poolCv (pool.size()), usedCv;
        std::vector<long> slot (C, -1);
        for (size_t i = 0; i < pool.size(); ++i)
        {
            const size_t c = cvOf (pool[i]);
            if (slot[c] < 0) { slot[c] = (long) usedCv.size(); usedCv.push_back (c); }
            poolCv[i] = (size_t) slot[c];
        }
        std::vector<float> sim (usedCv.size());
        size_t simFor = (size_t) -1;
        const long notNear = std::lround (s.notNearSeconds / hop);
        std::vector<std::pair<float, size_t>> cand;
        // the k nearest well sung frames: the same sound (content), within the pitch window of the frame's new pitch
        auto neighbours = [&] (size_t k) -> size_t
        {
            const size_t c = cvOf (k);
            if (c != simFor)
            {
                const float* q = &unit[c * D];
                for (size_t u = 0; u < usedCv.size(); ++u)
                {
                    const float* p = &unit[usedCv[u] * D];
                    float a = 0; for (size_t d = 0; d < D; ++d) a += q[d] * p[d];
                    sim[u] = a;
                }
                simFor = c;
            }
            const double st = 12.0 * std::log2 (edit.sourceHz[k]) + shiftAt (k) / 100.0;
            double width = s.pitchWindowSemitones;
            for (double w : { s.pitchWindowSemitones, 2.0 * s.pitchWindowSemitones, 1e9 })
            {
                size_t n = 0;
                for (double p : poolSt) if (std::abs (p - st) <= w) ++n;
                width = w;
                if (n >= 8) break;
            }
            cand.clear();
            for (size_t i = 0; i < pool.size(); ++i)
            {
                if (std::abs (poolSt[i] - st) > width) continue;
                if (std::abs ((long) pool[i] - (long) k) < notNear) continue;
                cand.emplace_back (sim[poolCv[i]], i);
            }
            const size_t nb = std::min (cand.size(), (size_t) std::max (1, s.neighbours));
            std::partial_sort (cand.begin(), cand.begin() + (long) nb, cand.end(), [] (auto& a, auto& b) { return a.first > b.first; });
            return nb;
        };
        auto nbNoiseOf = [&] (size_t nb) { std::vector<double> v; for (size_t j = 0; j < nb; ++j) v.push_back (poolNoise[cand[j].second]); return median (v); };

        // rough (276): a frame with much more noise in its tone than the singer has on the same sound where he sings it
        // well - strain, rasp, a crack; a voiced consonant ("z", "v") is as noisy in the neighbours and is left
        std::vector<double> bad = bad0, nbNoise (K, NAN);
        if (s.rough)
            for (size_t k = 0; k < K; ++k)
                if (roughCandidate (k))
                {
                    const size_t nb = neighbours (k);
                    if (nb == 0) continue;
                    nbNoise[k] = nbNoiseOf (nb);
                    const double r = ramp (noise[k] - nbNoise[k], s.roughFromDb, s.roughFullDb);
                    if (r > 0.0 && report != nullptr) ++report->roughFrames;
                    bad[k] = std::max (bad[k], r);
                }

        // what to rebuild: held (max over 7 frames), then softened over 9 frames (45 ms)
        std::vector<double> held (K, 0.0);
        for (size_t k = 0; k < K; ++k)
            for (long d = -3; d <= 3; ++d) held[k] = std::max (held[k], bad[(size_t) std::clamp ((long) k + d, 0L, (long) K - 1)]);
        for (size_t k = 0; k < K; ++k)
        {
            double a = 0;
            for (long d = -4; d <= 4; ++d) a += held[(size_t) std::clamp ((long) k + d, 0L, (long) K - 1)];
            bad[k] = voicedAt (k) ? a / 9.0 : 0.0;
        }

        std::vector<double> sims, dists;
        if (s.pulse) track.pulse.assign (K, {});
        if (s.residual) { track.residualToo = true; track.residualHopDb.assign (K, 0.0f); }
        for (size_t k = 0; k < K; ++k)
        {
            if (! voicedAt (k) || bad[k] <= 1e-6) continue;
            const size_t nb = neighbours (k);
            if (nb == 0) continue;
            std::vector<double> p (G, 0.0);
            double sm = 0, pd = 0;
            const double st = 12.0 * std::log2 (edit.sourceHz[k]) + shiftAt (k) / 100.0;
            for (size_t j = 0; j < nb; ++j)
            {
                const auto& e = poolEnv[cand[j].second];
                for (size_t g = 0; g < G; ++g) p[g] += std::pow (10.0, e[g] / 10.0);
                sm += cand[j].first; pd += std::abs (poolSt[cand[j].second] - st);
            }
            const auto own = envelopeDb (amps[k], edit.sourceHz[k], G, s.gridHz);
            const double lvl = levelDb (own, edit.sourceHz[k], s.gridHz, s.maxHz);
            std::vector<float> corr (G);
            for (size_t g = 0; g < G; ++g)
                corr[g] = (float) std::clamp (10.0 * std::log10 (p[g] / (double) nb + 1e-14) + lvl - own[g], -s.clipDb, s.clipDb);
            track.mix[k] = (float) bad[k];
            track.db[k] = std::move (corr);
            // the breath: down to the neighbours' noise in the tone (never up)
            if (s.residual && std::isfinite (noise[k]))
                track.residualHopDb[k] = (float) std::clamp (nbNoiseOf (nb) - noise[k], -s.residualClipDb, 0.0);
            // the pulse shape: the neighbours' relative phases as unit vectors (their agreement is the length)
            if (s.pulse)
            {
                const size_t H = (size_t) std::max (1.0, std::floor (s.maxHz / (edit.sourceHz[k] * std::exp2 (shiftAt (k) / 1200.0))));
                std::vector<float> pv (2 * H, 0.0f);
                for (size_t h = 0; h < H; ++h)
                {
                    double re = 0, im = 0; int n = 0;
                    for (size_t j = 0; j < nb; ++j)
                    {
                        const auto& r = poolRel[cand[j].second];
                        if (h < r.size()) { re += std::cos (r[h]); im += std::sin (r[h]); ++n; }
                    }
                    if (n > 0) { pv[2 * h] = (float) (re / n); pv[2 * h + 1] = (float) (im / n); }
                }
                track.pulse[k] = std::move (pv);
            }
            sims.push_back (sm / (double) nb); dists.push_back (pd / (double) nb);
        }
        // smoothed over time (the neighbours change frame to frame): the envelope 15 ms, the pulse and the breath 25 ms
        {
            std::vector<std::vector<float>> sm (K), ps (K);
            std::vector<float> rs = track.residualHopDb;
            for (size_t k = 0; k < K; ++k)
            {
                if (track.db[k].empty()) continue;
                std::vector<float> a (G, 0.0f); int n = 0;
                for (long d = -1; d <= 1; ++d)
                {
                    const long j = (long) k + d;
                    if (j < 0 || j >= (long) K || track.db[(size_t) j].empty()) continue;
                    for (size_t g = 0; g < G; ++g) a[g] += track.db[(size_t) j][g];
                    ++n;
                }
                for (auto& v : a) v /= (float) n;
                sm[k] = std::move (a);
                if (! track.pulse.empty() && ! track.pulse[k].empty())
                {
                    std::vector<float> q (track.pulse[k].size(), 0.0f); int m = 0;
                    for (long d = -2; d <= 2; ++d)
                    {
                        const long j = (long) k + d;
                        if (j < 0 || j >= (long) K || track.pulse[(size_t) j].empty()) continue;
                        const auto& o = track.pulse[(size_t) j];
                        for (size_t i = 0; i < q.size() && i < o.size(); ++i) q[i] += o[i];
                        ++m;
                    }
                    for (auto& v : q) v /= (float) m;
                    ps[k] = std::move (q);
                }
                if (! rs.empty())
                {
                    float a2 = 0; int m = 0;
                    for (long d = -2; d <= 2; ++d)
                    {
                        const long j = (long) k + d;
                        if (j < 0 || j >= (long) K || track.db[(size_t) j].empty()) continue;
                        a2 += track.residualHopDb[(size_t) j]; ++m;
                    }
                    rs[k] = a2 / (float) m;
                }
            }
            for (size_t k = 0; k < K; ++k) if (! sm[k].empty()) track.db[k] = std::move (sm[k]);
            if (! track.pulse.empty()) for (size_t k = 0; k < K; ++k) if (! ps[k].empty()) track.pulse[k] = std::move (ps[k]);
            track.residualHopDb = rs;
        }
        if (report != nullptr)
        {
            for (size_t k = 0; k < K; ++k) if (track.mix[k] > 0.0f && ! track.db[k].empty()) ++report->rebuiltFrames;
            report->medianSimilarity = median (sims);
            report->medianPitchSemitones = median (dists);
            report->noiseMedianDb = noiseMedian;
            for (size_t k = 0; k < K;)
            {
                if (bad[k] <= 0.5) { ++k; continue; }
                size_t j = k;
                while (j < K && bad[j] > 0.5) ++j;
                if ((double) (j - k) * hop >= 0.15) report->places.emplace_back ((double) k * hop, (double) j * hop);
                k = j;
            }
        }
        for (size_t k = 0; k < K; ++k) if (track.db[k].empty()) track.mix[k] = 0.0f;
        return track;
    }

    TimbreTrack buildVoiceTimbre (const Signal& target, const std::vector<double>& targetHz, const ContentFeatures& tc,
                                  const Signal& singer, const std::vector<double>& singerHz, const std::vector<double>& singerConf,
                                  const ContentFeatures& sc, double hop, const RebuildSettings& s, RebuildReport* report)
    {
        TimbreTrack track; track.gridHz = s.gridHz;
        const size_t K = targetHz.size(), D = (size_t) std::max (1, tc.dim);
        track.mix.assign (K, 0.0f); track.db.assign (K, {});
        if (K == 0 || tc.rows() == 0 || sc.rows() == 0 || tc.dim != sc.dim || target.empty() || singer.empty()) return track;
        const size_t G = (size_t) (s.maxHz / s.gridHz) + 1;
        auto envAt = [&] (const Signal& x, double hz, size_t k)
        {
            const auto amp = harmonicAmplitudes (x.samples, x.sampleRate, std::lround ((double) k * hop * x.sampleRate), hz, 3.0, s.maxHz);
            return envelopeDb (amp, hz, G, s.gridHz);
        };
        // the content features: each take's own mean off (two recordings differ in level, room, mic), unit length
        auto unitOf = [&] (const ContentFeatures& c)
        {
            const size_t C = (size_t) c.rows();
            std::vector<double> mean (D, 0.0);
            for (size_t r = 0; r < C; ++r) for (size_t d = 0; d < D; ++d) mean[d] += c.data[r * D + d];
            for (auto& m : mean) m /= (double) std::max<size_t> (1, C);
            std::vector<float> u (C * D);
            for (size_t r = 0; r < C; ++r)
            {
                double n = 0;
                for (size_t d = 0; d < D; ++d) { const double v = c.data[r * D + d] - mean[d]; u[r * D + d] = (float) v; n += v * v; }
                n = 1.0 / (std::sqrt (n) + 1e-9);
                for (size_t d = 0; d < D; ++d) u[r * D + d] = (float) (u[r * D + d] * n);
            }
            return u;
        };
        const auto tu = unitOf (tc), su = unitOf (sc);
        const size_t TC = (size_t) tc.rows(), SC = (size_t) sc.rows();
        // the singer's pool: voiced, the tracker sure; one content row per pool frame
        std::vector<size_t> pool; std::vector<std::vector<float>> poolEnv, poolRel; std::vector<double> poolSt; std::vector<size_t> poolRow;
        std::vector<double> singerResid, targetResid;
        for (size_t k = 0; k < singerHz.size(); ++k)
        {
            if (singerHz[k] <= 40.0) continue;
            if (k < singerConf.size() && singerConf[k] < s.poolConfidence) continue;
            auto e = envAt (singer, singerHz[k], k);
            {
                std::vector<double> amp, ph;
                const long c = std::lround ((double) k * hop * singer.sampleRate);
                harmonicFrame (singer.samples, singer.sampleRate, c, singerHz[k], 3.0, s.maxHz, amp, ph);
                std::vector<float> rel (ph.size());
                for (size_t h = 0; h < ph.size(); ++h) rel[h] = (float) std::remainder (ph[h] - (double) (h + 1) * ph[0], 2.0 * 3.14159265358979);
                poolRel.push_back (std::move (rel));
                if (pool.size() % 4 == 0) { const double r = residualRatioDb (singer, c, singerHz[k], s.maxHz); if (std::isfinite (r)) singerResid.push_back (r); }
            }
            const double l = levelDb (e, singerHz[k], s.gridHz, s.maxHz);
            for (auto& v : e) v = (float) (v - l);
            pool.push_back (k); poolEnv.push_back (std::move (e)); poolSt.push_back (12.0 * std::log2 (singerHz[k]));
            poolRow.push_back (std::min (SC - 1, (size_t) std::lround ((double) k * hop / sc.frameSeconds)));
        }
        if (report) { report->poolFrames = pool.size(); report->rebuiltFrames = 0; }
        if (pool.size() < 16) return track;
        std::vector<float> sim (SC);
        size_t simFor = (size_t) -1;
        track.pulse.assign (K, {});
        std::vector<double> sims, dists;
        std::vector<std::pair<float, size_t>> cand;
        for (size_t k = 0; k < K; ++k)
        {
            const double hz = targetHz[k];
            if (hz <= 40.0) continue;
            const size_t row = std::min (TC - 1, (size_t) std::lround ((double) k * hop / tc.frameSeconds));
            if (row != simFor)
            {
                const float* q = &tu[row * D];
                for (size_t r = 0; r < SC; ++r) { const float* p = &su[r * D]; float a = 0; for (size_t d = 0; d < D; ++d) a += q[d] * p[d]; sim[r] = a; }
                simFor = row;
            }
            const double st = 12.0 * std::log2 (hz);
            double width = s.pitchWindowSemitones;
            for (double w : { s.pitchWindowSemitones, 2.0 * s.pitchWindowSemitones, 1e9 })
            {
                size_t n = 0; for (double p : poolSt) if (std::abs (p - st) <= w) ++n;
                width = w; if (n >= 8) break;
            }
            cand.clear();
            for (size_t i = 0; i < pool.size(); ++i) if (std::abs (poolSt[i] - st) <= width) cand.emplace_back (sim[poolRow[i]], i);
            if (cand.empty()) continue;
            const size_t nb = std::min (cand.size(), (size_t) std::max (1, s.neighbours));
            std::partial_sort (cand.begin(), cand.begin() + (long) nb, cand.end(), [] (auto& a, auto& b) { return a.first > b.first; });
            std::vector<double> p (G, 0.0); double sm = 0, pd = 0;
            for (size_t j = 0; j < nb; ++j)
            {
                const auto& e = poolEnv[cand[j].second];
                for (size_t g = 0; g < G; ++g) p[g] += std::pow (10.0, e[g] / 10.0);
                sm += cand[j].first; pd += std::abs (poolSt[cand[j].second] - st);
            }
            const auto own = envAt (target, hz, k);
            const double lvl = levelDb (own, hz, s.gridHz, s.maxHz);
            std::vector<float> corr (G);
            for (size_t g = 0; g < G; ++g) corr[g] = (float) std::clamp (10.0 * std::log10 (p[g] / (double) nb + 1e-14) + lvl - own[g], -s.clipDb - 9.0, s.clipDb + 9.0);
            track.mix[k] = 1.0f; track.db[k] = std::move (corr);
            // the pulse shape: the neighbours' relative phases, averaged as unit vectors (their agreement is the length)
            {
                const size_t H = (size_t) std::max (1.0, std::floor (s.maxHz / hz));
                std::vector<float> pv (2 * H, 0.0f);
                for (size_t h = 0; h < H; ++h)
                {
                    double re = 0, im = 0; int n = 0;
                    for (size_t j = 0; j < nb; ++j)
                    {
                        const auto& r = poolRel[cand[j].second];
                        if (h < r.size()) { re += std::cos (r[h]); im += std::sin (r[h]); ++n; }
                    }
                    if (n > 0) { pv[2 * h] = (float) (re / n); pv[2 * h + 1] = (float) (im / n); }
                }
                track.pulse[k] = std::move (pv);
            }
            if (k % 4 == 0) { const double r = residualRatioDb (target, std::lround ((double) k * hop * target.sampleRate), hz, s.maxHz); if (std::isfinite (r)) targetResid.push_back (r); }
            sims.push_back (sm / (double) nb); dists.push_back (pd / (double) nb);
        }
        // smoothed over time (15 ms), and the mix ramped in / out over 20 ms at the voiced stretches' ends
        {
            std::vector<std::vector<float>> sm (K);
            for (size_t k = 0; k < K; ++k)
            {
                if (track.db[k].empty()) continue;
                std::vector<float> a (G, 0.0f); int n = 0;
                for (long d = -1; d <= 1; ++d) { const long j = (long) k + d; if (j < 0 || j >= (long) K || track.db[(size_t) j].empty()) continue; for (size_t g = 0; g < G; ++g) a[g] += track.db[(size_t) j][g]; ++n; }
                for (auto& v : a) v /= (float) n;
                sm[k] = std::move (a);
            }
            for (size_t k = 0; k < K; ++k) if (! sm[k].empty()) track.db[k] = std::move (sm[k]);
            // the pulse over 25 ms (+-2 hops), as vectors: steady where the neighbours change from hop to hop
            if (! track.pulse.empty())
            {
                std::vector<std::vector<float>> ps (K);
                for (size_t k = 0; k < K; ++k)
                {
                    if (track.pulse[k].empty()) continue;
                    std::vector<float> a (track.pulse[k].size(), 0.0f); int n = 0;
                    for (long d = -2; d <= 2; ++d)
                    {
                        const long j = (long) k + d;
                        if (j < 0 || j >= (long) K || track.pulse[(size_t) j].empty()) continue;
                        const auto& q = track.pulse[(size_t) j];
                        for (size_t i = 0; i < a.size() && i < q.size(); ++i) a[i] += q[i];
                        ++n;
                    }
                    for (auto& v : a) v /= (float) n;
                    ps[k] = std::move (a);
                }
                track.pulse = std::move (ps);
            }
            const long ramp = std::max (1L, std::lround (0.02 / hop));
            std::vector<float> m = track.mix;
            for (size_t k = 0; k < K; ++k)
            {
                if (track.mix[k] <= 0.0f) continue;
                long dl = 0, dr = 0;
                while (dl < ramp && (long) k - dl - 1 >= 0 && track.mix[(size_t) ((long) k - dl - 1)] > 0.0f) ++dl;
                while (dr < ramp && k + (size_t) dr + 1 < K && track.mix[k + (size_t) dr + 1] > 0.0f) ++dr;
                m[k] = (float) std::min (1.0, (std::min (dl, dr) + 1.0) / (double) ramp);
            }
            track.mix = m;
        }
        track.residualToo = true;
        if (! singerResid.empty() && ! targetResid.empty())
            track.residualDb = (float) std::clamp (median (singerResid) - median (targetResid), -12.0, 6.0);
        if (report)
        {
            for (size_t k = 0; k < K; ++k) if (track.mix[k] > 0.0f) ++report->rebuiltFrames;
            report->medianSimilarity = median (sims); report->medianPitchSemitones = median (dists);
        }
        return track;
    }

}
