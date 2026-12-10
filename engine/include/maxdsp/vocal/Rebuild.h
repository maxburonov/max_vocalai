#pragma once
// Max Rebuild (2026-11-10): the badly sung places of a take rebuilt from the singer's own voice.
//
// The user: "remake the badly sung places with the models - the letters and the timbre are there". Every frame of the
// take is described by what is sung (content features: ContentVec, the RVC project's content model, layer 9) and by
// how the voice sounds there (the harmonics' envelope, measured as the harmonic engine measures it). A badly sung
// frame - a big pitch move, or a voice that does not hold the tone - gets the envelope of the take's own well sung
// frames that sing the same sound at about the frame's new pitch (k nearest neighbours by the content features; the
// technique of kNN-VC, Baas, van Niekerk, Kamper 2023, and of RVC's retrieval index, without a trained network),
// level-matched to the frame. The result is a TimbreTrack for the harmonic engine: the letters stay (the residual -
// consonants, breath - is the frame's own), the timbre is the singer's own as he sings that sound well at that pitch.
// Research tool and measurements: maxdsp/tools/vocalmatch/neural/rebuild.py, rebuild_check.py.
#include "maxdsp/vocal/PitchShifter.h"
#include "maxdsp/vocal/Signal.h"
#include "maxdsp/vocal/VocalMatch.h"
#include <utility>
#include <vector>

namespace maxdsp::vocal
{
    struct RebuildSettings
    {
        double moveFromCents = 40.0, moveFullCents = 120.0;    // a pitch move from 40 c starts the rebuild, 120 c is full
        double unsureFrom = 0.75, unsureFull = 0.40;            // the pitch tracker's confidence (RMVPE) while voiced
        double poolMoveCents = 30.0, poolConfidence = 0.85;     // well sung: moved less than this, tracker sure
        int neighbours = 4;
        double pitchWindowSemitones = 2.0;                      // the neighbours sung within this of the new pitch
        double notNearSeconds = 0.2;                            // not from around the frame itself
        double clipDb = 15.0;
        double gridHz = 50.0, maxHz = 16000.0;
        // 276 (the user: "the badly sung places" are what still sounds bad): a rough frame - much more noise in its tone
        // (strain, rasp, a crack) than the singer has on the same sound where he sings it well - is rebuilt too: from
        // roughFromDb over the neighbours' (full at roughFullDb); looked at when roughCandidateDb over the take's median
        bool rough = false;                                   // (276 in progress: on after the measurements pass)
        double roughCandidateDb = 8.0, roughFromDb = 6.0, roughFullDb = 12.0;
        // and in a rebuilt frame: the breath / noise in the tone coloured like the harmonics and brought down to the
        // neighbours' level (never up, at most residualClipDb), the pulse shape (each harmonic's phase against the
        // fundamental's) the neighbours'
        bool residual = false, pulse = false;           // the pulse: measured worse on the user's take (276) - research switch
        double residualClipDb = 18.0;
    };

    struct RebuildReport
    {
        size_t rebuiltFrames = 0, poolFrames = 0;
        std::vector<std::pair<double, double>> places;          // stretches over 150 ms rebuilt at more than half, s
        double medianSimilarity = 0.0;                          // the neighbours' content similarity (cosine)
        double medianPitchSemitones = 0.0;                      // the neighbours' pitch from the target
        size_t roughFrames = 0;                                 // frames found rough (276)
        double noiseMedianDb = 0.0;                             // the take's noise in the tone, median of the sure frames
    };

    // voice: the take (mono guide); edit: its pitch edit (sourceHz, shiftCents per hop); confidence: the pitch tracker's,
    // per hop of the edit (empty = all sure); content: the take's content features (VocalMatch.h). Frames left at mix 0 are untouched.
    TimbreTrack buildTimbre (const Signal& voice, const PitchEdit& edit, const std::vector<double>& confidence,
                             const ContentFeatures& content, const RebuildSettings& settings = {}, RebuildReport* report = nullptr);

    // Max Voice (2026-11-10, the user: "the reference's performance in the singer's own timbre - better than RVC, the
    // letters right, not heard as AI"): the timbre track that puts a take of the same song by the singer onto the
    // reference. Every voiced frame of the reference (`target`, its F0 per hop `targetHz`) gets the envelope the singer
    // has on the same sound (content features) at about the same pitch, from the singer's well sung frames (tracker sure,
    // `singerConf` > poolConfidence), level-matched to the reference frame - mix 1 (ramped in and out over 20 ms). The
    // harmonic engine then sings the reference with it: its pitch, timing, dynamics and consonants stay (the letters are
    // the reference's own), the voice's colour is the singer's. 275 (the user: "too much of the reference, like two voices
    // mixed"): the singer's pulse shape too (each harmonic's phase against the fundamental's, from the same neighbours),
    // and the residual inside the voiced tone (breath, noise) coloured the same way and set to the singer's level of it.
    TimbreTrack buildVoiceTimbre (const Signal& target, const std::vector<double>& targetHz, const ContentFeatures& targetContent,
                                  const Signal& singer, const std::vector<double>& singerHz, const std::vector<double>& singerConf,
                                  const ContentFeatures& singerContent, double hopSeconds = 0.005,
                                  const RebuildSettings& settings = {}, RebuildReport* report = nullptr);

    // the harmonics of one frame at f0 (amplitude per harmonic; Hann window `periods` long) - the harmonic engine's own
    // measurement
    std::vector<double> harmonicAmplitudes (const std::vector<float>& x, double sampleRate, long centre, double f0,
                                            double periods = 3.0, double maxHz = 16000.0);
    // the same with the phases (at the centre)
    void harmonicFrame (const std::vector<float>& x, double sampleRate, long centre, double f0, double periods, double maxHz,
                        std::vector<double>& amp, std::vector<double>& phase);
}
