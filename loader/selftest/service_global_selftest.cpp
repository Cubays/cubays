// Offline selftest for the pure logic of core service "cubays.exp.global" (service_global_logic.h): what tempo, time
// signatures and chords are after a write (examples, then thousands of random songs: outside of the range they are what they
// were), the way from one list to the other, chord names and the passes of an arranger chain. No Cubase.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <vector>
#include "service_global_logic.h"

using namespace cucu::service::global::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { if (++g_fail <= 25) std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {

const Limits kLimits{ 1, 360 };
const double kNan = std::numeric_limits<double>::quiet_NaN();

template <class T> bool sameList(const std::vector<T>& a, const std::vector<T>& b) { return differenceOf(a, b) == -1; }
Tempo tempo(const Tempo& old, double from, double to, const std::vector<TempoPoint>& points, After after, int* status = nullptr, double end = 1000)
{
    Tempo out;
    const Verdict v = writeTempo(old, { from, to, end }, points, after, kLimits, out);
    if (status) *status = v.status; else CHECK(v.ok());
    return out;
}

void testTempoAt()
{
    const Tempo t{ { 0, 120 }, { 8, 100 }, { 16, 60, true }, { 32, 90 } };
    CHECK(tempoAt(t, 0) == 120 && tempoAt(t, 7.9) == 120 && tempoAt(t, 8) == 100 && tempoAt(t, 12) == 80);
    CHECK(tempoAt(t, 16) == 60 && tempoAt(t, 31) == 60 && tempoAt(t, 500) == 90);
}

void testTempoWrite()
{
    const Tempo one{ { 0, 120 } };
    CHECK(sameList(tempo(one, 16, 32, { { 16, 90 } }, After::Keep), { { 0, 120 }, { 16, 90 }, { 32, 120 } }));
    CHECK(sameList(tempo(one, 16, 32, { { 16, 90 } }, After::Hold), { { 0, 120 }, { 16, 90 } }));
    CHECK(sameList(tempo(one, 16, 16, { { 16, 90 } }, After::Hold), { { 0, 120 }, { 16, 90 } }));
    CHECK(sameList(tempo(one, 0, 1000, { { 0, 90 } }, After::Keep), { { 0, 90 } }));        // to the end: nothing to restore
    CHECK(sameList(tempo(one, 0, 4000, { { 0, 90 } }, After::Keep), { { 0, 90 } }));
    CHECK(sameList(tempo(one, 0, 16, { { 0, 90 } }, After::Keep), { { 0, 90 }, { 16, 120 } }));
    CHECK(sameList(tempo(one, 0, 16, { { 4, 90 } }, After::Keep), { { 0, 120 }, { 4, 90 }, { 16, 120 } }));
    CHECK(sameList(tempo(one, 0, 16, {}, After::Keep), one));
    CHECK(sameList(tempo(one, 16, 32, { { 16, 120 } }, After::Keep), { { 0, 120 }, { 16, 120 } }));
    // a ritardando to the end of the range, then the old tempo; and one that begins inside
    CHECK(sameList(tempo(one, 16, 32, { { 16, 120 }, { 32, 80, true } }, After::Keep),
                   { { 0, 120 }, { 16, 120 }, { 32 - kTick, 80, true }, { 32, 120 } }));
    CHECK(sameList(tempo(one, 16, 32, { { 32, 80, true } }, After::Keep), { { 0, 120 }, { 16, 120 }, { 32 - kTick, 80, true }, { 32, 120 } }));
    CHECK(sameList(tempo(one, 16, 32, { { 32, 80, true } }, After::Hold), { { 0, 120 }, { 16, 120 }, { 32, 80, true } }));
    CHECK(sameList(tempo(one, 16, 32, { { 20, 80, true }, { 32, 120, true } }, After::Keep),
                   { { 0, 120 }, { 16, 120 }, { 20, 80, true }, { 32, 120, true } }));
    // changes behind the range
    const Tempo two{ { 0, 120 }, { 32, 100 }, { 64, 140 } };
    CHECK(sameList(tempo(two, 16, 32, { { 16, 90 } }, After::Keep), { { 0, 120 }, { 16, 90 }, { 32, 100 }, { 64, 140 } }));
    CHECK(sameList(tempo(two, 16, 48, { { 16, 90 } }, After::Keep), { { 0, 120 }, { 16, 90 }, { 48, 100 }, { 64, 140 } }));
    CHECK(sameList(tempo(two, 16, 48, { { 16, 90 } }, After::Hold), { { 0, 120 }, { 16, 90 }, { 64, 140 } }));
    CHECK(sameList(tempo(two, 32, 32, { { 32, 90 } }, After::Hold), { { 0, 120 }, { 32, 90 }, { 64, 140 } }));
    CHECK(sameList(tempo(two, 0, 0, { { 0, 90 } }, After::Hold), { { 0, 90 }, { 32, 100 }, { 64, 140 } }));   // setTempo of the song service
    CHECK(sameList(tempo(two, 20, 40, {}, After::Keep), { { 0, 120 }, { 40, 100 }, { 64, 140 } }));
    CHECK(sameList(tempo(two, 20, 40, {}, After::Hold), { { 0, 120 }, { 64, 140 } }));
    // inside a ramp
    const Tempo ramp{ { 0, 120 }, { 8, 120 }, { 40, 80, true } };
    CHECK(sameList(tempo(ramp, 16, 24, { { 16, 60 } }, After::Keep),
                   { { 0, 120 }, { 8, 120 }, { 16 - kTick, 110 + 1.25 * kTick, true }, { 16, 60 }, { 24, 100 }, { 40, 80, true } }));
    CHECK(sameList(tempo(ramp, 16, 24, { { 16, 110 }, { 20, 60, true } }, After::Keep),
                   { { 0, 120 }, { 8, 120 }, { 16, 110, true }, { 20, 60, true }, { 24, 100 }, { 40, 80, true } }));
    CHECK(sameList(tempo(ramp, 16, 24, { { 16, 60 } }, After::Hold),
                   { { 0, 120 }, { 8, 120 }, { 16 - kTick, 110 + 1.25 * kTick, true }, { 16, 60 }, { 40, 80 } }));
    // put back as it was
    const Tempo cut = tempo(ramp, 8, 48, { { 10, 60 } }, After::Keep);
    CHECK(sameList(tempo(cut, 8, 49, { { 8, 120 }, { 40, 80, true } }, After::Raw), ramp));
    const Tempo start = tempo(two, 0, 40, { { 0, 77 } }, After::Keep);
    CHECK(sameList(tempo(start, 0, 41, { { 0, 120 }, { 32, 100 } }, After::Raw), two));
}

void testTempoRefused()
{
    const Tempo one{ { 0, 120 } };
    int s = 0;
    const auto refused = [&](double from, double to, const std::vector<TempoPoint>& p, After after = After::Keep) {
        const Tempo out = tempo(one, from, to, p, after, &s);
        CHECK(sameList(out, one));
        return s;
    };
    CHECK(refused(16, 16, { { 16, 90 } }) == CU_ARR_OUT_OF_RANGE);
    CHECK(refused(-1, 16, {}) == CU_ARR_OUT_OF_RANGE);
    CHECK(refused(20, 16, {}, After::Hold) == CU_ARR_OUT_OF_RANGE);
    CHECK(refused(2000, 3000, {}) == CU_ARR_OUT_OF_RANGE);
    CHECK(refused(kNan, 16, {}) == CU_ARR_BAD_ARG && refused(0, kNan, {}) == CU_ARR_BAD_ARG);
    CHECK(refused(16, 32, { { 15, 90 } }) == CU_ARR_OUT_OF_RANGE);
    CHECK(refused(16, 32, { { 33, 90 } }) == CU_ARR_OUT_OF_RANGE);
    CHECK(refused(16, 2000, { { 1500, 90 } }) == CU_ARR_OUT_OF_RANGE);
    CHECK(refused(16, 32, { { kNan, 90 } }) == CU_ARR_BAD_ARG);
    CHECK(refused(16, 32, { { 20, 90 }, { 18, 90 } }) == CU_ARR_BAD_ARG);
    CHECK(refused(16, 32, { { 20, 90 }, { 20, 80 } }) == CU_ARR_BAD_ARG);
    CHECK(refused(16, 32, { { 20, 0.5 } }) == CU_ARR_OUT_OF_RANGE && refused(16, 32, { { 20, kNan } }) == CU_ARR_OUT_OF_RANGE);
    CHECK(refused(16, 32, { { 32, 90 } }) == CU_ARR_BAD_ARG);           // a jump at the end, where the old tempo is wanted
    CHECK(refused(16, 32, std::vector<TempoPoint>(CU_GLB_POINTS_MAX + 1)) == CU_ARR_BAD_ARG);
}

template <class T> std::vector<T> applied(const std::vector<T>& old, const std::vector<T>& now, const Changes& c)
{
    std::vector<T> all;
    for (size_t i = 0; i < old.size(); ++i)
        if (!std::binary_search(c.remove.begin(), c.remove.end(), i)) all.push_back(old[i]);
    if (c.first) all[0] = now[0];
    for (size_t i : c.insert) all.push_back(now[i]);
    std::sort(all.begin(), all.end(), [](const T& a, const T& b) { return a.ppq < b.ppq; });
    return all;
}

void testTempoRandom()
{
    std::mt19937 rng(20261223);
    const auto pick = [&](int from, int to) { return std::uniform_int_distribution<int>(from, to)(rng); };
    for (int round = 0; round < 20000; ++round) {
        Tempo old{ { 0, double(pick(60, 180)) } };
        for (int at = 0, n = pick(0, 8); n > 0; --n) old.push_back({ double(at += pick(1, 12)), double(pick(60, 180)), pick(0, 1) == 1 });
        const double from = pick(0, 60), to = from + pick(1, 40);
        std::vector<TempoPoint> mine;
        for (double at = from + pick(0, 3); at < to && mine.size() < 5; at += pick(1, 9)) mine.push_back({ at, double(pick(60, 180)), pick(0, 1) == 1 });
        if (pick(0, 3) == 0 && !mine.empty()) mine.push_back({ to, double(pick(60, 180)), true });
        const bool atEnd = !mine.empty() && mine.back().ppq == to;
        const Tempo now = tempo(old, from, to, mine, After::Keep);
        CHECK(!now.empty() && now[0].ppq == 0);
        for (size_t i = 1; i < now.size(); ++i) CHECK(now[i].ppq > now[i - 1].ppq + kSame);
        for (double x = 0; x < 120; x += 0.25)
            if (x <= from - kTick || x >= to) CHECK(std::fabs(tempoAt(old, x) - tempoAt(now, x)) < 1e-6);
        // inside: yours, a ramp at the end a tick early
        for (size_t i = 0; i < mine.size(); ++i) {
            if (mine[i].ppq < to) CHECK(std::fabs(tempoAt(now, mine[i].ppq) - mine[i].bpm) < 1e-6);
            if (i + 1 < mine.size() && !(atEnd && i + 2 == mine.size())) {
                const double half = (mine[i].ppq + mine[i + 1].ppq) / 2, want = mine[i + 1].ramp ? (mine[i].bpm + mine[i + 1].bpm) / 2 : mine[i].bpm;
                CHECK(std::fabs(tempoAt(now, half) - want) < 1e-6);
            }
        }
        if (atEnd) CHECK(std::fabs(tempoAt(now, to - kTick) - mine.back().bpm) < 0.6);
        const Changes c = changesOf(old, now);
        CHECK(sameList(applied(old, now, c), now));
        CHECK(changesOf(now, now).none());
        // Put back: what was in the touched part, written there again
        Tempo part;
        for (const TempoPoint& p : old) if (p.ppq >= std::max(0.0, from - 1) && p.ppq < to + 1) part.push_back(p);
        CHECK(sameList(tempo(now, std::max(0.0, from - 1), to + 1, part, After::Raw), old));
        // Hold: nothing further right than the next point changes
        const Tempo held = tempo(old, from, to, mine, After::Hold);
        const auto next = std::find_if(old.begin(), old.end(), [&](const TempoPoint& p) { return p.ppq > to; });
        for (double x = next == old.end() ? 1000 : next->ppq; x < 120; x += 0.25) CHECK(std::fabs(tempoAt(old, x) - tempoAt(held, x)) < 1e-6);
    }
}

void testSignatures()
{
    const Signatures one{ { 0, 4, 4 } };
    Signatures out;
    CHECK(writeSignature(one, 16, 4, 3, 4, out).ok() && sameList(out, { { 0, 4, 4 }, { 16, 3, 4 }, { 20, 4, 4 } }));      // bars 17 to 20
    const Signatures three = out;
    CHECK(writeSignature(one, 16, 0, 3, 4, out).ok() && sameList(out, { { 0, 4, 4 }, { 16, 3, 4 } }));
    CHECK(writeSignature(three, 0, 0, 6, 8, out).ok() && sameList(out, { { 0, 6, 8 }, { 16, 3, 4 }, { 20, 4, 4 } }));     // setSignature of the song service
    CHECK(writeSignature(three, 18, 10, 5, 4, out).ok() && sameList(out, { { 0, 4, 4 }, { 16, 3, 4 }, { 18, 5, 4 }, { 28, 4, 4 } }));
    CHECK(writeSignature(three, 16, 4, 4, 4, out).ok() && sameList(out, one));
    CHECK(writeSignature(three, 16, 2, 3, 4, out).ok() && sameList(out, three));
    CHECK(writeSignature(three, 16, 0, 7, 8, out).ok() && sameList(out, { { 0, 4, 4 }, { 16, 7, 8 }, { 20, 4, 4 } }));
    const Changes c = changesOf(three, out);
    CHECK(c.remove == std::vector<size_t>{ 1 } && c.insert == std::vector<size_t>{ 1 } && !c.first);
    CHECK(writeSignature(one, 0, 0, 3, 4, out).ok() && changesOf(one, out).first && changesOf(one, out).insert.empty());
    CHECK(writeSignature(one, 0, 2, 3, 4, out).ok() && sameList(out, { { 0, 3, 4 }, { 2, 4, 4 } }));
    CHECK(writeSignature(one, -1, 0, 3, 4, out).status == CU_ARR_OUT_OF_RANGE && sameList(out, one));
    CHECK(writeSignature(one, 1, -1, 3, 4, out).status == CU_ARR_BAD_ARG);
    CHECK(writeSignature(one, 1, 0, 0, 4, out).status == CU_ARR_OUT_OF_RANGE && writeSignature(one, 1, 0, 33, 4, out).status == CU_ARR_OUT_OF_RANGE);
    CHECK(writeSignature(one, 1, 0, 3, 3, out).status == CU_ARR_OUT_OF_RANGE && writeSignature(one, 1, 0, 3, 64, out).status == CU_ARR_OUT_OF_RANGE);
    CHECK(signatureAt(three, 17).num == 3 && signatureAt(three, 20).num == 4 && signatureAt(three, 15).num == 4);
}

bool chordIs(const char* text, int root, int bass, uint32_t notes)
{
    Chord c;
    const bool ok = parseChord(text, c) && c.root == root && c.bass == bass && c.notes == notes;
    if (!ok) std::printf("  \"%s\": root %d, bass %d, notes %x\n", text, c.root, c.bass, c.notes);
    return ok;
}

void testChordNames()
{
    CHECK(chordIs("C", 0, 0, 0x48));
    CHECK(chordIs("Cmaj", 0, 0, 0x48) && chordIs("CM", 0, 0, 0x48));
    CHECK(chordIs("Am", 9, 9, 0x44) && chordIs("Amin", 9, 9, 0x44) && chordIs("A-", 9, 9, 0x44));
    CHECK(chordIs("Am7", 9, 9, 0x244) && chordIs("A-7", 9, 9, 0x244));
    CHECK(chordIs("Am7/G", 9, 7, 0x244) && chordIs(" Am7 / G ", 9, 7, 0x244));
    CHECK(chordIs("G7", 7, 7, 0x248));
    CHECK(chordIs("Fmaj7", 5, 5, 0x448) && chordIs("FM7", 5, 5, 0x448) && chordIs("F\xCE\x94", 5, 5, 0x48) && chordIs("F\xCE\x94" "7", 5, 5, 0x448));
    CHECK(chordIs("F#maj9", 6, 6, 0x44A) && chordIs("Gb", 6, 6, 0x48) && chordIs("Cb", 11, 11, 0x48) && chordIs("B#", 0, 0, 0x48));
    CHECK(chordIs("F\xE2\x99\xAF" "m", 6, 6, 0x44) && chordIs("B\xE2\x99\xAD", 10, 10, 0x48));
    CHECK(chordIs("Bbsus4", 10, 10, 0x50) && chordIs("Bbsus", 10, 10, 0x50) && chordIs("Dsus2", 2, 2, 0x42) && chordIs("G7sus4", 7, 7, 0x250));
    CHECK(chordIs("Dm7b5/Ab", 2, 8, 0x224) && chordIs("Dm7(b5)", 2, 2, 0x224) && chordIs("D\xC3\xB8", 2, 2, 0x224) && chordIs("Dm7-5", 2, 2, 0x224));
    CHECK(chordIs("Bdim", 11, 11, 0x24) && chordIs("Bdim7", 11, 11, 0x124) && chordIs("B\xC2\xB0" "7", 11, 11, 0x124) && chordIs("Bo7", 11, 11, 0x124));
    CHECK(chordIs("Caug", 0, 0, 0x88) && chordIs("C+", 0, 0, 0x88) && chordIs("C7#5", 0, 0, 0x288) && chordIs("C7+5", 0, 0, 0x288));
    CHECK(chordIs("C5", 0, 0, 0x40) && chordIs("C6", 0, 0, 0x148) && chordIs("C6/9", 0, 0, 0x14A) && chordIs("C69/E", 0, 4, 0x14A));
    CHECK(chordIs("Cadd9", 0, 0, 0x4A) && chordIs("C(add9)", 0, 0, 0x4A) && chordIs("Cadd#11", 0, 0, 0x68) && chordIs("C9", 0, 0, 0x24A));
    CHECK(chordIs("C7b9", 0, 0, 0x249) && chordIs("C7(b9,#11)", 0, 0, 0x269) && chordIs("C7#9", 0, 0, 0x24C) && chordIs("C13", 0, 0, 0x34A));
    CHECK(chordIs("CmMaj7", 0, 0, 0x444) && chordIs("Cmmaj7", 0, 0, 0x444) && chordIs("CmM7", 0, 0, 0x444) && chordIs("Cm9", 0, 0, 0x246));
    CHECK(chordIs("Em11", 4, 4, 0x256) && chordIs("C7no5", 0, 0, 0x208) && chordIs("C/D", 0, 2, 0x48) && chordIs("Cm7/Bb", 0, 10, 0x244));
    CHECK(chordIs("N.C.", 0, 0, 0) && chordIs("NC", 0, 0, 0));
    Chord c;
    for (const char* bad : { "", "H", "c", "x", "Cx", "C/", "C/X", "C/Gm", "Csus3", "Am7/G/E", "/G", "C7foo", "7", "#" }) CHECK(!parseChord(bad, c));
    c.ppq = 12;
    CHECK(parseChord("F", c) && c.ppq == 12 && parseChord("N.C.", c) && c.ppq == 12);
}

void testChords()
{
    const Chord C{ 0, 0, 0, 0x48 }, Am{ 4, 9, 9, 0x44 }, F{ 8, 5, 5, 0x48 }, G{ 16, 7, 7, 0x48 };
    const auto at = [](Chord c, double ppq) { c.ppq = ppq; return c; };
    const Chords old{ C, Am, F, G };
    Chords out;
    CHECK(writeChords(old, { 4, 8, 100 }, { at(G, 4) }, After::Keep, out).ok() && sameList(out, { C, at(G, 4), F, G }));
    CHECK(writeChords(old, { 4, 12, 100 }, { at(G, 4) }, After::Keep, out).ok() && sameList(out, { C, at(G, 4), at(F, 12), G }));
    CHECK(writeChords(old, { 4, 12, 100 }, { at(G, 4) }, After::Hold, out).ok() && sameList(out, { C, at(G, 4), G }));
    CHECK(writeChords(old, { 4, 12, 100 }, { at(C, 4), at(F, 6) }, After::Keep, out).ok() && sameList(out, { C, at(C, 4), at(F, 6), G }));    // F holds already
    CHECK(writeChords(old, { 4, 12, 100 }, {}, After::Keep, out).ok() && sameList(out, { C, at(F, 12), G }));
    CHECK(writeChords(old, { 5, 7, 100 }, {}, After::Keep, out).ok() && sameList(out, old));
    CHECK(writeChords(old, { 5, 7, 100 }, { at(G, 5) }, After::Keep, out).ok() && sameList(out, { C, Am, at(G, 5), at(Am, 7), F, G }));
    CHECK(writeChords(old, { 4, 4, 100 }, { at(G, 4) }, After::Hold, out).ok() && sameList(out, { C, at(G, 4), F, G }));
    CHECK(writeChords({}, { 4, 8, 100 }, { at(G, 4) }, After::Keep, out).ok() && sameList(out, { at(G, 4) }));      // nothing held: nothing comes back
    CHECK(writeChords(old, { 20, 100, 100 }, { at(C, 20) }, After::Keep, out).ok() && sameList(out, { C, Am, F, G, at(C, 20) }));
    CHECK(writeChords(old, { 4, 13, 100 }, { at(G, 4) }, After::Raw, out).ok() && sameList(out, { C, at(G, 4), G }));
    // the same ones again: every object stays
    CHECK(writeChords(old, { 0, 100, 100 }, old, After::Keep, out).ok() && changesOf(old, out).none());
    CHECK(writeChords(old, { 0, 100, 100 }, { C, at(G, 4), F, G }, After::Keep, out).ok());
    const Changes c = changesOf(old, out);
    CHECK(c.remove == std::vector<size_t>{ 1 } && c.insert == std::vector<size_t>{ 1 });
    CHECK(writeChords(old, { 4, 8, 100 }, { at(G, 8) }, After::Keep, out).status == CU_ARR_OUT_OF_RANGE && sameList(out, old));
    CHECK(writeChords(old, { 4, 8, 100 }, { { 4, 12, 0, 0x48 } }, After::Keep, out).status == CU_ARR_OUT_OF_RANGE);
    CHECK(writeChords(old, { 4, 8, 100 }, { { 4, 0, -1, 0x48 } }, After::Keep, out).status == CU_ARR_OUT_OF_RANGE);
    CHECK(writeChords(old, { 4, 8, 100 }, { { 4, 0, 0, 0x800 } }, After::Keep, out).status == CU_ARR_OUT_OF_RANGE);
}

void testArranger()
{
    const std::vector<Section> s{ { 0, 16, "Verse" }, { 16, 32, "Chorus" }, { 32, 48, "Verse" }, { 48, 64, "Chorus" } };
    const std::vector<Nth> nth = nthOfName({ "Verse", "Chorus", "Verse", "Chorus", "End" });
    CHECK(nth.size() == 5 && nth[2].nth == 2 && nth[2].of == 2 && nth[4].nth == 1 && nth[4].of == 1);
    const std::vector<CuGlbChainStep> steps = stepsOf({ { 0, 1, 0 }, { 1, 2, 0.5 }, { 9, 1, 0 }, { 0, 1, 0 }, { 3, 1, 0 } }, s);
    CHECK(steps.size() == 6);
    if (steps.size() != 6) return;
    CHECK(steps[0].section == 0 && steps[0].nth == 1 && steps[0].ofName == 2 && steps[0].passes == 1);
    CHECK(steps[2].section == 1 && steps[2].entry == 1 && steps[2].pass == 2 && steps[2].passes == 3 && steps[2].nth == 2 && steps[2].ofName == 4);
    CHECK(steps[3].startPpq == 16 && steps[3].endPpq == 24);
    CHECK(steps[4].entry == 3 && steps[5].section == 3 && steps[5].nth == 4);
    CHECK(stepsOf({}, s).empty() && stepsOf({ { 0, 0, 0 } }, s).empty() && stepsOf({ { 0, -3, 0 } }, s).empty());
}

} // namespace

// Every project has an active Marker track; it counts only when it is one of the tracks the project shows.
void testTrackOf()
{
    int hidden = 0, shown = 1, other = 1, audio = 2;
    const auto isMarker = [](void* t) { return *static_cast<int*>(t) < 2; };
    CHECK(trackOf({}, &hidden, isMarker) == nullptr);
    CHECK(trackOf({ &audio }, &hidden, isMarker) == nullptr);                       // else a marker is written where nobody sees it
    CHECK(trackOf({ &audio, &other, &shown }, &shown, isMarker) == &shown);
    CHECK(trackOf({ &audio, &other, &shown }, &hidden, isMarker) == &other);        // after Undo and Redo of a new track
    CHECK(trackOf({ &audio, &other, &shown }, nullptr, isMarker) == &other);        // Chord and Arranger have no active one
}

// The Tempo track's switch: a part of the caller's edit, a row of its own only without one.
void testInEditOrAlone()
{
    int alone = 0;
    const auto call = [&](int step) { return inEditOrAlone([&] { return step; }, [&] { ++alone; return static_cast<int>(CU_ARR_BUSY); }); };
    CHECK(call(CU_ARR_OK) == CU_ARR_OK && call(CU_ARR_FAILED) == CU_ARR_FAILED && call(CU_ARR_PROJECT_CHANGED) == CU_ARR_PROJECT_CHANGED);
    CHECK(call(CU_ARR_ROLLED_BACK) == CU_ARR_ROLLED_BACK);          // else it would stay on after the edit was taken back
    CHECK(alone == 0);
    CHECK(call(CU_ARR_NO_EDIT) == CU_ARR_BUSY && alone == 1);
}

int main()
{
    testInEditOrAlone();
    testTrackOf();
    testTempoAt();
    testTempoWrite();
    testTempoRefused();
    testTempoRandom();
    testSignatures();
    testChordNames();
    testChords();
    testArranger();
    std::printf("service_global selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
