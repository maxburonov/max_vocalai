#pragma once
// The resynthesis engines (stage 2). Two ways are built behind one interface and chosen by a blind A/B listening
// test: A = WORLD-type analysis / synthesis, B = PSOLA with the spectral envelope kept. No neural resynthesis.
#include "maxdsp/vocal/Signal.h"
#include <string>
#include <vector>

namespace maxdsp::vocal
{
    // Max Rebuild (2026-11-10, the user: "remake the badly sung places with the models - the letters and the timbre are
    // there"): per hop a timbre correction from a model of the singer's own voice - dB on a grid (0, gridHz, 2 gridHz,
    // ...), the model's envelope for this sound at this pitch minus the frame's own - taken in at `mix` (0 = the frame
    // as sung, 1 = rebuilt). Only the harmonic engine (C) uses it.
    struct TimbreTrack
    {
        double gridHz = 50.0;
        std::vector<float> mix;                     // per hop
        std::vector<std::vector<float>> db;         // per hop (empty where mix is 0)
        float correctionDb (size_t k, double hz) const;     // mix x the correction at hz (0 outside the track)
        // Max Voice (2026-11-10, 275): the other voice's pulse shape - per hop, per harmonic h (1..): re, im of where
        // its phase sits against h x the fundamental's (a unit vector scaled by how much its neighbours agree); empty =
        // the voice's own. And the residual (breath, the noise in the tone - what the harmonics leave) coloured by the same
        // correction, plus residualDb at mix 1: false = the residual stays the voice's own (Max Rebuild).
        std::vector<std::vector<float>> pulse;
        bool residualToo = false;
        float residualDb = 0.0f;
        std::vector<float> residualHopDb;           // per hop, at mix 1, on top of residualDb (Max Rebuild: the breath brought down)
    };

    struct PitchEdit
    {
        double hopSeconds = 0.005;          // frame k is at k * hopSeconds
        std::vector<double> sourceHz;       // per hop: the analysed F0 (0 = unvoiced)
        std::vector<double> shiftCents;     // per hop: how far to move the pitch (0 = untouched)
        std::vector<double> formantCents;   // per hop: formant shift (0 = keep the voice's own)
        std::vector<double> gainDb;         // per hop: level change
        std::vector<bool> protect;          // per hop: consonants / sibilants - left as they are
        const TimbreTrack* timbre = nullptr;   // Max Rebuild (above); null = the voice's own timbre

        bool isIdentity() const;
    };

    class PitchShifter
    {
    public:
        virtual ~PitchShifter() = default;
        virtual std::string name() const = 0;
        virtual Signal render (const Signal& input, const PitchEdit& edit) = 0;
        // several channels moved together: the timing (pitch marks) comes from `guide` (e.g. the mono mix), so the
        // channels stay in phase with each other
        virtual std::vector<Signal> renderChannels (const Signal& guide, const std::vector<Signal>& channels, const PitchEdit& edit)
        {
            (void) guide;
            std::vector<Signal> out;
            for (auto& c : channels) out.push_back (render (c, edit));
            return out;
        }
    };

    // passes the audio through untouched
    class BypassShifter : public PitchShifter
    {
    public:
        std::string name() const override { return "bypass"; }
        Signal render (const Signal& input, const PitchEdit&) override { return input; }
    };

    // Path B: TD-PSOLA (time-domain pitch-synchronous overlap-add; Moulines & Charpentier 1990, a published method).
    // The voice is cut into grains two periods long, centred on its glottal pulses ("pitch marks"); each grain carries
    // the vocal tract's response, i.e. the spectral envelope, so placing the same grains closer together (higher) or
    // further apart (lower) moves the pitch and keeps the formants. A formant shift resamples the grains themselves.
    // Unvoiced and protected parts pass through unchanged (the grains then sum back to the input exactly).
    class PsolaShifter : public PitchShifter
    {
    public:
        struct Params
        {
            double lowpassHz = 1200.0;      // the pulses are searched on a smoothed copy of the signal
            double searchShare = 0.3;       // +- this share of a period around the predicted next pulse
            double unvoicedStepSeconds = 0.005;
            double minHz = 50.0, maxHz = 1600.0;
            double lowerWiden = 1.0;        // a lower pitch spaces the grains apart: grains up to this x longer (measured: 1 is best)
            double lowerShrinkPower = 0.5;  // ... and shorter, x ratio^this: a long grain carries the old period along (measured)
            double edgeFadeSeconds = 0.006; // where moved grains meet unchanged ones: a crossfade to the input itself (no edge click)
            bool followShape = true;        // 2026-12-14: a mark follows the last period's shape (not the loudest peak)
            double shapeMinCorr = 0.6;      // ... when the periods are this alike; below it the peak search as before
        };
        PsolaShifter() = default;
        explicit PsolaShifter (Params p) : params (p) {}

        std::string name() const override { return "B: PSOLA"; }
        Signal render (const Signal& input, const PitchEdit& edit) override;
        std::vector<Signal> renderChannels (const Signal& guide, const std::vector<Signal>& channels, const PitchEdit& edit) override;

        // the analysis pitch marks (sample positions) for a signal: one per period where voiced, every
        // unvoicedStepSeconds where not; first at 0, last at the final sample
        std::vector<double> pitchMarks (const Signal& guide, const PitchEdit& edit) const;

    private:
        Params params;
        Signal renderWithMarks (const Signal& input, const std::vector<double>& marks, const std::vector<bool>& voicedMark, const PitchEdit& edit) const;
    };

    // Path A: a WORLD-type vocoder - our own implementation of published methods (Morise et al.: CheapTrick
    // spectral envelope 2015, band aperiodicity in the spirit of D4C 2016, the WORLD pulse + noise synthesis 2016;
    // no code from the WORLD library). The voice is described every hop by its F0 (the edit's), a smooth spectral
    // envelope (pitch-adaptive window, smoothing over one harmonic spacing, cepstral liftering) and how noisy each band
    // is; it is then rebuilt from minimum-phase pulses at the NEW pitch plus shaped noise, so the envelope (the vowel,
    // the formants) stays where it was. Only the moved parts are rebuilt (with short crossfades); everything else is
    // the input bit for bit, as in path B.
    class WorldShifter : public PitchShifter
    {
    public:
        struct Params
        {
            double floorHz = 71.0;          // the lowest F0 the analysis window is made for
            double q1 = -0.15;              // CheapTrick's compensation lifter
            double unvoicedHz = 500.0;      // the window for frames without F0
            double marginSeconds = 0.03;    // a moved part is rebuilt this much wider on each side
            double fadeSeconds = 0.01;      // crossfade between the input and the rebuilt part
            unsigned seed = 1;              // the noise (the same for every channel: they stay together)
            double noise = 1.0;             // x the aperiodicity (tests: 0 = pulses only)
        };
        WorldShifter() = default;
        explicit WorldShifter (Params p) : params (p) {}

        std::string name() const override { return "A: WORLD-type"; }
        Signal render (const Signal& input, const PitchEdit& edit) override;

        // one frame's analysis (tests, tools): the envelope (power) and the aperiodicity (0..1) per bin of an
        // fftSize-point spectrum, at sample `centre` with F0 `hz` (0 = unvoiced)
        struct Frame { std::vector<double> envelope, aperiodicity; size_t fftSize = 0; };
        Frame analyseFrame (const Signal& input, long centre, double hz) const;

    private:
        Params params;
    };

    // Path C (2026-11-09, the user's "study the spectral side"): a harmonic + residual model - our own code from the
    // published sinusoidal / harmonic-plus-noise literature (McAulay & Quatieri 1986: sinusoids with cubic phase
    // between frames; Serra 1989 and Stylianou 1996: the harmonics taken out, the rest - breath, consonants, noise -
    // left as the residual). Every 5 ms the voice's harmonics are measured at the analysed F0 (amplitude and phase,
    // a three-period window); the output is the input plus (moved harmonics - measured harmonics): the residual is
    // never touched, so breath and consonants cannot crackle. The moved harmonics sit at the new F0, their amplitudes
    // read off the measured ones' envelope (the formants stay), their phases keep the voice's own pulse shape (each
    // harmonic's phase relative to the fundamental's). Unmoved parts are the input bit for bit.
    class HarmonicShifter : public PitchShifter
    {
    public:
        struct Params
        {
            double periods = 3.0;           // analysis window, in periods of the F0
            double maxHz = 16000.0;         // the highest harmonic modelled (above: the residual)
            double refine = 0.015;          // the F0 is refined per frame within +-1.5 % (the strongest harmonics)
            // the residual (what the harmonics do not explain: breath, and their own modelling error, about -22 dB on a
            // real voice) moved along with PSOLA: left at the old pitch it sounds as a second, unmoved voice under the
            // moved one - hollow, "out of a pipe" (the user, 2026-11-10)
            bool shiftResidual = true;       // (the user preferred it: B2 / A2, 2026-11-10)
            // v14, against crackles (each measured on the user's two songs, docs/match_reference.md):
            int edgeHops = 3;               // the change fades out over this many frames past a voicing edge (0 = v13)
            bool tractPhase = true;         // a moved harmonic takes the tract's (minimum) phase of the place it comes to
            bool fadeEdges = true;          // a touched stretch meets the untouched input through a short fade
            bool asSung = true;             // where nothing is asked after a moved stretch, the output is the input itself,
                                            // samples as they are, at the delay the move left (under half a period) - not
                                            // the harmonics built again (HarmonicShifter.cpp, "as sung"; 2026-12-10)
            bool splitSteps = false;        // tracker slips inside a voiced stretch not moved (sanitised()): measured
                                            // worse (new edges in the middle of the voice), research switch only
        };
        HarmonicShifter() = default;
        explicit HarmonicShifter (Params p) : params (p) {}

        std::string name() const override { return "C: harmonic + residual"; }
        Signal render (const Signal& input, const PitchEdit& edit) override;
        std::vector<Signal> renderChannels (const Signal& guide, const std::vector<Signal>& channels, const PitchEdit& edit) override;

        // (tests) how much of a voiced signal the harmonics explain: residual energy / input energy over voiced frames, dB
        double residualDb (const Signal& input, const PitchEdit& edit);

    private:
        Params params;
    };
}
