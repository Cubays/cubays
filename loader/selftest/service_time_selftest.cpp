// Offline selftest for core service "cubays.exp.time" v1 pure logic (service_time_logic.h): what a call may ask for, and the
// time signatures and the tempo after it, which parts and events have to be elsewhere. No Cubase.
#include <cstdio>
#include <limits>
#include "service_time_logic.h"

using namespace cucu::service::time::logic;
namespace global = cucu::service::global;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {

const double kNan = std::numeric_limits<double>::quiet_NaN();
int g_objects[8];
Placed on(int object, double start, double end, bool locked = false) { return { &g_objects[object], { start, end }, locked }; }

void testRequests()
{
    CHECK(checkStretch({ 0, 16 }, 64).ok() && checkStretch({ 48, 64 }, 64).ok() && checkStretch({ 0, 64.000001 }, 64).ok());
    CHECK(checkStretch({ 16, 16 }, 64).status == CU_ARR_OUT_OF_RANGE && checkStretch({ 16, 8 }, 64).status == CU_ARR_OUT_OF_RANGE);
    CHECK(checkStretch({ -1, 8 }, 64).status == CU_ARR_OUT_OF_RANGE && checkStretch({ 60, 65 }, 64).status == CU_ARR_OUT_OF_RANGE);
    CHECK(checkStretch({ kNan, 8 }, 64).status == CU_ARR_BAD_ARG && checkStretch({ 0, kNan }, 64).status == CU_ARR_BAD_ARG);
    CHECK(checkPlace(0, 16, 64).ok() && checkPlace(64, 1000, 64).ok() && checkPlace(8, 1 / 480.0, 64).ok());
    CHECK(checkPlace(65, 16, 64).status == CU_ARR_OUT_OF_RANGE && checkPlace(-1, 16, 64).status == CU_ARR_OUT_OF_RANGE);
    CHECK(checkPlace(8, 0, 64).status == CU_ARR_OUT_OF_RANGE && checkPlace(8, -4, 64).status == CU_ARR_OUT_OF_RANGE && checkPlace(8, 1e9, 64).status == CU_ARR_OUT_OF_RANGE);
    CHECK(checkPlace(kNan, 16, 64).status == CU_ARR_BAD_ARG && checkPlace(8, kNan, 64).status == CU_ARR_BAD_ARG);
}

// 16 quarter notes put in at 16: one before, one across, one from there on, one behind.
void testInsert()
{
    const std::vector<Placed> before{ on(0, 0, 16), on(1, 8, 24), on(2, 16, 32), on(3, 40, 44) };
    const std::vector<Placed> done{ on(0, 0, 16), on(4, 8, 16), on(5, 32, 40), on(2, 32, 48), on(3, 56, 60) };
    CHECK(!leftByInsert(before, done, 16, 16));
    CHECK(leftByInsert(before, before, 16, 16) == &before[2]);                         // nothing moved
    std::vector<Placed> part = done;
    part[4] = on(3, 40, 44);
    CHECK(leftByInsert(before, part, 16, 16) == &before[3]);                           // one stayed
    part.pop_back();
    CHECK(leftByInsert(before, part, 16, 16) == &before[3]);                           // one is lost
    CHECK(!leftByInsert({ on(0, 16.0005, 20) }, { on(4, 16.0005, 16.001), on(5, 32, 36) }, 16, 16));    // cut, a hair behind the place
    std::vector<Placed> other = done;
    other[4] = on(3, 57.4, 61.4);
    CHECK(leftByInsert(before, other, 16, 16) == &before[3] && !leftByInsert(before, other, 16, 0));      // it left its bar
    CHECK(!leftByInsert({ on(0, 0, 16) }, { on(0, 0, 16) }, 16, 16) && !leftByInsert({}, {}, 0, 16));
}

// 16 to 32 taken out.
void testRemove()
{
    const Span out{ 16, 32 };
    const std::vector<Placed> before{ on(0, 0, 16), on(1, 8, 24), on(2, 16, 32), on(3, 20, 24), on(4, 32, 40), on(5, 48, 52) };
    CHECK(!leftByRemove(before, { on(0, 0, 16), on(6, 8, 16), on(4, 16, 24), on(5, 32, 36) }, out, true));
    CHECK(leftByRemove(before, before, out, true) == &before[1]);
    CHECK(leftByRemove(before, { on(0, 0, 16), on(2, 16, 32), on(4, 16, 24), on(5, 32, 36) }, out, true) == &before[2]);
    CHECK(leftByRemove(before, { on(0, 0, 16), on(4, 32, 40), on(5, 32, 36) }, out, true) == &before[4]);
    CHECK(leftByRemove(before, { on(0, 0, 16), on(4, 16, 24) }, out, true) == &before[5]);
    const std::vector<Placed> other{ on(0, 0, 16), on(4, 16, 24), on(5, 33, 37) };                       // it left its bar
    CHECK(leftByRemove(before, other, out, true) == &before[5] && !leftByRemove(before, other, out, false));
    CHECK(!leftByRemove({ on(0, 20, 24, true), on(1, 40, 44, true) }, { on(0, 20, 24, true), on(1, 40, 44, true) }, out, true));  // locked: they stay
    CHECK(!leftByRemove({ on(0, 0, 16.0005), on(1, 31.9995, 40) }, { on(0, 0, 16), on(1, 16, 24) }, out, true));                  // a hair across a border
}

void testCopy()
{
    const std::vector<Placed> before{ on(0, 0, 16), on(1, 16, 32) };
    const Span verse{ 16, 32 };
    CHECK(!leftByCopy(before, before, { on(0, 0, 16), on(1, 16, 32), on(2, 32, 48) }, verse, 32, true));
    CHECK(leftByCopy(before, before, before, verse, 32, true) == &before[1] && leftByCopy(before, before, before, verse, 32, false) == &before[1]);
    CHECK(!leftByCopy(before, before, before, { 32, 48 }, 64, true));                                                                     // nothing there
    CHECK(leftByCopy(before, before, { on(0, 0, 16), on(1, 16, 32), on(2, 32, 44) }, verse, 32, true) == &before[1]);                    // it lost its tail
    CHECK(!leftByCopy(before, before, { on(0, 0, 16), on(1, 16, 32), on(2, 32, 44) }, verse, 32, false));
    CHECK(!leftByCopy(before, before, { on(0, 0, 16), on(1, 16, 32), on(2, 64, 72), on(3, 72, 80) }, { 8, 24 }, 64, true));              // both cut at a border
    const std::vector<Placed> split{ on(3, 0, 16), on(1, 32, 48) };
    CHECK(leftByCopy(before, split, split, { 0, 16 }, 16, true) == &before[0]);                                                          // new by the insert, not by the copy
}

bool is(const Signatures& a, const Signatures& b) { return global::logic::differenceOf(a, b) < 0; }
Signatures after(const Meters& m)
{
    Signatures s;
    return signaturesOf(m, s).ok() ? s : Signatures{};
}

// 4/4, 3/4 from bar 32 on (from 0: Cubase shows 33), at quarter note 128.
void testSignatures()
{
    const Signatures old{ { 0, 4, 4 }, { 32, 3, 4 } };
    const Meters song = metersOf(old);
    CHECK(song.size() == 2 && song[1].ppq == 128 && is(after(song), old));
    CHECK(is(after(metersAfterInsert(song, 96, 64)), { { 0, 4, 4 }, { 48, 3, 4 } }));                 // 16 bars at bar 25: the change stays with its music
    CHECK(is(after(metersAfterInsert(song, 128, 16)), { { 0, 4, 4 }, { 36, 3, 4 } }));                // at the change: the new bars are 4/4
    CHECK(is(after(metersAfterInsert(song, 0, 16)), { { 0, 4, 4 }, { 36, 3, 4 } }) && is(after(metersAfterInsert(song, 140, 1)), old));
    Signatures none{ { 7, 7, 8 } };
    CHECK(signaturesOf(metersAfterInsert(song, 96, 3), none).status == CU_ARR_OUT_OF_RANGE && none.size() == 1);
    CHECK(is(after(metersAfterInsert(metersOf({ { 0, 4, 4 } }), 8, 3)), { { 0, 4, 4 } }));            // no change behind it: any length

    CHECK(is(after(metersAfterRemove(song, { 0, 64 })), { { 0, 4, 4 }, { 16, 3, 4 } }));
    CHECK(is(after(metersAfterRemove(song, { 64, 128 })), { { 0, 4, 4 }, { 16, 3, 4 } }));            // up to the change
    CHECK(is(after(metersAfterRemove(song, { 112, 134 })), { { 0, 4, 4 }, { 28, 3, 4 } }));           // across it
    CHECK(is(after(metersAfterRemove(song, { 128, 140 })), old) && is(after(metersAfterRemove(song, { 0, 128 })), { { 0, 3, 4 } }));
    const Meters back = metersOf({ { 0, 4, 4 }, { 32, 3, 4 }, { 40, 4, 4 } });                         // the 3/4 goes: no second 4/4 at the bar
    CHECK(is(after(metersAfterRemove(back, { 128, 152 })), { { 0, 4, 4 } }));
    CHECK(signaturesOf(metersAfterRemove(song, { 110, 134 }), none).status == CU_ARR_OUT_OF_RANGE);

    // The verse of the header, bars 9 to 24, once more after bar 24, where 3/4 begins.
    const Meters verse = metersOf({ { 0, 4, 4 }, { 24, 3, 4 } });
    CHECK(is(after(metersAfterCopy(verse, metersAfterInsert(verse, 96, 64), { 32, 96 }, 96, 1000)), { { 0, 4, 4 }, { 40, 3, 4 } }));
    // 4 bars of 3/4 into the 4/4, put in and laid over; the last 2 bars of 4/4 and the first 4 of 3/4 to the end.
    CHECK(is(after(metersAfterCopy(verse, metersAfterInsert(verse, 16, 12), { 96, 108 }, 16, 1000)), { { 0, 4, 4 }, { 4, 3, 4 }, { 8, 4, 4 }, { 28, 3, 4 } }));
    CHECK(is(after(metersAfterCopy(verse, verse, { 96, 108 }, 0, 1000)), { { 0, 3, 4 }, { 4, 4, 4 }, { 25, 3, 4 } }));
    CHECK(is(after(metersAfterCopy(verse, verse, { 88, 108 }, 120, 1000)), { { 0, 4, 4 }, { 24, 3, 4 }, { 32, 4, 4 }, { 34, 3, 4 } }));
    CHECK(is(after(metersAfterCopy(verse, verse, { 0, 16 }, 120, 136)), { { 0, 4, 4 }, { 24, 3, 4 }, { 32, 4, 4 } }));       // up to the end of the song
    CHECK(signaturesOf(metersAfterCopy(verse, verse, { 96, 108 }, 2, 1000), none).status == CU_ARR_OUT_OF_RANGE);
}

// 120, 60 from 32 on, a ramp to 100 at 48, 90 from 64 on.
void testTempo()
{
    const Tempo old{ { 0, 120, false }, { 32, 60, false }, { 48, 100, true }, { 64, 90, false } };
    const auto same = [](const Tempo& a, const Tempo& b) { return global::logic::differenceOf(a, b) < 0; };
    CHECK(same(tempoOfCopy(old, { 16, 32 }, 64), { { 64, 120, false } }));
    CHECK(same(tempoOfCopy(old, { 16, 64 }, 100), { { 100, 120, false }, { 116, 60, false }, { 132, 100, true } }));
    CHECK(same(tempoOfCopy(old, { 40, 44 }, 0), { { 0, 80, false }, { 4, 90, true } }));             // out of the middle of the ramp
    CHECK(same(tempoOfCopy(old, { 32, 48 }, 0), { { 0, 60, false }, { 16, 100, true } }));
    // Written: where the copy lies the tempo is that of the source, a tick before its end too, and behind it the old one.
    Tempo now;
    CHECK(writeTempo(old, { 64, 112, 200 }, tempoOfCopy(old, { 16, 64 }, 64), global::logic::After::Keep, { 1, 300 }, now).ok());
    for (double p = 0; p < 48; p += 0.5) CHECK(std::fabs(tempoAt(now, 64 + p) - tempoAt(old, 16 + p)) < 1e-9);
    CHECK(tempoAt(now, 112) == 90 && tempoAt(now, 63) == 100);
}

// 100, a ramp to 140 at 32, one to 90 at 64. Cubase after 16 at 32: the end of the first ramp went along, a jump is in its place.
void testRamps()
{
    const auto same = [](const Tempo& a, const Tempo& b) { return a.size() == b.size() && global::logic::differenceOf(a, b) < 0; };
    const Tempo old{ { 0, 100, false }, { 32, 140, true }, { 64, 90, true } }, kept{ { 0, 100, false }, { 32, 140, true }, { 48, 140, true }, { 80, 90, true } };
    for (double left : { 100.0, 140.0 }) {
        const Tempo now{ { 0, 100, false }, { 32, left, false }, { 48, 140, true }, { 80, 90, true } };
        CHECK(same(keepRamp(old, now, 32), kept));
    }
    CHECK(same(keepRamp(old, { { 0, 100, false }, { 48, 140, true }, { 80, 90, true } }, 32), kept));
    CHECK(same(keepRamp(old, kept, 32), kept) && same(keepRamp(old, old, 16), old) && same(keepRamp({ { 0, 100, false } }, { { 0, 100, false } }, 0), { { 0, 100, false } }));

    const Tempo first{ { 0, 100, false }, { 16, 100, false }, { 48, 140, true } };           // all points set to Ramp in Cubase, the first too
    CHECK(same(keepRamp({ { 0, 100, true }, { 32, 140, true } }, first, 0), first));

    // A ramp cut off at 40, where 120 joined it: two points at nearly the same position. Then a long copy across it.
    const double hair = 0.0002 / 480;
    for (double first : { 40.0, 40 - hair }) {
        const Tempo joined{ { 0, 120, false }, { 32, 90, false }, { first, 115, true }, { first + hair, 120, false }, { 72, 80, false } }, clean = apart(joined);
        CHECK(clean.size() == 5 && std::fabs(clean[2].ppq - (40 - global::logic::kTick)) < 1e-6 && clean[2].bpm == 115 && clean[2].ramp && clean[3].bpm == 120);
        for (const Span& source : { Span{ 16, 64 }, Span{ 16, 40 }, Span{ 40, 80 }, Span{ 36, 40 } }) {
            const double length = source.end - source.start;
            Tempo now;
            CHECK(writeTempo(clean, { 96, 96 + length, 400 }, tempoOfCopy(clean, source, 96), global::logic::After::Keep, { 1, 300 }, now).ok());
            bool as = true;
            for (double p = 0; p < length - 0.01; p += 0.25) as &= std::fabs(tempoAt(now, 96 + p) - (source.start + p > 32 && source.start + p < 40 ? 90 + 25 * (source.start + p - 32) / 8 : tempoAt(joined, source.start + p))) < 0.05;
            CHECK(as && tempoAt(now, 96 + length) == 80);
        }
        // Laid down at the join: the ramp still arrives at 115.
        Tempo now;
        CHECK(writeTempo(clean, { 40, 56, 400 }, { { 40, 120, false } }, global::logic::After::Keep, { 1, 300 }, now).ok() && std::fabs(tempoAt(now, 39.9) - 114.7) < 0.1);
    }
    CHECK(same(apart(old), old) && same(apart({ { 0, 100, false } }), { { 0, 100, false } }));
    CHECK(same(apart({ { 0, 100, false }, { hair, 90, true }, { 2 * hair, 80, false } }), { { 0, 100, false }, { 2 * hair, 80, false } }));
}

void testLocked()
{
    const std::vector<Placed> track{ on(0, 0, 16, true), on(1, 16, 32), on(2, 32, 48, true) };
    CHECK(lockedInTheWay(track, 16) == &track[2] && lockedInTheWay(track, 8) == &track[0] && !lockedInTheWay(track, 48) && !lockedInTheWay({}, 0));
}

} // namespace

int main()
{
    testRequests();
    testInsert();
    testRemove();
    testCopy();
    testSignatures();
    testTempo();
    testRamps();
    testLocked();
    std::printf("service_time selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
