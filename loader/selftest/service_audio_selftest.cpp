// Offline selftest for core service "cubays.exp.audio" v1 pure logic (service_audio_logic.h): units, what trimming, fading and
// stretching make of an event, which overlap can be crossfaded, where an event can be cut. No Cubase.
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include "service_audio_logic.h"

using namespace cucu::service::audio::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {

const double kNan = std::numeric_limits<double>::quiet_NaN();
bool near(double a, double b, double by = 1e-9) { return std::fabs(a - b) <= by; }

// 4 s of a clip of 10 s, from its second 3 on, at 20 s in the project.
Event event()
{
    Event e;
    e.start = 20; e.end = 24; e.offset = 3; e.clipLength = 10; e.fadeIn = 0.5; e.fadeOut = 1;
    return e;
}

void testUnits()
{
    CHECK(dbOfGain(1) == 0 && dbOfGain(0) == CU_AUDIO_SILENCE_DB && near(dbOfGain(0.5), -6.0206) && near(dbOfGain(15.848932), 24));
    CHECK(gainOfDb(CU_AUDIO_SILENCE_DB) == 0 && gainOfDb(0) == 1 && near(gainOfDb(20), 10));
    CHECK(semitonesOf(1) == 0 && semitonesOf(2) == 12 && semitonesOf(0.5) == -12 && near(semitonesOf(factorOf(-0.25)), -0.25) && semitonesOf(0) == 0);
    CHECK(!std::signbit(semitonesOf(0.99999999999)));
}

void testTrim()
{
    CHECK(event().earliest() == 17 && event().latest() == 27);
    Event e = event();
    CHECK(trimmed(e, 21, 23, 100).ok() && e.start == 21 && e.end == 23 && e.offset == 4 && e.fadeIn == 0.5 && e.fadeOut == 1);
    CHECK(near(e.earliest(), 17) && near(e.latest(), 27));
    e = event();
    CHECK(trimmed(e, 17, 27, 100).ok() && e.offset == 0 && e.length() == 10);
    e = event();
    CHECK(trimmed(e, 17 - 1e-5, 27 + 1e-5, 100).ok() && e.start == 17 && e.offset == 0 && e.end == 27);      // rounded on the way: held to the clip
    e = event();
    CHECK(trimmed(e, 16.9, 24, 100).status == CU_ARR_OUT_OF_RANGE && trimmed(e, 20, 27.1, 100).status == CU_ARR_OUT_OF_RANGE);
    CHECK(trimmed(e, 20, 26, 25).status == CU_ARR_OUT_OF_RANGE && trimmed(e, 22, 22, 100).status == CU_ARR_OUT_OF_RANGE && trimmed(e, 23, 21, 100).status == CU_ARR_OUT_OF_RANGE);
    CHECK(trimmed(e, kNan, 24, 100).status == CU_ARR_BAD_ARG && e.start == 20 && e.offset == 3);
    // shorter than its fades
    CHECK(trimmed(e, 20, 21, 100).ok() && e.fadeIn == 0.5 && near(e.fadeOut, 0.5));
    CHECK(trimmed(e, 20, 20.25, 100).ok() && near(e.fadeIn, 0.25) && near(e.fadeOut, 0));
    // the start of the project is nearer than that of the clip
    e = event(); e.start = 1; e.end = 5;
    CHECK(e.earliest() == 0 && trimmed(e, 0, 5, 100).ok() && e.offset == 2);
    // an event that already shows more than the clip has keeps its end
    e = event(); e.end = 30;
    CHECK(e.latest() == 30 && trimmed(e, 21, 30, 100).ok());
}

void testClip()
{
    const Definition is{ 4, 4, 4, 0, false };
    const auto check = [&](uint32_t fields, auto&& set, bool musical = false, double bpm = 100, bool sliced = false) {
        CuAudioClipChange want{ sizeof want, fields };
        set(want);
        Definition d = is;
        d.sliced = sliced;
        return checkClip(want, musical, bpm, d).status;
    };
    const auto on = [](CuAudioClipChange& w) { w.musical = 1; };
    CHECK(check(CU_AUDIO_CLIP_MODE, on) == CU_ARR_OK && check(CU_AUDIO_CLIP_MODE, [](auto&) {}) == CU_ARR_OK && check(CU_AUDIO_CLIP_MODE, [](auto& w) { w.musical = 2; }) == CU_ARR_BAD_ARG);
    CHECK(check(0, on) == CU_ARR_BAD_ARG && check(16, on) == CU_ARR_BAD_ARG);
    CHECK(check(CU_AUDIO_CLIP_MODE, on, false, 0) == CU_AUDIO_NO_TEMPO && check(CU_AUDIO_CLIP_MODE, on, false, 100, true) == CU_AUDIO_SLICED);
    CHECK(check(CU_AUDIO_CLIP_MODE, on, true, 0, true) == CU_ARR_OK && check(CU_AUDIO_CLIP_MODE, [](auto&) {}, true, 0) == CU_ARR_OK);       // it is on already; off always goes
    CHECK(check(CU_AUDIO_CLIP_MODE | CU_AUDIO_CLIP_BPM, [](auto& w) { w.musical = 1, w.bpm = 128; }, false, 0) == CU_ARR_OK);
    CHECK(check(CU_AUDIO_CLIP_MODE | CU_AUDIO_CLIP_LENGTH, [](auto& w) { w.musical = 1, w.bars = 4; }, false, 0) == CU_ARR_OK);
    for (const double bpm : { 19.9, 500.1, 0.0, -100.0, kNan }) CHECK(check(CU_AUDIO_CLIP_BPM, [&](auto& w) { w.bpm = bpm; }) == CU_ARR_OUT_OF_RANGE);
    CHECK(check(CU_AUDIO_CLIP_BPM, [](auto& w) { w.bpm = 20; }) == CU_ARR_OK && check(CU_AUDIO_CLIP_BPM, [](auto& w) { w.bpm = 500; }) == CU_ARR_OK);
    CHECK(check(CU_AUDIO_CLIP_BPM | CU_AUDIO_CLIP_LENGTH, [](auto& w) { w.bpm = 120, w.bars = 4; }) == CU_ARR_BAD_ARG);
    const auto signature = [&](int n, int d) { return check(CU_AUDIO_CLIP_SIGNATURE, [&](auto& w) { w.numerator = n, w.denominator = d; }); };
    CHECK(signature(3, 4) == CU_ARR_OK && signature(7, 8) == CU_ARR_OK && signature(0, 4) == CU_ARR_OUT_OF_RANGE && signature(3, 3) == CU_ARR_OUT_OF_RANGE && signature(3, 0) == CU_ARR_OUT_OF_RANGE);
    const auto length = [&](int bars, int beats) { return check(CU_AUDIO_CLIP_LENGTH, [&](auto& w) { w.bars = bars, w.beats = beats; }); };
    CHECK(length(4, 0) == CU_ARR_OK && length(0, 2) == CU_ARR_OK && length(0, 0) == CU_ARR_OUT_OF_RANGE && length(2, 4) == CU_ARR_OUT_OF_RANGE && length(-1, 2) == CU_ARR_OUT_OF_RANGE);
    // the beats are counted in the signature that comes with them
    CHECK(check(CU_AUDIO_CLIP_LENGTH | CU_AUDIO_CLIP_SIGNATURE, [](auto& w) { w.numerator = 3, w.denominator = 4, w.bars = 2, w.beats = 3; }) == CU_ARR_OUT_OF_RANGE);
}

void testValues()
{
    CHECK(checkFades(0, 0, 4).ok() && checkFades(1, 3, 4).ok() && checkFades(1, 3.1, 4).status == CU_ARR_OUT_OF_RANGE);
    CHECK(checkFades(-0.1, 0, 4).status == CU_ARR_OUT_OF_RANGE && checkFades(0, kNan, 4).status == CU_ARR_BAD_ARG);
    double g = 1;
    CHECK(newGain(g, -6, false).ok() && near(g, 0.501187, 1e-6) && newGain(g, -6, true).ok() && near(dbOfGain(g), -12, 1e-4));
    CHECK(newGain(g, 40, true).status == CU_ARR_OUT_OF_RANGE && newGain(g, 24.1, false).status == CU_ARR_OUT_OF_RANGE && newGain(g, -121, false).status == CU_ARR_OUT_OF_RANGE);
    CHECK(newGain(g, kNan, false).status == CU_ARR_BAD_ARG && near(dbOfGain(g), -12, 1e-4));
    CHECK(newGain(g, CU_AUDIO_SILENCE_DB, false).ok() && g == 0 && newGain(g, 3, true).ok() && g == 0 && newGain(g, 24, false).ok() && near(g, 15.8489, 1e-4));
    double p = factorOf(0.25);
    CHECK(newPitch(p, -1, true).ok() && near(semitonesOf(p), -0.75) && newPitch(p, 2, false).ok() && near(semitonesOf(p), 2));
    CHECK(newPitch(p, 24, false).ok() && newPitch(p, 0.1, true).status == CU_ARR_OUT_OF_RANGE && newPitch(p, -24.5, false).status == CU_ARR_OUT_OF_RANGE && newPitch(p, kNan, true).status == CU_ARR_BAD_ARG);
    CHECK(near(semitonesOf(p), 24));
}

void testCurves()
{
    CuAudioVolumePoint v[] = { { 4, -6 }, { 5, 0, 0.5f, 0.2f, 1, CU_AUDIO_POINT_CURVED }, { 6, -60 }, { 7, 24, 0, 0, 0, CU_AUDIO_POINT_STEP } };
    CHECK(checkVolume(v, 4).ok() && checkVolume(nullptr, 0).ok() && checkVolume(nullptr, 1).status == CU_ARR_BAD_ARG);
    const auto with = [&](auto&& change) { CuAudioVolumePoint w[] = { v[0], v[1], v[2], v[3] }; change(w); return checkVolume(w, 4).status; };
    CHECK(with([](auto* w) { w[2].ppq = 5; }) == CU_ARR_BAD_ARG && with([](auto* w) { w[0].ppq = -1; }) == CU_ARR_BAD_ARG);
    CHECK(with([](auto* w) { w[2].gainDb = -61; }) == CU_ARR_OUT_OF_RANGE && with([](auto* w) { w[3].gainDb = 25; }) == CU_ARR_OUT_OF_RANGE);
    CHECK(with([](auto* w) { w[1].curveX = 2; }) == CU_ARR_BAD_ARG && with([](auto* w) { w[1].flags = 3; }) == CU_ARR_BAD_ARG && with([](auto* w) { w[1].flags = 4; }) == CU_ARR_BAD_ARG);
    std::vector<VolumePoint> a, b;
    for (const CuAudioVolumePoint& p : v) a.push_back(pointOf(p, p.ppq / 2));
    b = a;
    CHECK(near(a[0].gain, 0.501187, 1e-6) && a[1].curved && !a[1].step && a[3].step && near(a[2].gain, 0.001) && sameVolume(a, b));
    b[1].y = 0.3f; CHECK(!sameVolume(a, b)); b = a;
    b[2].seconds += 0.001; CHECK(!sameVolume(a, b)); b = a;
    b[0].gain = 0.5; CHECK(!sameVolume(a, b)); b = a;
    b[3].step = false; CHECK(!sameVolume(a, b)); b = a;
    b.pop_back(); CHECK(!sameVolume(a, b) && !sameVolume(b, a));

    const CuAudioShapePoint s[] = { { 0, 0 }, { 0.5, 0.2 }, { 1, 1 } }, late[] = { { 0.1, 0 }, { 1, 1 } }, high[] = { { 0, 0 }, { 1, 1.1 } }, back[] = { { 0, 0 }, { 0, 0.5 }, { 1, 1 } };
    CHECK(checkShape(CU_AUDIO_SHAPE_LINES, s, 3).ok() && checkShape(CU_AUDIO_SHAPE_DAMPED, s, 3).ok() && checkShape(CU_AUDIO_SHAPE_LINES, s, 2).status == CU_ARR_BAD_ARG);
    CHECK(checkShape(CU_AUDIO_SHAPE_OTHER, s, 3).status == CU_ARR_BAD_ARG && checkShape(4, s, 3).status == CU_ARR_BAD_ARG && checkShape(CU_AUDIO_SHAPE_LINES, s, 1).status == CU_ARR_BAD_ARG);
    CHECK(checkShape(CU_AUDIO_SHAPE_LINES, late, 2).status == CU_ARR_BAD_ARG && checkShape(CU_AUDIO_SHAPE_LINES, high, 2).status == CU_ARR_OUT_OF_RANGE && checkShape(CU_AUDIO_SHAPE_LINES, back, 3).status == CU_ARR_BAD_ARG);
    CHECK(sameShape({ { 0, 0 }, { 1, 1 } }, { { 0, 0 }, { 1, 1 } }) && !sameShape({ { 0, 0 }, { 1, 1 } }, { { 0, 0 }, { 1, 0.9 } }) && !sameShape({ { 0, 0 } }, { { 0, 0 }, { 1, 1 } }));
}

void testStretch()
{
    Event e = event();
    CHECK(stretched(e, 2, 100).ok() && e.start == 20 && e.end == 28 && e.offset == 6 && e.clipLength == 20 && e.stretch == 2 && e.fadeIn == 0.5 && e.fadeOut == 1);
    CHECK(stretched(e, 1, 100).ok() && near(e.end, 24) && near(e.offset, 3) && near(e.clipLength, 10));
    CHECK(stretched(e, 0.25, 100).ok() && near(e.length(), 1) && e.fadeIn == 0.5 && near(e.fadeOut, 0.5));
    e = event();
    CHECK(stretched(e, 0.09, 100).status == CU_ARR_OUT_OF_RANGE && stretched(e, 10.1, 100).status == CU_ARR_OUT_OF_RANGE && stretched(e, 2, 27).status == CU_ARR_OUT_OF_RANGE);
    CHECK(stretched(e, kNan, 100).status == CU_ARR_BAD_ARG && e.stretch == 1 && e.end == 24);
    CHECK(stretched(e, 0.1, 100).ok() && stretched(e, 10, 100).ok());
}

void testPairs()
{
    Event a = event(), b = event();
    double s = 0;
    b.start = 23; b.end = 27;
    CHECK(overlapOf(a, b, s).ok() && s == 1);
    CHECK(overlapOf(b, a, s).status == CU_ARR_BAD_ARG);
    b.start = 24; b.end = 28;
    CHECK(overlapOf(a, b, s).status == CU_AUDIO_NO_OVERLAP);                       // they only touch
    b.start = 21; b.end = 23;
    CHECK(overlapOf(a, b, s).status == CU_AUDIO_NO_OVERLAP);                       // inside of the first
    b.start = 20.2; b.end = 27;
    CHECK(overlapOf(a, b, s).status == CU_ARR_OUT_OF_RANGE);                       // the fade in of the first is longer than what is left of it

    a = event();
    CHECK(checkCut(a, 22, 0, 0).ok() && checkCut(a, 20, 0, 0).status == CU_ARR_OUT_OF_RANGE && checkCut(a, 24, 0, 0).status == CU_ARR_OUT_OF_RANGE);
    CHECK(checkCut(a, 19, 0, 0).status == CU_ARR_OUT_OF_RANGE && checkCut(a, kNan, 0, 0).status == CU_ARR_BAD_ARG);
    CHECK(checkCut(a, 20.5, 1, 0).status == CU_AUDIO_IN_CROSSFADE && checkCut(a, 21.5, 1, 0).ok() && checkCut(a, 23.5, 0, 1).status == CU_AUDIO_IN_CROSSFADE && checkCut(a, 22.5, 1, 1).ok());
}

void testDifference()
{
    const Event a = event();
    Event b = a;
    CHECK(!difference(a, b));
    b.end += 1e-5; b.gain += 1e-8;
    CHECK(!difference(a, b));
    b = a; b.end += 0.001;    CHECK(std::string(difference(a, b)) == "end");
    b = a; b.offset += 0.001; CHECK(std::string(difference(a, b)) == "place of the sound");
    b = a; b.fadeOut = 0;     CHECK(std::string(difference(a, b)) == "fade out");
    b.crossfadedOut = true;   CHECK(!difference(a, b));                       // Cubase's own
    b = a; b.fadeIn += 0.1; b.crossfadedIn = true; CHECK(!difference(a, b));
    CHECK(tidy(-1e-12) == 0 && !std::signbit(tidy(-0.0)) && tidy(-0.5) == -0.5 && tidy(0.001) == 0.001);
    b = a; b.gain = 0.9;      CHECK(std::string(difference(a, b)) == "volume");
    b = a; b.pitch = 1.01;    CHECK(std::string(difference(a, b)) == "pitch");
    b = a; b.stretch = 1.01;  CHECK(std::string(difference(a, b)) == "stretch");
}

void testProcesses()
{
    const CuAudioShapePoint line[] = { { 0, 0 }, { 1, 1 } };
    const auto status = [&](int32_t kind, double value, int32_t mode = 0, const CuAudioShapePoint* points = nullptr, int32_t count = 0) {
        CuAudioProcess p{ sizeof p, kind, 0, mode, value };
        p.points = points;
        p.pointCount = count;
        const Verdict v = checkProcess(p, 2);
        CHECK(v.ok() || v.item == 2);
        return v.status;
    };
    CHECK(status(CU_AUDIO_PROCESS_REVERSE, 0) == CU_ARR_OK && status(CU_AUDIO_PROCESS_OTHER, 0) == CU_ARR_BAD_ARG && status(14, 0) == CU_ARR_BAD_ARG);
    CHECK(status(CU_AUDIO_PROCESS_NORMALIZE, -1) == CU_ARR_OK && status(CU_AUDIO_PROCESS_NORMALIZE, 1) == CU_ARR_OUT_OF_RANGE && status(CU_AUDIO_PROCESS_NORMALIZE, -14, 2) == CU_ARR_BAD_ARG);
    CHECK(status(CU_AUDIO_PROCESS_FLIP, 0, 4) == CU_ARR_OK && status(CU_AUDIO_PROCESS_FLIP, 0, 5) == CU_ARR_BAD_ARG);
    CHECK(status(CU_AUDIO_PROCESS_STRETCH, 0) == CU_ARR_OUT_OF_RANGE && status(CU_AUDIO_PROCESS_PITCH, NAN) == CU_ARR_OUT_OF_RANGE);
    CHECK(status(CU_AUDIO_PROCESS_FADE_IN, 0, CU_AUDIO_SHAPE_LINES, line, 2) == CU_ARR_OK && status(CU_AUDIO_PROCESS_ENVELOPE, 0, CU_AUDIO_SHAPE_LINES, line, 1) == CU_ARR_BAD_ARG);
    CHECK(transposeOf(-1.5).semitones == -2 && transposeOf(-1.5).cents == 50 && transposeOf(12.25).semitones == 12 && transposeOf(12.25).cents == 25 && transposeOf(0.999).cents == 0);
}

void testKeepsLength()
{
    const Length was{ 4, 8 };                                                            // moved from 120 bpm to 60
    CHECK(keepsLength({ 8, 8 }, was, true) && !keepsLength({ 8, 8 }, was, false));       // a part on a musical track; anything else would have been stretched
    CHECK(keepsLength({ 4, 4 }, was, true) && keepsLength({ 4, 4 }, was, false));        // a part on a linear track, an event
    CHECK(!keepsLength({ 6, 6 }, was, true) && !keepsLength({ 8, 8.01 }, was, true));
}

// 120 bpm up to second 40, then 60.
struct TwoTempos {
    double toTicks(double s) const { return 480 * (s < 40 ? s * 2 : 80 + (s - 40)); }
    double toSeconds(double ticks) const { return ticks / 480 < 80 ? ticks / 960 : 40 + (ticks / 480 - 80); }
};

void testLengthElsewhere()
{
    TwoTempos map;
    // To the slower tempo near the end of the project: what keeps its bars is longer there, and does not fit in any more.
    const Length was = lengthOf(map, 20, 24);
    CHECK(near(was.seconds, 4) && near(was.quarters, 8));
    CHECK(near(endFrom(map, 44, was, true), 52) && near(endFrom(map, 44, was, false), 48));
    // The same seconds are other bars at another start: the length is taken where the event is, not where its start reads as on another track.
    CHECK(near(lengthOf(map, 44, 48).quarters, 4) && near(endFrom(map, 20, lengthOf(map, 44, 48), true), 22));
}

void testKept()
{
    double s = 0;
    CHECK(placeOfKept({ 4, 6 }, { 4, 6 }, { 4, 6 }, s) && s == 4);                       // nothing changed
    CHECK(placeOfKept({ 8, 12 }, { 4, 6 }, { 8, 12 }, s) && s == 8);                     // another tempo since: a part on a musical track
    CHECK(placeOfKept({ 8, 10 }, { 4, 6 }, { 8, 12 }, s) && s == 8);                     // an event there: at its bar, as long as before
    CHECK(placeOfKept({ 4, 6 }, { 4, 6 }, { 8, 12 }, s) && s == 4);                      // a linear track
    CHECK(placeOfKept({ 3840, 3842 }, { 4, 6 }, { 8, 12 }, s) && s == 8);                // a track that counts the other way
    CHECK(!placeOfKept({ 3840, 5760 }, { 4, 6 }, { 4, 6 }, s));
    CHECK(!placeOfKept({ 0, 1920 }, { 0, 2 }, { 0, 2 }, s));                             // 0 is 0 on both
}

} // namespace

int main()
{
    testUnits();
    testTrim();
    testValues();
    testClip();
    testCurves();
    testProcesses();
    testStretch();
    testPairs();
    testDifference();
    testKeepsLength();
    testLengthElsewhere();
    testKept();
    std::printf("service_audio selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
