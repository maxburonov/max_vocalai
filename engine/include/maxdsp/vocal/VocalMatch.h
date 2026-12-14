#pragma once
// Match to Reference: a sung vocal tuned toward a reference vocal (another singer, a demo, a guide) - note by note,
// and smart: only the notes the singer meant as the reference's note but sang out of tune are moved. Notes sung
// another way on purpose (another note held steadily, a run, a harmony line, another octave) stay as they are.
//
// How (all our own code):
//   1. both voices: pitch with our F0 tracker (pYIN + the MaxF0 net), the vocal split into notes
//   2. the two performances lined up in time: DTW over the sound (mean-normalised cepstra: the words), the level
//      changes (onsets) and the pitch class - so another tempo or loose timing is fine
//   3. the key, the reference's tuning (it need not be A=440) and an octave between the singers
//   4. every note described by features (how far off, whether the distance is a whole interval, whether the phrase
//      keeps the same distance - a harmony -, whether the reference holds one note while the vocal runs, ...) and
//      a small trained model says how likely the difference is a mistake, on purpose, or a harmony line
//   5. a mistake moves toward the reference's note centre, a harmony toward the nearest note of the key; only the
//      note's centre moves, so the vibrato, the slides and the breaths stay the singer's own
//   6. rendered with the formant-keeping PSOLA shifter (the voice keeps its own colour)
#include "maxdsp/vocal/Notes.h"
#include "maxdsp/vocal/PitchShifter.h"
#include "maxdsp/vocal/Signal.h"
#include <array>
#include <cmath>
#include <limits>
#include <functional>
#include <string>
#include <vector>

namespace maxdsp::vocal
{
    enum class MatchDecision { tuned, kept, harmony, inTune, noReference };
    const char* decisionName (MatchDecision d);

    struct MatchSettings
    {
        double amount = 1.0;            // 0..1: how far toward the target centre (1 = onto it; user 2026-11-09: clean, no falsh)
        double ownWay = 0.35;            // 0..1: how easily a difference counts as "on purpose" (higher = keeps more)
        double inTuneCents = 8.0;       // closer than this already counts as in tune
        bool exact = false;             // (2026-12-14, the user: "100% atrofida bir xil qilib ber reference bilan") every note the
                                        // reference sings goes to its note, Follow from 3 c, no revert to the singer's figure, no Leave
        bool tuneHarmonies = true;      // a harmony line is tuned to the key (off: kept like any other own note)
        bool tuneOwnNotes = true;       // a note sung another way on purpose keeps its note but is put in tune (the
                                        // nearest semitone in the reference's tuning): no falsh anywhere
        double nola = 1.0;              // 0..1: in the reference's ornaments (nola, melisma, trills) its pitch shape is
                                        // taken over, lined up on the pitch itself; the singer's fine detail stays on top
        double steady = 0.4;            // 0..1: the slow wander inside a note (sagging, drifting) taken out; the vibrato
                                        // and the note's way in (scoop) and out stay (0.8: the user's second song, steady
                                        // 200 ms more than 15 c off the scale 19.9 % -> 11.3 % at 0.8, but the user
                                        // heard 0.4 as more natural, 2026-11-10: 0.4)
        bool keepFormants = true;       // the voice keeps its colour (off: the formants move with the pitch)
        int engine = 2;                 // the voice rebuilt by: 0 = PSOLA, 1 = the WORLD-type vocoder, 2 = harmonic + residual
                                        // (2 measured cleanest on the user's song: 7 new impulses against PSOLA's 21)
        int timing = 0;                 // note starts toward the reference's: 0 = off, 1 = gentle (half way), 2 = tight
        bool timingLocal = false;       // Timing between two files that share no timeline (the online service): a note's
                                        // lateness is counted against the notes around it (+-5 s), not against the clock
        double expression = 0.7;        // 0..1: the reference's musicality taken over - its fine pitch movement inside the
                                        // notes (vibrato, scoops, falls, the way into a note) in place of the singer's,
                                        // and its dynamics (how each note and phrase swells and falls, relative to its
                                        // phrase; at most +-6 dB). 0 = the singer's own (user, 2026-11-10: "muzikalnost")
        // Repair (2026-11-23): places the check found, fixed in a second render - kind 0: the shift there moved by `cents` (a held note
        // off the scale), kind 1: the shift smoothed over t0..t1 (a crackle where it changed fast). Null = none.
        struct Patch { double t0 = 0.0, t1 = 0.0, cents = 0.0; int kind = 0; };
        const std::vector<Patch>* patches = nullptr;
        double glide = 0.0;             // 0..1: a note-to-note step is never made faster than the singer's own (user 2026-11-23: the
                                        // reference's fast steps in a melisma sounded robot on the singer's slower voice); 0 = off
        double expressionPitch = 0.3;  // the pitch part of Expression on its own (-1 = the same as expression); the
                                        // reference's vibrato in full on a held note sounded shaky (user, 2026-11-10)
        const TimbreTrack* timbre = nullptr;     // Max Rebuild: the badly sung places rebuilt from a model of the
                                                // singer's own voice (PitchShifter.h); null = off
        bool onScale = true;            // a tuned note goes onto the song's degree nearest the reference's note (the
                                        // reference's own small deviations and the alignment's smear left out: no falsh);
                                        // off = exactly the reference's note centre
        double scaleToleranceCents = 6.0;   // a held note that matches the reference but sits further than this from the
                                        // song's degree is put on the degree (0 = left as sung, as in v13); listeners let
                                        // about 10 c pass (docs/match_reference_study.md)
        double scaleCapCents = 45.0;     // ... up to this far (v14 part 6: 35 left notes both voices sing 36-45 c off the scale as
                                        // they were - the user heard falsh left, 2026-11-23 04:18)
        bool tuneByKey = true;          // a note where the reference is silent is cleaned by the song's key (off: left as sung)
        double noRefStrength = 0.9;     // how far a STEADY note moves toward the song's grid when there is no reference (1 = onto it)
        double noRefUnsteadyStrength = 0.6;   // ... a sliding / wobbling one (spread above noRefUnsteadyAboveCents)
        double noRefSteadyBelowCents = 20.0, noRefUnsteadyAboveCents = 70.0;   // linear in between
                                        // The user's three Melodyne-cleaned songs (2026-12-11): steady notes moved 0.9-1.1 of the way, unsteady
                                        // ones 0.35-0.7. Parameters picked on two songs and tested on the third each way: median distance of the
                                        // note to his 7.0 -> 6.0, 9.8 -> 9.0, 10.0 -> 9.4 c against a constant 0.85
        bool partOrnaments = true;      // an ornament covering part of a note is taken over where the singer sings it too
        double driftCapCents = 5.0;     // the slow wander left inside a note after Steady is held to about this (0 = off)
        double follow = 0.0;            // 0..1 (the online service: 1): after the note-by-note tuning and the ornaments, wherever
                                        // the render's line is still more than a listener lets pass (12-30 c) from the
                                        // reference's line over the lined-up time it goes onto that line - runs, turns and
                                        // ways into a note sung another way, short notes "kept"; a held note's own vibrato
                                        // stays (VocalMatch.cpp, "Follow"). 0 = off (Max Studio: the singer's own way stays)
        double leaveCents = 0.0;        // what is good as sung stays untouched, bit for bit (VocalMatch.cpp, "Leave"): a note
                                        // of which all the tuning asks less than this in its middle (twice this in 90 %
                                        // of its frames), a stretch of 60 ms+ that asks under half of it, and a wander
                                        // inside it. 0 = off (the DAW); the online service 12 / 18 (natural)
        bool centreNotes = false;       // every note that is tuned (not one kept on purpose) has its middle put exactly on its
                                        // target (VocalMatch.cpp, "Centre"); the online service: on (user 2026-12-11)
        double centreLeaveCents = 5.0;  // with centreNotes, a whole note is left as sung only when its middle is this close
        std::vector<double>* followLineOut = nullptr;   // (research) per hop the line Follow heads for (cents, 0 = none)
        bool toReferenceKey = false;    // the vocal sings in another key than the reference (MatchAnalysis::keyShiftCents):
                                        // off = it keeps its own key (the beat it was sung to) and follows the reference
                                        // moved by that much; on = the whole vocal is moved into the reference's key
    };

    // what the model looks at for one note (also written by the training tool)
    struct NoteFeatures
    {
        static constexpr int count = 11;
        std::array<double, count> v {};
        static const char* name (int i);
    };

    struct MatchNote
    {
        Note note;                      // the vocal's note (frames into MatchAnalysis::user)
        double userCents = 0.0;         // the note's centre
        double spreadCents = 0.0;       // how unsteady the note is: the standard deviation of its line, 40 ms in from each end
        double refCents = 0.0;          // the reference's centre over the same (lined up) time, in the vocal's octave
        double harmonyCents = 0.0;      // the nearest note of the key (what a harmony note is tuned to)
        double ownCents = 0.0;          // the nearest semitone in the reference's tuning (what an own note is tuned to)
        double refDegreeCents = 0.0;    // what a mistake is tuned to: the song's degree nearest the reference's centre when
                                        // that is within 40 c of one (the alignment smears a centre across a slide or the
                                        // next note: on the user's second song 23 tuned notes came out 25-45 c off the
                                        // scale while the reference itself sings within 4 c of it), else the centre
        double refVoiced = 0.0;         // share of the lined-up time where the reference sings
        int refNotes = 0;               // how many reference notes the lined-up time covers
        NoteFeatures features;
        std::array<double, 3> prob {};  // the model: mistake, on purpose, harmony
        MatchDecision decision = MatchDecision::noReference;
        bool userChoice = false;        // the user switched it by hand (tuned <-> kept): decide() leaves it
        double manualCents = std::numeric_limits<double>::quiet_NaN();   // dragged by hand to this centre (NaN = not)
        double targetCents = 0.0;       // where the centre goes (with MatchSettings::amount)
        double vibrato = 1.0;           // the editor: keep this much of the note's own wiggle around its line (1 = all, 0 = flat)
        double drift = 1.0;             // the editor: keep this much of the note's slow drift (its 150 ms line off its centre; 0 = held level)
        double formantShift = 0.0;      // the editor: the note's timbre moved by hand, cents (+ brighter)
        double gain = 0.0;              // the editor: the note's level moved by hand, dB
        double shiftCents() const { return targetCents - userCents; }
    };

    struct MatchAnalysis
    {
        F0Track user, ref;
        std::vector<double> refFrameOfUser;   // per user frame: the lined-up reference frame (fractional)
        // (2026-12-14, the user's spec: "if alignment confidence is low, attempt realignment; preserve the original if it
        // stays insufficient") per user frame: 1 = the reference could not be lined up there with confidence - not moved
        std::vector<char> alignUnsure;
        double realignedSeconds = 0.0, unsureSeconds = 0.0;
        bool sharedTimeline = false;          // the two takes run on one timeline (the same song over the same backing)
        double sharedOffsetFrames = 0.0;      // ... and the reference runs this many frames after the vocal
        std::vector<MatchNote> notes;
        struct ManualRegion { double t0 = 0.0, t1 = 0.0, cents = 0.0; };  // the editor: a part moved by hand (a piece of a
        std::vector<ManualRegion> manualRegions;                          // note cut out and nudged), cents on top of the shift
        double octaveCents = 0.0;             // the vocal sits this far from the reference: octaves + keyShiftCents
        double keyShiftCents = 0.0;           // the vocal is in another key: this many cents (whole semitones, within an
                                              // octave) from the reference's, the whole song long (0 = the same key)
        double tuningCents = 0.0;             // the reference's tuning against A=440 (-50 .. +50), plus keyShiftCents
        double placeShiftCents = 0.0;         // added to the targets read on the vocal's own tuning (no reference: the assumed grid's offset)
        int keyRoot = 0;                      // 0 = C
        bool keyMinor = false;
        std::array<bool, 12> scale {};        // pitch classes of the key: the ones the reference really sings (learned), else the key's
        std::vector<double> degrees;          // the song's degrees learned from the reference (cents within the octave, C = 0)
        bool scaleLearned = false;            // scale taken from the reference's notes (enough sung notes), not from the key profile
        bool keyFromSong = false;             // ... and the key's name is the backing track's (MatchExtras::song)
        bool keyFromVocal = false;            // the reference has under 5 s of voice: the key and scale are the vocal's own
        double alignCost = 0.0;               // mean DTW cost per step (lower = the two takes resemble each other)
        // where the reference's sample 0 sits in the vocal's time (seconds; e.g. -3 when the reference was read from
        // 3 s before the clip); NaN = the two have no common timeline (a file), so Timing is not offered
        double refStartInVocal = std::numeric_limits<double>::quiet_NaN();
        // the reference's ornaments in the vocal's time: per vocal frame the reference's pitch there (cents, NaN =
        // not in an ornament), lined up on the pitch shape; and the stretches (first, last frame) it covers
        std::vector<double> ornament;
        std::vector<std::pair<int, int>> ornamentSpans;
        int ornamentsKept = 0;                // stretches where the vocal sings something else on purpose (left alone)
        std::vector<double> userFillHz;       // per vocal frame: a neural pitch where ours hears no voice (0 = none)
        bool timingAvailable() const { return ! std::isnan (refStartInVocal); }
        std::string keyName() const;
    };

    // what the neural models of the app add (all optional): per-frame content features of each take (what is sung -
    // the words - without the voice: a speaker-independent self-supervised speech model), which line the two takes up
    // across two different singers, and a neural pitch track of each take
    struct ContentFeatures
    {
        double frameSeconds = 0.02;          // one row per frame
        int dim = 0;
        std::vector<float> data;             // rows x dim
        int rows() const { return dim > 0 ? (int) (data.size() / (size_t) dim) : 0; }
    };
    struct MatchExtras
    {
        const ContentFeatures* vocalContent = nullptr;
        const ContentFeatures* referenceContent = nullptr;
        // a neural pitch track (Hz per frame, 0 = unvoiced; RMVPE in the app): it replaces our tracker's pitch where both
        // hear a voice (the voicing stays ours). Measured: a vocal under reverb and a backing, 90th percentile error
        // 24-29 c against our 49-80 c (tools/vocalmatch, 2026-11-10); dry takes: about the same
        const std::vector<double>* vocalNeuralHz = nullptr;
        const std::vector<double>* referenceNeuralHz = nullptr;
        // the vocal's neural pitch used only where our tracker hears no voice: so "Move to the reference's key" moves
        // every sung bit (the independent test found 0.8 s of short sung stretches left in the old key)
        const std::vector<double>* vocalFillHz = nullptr;
        double neuralHopSeconds = 0.01;
        // (research, user 2026-12-12 07:29: "let RMVPE do all of the hearing") true: the neural tracks above replace ours
        // completely - pitch AND voicing (a frame is voiced where the neural track has a pitch); our loudness stays
        bool neuralReplaces = false;
        // the song's key and tuning read from its backing track (Max Guide, maxdsp/KeyFinder.h). Used when there is no
        // reference to read them from (MatchAnalysis::keyFromVocal): the tuning always - a vocal is cleaned onto the
        // track's pitch, not onto its own average - and the key when the finder is sure enough (confidence 0.15)
        struct Song { bool valid = false; int root = 0; bool minor = false; double tuningCents = 0.0; double confidence = 0.0;
                     // true = no track was heard: tuningCents (A=440 = 0) is only assumed. The notes are told apart on the vocal's
                     // own tuning (a singer 26 c flat all song still means the semitone below) and then PLACED on the assumed grid
                     // (MatchAnalysis::placeShiftCents). User's three Melodyne-cleaned songs, 2026-12-11: all sit on A=440
                     bool assumed = false; };
        Song song;
    };
    // our track with the neural pitch put in (see MatchExtras); a sure octave disagreement keeps ours
    F0Track withNeuralPitch (const F0Track& ours, const std::vector<double>& hz, double hopSeconds, int* changedFrames = nullptr);

    // the analysis (slow part: the pitch of both voices + the alignment). progress: 0..1, return false to stop.
    MatchAnalysis analyseMatch (const Signal& vocal, const Signal& reference, const std::function<bool (double)>& progress = {},
                                const MatchExtras& extras = {});

    // the decisions and targets from the probabilities and the settings (fast: call it when a control moves)
    void decideMatch (MatchAnalysis& a, const MatchSettings& s);

    // a note switched by hand: tuned <-> kept
    void toggleMatchNote (MatchAnalysis& a, int index, const MatchSettings& s);

    // a note dragged by hand to a centre (cents; 2026-11-10, the user: "can I bring it to the tone I want?") - it goes
    // exactly there, whatever How far says; clearMatchNoteTarget gives it back to the match
    void setMatchNoteTarget (MatchAnalysis& a, int index, double cents, const MatchSettings& s);
    void clearMatchNoteTarget (MatchAnalysis& a, int index, const MatchSettings& s);
    // the editor's "back to the voice, cleaned" (user 2026-12-11 20:17): the note leaves the reference alone - the singer's
    // own line as sung (no Follow, no Steady, no ornaments), only its middle put on the singer's own nearest semitone
    void setMatchNoteOwn (MatchAnalysis& a, int index, const MatchSettings& s);
    // the editor's extra moves (no re-deciding needed): keep part of a note's wiggle (0..1), move its timbre / level
    void setMatchNoteVibrato (MatchAnalysis& a, int index, double keep);
    void setMatchNoteDrift (MatchAnalysis& a, int index, double keep);
    void setMatchNoteFormant (MatchAnalysis& a, int index, double cents);
    void setMatchNoteGain (MatchAnalysis& a, int index, double db);
    // a part of the song moved by hand (a piece cut out of a note and nudged): cents on top, over t0..t1. Replaces any
    // region with the same bounds (within 20 ms); cents 0 with clear = true removes it.
    void setMatchRegion (MatchAnalysis& a, double t0, double t1, double cents, bool clear = false);

    // the pitch edit for the shifter (per 5 ms hop) and the render
    PitchEdit matchEdit (const MatchAnalysis& a, const MatchSettings& s);
    // the level change per vocal frame (dB) for MatchSettings::expression: the reference's dynamics
    std::vector<double> matchDynamics (const MatchAnalysis& a, const MatchSettings& s);
    Signal renderMatch (const Signal& vocal, const MatchAnalysis& a, const MatchSettings& s);
    // every channel of the vocal (`guide` = their mono mix, the analysed signal): the pitch, then the timing
    std::vector<Signal> renderMatchChannels (const Signal& guide, const std::vector<Signal>& channels, const MatchAnalysis& a, const MatchSettings& s);
    // the same for a stretch only (the live preview: a note moved is heard at once). The stretch is widened to the
    // nearest pauses (unvoiced) up to 2 s each side, so the shifters start and end where the whole render does too -
    // the result splices into a whole render without a seam. Returns the channels from `*from` (seconds) on.
    // Not with Timing (it moves time): then the whole render is needed.
    std::vector<Signal> renderMatchRegion (const Signal& guide, const std::vector<Signal>& channels, const MatchAnalysis& a,
                                           const MatchSettings& s, double t0, double t1, double* from);

    // Timing: the note starts that move (input seconds -> output seconds), with the reference's start they head for
    struct TimingAnchor { double from = 0.0, to = 0.0, refStart = 0.0; int note = -1; };
    std::vector<TimingAnchor> matchTiming (const MatchAnalysis& a, const MatchSettings& s, double lengthSeconds);
    // a time warp of the same length: output time -> input time through the anchors (linear between them), done with
    // WSOLA on `guide` (25 ms windows, +-6 ms search); every channel takes the guide's grain positions, so they stay together
    // the same anchors plus one for the consonant before each moved note, so the consonant moves whole with its vowel
    std::vector<TimingAnchor> keepConsonants (const MatchAnalysis& a, const std::vector<TimingAnchor>& anchors);
    std::vector<Signal> timeWarp (const Signal& guide, const std::vector<Signal>& channels, const std::vector<TimingAnchor>& anchors, const F0Track* track = nullptr);
    // with the vocal's track the time goes into the steady parts of vowels (and silence); consonants and voicing edges are played at speed 1

    // How close a take is to the reference's line: the share of the hops (the vocal, the reference at the lined-up time
    // and the take all voiced) whose pitch is within `withinCents` of the reference's there, in the vocal's octave and
    // key - a tracker's octave slip folded out. `takeCents`: the take's own pitch per hop of the analysis (0 = unvoiced),
    // on the vocal's timeline (a render without Timing); before = the vocal itself, the same hops.
    struct MatchAccuracy { double before = 0.0, after = 0.0; int hops = 0; };
    MatchAccuracy matchAccuracy (const MatchAnalysis& a, const std::vector<double>& takeCents, double withinCents = 25.0);

    // The check's "robot" marks sorted out with the reference at hand (MatchCheck knows only the vocal and the render): a
    // step the render makes faster than the singer did is no fault when the reference makes that step as fast - it is
    // the reference's own way into the note, which is what was asked for. A mark stays only when the render's step is
    // also clearly faster than the reference's own there (under 0.6 of its time, the alignment's local tempo counted
    // in) or the reference has no step there at all. Returns how many marks were taken off.
    struct MatchCheck;
    int dropReferenceSteps (MatchCheck& check, const MatchAnalysis& a);

    // the tracker's stray frames taken out of a pitch track (octave slips folded back, pieces at the tracker's floor and
    // lone blips unvoiced, short holes inside the voice bridged); analyseMatch does it to both voices. Returns the
    // number of frames changed.
    int repairTrack (F0Track& track);

    // the pieces, for the tests and the training tool
    NoteFeatures noteFeatures (const MatchAnalysis& a, int index);
    std::array<double, 3> noteModel (const NoteFeatures& f);
    std::vector<double> alignTakes (const Signal& vocal, const F0Track& vt, const Signal& reference, const F0Track& rt, double* meanCost = nullptr,
                                    const ContentFeatures* vocalContent = nullptr, const ContentFeatures* referenceContent = nullptr);
}
