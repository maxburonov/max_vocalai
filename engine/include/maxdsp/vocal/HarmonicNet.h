#pragma once
// MaxF0: our own small neural pitch model (stage 2c). Trained by us, on our synthetic voices (mspitch_synth), with
// our own trainer (tools/mspitch_train) - no outside model or weights.
//
// Idea: a pitch shows up in a log-frequency spectrum as a pattern (energy at f0, 2 f0, 3 f0 ...; none at 1.5 f0 if
// f0 is right, energy at 0.5 f0 if f0 is really an octave lower). The pattern is the same at every pitch, so ONE tiny
// network looks at every candidate pitch with the same weights (like a learned harmonic sum):
//   - log spectrum, 60 bins per octave (20 cents), C1 (32.7 Hz) .. 8.4 kHz, each frame's peak = 0 dB, 80 dB range
//   - for candidate bin b: the spectrum at b + 60 log2(h) for h = 0.5, 1, 1.5, 2, 2.5, 3, 4, 5, 6, 8, each with its
//     neighbours +-2 bins = 50 numbers
//   - an MLP 50 -> 32 -> 16 -> 1 (ReLU) gives the candidate's score; a softmax over the candidates (55 - 1600 Hz) is
//     the pitch posterior; the pitch = the posterior-weighted mean around the best bin (finer than 20 cents)
// The voicing decision stays pYIN's (measured in stage 1); the model replaces the pitch choice, and a Viterbi pass
// over its posteriors keeps the track smooth. "Hybrid" = the model chooses, pYIN's finer value is kept when the two
// agree within 60 cents.
#include "maxdsp/vocal/PYin.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace maxdsp::vocal
{
    struct LogSpectrum
    {
        static constexpr int binsPerOctave = 60;
        static constexpr double fminHz = 32.703195662574829;       // C1
        static constexpr int bins = 480;                           // 8 octaves
        double hopSeconds = 0.005;
        int frames = 0;
        std::vector<float> data;                                   // [frames x bins], -1 .. 0 (0 = the frame's peak)
        const float* frame (int f) const { return data.data() + (size_t) f * bins; }
        static double binToCents (double b) { return 2400.0 + b * 1200.0 / binsPerOctave; }   // C1 = 2400 c
        static double centsToBin (double c) { return (c - 2400.0) * binsPerOctave / 1200.0; }
    };

    // frame k at k * hopSeconds (the same hops as PYin), a 2048-point window at 44.1 kHz (46 ms; scaled with the rate)
    LogSpectrum logSpectrum (const Signal& signal, double hopSeconds = 0.005);

    class HarmonicNet
    {
    public:
        static constexpr int context = 2;                          // neighbours on each side
        static constexpr int nHarm = 10;
        static constexpr int inputs = nHarm * (2 * context + 1);   // 50
        static constexpr int h1 = 32, h2 = 16;
        static const double harmonicSet[nHarm];
        static int harmonicShift (int i);                          // bins: round (60 log2 h)

        // candidates: 55 Hz .. 1600 Hz
        int candLo = 0, candHi = 0;
        int candidates() const { return candHi - candLo + 1; }

        std::vector<float> W1, B1, W2, B2, W3; float B3 = 0.0f;
        std::string version = "maxf0-s-1";
        std::string trainedOn;                                     // a line about the training data and result
        double voicingAssist = 0.0;                                // the measured threshold for neuralTrack's assist (0 = off)

        HarmonicNet();
        void init (uint32_t seed);
        int parameters() const;

        // the 50 inputs of candidate bin b of one frame
        void features (const float* frame, int b, float* x) const;
        // the scores (logits) of every candidate of one frame
        void logits (const float* frame, float* out) const;
        // the pitch of one frame from its logits: cents, and the posterior of the best bin's neighbourhood
        static double pitchFromLogits (const float* logits, int n, int candLo, double* confidence = nullptr);

        bool save (const std::string& path) const;
        // the same network as an ONNX graph (Gemm / Relu, opset 13): input "x" [N x 50] = the features of N
        // candidates, output "y" [N x 1] = their scores; for ONNX Runtime + CoreML
        bool exportOnnx (const std::string& path) const;
        bool load (const std::string& path, std::string* error = nullptr);
        // the trained weights built into the program (ml/src/MaxF0Weights.cpp, written by mspitch_train)
        bool loadBuiltIn();
        // the C++ source of loadBuiltIn() for these weights
        std::string builtInSource() const;
    };

    // training (used by tools/mspitch_train and the tests): one Adam step on a batch of frames
    struct TrainFrame { std::vector<float> spectrum; double cents = 0.0; };
    class HarmonicNetTrainer
    {
    public:
        explicit HarmonicNetTrainer (HarmonicNet& net, uint32_t seed = 1);
        double learningRate = 1e-3, sigmaBins = 1.0;
        int negatives = 48;                                        // random far candidates per frame (sampled softmax)
        int threads = 2;
        // returns the mean cross-entropy of the batch
        double step (const std::vector<const TrainFrame*>& batch);
    private:
        HarmonicNet& net;
        std::vector<float> m, v;                                   // Adam moments (all parameters in one row)
        long t = 0;
        uint32_t rngState;
    };

    // a whole track: pYIN's voicing and frames; the pitch from the model (with a Viterbi pass); hybrid = keep pYIN's
    // value where the two agree within 60 cents
    enum class NeuralMode { model, hybrid };
    F0Track neuralTrack (const Signal& signal, const HarmonicNet& net, NeuralMode mode = NeuralMode::hybrid, const PYinParams& params = {});
    // the same from a pYIN track already made (saves the second pYIN run)
    // voicingAssist > 0: a frame pYIN calls unvoiced (but louder than -50 dB) counts as voiced when the model puts at
    // least this much of its posterior within +-2 bins of one pitch (measured: see mspitch_train eval)
    // progress: 0..1, return false to stop (then pYIN's track comes back unchanged)
    F0Track neuralTrack (const Signal& signal, const F0Track& pyinTrack, const HarmonicNet& net, NeuralMode mode = NeuralMode::hybrid,
                         double voicingAssist = 0.0, const std::function<bool (double)>& progress = {});
}
