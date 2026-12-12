#pragma once
// Learning from the user's hand corrections (user 2026-12-12 08:01: "learn from the places I correct and get smarter").
//   The server keeps every correction the user makes in the editor as a case: what the note was like (the features
//   below, written by maxmatch_job into curves.json as "notes_x") and what the user did with it (the rule). Before a new
//   job the server writes the cases into the job folder as learned.txt, one per line:
//       x0 x1 x2 x3 x4 x5 <rule> <k>      rule: own (left as sung) | ref (onto the reference's note)
//                                               | sung (onto the semitone nearest to what was sung) | rel (target + k semitones)
//   maxmatch_job and maxmatch_edit read it after the notes are decided and before anything is rendered: a note whose
//   nearest cases (within distance 0.6, at least 3 of them) agree on one rule (75 % and more) gets that rule, as if the
//   user had done it by hand. The note is then marked "learned" (the editor can undo it like any hand edit).
#include "maxdsp/vocal/VocalMatch.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace maxlearn
{
    using namespace maxdsp::vocal;

    struct Case { std::array<double, 6> x {}; std::string rule; int k = 0; };

    // the note as the cases see it (cents / 100 = semitones; the decision weighs most: a tuned note is not a kept one)
    inline std::array<double, 6> features (const MatchAnalysis& a, int i)
    {
        const auto& m = a.notes[(size_t) i];
        const double dur = std::max (0.02, m.note.end - m.note.start);
        double dec = -2.0;
        if (m.decision == MatchDecision::tuned) dec = 2.0;
        else if (m.decision == MatchDecision::inTune) dec = 1.0;
        else if (m.decision == MatchDecision::kept) dec = 0.0;
        const double ref = m.refCents != 0.0 ? m.refCents : m.userCents;
        return { (m.targetCents - m.userCents) / 100.0, (ref - m.userCents) / 100.0, (ref - m.targetCents) / 100.0,
                 std::log2 (dur / 0.2), m.spreadCents / 50.0, dec };
    }

    inline std::vector<Case> load (const std::string& path)
    {
        std::vector<Case> out;
        std::ifstream f (path);
        std::string line;
        while (std::getline (f, line))
        {
            std::istringstream in (line);
            Case c;
            bool ok = true;
            for (auto& v : c.x) if (! (in >> v)) ok = false;
            if (! ok || ! (in >> c.rule)) continue;
            in >> c.k;
            if (c.rule == "own" || c.rule == "ref" || c.rule == "sung" || c.rule == "rel") out.push_back (c);
        }
        return out;
    }

    // the semitone grid of the song (a note's own target sits on it) nearest to `cents`
    inline double onGrid (double cents, double gridOf)
    {
        const double off = gridOf - 100.0 * std::round (gridOf / 100.0);
        return off + 100.0 * std::round ((cents - off) / 100.0);
    }

    // Applies the cases to the notes not touched by hand. Returns the indices of the notes it changed.
    inline std::vector<int> apply (MatchAnalysis& a, const MatchSettings& s, const std::vector<Case>& cases)
    {
        std::vector<int> changed;
        if (cases.size() < 3) return changed;
        for (int i = 0; i < (int) a.notes.size(); ++i)
        {
            auto& m = a.notes[(size_t) i];
            if (m.userChoice || ! std::isnan (m.manualCents)) continue;
            if (m.decision == MatchDecision::noReference || m.decision == MatchDecision::harmony) continue;
            const auto x = features (a, i);
            std::vector<std::pair<double, const Case*>> near;
            for (auto& c : cases)
            {
                double d = 0;
                for (size_t q = 0; q < x.size(); ++q) { const double w = q == 5 ? 2.0 : 1.0; d += w * (x[q] - c.x[q]) * (x[q] - c.x[q]); }
                d = std::sqrt (d);
                if (d <= 0.6) near.push_back ({ d, &c });     // (a first run: three quite different corrections reached five other notes at 1.0)
            }
            if (near.size() < 3) continue;
            std::sort (near.begin(), near.end(), [] (auto& p, auto& q) { return p.first < q.first; });
            if (near.size() > 7) near.resize (7);
            std::map<std::pair<std::string, int>, int> votes;
            for (auto& [d, c] : near) ++votes[{ c->rule, c->rule == "rel" ? c->k : 0 }];
            auto best = std::max_element (votes.begin(), votes.end(), [] (auto& p, auto& q) { return p.second < q.second; });
            if (best->second < 3 || best->second * 4 < (int) near.size() * 3) continue;
            const auto& rule = best->first.first;
            const int k = best->first.second;
            if (rule == "own")
            {
                if (m.decision == MatchDecision::kept) continue;
                setMatchNoteOwn (a, i, s);
                changed.push_back (i);
                continue;
            }
            double want = m.targetCents;
            if (rule == "ref") want = onGrid (m.refCents != 0.0 ? m.refCents : m.targetCents, m.targetCents);
            else if (rule == "sung") want = onGrid (m.userCents, m.targetCents);
            else if (rule == "rel") want = m.targetCents + 100.0 * k;
            if (std::abs (want - m.targetCents) < 40.0) continue;
            setMatchNoteTarget (a, i, want, s);
            changed.push_back (i);
        }
        return changed;
    }
}
