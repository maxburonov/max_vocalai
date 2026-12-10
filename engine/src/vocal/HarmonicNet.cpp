#include "maxdsp/vocal/HarmonicNet.h"
#include "maxdsp/vocal/Units.h"
#include "pocketfft_hdronly.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <complex>
#include <fstream>
#include <numeric>
#include <random>
#include <thread>

namespace maxdsp::vocal
{
    // ------------------------------------------------------------------------------------------------ log spectrum
    LogSpectrum logSpectrum (const Signal& s, double hop)
    {
        LogSpectrum L;
        L.hopSeconds = hop;
        const double sr = s.sampleRate;
        const long n = (long) s.samples.size();
        L.frames = (int) std::floor ((double) n / sr / hop) + 1;
        L.data.assign ((size_t) L.frames * LogSpectrum::bins, -1.0f);
        if (n == 0) return L;
        size_t W = 1024; while ((double) W < 2048.0 * sr / 44100.0 * 0.75) W *= 2;     // ~46 ms
        const size_t N = W * 4;                                                         // zero-padded 4x
        const size_t nb = N / 2 + 1;
        std::vector<double> win (W), x (N, 0.0), mag (nb);
        for (size_t i = 0; i < W; ++i) win[i] = 0.5 - 0.5 * std::cos (2.0 * 3.141592653589793 * (double) i / (double) W);
        std::vector<std::complex<double>> X (nb);
        const pocketfft::shape_t shape { N };
        const pocketfft::stride_t st { sizeof (double) }, sc { sizeof (std::complex<double>) };
        const double binHz = sr / (double) N;
        // where each log bin reads the spectrum
        struct Read { double lo, hi; bool interp; };
        std::vector<Read> rd (LogSpectrum::bins);
        for (int k = 0; k < LogSpectrum::bins; ++k)
        {
            const double f = LogSpectrum::fminHz * std::exp2 ((double) k / LogSpectrum::binsPerOctave);
            const double lo = f * std::exp2 (-0.5 / LogSpectrum::binsPerOctave), hi = f * std::exp2 (0.5 / LogSpectrum::binsPerOctave);
            rd[(size_t) k] = { lo / binHz, hi / binHz, hi - lo < binHz };
        }
        std::vector<double> db (LogSpectrum::bins);
        for (int fr = 0; fr < L.frames; ++fr)
        {
            const long c = (long) std::lround ((double) fr * hop * sr), a = c - (long) W / 2;
            std::fill (x.begin(), x.end(), 0.0);
            double e = 0;
            for (size_t i = 0; i < W; ++i)
            {
                const long k = a + (long) i;
                const double v = k >= 0 && k < n ? s.samples[(size_t) k] : 0.0;
                x[i] = v * win[i]; e += v * v;
            }
            if (e < 1e-12) continue;                                  // silence: all -1
            pocketfft::r2c (shape, st, sc, 0, pocketfft::FORWARD, x.data(), X.data(), 1.0);
            for (size_t b = 0; b < nb; ++b) mag[b] = std::abs (X[b]);
            double mx = -1e9;
            for (int k = 0; k < LogSpectrum::bins; ++k)
            {
                const auto& r = rd[(size_t) k];
                double m = 0;
                if (r.hi >= (double) (nb - 1)) m = 0;
                else if (r.interp)
                {
                    const double p = 0.5 * (r.lo + r.hi);
                    const size_t i = (size_t) p; const double fr2 = p - (double) i;
                    m = mag[i] + (mag[i + 1] - mag[i]) * fr2;
                }
                else
                    for (size_t i = (size_t) std::ceil (r.lo); i <= (size_t) std::floor (r.hi); ++i) m = std::max (m, mag[i]);
                db[(size_t) k] = 20.0 * std::log10 (m + 1e-12);
                mx = std::max (mx, db[(size_t) k]);
            }
            float* out = L.data.data() + (size_t) fr * LogSpectrum::bins;
            for (int k = 0; k < LogSpectrum::bins; ++k) out[k] = (float) std::max (-1.0, (db[(size_t) k] - mx) / 80.0);
        }
        return L;
    }

    // ------------------------------------------------------------------------------------------------ the network
    const double HarmonicNet::harmonicSet[HarmonicNet::nHarm] = { 0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 4.0, 5.0, 6.0, 8.0 };

    int HarmonicNet::harmonicShift (int i)
    {
        return (int) std::lround (LogSpectrum::binsPerOctave * std::log2 (harmonicSet[i]));
    }

    HarmonicNet::HarmonicNet()
    {
        candLo = (int) std::floor (LogSpectrum::centsToBin (hzToCents (55.0)));
        candHi = (int) std::ceil (LogSpectrum::centsToBin (hzToCents (1600.0)));
        init (1);
    }

    void HarmonicNet::init (uint32_t seed)
    {
        std::mt19937 rng (seed);
        auto he = [&rng] (std::vector<float>& w, size_t n, int fanIn)
        {
            std::normal_distribution<float> g (0.0f, std::sqrt (2.0f / (float) fanIn));
            w.resize (n); for (auto& x : w) x = g (rng);
        };
        he (W1, (size_t) h1 * inputs, inputs); B1.assign (h1, 0.0f);
        he (W2, (size_t) h2 * h1, h1);         B2.assign (h2, 0.0f);
        he (W3, (size_t) h2, h2);              B3 = 0.0f;
    }

    int HarmonicNet::parameters() const { return (int) (W1.size() + B1.size() + W2.size() + B2.size() + W3.size() + 1); }

    void HarmonicNet::features (const float* frame, int b, float* x) const
    {
        int q = 0;
        for (int i = 0; i < nHarm; ++i)
        {
            const int s = harmonicShift (i);
            for (int o = -context; o <= context; ++o)
            {
                const int idx = b + s + o;
                x[q++] = idx >= 0 && idx < LogSpectrum::bins ? frame[idx] : -1.0f;
            }
        }
    }

    namespace
    {
        // one candidate through the MLP; keeps the activations when asked (training)
        inline float mlp (const HarmonicNet& n, const float* x, float* z1 = nullptr, float* z2 = nullptr)
        {
            float a1[HarmonicNet::h1], a2[HarmonicNet::h2];
            for (int j = 0; j < HarmonicNet::h1; ++j)
            {
                const float* w = n.W1.data() + (size_t) j * HarmonicNet::inputs;
                float s = n.B1[(size_t) j];
                for (int i = 0; i < HarmonicNet::inputs; ++i) s += w[i] * x[i];
                if (z1 != nullptr) z1[j] = s;
                a1[j] = s > 0 ? s : 0.0f;
            }
            float y = n.B3;
            for (int j = 0; j < HarmonicNet::h2; ++j)
            {
                const float* w = n.W2.data() + (size_t) j * HarmonicNet::h1;
                float s = n.B2[(size_t) j];
                for (int i = 0; i < HarmonicNet::h1; ++i) s += w[i] * a1[i];
                if (z2 != nullptr) z2[j] = s;
                a2[j] = s > 0 ? s : 0.0f;
                y += n.W3[(size_t) j] * a2[j];
            }
            return y;
        }
    }

    void HarmonicNet::logits (const float* frame, float* out) const
    {
        // the same sums as mlp(), ordered so the compiler can use vector instructions without reordering any
        // addition (input-major, the weights transposed): about 3x faster, bit-identical results are not needed
        // but the tests check the difference stays below 1e-4
        float w1t[inputs][h1], w2t[h1][h2];
        for (int j = 0; j < h1; ++j) for (int i = 0; i < inputs; ++i) w1t[i][j] = W1[(size_t) j * inputs + (size_t) i];
        for (int j = 0; j < h2; ++j) for (int i = 0; i < h1; ++i) w2t[i][j] = W2[(size_t) j * h1 + (size_t) i];
        float x[inputs];
        for (int b = candLo; b <= candHi; ++b)
        {
            features (frame, b, x);
            float z1[h1], z2[h2];
            for (int j = 0; j < h1; ++j) z1[j] = B1[(size_t) j];
            for (int i = 0; i < inputs; ++i) { const float xi = x[i]; for (int j = 0; j < h1; ++j) z1[j] += w1t[i][j] * xi; }
            for (int j = 0; j < h2; ++j) z2[j] = B2[(size_t) j];
            for (int i = 0; i < h1; ++i) { const float a = z1[i] > 0 ? z1[i] : 0.0f; for (int j = 0; j < h2; ++j) z2[j] += w2t[i][j] * a; }
            float y = B3;
            for (int j = 0; j < h2; ++j) y += W3[(size_t) j] * (z2[j] > 0 ? z2[j] : 0.0f);
            out[b - candLo] = y;
        }
    }

    double HarmonicNet::pitchFromLogits (const float* lg, int n, int candLo, double* confidence)
    {
        const float mx = *std::max_element (lg, lg + n);
        std::vector<double> p ((size_t) n);
        double sum = 0;
        for (int i = 0; i < n; ++i) { p[(size_t) i] = std::exp ((double) (lg[i] - mx)); sum += p[(size_t) i]; }
        const int j = (int) (std::max_element (lg, lg + n) - lg);
        double w = 0, wb = 0;
        for (int k = std::max (0, j - 2); k <= std::min (n - 1, j + 2); ++k) { w += p[(size_t) k]; wb += p[(size_t) k] * k; }
        if (confidence != nullptr) *confidence = w / sum;
        return LogSpectrum::binToCents (candLo + wb / w);
    }

    bool HarmonicNet::save (const std::string& path) const
    {
        nlohmann::json j;
        j["format"] = "mspitch-model"; j["model"] = "harmonic-net"; j["version"] = version; j["trainedOn"] = trainedOn;
        j["inputs"] = inputs; j["h1"] = h1; j["h2"] = h2; j["candLo"] = candLo; j["candHi"] = candHi;
        j["voicingAssist"] = voicingAssist; j["W1"] = W1; j["B1"] = B1; j["W2"] = W2; j["B2"] = B2; j["W3"] = W3; j["B3"] = B3;
        std::ofstream f (path);
        if (! f) return false;
        f << j.dump();
        return (bool) f;
    }

    std::string HarmonicNet::builtInSource() const
    {
        std::string o = "// MaxF0 weights, written by mspitch_train (do not edit): " + version + "\n// " + trainedOn + "\n"
                        "#include \"mspitch/ml/HarmonicNet.h\"\n\nnamespace maxdsp::vocal\n{\n    namespace\n    {\n";
        auto arr = [&o] (const char* name, const std::vector<float>& v)
        {
            o += std::string ("        const float ") + name + "[] = {";
            char b[40];
            for (size_t i = 0; i < v.size(); ++i) { std::snprintf (b, sizeof b, "%s%.9g", i % 8 == 0 ? "\n            " : " ", (double) v[i]); o += b; if (i + 1 < v.size()) o += ","; }
            o += " };\n";
        };
        arr ("w1", W1); arr ("b1", B1); arr ("w2", W2); arr ("b2", B2); arr ("w3", W3);
        char b[200];
        std::snprintf (b, sizeof b, "        const float b3 = %.9g;\n    }\n\n    bool HarmonicNet::loadBuiltIn()\n    {\n", (double) B3);
        o += b;
        o += "        W1.assign (std::begin (w1), std::end (w1)); B1.assign (std::begin (b1), std::end (b1));\n"
             "        W2.assign (std::begin (w2), std::end (w2)); B2.assign (std::begin (b2), std::end (b2));\n"
             "        W3.assign (std::begin (w3), std::end (w3)); B3 = b3;\n";
        std::snprintf (b, sizeof b, "        candLo = %d; candHi = %d; voicingAssist = %.3f;\n", candLo, candHi, voicingAssist);
        o += b;
        o += "        version = \"" + version + "\";\n        trainedOn = \"" + trainedOn + "\";\n"
             "        return W1.size() == (size_t) h1 * inputs && W2.size() == (size_t) h2 * h1 && W3.size() == (size_t) h2;\n    }\n}\n";
        return o;
    }

    // ---- ONNX: a tiny protobuf writer (only what the graph needs)
    namespace
    {
        struct Pb
        {
            std::string b;
            void varint (uint64_t v) { while (v >= 0x80) { b.push_back ((char) (v | 0x80)); v >>= 7; } b.push_back ((char) v); }
            void key (int field, int wire) { varint ((uint64_t) (field << 3 | wire)); }
            void i64 (int field, int64_t v) { key (field, 0); varint ((uint64_t) v); }
            void bytes (int field, const std::string& v) { key (field, 2); varint (v.size()); b += v; }
            void msg (int field, const Pb& m) { bytes (field, m.b); }
        };
        Pb tensor (const std::string& name, const std::vector<int64_t>& dims, const float* data, size_t n)
        {
            Pb t;
            for (auto d : dims) t.i64 (1, d);
            t.i64 (2, 1);                                   // FLOAT
            t.bytes (8, name);
            t.bytes (9, std::string ((const char*) data, n * sizeof (float)));    // raw_data (little endian)
            return t;
        }
        Pb valueInfo (const std::string& name, const std::string& dim0, int64_t dim1)
        {
            Pb d0; d0.bytes (2, dim0);                      // a named (free) first dimension
            Pb d1; d1.i64 (1, dim1);
            Pb shape; shape.msg (1, d0); shape.msg (1, d1);
            Pb tt; tt.i64 (1, 1); tt.msg (2, shape);
            Pb type; type.msg (1, tt);
            Pb v; v.bytes (1, name); v.msg (2, type);
            return v;
        }
        Pb node (const std::string& op, const std::vector<std::string>& in, const std::string& out, bool transB)
        {
            Pb n;
            for (auto& i : in) n.bytes (1, i);
            n.bytes (2, out); n.bytes (3, out + "_node"); n.bytes (4, op);
            if (transB) { Pb a; a.bytes (1, "transB"); a.i64 (3, 1); a.i64 (20, 2); n.msg (5, a); }
            return n;
        }
    }

    bool HarmonicNet::exportOnnx (const std::string& path) const
    {
        Pb g;
        g.msg (1, node ("Gemm", { "x", "W1", "B1" }, "z1", true));
        g.msg (1, node ("Relu", { "z1" }, "a1", false));
        g.msg (1, node ("Gemm", { "a1", "W2", "B2" }, "z2", true));
        g.msg (1, node ("Relu", { "z2" }, "a2", false));
        g.msg (1, node ("Gemm", { "a2", "W3", "B3" }, "y", true));
        g.bytes (2, "maxf0");
        g.msg (5, tensor ("W1", { h1, inputs }, W1.data(), W1.size()));
        g.msg (5, tensor ("B1", { h1 }, B1.data(), B1.size()));
        g.msg (5, tensor ("W2", { h2, h1 }, W2.data(), W2.size()));
        g.msg (5, tensor ("B2", { h2 }, B2.data(), B2.size()));
        g.msg (5, tensor ("W3", { 1, h2 }, W3.data(), W3.size()));
        g.msg (5, tensor ("B3", { 1 }, &B3, 1));
        g.msg (11, valueInfo ("x", "N", inputs));
        g.msg (12, valueInfo ("y", "N", 1));
        Pb opset; opset.bytes (1, ""); opset.i64 (2, 13);
        Pb m;
        m.i64 (1, 8);                                       // IR version 8
        m.bytes (2, "mspitch"); m.bytes (3, version);
        m.msg (7, g);
        m.msg (8, opset);
        std::ofstream f (path, std::ios::binary);
        if (! f) return false;
        f.write (m.b.data(), (std::streamsize) m.b.size());
        return (bool) f;
    }

    bool HarmonicNet::load (const std::string& path, std::string* error)
    {
        std::ifstream f (path);
        if (! f) { if (error) *error = "cannot open " + path; return false; }
        auto j = nlohmann::json::parse (f, nullptr, false);
        if (j.is_discarded() || j.value ("format", std::string()) != "mspitch-model" || j.value ("model", std::string()) != "harmonic-net"
            || j.value ("inputs", 0) != inputs || j.value ("h1", 0) != h1 || j.value ("h2", 0) != h2)
        { if (error) *error = "not a harmonic-net model of this shape"; return false; }
        W1 = j["W1"].get<std::vector<float>>(); B1 = j["B1"].get<std::vector<float>>();
        W2 = j["W2"].get<std::vector<float>>(); B2 = j["B2"].get<std::vector<float>>();
        W3 = j["W3"].get<std::vector<float>>(); B3 = j["B3"].get<float>();
        candLo = j["candLo"]; candHi = j["candHi"];
        version = j.value ("version", version); trainedOn = j.value ("trainedOn", std::string());
        voicingAssist = j.value ("voicingAssist", 0.0);
        if (W1.size() != (size_t) h1 * inputs || W2.size() != (size_t) h2 * h1 || W3.size() != (size_t) h2) { if (error) *error = "weights of the wrong size"; return false; }
        return true;
    }

    // ------------------------------------------------------------------------------------------------ training
    HarmonicNetTrainer::HarmonicNetTrainer (HarmonicNet& n, uint32_t seed) : net (n), rngState (seed * 2654435761u + 1u)
    {
        m.assign ((size_t) net.parameters(), 0.0f); v = m;
    }

    double HarmonicNetTrainer::step (const std::vector<const TrainFrame*>& batch)
    {
        const size_t P = (size_t) net.parameters();
        const int T = std::max (1, threads);
        std::vector<std::vector<float>> grads ((size_t) T, std::vector<float> (P, 0.0f));
        std::vector<double> losses ((size_t) T, 0.0);
        const int C = net.candidates();
        std::vector<uint32_t> seeds ((size_t) T);
        for (auto& s : seeds) { rngState = rngState * 1664525u + 1013904223u; s = rngState; }

        auto work = [&] (int ti)
        {
            auto& g = grads[(size_t) ti];
            float* gW1 = g.data(); float* gB1 = gW1 + net.W1.size(); float* gW2 = gB1 + net.B1.size(); float* gB2 = gW2 + net.W2.size();
            float* gW3 = gB2 + net.B2.size(); float* gB3 = gW3 + net.W3.size();
            std::mt19937 rng (seeds[(size_t) ti]);
            std::uniform_int_distribution<int> any (0, C - 1);
            std::vector<int> S; std::vector<float> X, Z1, Z2, lg; std::vector<double> q;
            for (size_t bi = (size_t) ti; bi < batch.size(); bi += (size_t) T)
            {
                const auto& fr = *batch[bi];
                const double tb = LogSpectrum::centsToBin (fr.cents) - net.candLo;
                // the candidates looked at: around the answer, its octave / fifth relatives, and random others
                S.clear();
                const int r = (int) std::lround (tb);
                for (int d = -8; d <= 8; ++d) S.push_back (r + d);
                for (double h : { 0.5, 2.0, 1.0 / 3.0, 3.0, 1.5, 2.0 / 3.0, 0.25, 4.0 })
                {
                    const int c = (int) std::lround (tb + LogSpectrum::binsPerOctave * std::log2 (h));
                    for (int d = -2; d <= 2; ++d) S.push_back (c + d);
                }
                for (int k = 0; k < negatives; ++k) S.push_back (any (rng));
                S.erase (std::remove_if (S.begin(), S.end(), [C] (int c) { return c < 0 || c >= C; }), S.end());
                std::sort (S.begin(), S.end()); S.erase (std::unique (S.begin(), S.end()), S.end());
                const size_t n = S.size();
                X.resize (n * HarmonicNet::inputs); Z1.resize (n * HarmonicNet::h1); Z2.resize (n * HarmonicNet::h2); lg.resize (n); q.resize (n);
                float mx = -1e30f;
                for (size_t i = 0; i < n; ++i)
                {
                    net.features (fr.spectrum.data(), S[i] + net.candLo, X.data() + i * HarmonicNet::inputs);
                    lg[i] = mlp (net, X.data() + i * HarmonicNet::inputs, Z1.data() + i * HarmonicNet::h1, Z2.data() + i * HarmonicNet::h2);
                    mx = std::max (mx, lg[i]);
                }
                double sp = 0, sq = 0;
                std::vector<double> p (n);
                for (size_t i = 0; i < n; ++i)
                {
                    p[i] = std::exp ((double) (lg[i] - mx)); sp += p[i];
                    const double d = (S[i] - tb) / sigmaBins; q[i] = std::exp (-0.5 * d * d); sq += q[i];
                }
                double loss = 0;
                for (size_t i = 0; i < n; ++i)
                {
                    p[i] /= sp; q[i] /= std::max (1e-12, sq);
                    if (q[i] > 1e-12) loss -= q[i] * std::log (std::max (1e-12, p[i]));
                }
                losses[(size_t) ti] += loss;
                // back through the MLP, every candidate
                for (size_t i = 0; i < n; ++i)
                {
                    const float dy = (float) (p[i] - q[i]) / (float) batch.size();
                    if (std::abs (dy) < 1e-9f) continue;
                    const float* x = X.data() + i * HarmonicNet::inputs; const float* z1 = Z1.data() + i * HarmonicNet::h1; const float* z2 = Z2.data() + i * HarmonicNet::h2;
                    float a1[HarmonicNet::h1], dz1[HarmonicNet::h1] = {};
                    for (int j = 0; j < HarmonicNet::h1; ++j) a1[j] = z1[j] > 0 ? z1[j] : 0.0f;
                    *gB3 += dy;
                    for (int j = 0; j < HarmonicNet::h2; ++j)
                    {
                        const float a2 = z2[j] > 0 ? z2[j] : 0.0f;
                        gW3[j] += dy * a2;
                        if (z2[j] <= 0) continue;
                        const float dz2 = dy * net.W3[(size_t) j];
                        gB2[j] += dz2;
                        float* gw = gW2 + (size_t) j * HarmonicNet::h1; const float* w = net.W2.data() + (size_t) j * HarmonicNet::h1;
                        for (int k = 0; k < HarmonicNet::h1; ++k) { gw[k] += dz2 * a1[k]; dz1[k] += dz2 * w[k]; }
                    }
                    for (int k = 0; k < HarmonicNet::h1; ++k)
                    {
                        if (z1[k] <= 0) continue;
                        gB1[k] += dz1[k];
                        float* gw = gW1 + (size_t) k * HarmonicNet::inputs;
                        for (int ii = 0; ii < HarmonicNet::inputs; ++ii) gw[ii] += dz1[k] * x[ii];
                    }
                }
            }
        };
        std::vector<std::thread> th;
        for (int ti = 1; ti < T; ++ti) th.emplace_back (work, ti);
        work (0);
        for (auto& x : th) x.join();
        for (int ti = 1; ti < T; ++ti) for (size_t i = 0; i < P; ++i) grads[0][i] += grads[(size_t) ti][i];
        // Adam
        ++t;
        const float b1 = 0.9f, b2 = 0.999f, eps = 1e-8f;
        const float c1 = 1.0f - std::pow (b1, (float) t), c2 = 1.0f - std::pow (b2, (float) t);
        std::vector<float*> params;
        size_t off = 0;
        auto upd = [&] (float* w, size_t cnt)
        {
            for (size_t i = 0; i < cnt; ++i, ++off)
            {
                const float gr = grads[0][off];
                m[off] = b1 * m[off] + (1 - b1) * gr;
                v[off] = b2 * v[off] + (1 - b2) * gr * gr;
                w[i] -= (float) learningRate * (m[off] / c1) / (std::sqrt (v[off] / c2) + eps);
            }
        };
        upd (net.W1.data(), net.W1.size()); upd (net.B1.data(), net.B1.size()); upd (net.W2.data(), net.W2.size());
        upd (net.B2.data(), net.B2.size()); upd (net.W3.data(), net.W3.size()); upd (&net.B3, 1);
        return std::accumulate (losses.begin(), losses.end(), 0.0) / (double) std::max<size_t> (1, batch.size());
    }

    // ------------------------------------------------------------------------------------------------ tracking
    F0Track neuralTrack (const Signal& s, const HarmonicNet& net, NeuralMode mode, const PYinParams& params)
    {
        return neuralTrack (s, PYin (params).analyse (s), net, mode, 0.0);
    }

    F0Track neuralTrack (const Signal& s, const F0Track& py, const HarmonicNet& net, NeuralMode mode, double voicingAssist,
                         const std::function<bool (double)>& progress)
    {
        F0Track out = py;
        const auto L = logSpectrum (s, py.hopSeconds);
        const int C = net.candidates();
        const size_t nf = std::min (py.frames.size(), (size_t) L.frames);
        const double jump = 0.1;                      // nats per 20-cent bin of movement between frames
        const int maxJump = 30;                       // bins (600 cents) per frame; further = start again
        std::vector<float> lg ((size_t) C);
        std::vector<std::vector<float>> logp;         // per voiced frame of the current run
        std::vector<size_t> runFrames;
        std::vector<double> conf (nf, 0.0);                // the model's certainty per frame
        auto finishRun = [&]
        {
            if (runFrames.empty()) return;
            const size_t R = runFrames.size();
            std::vector<std::vector<int>> from (R, std::vector<int> ((size_t) C, -1));
            std::vector<double> score (logp[0].begin(), logp[0].end()), next ((size_t) C);
            for (size_t r = 1; r < R; ++r)
            {
                for (int j = 0; j < C; ++j)
                {
                    double best = -1e300; int arg = -1;
                    for (int k = std::max (0, j - maxJump); k <= std::min (C - 1, j + maxJump); ++k)
                    {
                        const double v = score[(size_t) k] - jump * std::abs (j - k);
                        if (v > best) { best = v; arg = k; }
                    }
                    // a bigger jump: from the best of the frame before, at a fixed price
                    const int kb = (int) (std::max_element (score.begin(), score.end()) - score.begin());
                    if (score[(size_t) kb] - jump * maxJump - 2.0 > best) { best = score[(size_t) kb] - jump * maxJump - 2.0; arg = kb; }
                    next[(size_t) j] = best + logp[r][(size_t) j];
                    from[r][(size_t) j] = arg;
                }
                score.swap (next);
            }
            int j = (int) (std::max_element (score.begin(), score.end()) - score.begin());
            for (size_t r = R; r-- > 0;)
            {
                const size_t f = runFrames[r];
                // the value: posterior-weighted around the chosen bin
                const auto& lp = logp[r];
                double w = 0, wb = 0;
                for (int k = std::max (0, j - 2); k <= std::min (C - 1, j + 2); ++k) { const double p = std::exp ((double) lp[(size_t) k]); w += p; wb += p * k; }
                double cents = LogSpectrum::binToCents (net.candLo + (w > 0 ? wb / w : j));
                if (mode == NeuralMode::hybrid && py.frames[f].voiced && std::abs (py.frames[f].cents - cents) < 60.0) cents = py.frames[f].cents;
                if (! py.frames[f].voiced)
                {   // voiced by the model only (voicing assist): marked less sure than pYIN's own
                    out.frames[f].voiced = true;
                    out.frames[f].voicedProb = conf[f];
                    out.frames[f].confidence = 0.6 * conf[f];
                }
                out.frames[f].cents = cents;
                out.frames[f].hz = centsToHz (cents);
                if (r > 0) j = from[r][(size_t) j];
            }
            runFrames.clear(); logp.clear();
        };
        for (size_t f = 0; f < nf; ++f)
        {
            // a frame pYIN calls unvoiced is looked at too when assisting (loud enough, the model sure enough)
            if (progress && f % 64 == 0 && ! progress ((double) f / (double) nf)) return py;
            const bool look = py.frames[f].voiced || (voicingAssist > 0.0 && py.frames[f].rmsDb > -50.0);
            if (! look) { finishRun(); continue; }
            net.logits (L.frame ((int) f), lg.data());
            const float mx = *std::max_element (lg.begin(), lg.end());
            double sum = 0; for (float x : lg) sum += std::exp ((double) (x - mx));
            const float lse = mx + (float) std::log (sum);
            const int jb = (int) (std::max_element (lg.begin(), lg.end()) - lg.begin());
            double peak = 0;
            for (int k = std::max (0, jb - 2); k <= std::min (C - 1, jb + 2); ++k) peak += std::exp ((double) (lg[(size_t) k] - lse));
            conf[f] = peak;
            if (! py.frames[f].voiced && peak < voicingAssist) { finishRun(); continue; }
            std::vector<float> lp ((size_t) C);
            for (int j = 0; j < C; ++j) lp[(size_t) j] = lg[(size_t) j] - lse;
            logp.push_back (std::move (lp)); runFrames.push_back (f);
        }
        finishRun();
        return out;
    }
}
