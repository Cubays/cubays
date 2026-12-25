#pragma once
// cubays.exp.audio without Cubase: the numbers of an audio event and what an edit may make of them. Exercised by
// loader/selftest/service_audio_selftest.cpp.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>
#include <cubays/service_audio.h>
#include "service_arrange_logic.h"

namespace cucu::service::audio::logic {

using arrange::logic::Verdict;
using arrange::logic::refuse;

constexpr double kMinSeconds = 0.001;       // no event gets shorter than this
constexpr double kSameSeconds = 5e-5;       // two times this near are the same: Cubase keeps an event to a sample or to 1/1000 tick
constexpr double kSameFactor = 1e-6;
constexpr double kMaxDb = 24, kMinDb = -120;
constexpr double kMaxSemitones = 24;
constexpr double kMinStretch = 0.1, kMaxStretch = 10;   // of Cubase's Object Selection tool (Sizing Applies Time Stretch)

inline double roundTo(double v, double steps) { return std::round(v * steps) / steps; }

// ------------------------------------------------------------------ units
inline double dbOfGain(double gain) { return gain < 1e-6 ? CU_AUDIO_SILENCE_DB : roundTo(20 * std::log10(gain), 1e4); }
inline double gainOfDb(double db) { return db <= CU_AUDIO_SILENCE_DB ? 0.0 : std::pow(10.0, db / 20); }
inline double semitonesOf(double factor) { return factor > 0 ? roundTo(12 * std::log2(factor), 1e6) + 0.0 : 0.0; }
inline double factorOf(double semitones) { return std::pow(2.0, semitones / 12); }

// Times Cubase counts out can end a hair beside 0.
inline double tidy(double seconds) { return std::fabs(seconds) < 1e-9 ? 0.0 : seconds; }

// ------------------------------------------------------------------ an event as numbers, in seconds of the project
struct Event {
    double start = 0, end = 0;
    double offset = 0;            // of its start in the clip, stretched
    double clipLength = 0;        // of the whole clip, stretched
    double fadeIn = 0, fadeOut = 0;
    bool crossfadedIn = false, crossfadedOut = false;   // that fade is one of a crossfade: Cubase keeps it as long as the overlap
    double gain = 1;              // linear
    double pitch = 1, stretch = 1;
    double length() const { return end - start; }
    // How far the edges can go until the clip has no more sound.
    double earliest() const { return std::max(0.0, start - std::max(0.0, offset)); }
    double latest() const { return std::max(end, start - offset + clipLength); }
};

// The fades of an event that got shorter: both fit in, the fade in goes first.
inline void fitFades(Event& e)
{
    e.fadeIn = std::min(e.fadeIn, e.length());
    e.fadeOut = std::min(e.fadeOut, e.length() - e.fadeIn);
}

// How long an event is, in both units. At a place with another tempo it is not as long in one of them any more.
struct Length { double seconds = 0, quarters = 0; };
// bars: a clip in Musical Mode, or an audio part, which on a track with musical time base is as long as its bars, not its seconds.
inline bool keepsLength(const Length& is, const Length& was, bool bars)
{
    return std::fabs(is.seconds - was.seconds) <= kSameSeconds || (bars && std::fabs(is.quarters - was.quarters) <= 1.0 / 480);
}

// What the event is as long as, with the map of the tempo: toSeconds and toTicks.
template <class Map> Length lengthOf(Map& map, double start, double end)
{
    return { end - start, (map.toTicks(end) - map.toTicks(start)) / arrange::logic::kTicks };
}

// Where it ends once it starts at `start`, whose tempo can be another. bars: it keeps its quarter notes there, else its seconds.
template <class Map> double endFrom(Map& map, double start, const Length& length, bool bars)
{
    return bars ? map.toSeconds(map.toTicks(start) + length.quarters * arrange::logic::kTicks) : start + length.seconds;
}

// The event with new edges, or why not.
inline Verdict trimmed(Event& e, double start, double end, double projectEnd)
{
    if (!std::isfinite(start) || !std::isfinite(end)) return refuse(CU_ARR_BAD_ARG, -1, "a position is not a number");
    if (end - start < kMinSeconds) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the end is not after the start");
    if (start < -kSameSeconds || end > projectEnd + kSameSeconds) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the event would not be inside the project");
    if (start < e.earliest() - kSameSeconds) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the clip has no sound that early: %.4f s is the earliest start", e.earliest());
    if (end > e.latest() + kSameSeconds) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the clip has no sound that late: %.4f s is the last end", e.latest());
    start = std::max(start, e.earliest());
    end = std::min(end, e.latest());
    e.offset += start - e.start;
    e.start = start;
    e.end = end;
    fitFades(e);
    return {};
}

// Both fades at once: together they are not longer than the event.
inline Verdict checkFades(double fadeIn, double fadeOut, double length)
{
    if (!std::isfinite(fadeIn) || !std::isfinite(fadeOut)) return refuse(CU_ARR_BAD_ARG, -1, "the length of a fade is not a number");
    if (fadeIn < 0 || fadeOut < 0) return refuse(CU_ARR_OUT_OF_RANGE, -1, "a fade is not shorter than 0");
    if (fadeIn + fadeOut > length + kSameSeconds)
        return refuse(CU_ARR_OUT_OF_RANGE, -1, "the fades (%.4f and %.4f s) are longer than the event (%.4f s)", fadeIn, fadeOut, length);
    return {};
}

inline Verdict newGain(double& gain, double db, bool by)
{
    if (!std::isfinite(db)) return refuse(CU_ARR_BAD_ARG, -1, "the volume is not a number");
    if (by && gain > 0) db += 20 * std::log10(gain);
    else if (by) return {};                                     // -oo stays
    if (db != CU_AUDIO_SILENCE_DB && (db < kMinDb || db > kMaxDb + 1e-4))
        return refuse(CU_ARR_OUT_OF_RANGE, -1, "a volume of %.2f dB: it goes from %.0f to %.0f, or CU_AUDIO_SILENCE_DB", db, kMinDb, kMaxDb);
    gain = gainOfDb(std::min(db, kMaxDb));
    return {};
}

inline Verdict newPitch(double& factor, double semitones, bool by)
{
    if (!std::isfinite(semitones)) return refuse(CU_ARR_BAD_ARG, -1, "the pitch is not a number");
    if (by) semitones += semitonesOf(factor);
    if (std::fabs(semitones) > kMaxSemitones + 1e-6)
        return refuse(CU_ARR_OUT_OF_RANGE, -1, "a pitch of %.2f semitones: it goes from %.0f to %.0f", semitones, -kMaxSemitones, kMaxSemitones);
    factor = factorOf(std::clamp(semitones, -kMaxSemitones, kMaxSemitones));
    return {};
}

// `wanted`: the new stretch of the event. Its start stays, so do the lengths of its fades.
inline Verdict stretched(Event& e, double wanted, double projectEnd)
{
    if (!std::isfinite(wanted)) return refuse(CU_ARR_BAD_ARG, -1, "the stretch is not a number");
    if (wanted < kMinStretch * (1 - 1e-9) || wanted > kMaxStretch * (1 + 1e-9))
        return refuse(CU_ARR_OUT_OF_RANGE, -1, "the event would be %.3f times as long as in its clip: Cubase stretches from %.1f to %.0f", wanted, kMinStretch, kMaxStretch);
    const double r = wanted / e.stretch;
    if (e.start + e.length() * r > projectEnd + kSameSeconds) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the event would not be inside the project");
    e.end = e.start + e.length() * r;
    e.offset *= r;
    e.clipLength *= r;
    e.stretch = wanted;
    fitFades(e);
    return {};
}

// The overlap two events can be crossfaded over.
inline Verdict overlapOf(const Event& first, const Event& second, double& seconds)
{
    if (first.start > second.start) return refuse(CU_ARR_BAD_ARG, -1, "the first event starts after the second");
    seconds = first.end - second.start;
    if (seconds < kMinSeconds)
        return refuse(CU_AUDIO_NO_OVERLAP, -1, "the first event ends at %.4f s, the second starts at %.4f s: draw one of them out over the other before", first.end, second.start);
    if (first.end > second.end + kSameSeconds) return refuse(CU_AUDIO_NO_OVERLAP, -1, "the second event is inside of the first");
    if (Verdict v = checkFades(first.fadeIn, seconds, first.length()); !v.ok()) return v;
    return checkFades(seconds, second.fadeOut, second.length());
}

// Whether `at` can cut the event. before, after: the overlaps of its crossfades, 0: none.
inline Verdict checkCut(const Event& e, double at, double before, double after)
{
    if (!std::isfinite(at)) return refuse(CU_ARR_BAD_ARG, -1, "the position is not a number");
    if (at < e.start + kMinSeconds || at > e.end - kMinSeconds) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the position is not inside of the event");
    if ((before > 0 && at < e.start + before + kMinSeconds) || (after > 0 && at > e.end - after - kMinSeconds))
        return refuse(CU_AUDIO_IN_CROSSFADE, -1, "the position is inside of a crossfade");
    return {};
}

inline bool sameSeconds(double a, double b) { return std::fabs(a - b) <= kSameSeconds; }

// Where an event that was kept goes. `read`: what its numbers count to on the track now. That is right as long as the track counts as the
// one it was on: `seconds`, where it was, on a linear one; `atBars`, the seconds its bars are at now, on a musical one, and there the
// length can be either. A track that counts the other way reads another place out of the same numbers: then its bar, and with another
// length, which would go for all that is in a part too, not at all.
struct Range { double start = 0, end = 0; };
inline bool placeOfKept(const Range& read, const Range& seconds, const Range& atBars, double& start)
{
    start = sameSeconds(read.start, seconds.start) || sameSeconds(read.start, atBars.start) ? read.start : atBars.start;
    const double length = read.end - read.start;
    return sameSeconds(length, seconds.end - seconds.start) || sameSeconds(length, atBars.end - atBars.start);
}

inline bool sameFactor(double a, double b) { return std::fabs(a - b) <= kSameFactor * std::max(1.0, std::fabs(b)); }
// What of the event is not as it should be, for the text of a refusal; null: nothing.
inline const char* difference(const Event& is, const Event& should)
{
    if (!sameSeconds(is.start, should.start)) return "start";
    if (!sameSeconds(is.end, should.end)) return "end";
    if (!sameSeconds(is.offset, should.offset)) return "place of the sound";
    if (!should.crossfadedIn && !sameSeconds(is.fadeIn, should.fadeIn)) return "fade in";
    if (!should.crossfadedOut && !sameSeconds(is.fadeOut, should.fadeOut)) return "fade out";
    if (!sameFactor(is.gain, should.gain)) return "volume";
    if (!sameFactor(is.pitch, should.pitch)) return "pitch";
    if (!sameFactor(is.stretch, should.stretch)) return "stretch";
    return nullptr;
}

// ------------------------------------------------------------------ the clip: Sample Editor > Definition
constexpr double kMinClipBpm = 20, kMaxClipBpm = 500;       // what Cubase takes when the length in bars is typed in there

struct Definition {
    int32_t numerator = 0, denominator = 0;
    int32_t bars = 0, beats = 0;
    bool sliced = false;          // at its hitpoints: Cubase does not let it follow the tempo
};

inline bool sameTempo(double a, double b) { return std::fabs(a - b) <= 1e-3; }      // Cubase keeps a float
inline Verdict checkTempo(double bpm)
{
    if (bpm >= kMinClipBpm - 1e-3 && bpm <= kMaxClipBpm + 1e-3) return {};
    return refuse(CU_ARR_OUT_OF_RANGE, -1, "the tempo of the clip would be %.2f; Cubase takes %.0f to %.0f", bpm, kMinClipBpm, kMaxClipBpm);
}

// `want` against the clip as it is. What would open one of Cubase's message boxes is refused here.
inline Verdict checkClip(const CuAudioClipChange& want, bool musical, double bpm, const Definition& is)
{
    constexpr uint32_t kAll = CU_AUDIO_CLIP_MODE | CU_AUDIO_CLIP_BPM | CU_AUDIO_CLIP_SIGNATURE | CU_AUDIO_CLIP_LENGTH;
    const bool tempo = (want.fields & CU_AUDIO_CLIP_BPM) != 0, length = (want.fields & CU_AUDIO_CLIP_LENGTH) != 0;
    if (!want.fields || (want.fields & ~kAll)) return refuse(CU_ARR_BAD_ARG, -1, "fields 0x%x", want.fields);
    if (tempo && length) return refuse(CU_ARR_BAD_ARG, -1, "the tempo and the length in bars say the same: one of the two");
    if ((want.fields & CU_AUDIO_CLIP_MODE) && want.musical != 0 && want.musical != 1) return refuse(CU_ARR_BAD_ARG, -1, "musical is 0 or 1");
    if (want.fields & CU_AUDIO_CLIP_SIGNATURE) {
        const int32_t d = want.denominator;
        if (want.numerator < 1 || want.numerator > 64 || d < 1 || d > 64 || (d & (d - 1))) return refuse(CU_ARR_OUT_OF_RANGE, -1, "no time signature: %d/%d", want.numerator, d);
    }
    if (tempo)
        if (Verdict v = checkTempo(want.bpm); !v.ok()) return v;
    if (length) {
        const int32_t inBar = (want.fields & CU_AUDIO_CLIP_SIGNATURE) ? want.numerator : is.numerator;
        if (want.bars < 0 || want.bars > 9999 || want.beats < 0 || want.beats >= std::max(1, inBar) || want.bars + want.beats == 0)
            return refuse(CU_ARR_OUT_OF_RANGE, -1, "no length: %d bars and %d beats of %d", want.bars, want.beats, inBar);
    }
    if ((want.fields & CU_AUDIO_CLIP_MODE) && want.musical && !musical) {
        if (is.sliced) return refuse(CU_AUDIO_SLICED, -1, "the clip is cut into slices: Cubase does not let it follow the tempo");
        if (!tempo && !length && !(bpm > 0)) return refuse(CU_AUDIO_NO_TEMPO, -1, "Cubase has no tempo for the clip: set one with it");
    }
    return {};
}

// ------------------------------------------------------------------ the volume curve in an event, the shape of a fade
constexpr double kMinCurveDb = -60, kMaxCurveDb = 24;       // Cubase's own ends of it

struct VolumePoint {
    double seconds = 0, gain = 1;
    bool step = false, curved = false;
    float x = 0.5f, y = 0.5f, weight = 1;
};
struct ShapePoint { double x = 0, y = 0; };

inline VolumePoint pointOf(const CuAudioVolumePoint& p, double seconds)
{
    VolumePoint v{ seconds, gainOfDb(p.gainDb), (p.flags & CU_AUDIO_POINT_STEP) != 0, (p.flags & CU_AUDIO_POINT_CURVED) != 0 };
    if (v.curved) v.x = p.curveX, v.y = p.curveY, v.weight = p.curveWeight;
    return v;
}

inline Verdict checkVolume(const CuAudioVolumePoint* points, int count)
{
    if (count < 0 || count > CU_AUDIO_VOLUME_POINTS_MAX || (count && !points)) return refuse(CU_ARR_BAD_ARG, -1, "a volume curve has 0 to %d points", CU_AUDIO_VOLUME_POINTS_MAX);
    for (int i = 0; i < count; ++i) {
        const CuAudioVolumePoint& p = points[i];
        if (!std::isfinite(p.ppq) || p.ppq < 0 || p.ppq > arrange::logic::kMaxPpq || !std::isfinite(p.gainDb)) return refuse(CU_ARR_BAD_ARG, i, "the point is no position and volume");
        if (i && p.ppq < points[i - 1].ppq + arrange::logic::kEps) return refuse(CU_ARR_BAD_ARG, i, "the points are not in their order");
        if (p.gainDb < kMinCurveDb - 1e-4 || p.gainDb > kMaxCurveDb + 1e-4) return refuse(CU_ARR_OUT_OF_RANGE, i, "%.2f dB: a volume curve goes from %.0f to %.0f", p.gainDb, kMinCurveDb, kMaxCurveDb);
        if ((p.flags & ~(CU_AUDIO_POINT_CURVED | CU_AUDIO_POINT_STEP)) || p.flags == (CU_AUDIO_POINT_CURVED | CU_AUDIO_POINT_STEP)) return refuse(CU_ARR_BAD_ARG, i, "flags 0x%x", p.flags);
        const auto part = [](float v) { return v >= 0 && v <= 1; };
        if ((p.flags & CU_AUDIO_POINT_CURVED) && (!part(p.curveX) || !part(p.curveY) || !(p.curveWeight > 0) || !std::isfinite(p.curveWeight)))
            return refuse(CU_ARR_BAD_ARG, i, "curveX and curveY are 0 to 1, curveWeight is above 0");
    }
    return {};
}

inline Verdict checkShape(int kind, const CuAudioShapePoint* points, int count)
{
    if (kind < CU_AUDIO_SHAPE_LINES || kind > CU_AUDIO_SHAPE_DAMPED) return refuse(CU_ARR_BAD_ARG, -1, "kind %d", kind);
    if (count < 2 || count > CU_AUDIO_SHAPE_POINTS_MAX || !points) return refuse(CU_ARR_BAD_ARG, -1, "a fade has 2 to %d points", CU_AUDIO_SHAPE_POINTS_MAX);
    for (int i = 0; i < count; ++i) {
        const CuAudioShapePoint& p = points[i];
        if (!(p.x >= 0 && p.x <= 1) || !(p.y >= 0 && p.y <= 1)) return refuse(CU_ARR_OUT_OF_RANGE, i, "x and y are 0 to 1");
        if (i && p.x < points[i - 1].x + 1e-6) return refuse(CU_ARR_BAD_ARG, i, "the points are not in their order");
    }
    return points[0].x == 0 && points[count - 1].x == 1 ? Verdict{} : refuse(CU_ARR_BAD_ARG, -1, "the first point is at x 0, the last one at x 1");
}

// ------------------------------------------------------------------ Direct Offline Processing
struct ProcessKind { int32_t kind; const char* name; const char* cls; };   // the English name Cubase makes it by, its class
constexpr ProcessKind kProcessKinds[] = {
    { CU_AUDIO_PROCESS_REVERSE, "Reverse", "PReverse" },          { CU_AUDIO_PROCESS_GAIN, "Gain", "PGain" },
    { CU_AUDIO_PROCESS_NORMALIZE, "Normalize", "PNormalize" },    { CU_AUDIO_PROCESS_SILENCE, "Silence", "PSilence" },
    { CU_AUDIO_PROCESS_PHASE, "Invert Phase", "PInvertPhase" },   { CU_AUDIO_PROCESS_DC, "Remove DC Offset", "PDCOffset" },
    { CU_AUDIO_PROCESS_FLIP, "Stereo Flip", "PStereoProcess" },   { CU_AUDIO_PROCESS_FADE_IN, "Fade In", "PFadeIn" },
    { CU_AUDIO_PROCESS_FADE_OUT, "Fade Out", "PFadeOut" },        { CU_AUDIO_PROCESS_ENVELOPE, "Envelope", "PEnvelope" },
    { CU_AUDIO_PROCESS_RESAMPLE, "Resample", "PResample" },       { CU_AUDIO_PROCESS_STRETCH, "Time Stretch", "PTimeStretchProcess" },
    { CU_AUDIO_PROCESS_PITCH, "Pitch Shift", "PTimebanditPitchProcess" },
};
inline bool hasShape(int32_t kind) { return kind == CU_AUDIO_PROCESS_FADE_IN || kind == CU_AUDIO_PROCESS_FADE_OUT || kind == CU_AUDIO_PROCESS_ENVELOPE; }

struct Transpose { int32_t semitones = 0, cents = 0; };
inline Transpose transposeOf(double semitones)
{
    const double whole = std::round(semitones);
    return { static_cast<int32_t>(whole), static_cast<int32_t>(std::round((semitones - whole) * 100)) };
}

inline Verdict checkProcess(const CuAudioProcess& p, int item)
{
    const auto from = [&](double low, double high, const char* unit) {
        return p.value >= low && p.value <= high ? Verdict{} : refuse(CU_ARR_OUT_OF_RANGE, item, "%g: from %g to %g %s", p.value, low, high, unit);
    };
    const auto mode = [&](int32_t high) { return p.mode >= 0 && p.mode <= high ? Verdict{} : refuse(CU_ARR_BAD_ARG, item, "mode %d", p.mode); };
    switch (p.kind) {
    case CU_AUDIO_PROCESS_REVERSE: case CU_AUDIO_PROCESS_SILENCE: case CU_AUDIO_PROCESS_DC: return {};
    case CU_AUDIO_PROCESS_GAIN: return from(kMinDb, kMaxDb, "dB");
    case CU_AUDIO_PROCESS_NORMALIZE: {
        const Verdict v = mode(CU_AUDIO_NORMALIZE_LOUDNESS);
        return v.ok() ? from(-60, 0, p.mode == CU_AUDIO_NORMALIZE_PEAK ? "dB" : "LUFS") : v;
    }
    case CU_AUDIO_PROCESS_PHASE: return mode(CU_AUDIO_PHASE_RIGHT);
    case CU_AUDIO_PROCESS_FLIP: return mode(CU_AUDIO_FLIP_SUBTRACT);
    case CU_AUDIO_PROCESS_RESAMPLE: return from(1000, 384000, "Hz");
    case CU_AUDIO_PROCESS_STRETCH: return from(kMinStretch, kMaxStretch, "times the length");
    case CU_AUDIO_PROCESS_PITCH: return from(-kMaxSemitones, kMaxSemitones, "semitones");
    default: break;
    }
    if (!hasShape(p.kind)) return refuse(CU_ARR_BAD_ARG, item, "process %d", p.kind);
    Verdict v = checkShape(p.mode, p.points, p.pointCount);
    v.item = v.ok() ? v.item : item;
    return v;
}

// Whether what was read is what was written.
inline bool sameVolume(const std::vector<VolumePoint>& is, const std::vector<VolumePoint>& wanted)
{
    const auto same = [](const VolumePoint& a, const VolumePoint& b) {
        const auto like = [](float p, float q) { return std::fabs(p - q) < 1e-4f; };
        return sameSeconds(a.seconds, b.seconds) && std::fabs(a.gain - b.gain) <= 1e-5 * std::max(1.0, b.gain) && a.step == b.step && a.curved == b.curved &&
               (!a.curved || (like(a.x, b.x) && like(a.y, b.y) && like(a.weight, b.weight)));
    };
    return std::equal(is.begin(), is.end(), wanted.begin(), wanted.end(), same);
}
inline bool sameShape(const std::vector<ShapePoint>& is, const std::vector<ShapePoint>& wanted)
{
    return std::equal(is.begin(), is.end(), wanted.begin(), wanted.end(),
                      [](const ShapePoint& a, const ShapePoint& b) { return std::fabs(a.x - b.x) < 1e-6 && std::fabs(a.y - b.y) < 1e-6; });
}

} // namespace cucu::service::audio::logic
