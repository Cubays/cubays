#pragma once
// Pure part of the core service cubays.exp.global: what the tempo points, time signatures and chords of a song are after a
// write, which of Cubase's objects have to go and which are new, chord names, and the passes of an arranger chain. No Cubase,
// no Windows calls; exercised by loader/selftest/service_global_selftest.cpp. Positions are quarter notes.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <cubays/service_global.h>
#include "service_arrange_logic.h"

namespace cucu::service::global::logic {

using arrange::logic::Verdict;
using arrange::logic::refuse;

constexpr double kTick = 1.0 / 480;        // the gap between two points that meet at a border
constexpr double kSame = kTick / 100;      // positions this near are the same

enum class After { Keep, Hold, Raw };
std::optional<After> afterOf(int after);   // CuGlbAfter

// [from, to) as asked, inside a project that ends at `end`; `to` may lie behind the end and then means it.
struct Range { double from = 0, to = 0, end = 0; };

// ------------------------------------------------------------------ in the caller's edit, or alone
// `step` is a call of the caller's edit. Only without one the call stands alone: an edit that was refused before still counts.
template <class Step, class Alone>
int inEditOrAlone(Step&& step, Alone&& alone)
{
    const int answer = step();
    return answer == CU_ARR_NO_EDIT ? alone() : answer;
}

// ------------------------------------------------------------------ the track of a kind
// The track to read and write: `active`, the one Cubase itself writes to (markers only), if it is among the project's tracks,
// else the first of its kind there. Every project has an active Marker track, but one that is in no track list shows nowhere.
template <class IsKind>
void* trackOf(const std::vector<void*>& tracks, void* active, IsKind&& isKind)
{
    void* first = nullptr;
    for (void* track : tracks) {
        if (active && track == active) return active;
        if (!first && isKind(track)) first = track;
    }
    return first;
}

// ------------------------------------------------------------------ tempo
struct TempoPoint {
    double ppq = 0, bpm = 0;
    bool   ramp = false;                   // from the point before to this one
};
using Tempo = std::vector<TempoPoint>;     // by position; the first one is at 0 and always there
double tempoAt(const Tempo& all, double ppq);
struct Limits { double min = 1, max = 300; };
// All points of the song after the write. The first one has the place and the index it had.
Verdict writeTempo(const Tempo& old, const Range& range, const std::vector<TempoPoint>& points, After after, const Limits& limits, Tempo& out);
bool sameBpm(double a, double b);          // Cubase keeps the length of a beat as a float

// ------------------------------------------------------------------ time signature
struct Signature { int64_t bar = 0; int num = 4, den = 4; };     // bar 0 is the first of the project, always there
using Signatures = std::vector<Signature>;
Signature signatureAt(const Signatures& all, int64_t bar);
// `bars` 0: up to the next one.
Verdict writeSignature(const Signatures& old, int64_t bar, int64_t bars, int num, int den, Signatures& out);

// ------------------------------------------------------------------ chords
struct Chord {
    double   ppq = 0;
    int      root = 0, bass = 0;           // 0..11
    uint32_t notes = 0;                    // CuGlbChord.notes
};
using Chords = std::vector<Chord>;
constexpr uint32_t kAllNotes = 0x7FF;
Verdict writeChords(const Chords& old, const Range& range, const Chords& chords, After after, Chords& out);
bool parseChord(std::string_view text, Chord& out);

// ------------------------------------------------------------------ from one list to the other
// Which objects go and what is new: whatever is the same in both lists stays as it is. For tempo and signature the first one
// is never in here: `first` says that its value changes.
struct Changes {
    std::vector<size_t> remove;            // of the old list
    std::vector<size_t> insert;            // of the new one
    bool first = false;
    bool none() const { return remove.empty() && insert.empty() && !first; }
};
Changes changesOf(const Tempo& old, const Tempo& now);
Changes changesOf(const Signatures& old, const Signatures& now);
Changes changesOf(const Chords& old, const Chords& now);
bool same(const TempoPoint& a, const TempoPoint& b);
bool same(const Signature& a, const Signature& b);
bool same(const Chord& a, const Chord& b);
// The first index at which what was read back is not what it should be; -1: all is.
template <class T> int differenceOf(const std::vector<T>& wanted, const std::vector<T>& read)
{
    for (size_t i = 0; i < wanted.size() || i < read.size(); ++i)
        if (i >= wanted.size() || i >= read.size() || !same(wanted[i], read[i])) return static_cast<int>(i);
    return -1;
}

// ------------------------------------------------------------------ arranger
struct Section { double start = 0, end = 0; std::string name; };
struct Nth { int nth = 1, of = 1; };
std::vector<Nth> nthOfName(const std::vector<std::string>& names);
struct Entry { int section = -1; int times = 1; double part = 0; };   // `part`: a last pass of only this much of it, 0: none
std::vector<CuGlbChainStep> stepsOf(const std::vector<Entry>& entries, const std::vector<Section>& sections);

} // namespace cucu::service::global::logic
