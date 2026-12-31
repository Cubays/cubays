// Offline selftest of the core service cubays.exp.view (service_view_logic.h, service_view_pointing_logic.h): kept selections, ranges, arming, what a range covers, which editor is told. No Cubase.
#include <cstdio>
#include <limits>
#include <string>
#include "service_view_logic.h"
#include "service_view_pointing_logic.h"

using namespace cucu::service::view::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void testRange()
{
    CHECK(rangeOk(0, 4) && rangeOk(32, 32.5) && rangeOk(1e6, 1e6 + 1));
    CHECK(!rangeOk(4, 4) && !rangeOk(4, 0) && !rangeOk(-1, 4) && !rangeOk(0, kShortestPpq / 2));
    const double inf = std::numeric_limits<double>::infinity(), nan = std::numeric_limits<double>::quiet_NaN();
    CHECK(!rangeOk(0, inf) && !rangeOk(nan, 4) && !rangeOk(0, nan));
}

static void testKept()
{
    Kept k;
    Selection s;
    s.project = 3;
    s.events = { 5, 6 };
    const uint64_t first = k.add("a", s);
    CHECK(first && k.find("a", first) && k.find("a", first)->events.size() == 2 && k.find("a", first)->project == 3);
    CHECK(!k.find("b", first) && !k.find("a", first + 1) && !k.find("a", 0));
    uint64_t last = first;
    for (size_t i = 0; i < Kept::kPerMod; ++i) { const uint64_t n = k.add("a", {}); CHECK(n > last); last = n; }
    CHECK(!k.find("a", first) && k.find("a", first + 1) && k.find("a", last));      // the oldest one went
    const uint64_t other = k.add("b", {});
    k.forget("a");
    CHECK(!k.find("a", last) && k.find("b", other));
    CHECK(k.add("a", {}) > other);
}

static void testArming()
{
    CHECK(armingFollows(true, false));
    CHECK(!armingFollows(true, true));          // a track shown while he records takes nothing over
    CHECK(!armingFollows(false, false) && !armingFollows(false, true));
}

static void testCovered()
{
    int things[8]{};
    void *a = things, *b = things + 1, *c = things + 2, *lane = things + 3, *curve = things + 4, *above = things + 5, *folder = things + 6, *inner = things + 7;
    using Rows = std::vector<TrackRow>;
    using Told = std::vector<void*>;
    const std::vector<TrackPlace> tracks{ { a }, { b }, { c } };
    const auto told = [](const std::vector<TrackPlace>& of, std::initializer_list<Rows> lists) {
        std::unordered_set<void*> covered;
        for (const Rows& rows : lists) addCovered(rows, of, covered);
        return tracksCovered(of, covered);
    };
    CHECK((told(tracks, { { { a, true }, { b, false }, { c, true } } }) == Told{ a, c }));
    // Lanes and automation tracks stand for their track, and it is told once.
    CHECK((told(tracks, { { { a, true }, { lane, true }, { curve, false }, { curve, true }, { b, false } } }) == Told{ a }));
    CHECK((told(tracks, { { { a, false }, { b, false }, { curve, true }, { c, true } } }) == Told{ b, c }));
    CHECK((told(tracks, { { { above, true }, { nullptr, true }, { a, false } } }).empty() && told(tracks, { {} }).empty()));
    CHECK((told(tracks, { { { c, true } }, { { a, true }, { c, true } } }) == Told{ a, c }));     // a divided list
    std::unordered_set<void*> none;
    CHECK(addCovered({ { a, false }, { b, true } }, tracks, none) && !addCovered({ { a, false }, { b, false } }, tracks, none) && !addCovered({}, tracks, none));
    // A folder: all that is in it, also when it is closed and its tracks have no rows; and nothing beside it.
    const std::vector<TrackPlace> nested{ { folder }, { a, folder }, { inner, folder }, { b, inner }, { c } };
    CHECK((told(nested, { { { folder, true }, { c, false } } }) == Told{ folder, a, inner, b }));
    CHECK((told(nested, { { { folder, true }, { a, true }, { inner, false }, { b, false } } }) == Told{ folder, a, inner, b }));
    CHECK((told(nested, { { { folder, false }, { a, false }, { inner, true }, { b, false }, { c, true } } }) == Told{ inner, b, c }));
}

static void testEditors()
{
    CHECK(mayHoldEditor(true, "MTimeEditController") && mayHoldEditor(true, ""));
    CHECK(mayHoldEditor(false, "MTimeEditController"));     // a Key Editor in its own window
    CHECK(!mayHoldEditor(false, ""));

    int things[5]{};
    void *a = things, *b = things + 1, *c = things + 2, *bass = things + 3, *lead = things + 4;
    using Parts = std::vector<void*>;
    const std::vector<EditedPart> shown{ { a, bass }, { b, lead }, { c, bass } };
    CHECK((partsInScope(shown, 0) == Parts{ a, b, c }));
    CHECK((partsInScope(shown, 1) == Parts{ a }));
    CHECK((partsInScope(shown, 2) == Parts{ a, c }));
    CHECK(partsInScope({}, 0).empty() && partsInScope({}, 1).empty() && partsInScope({}, 2).empty());

    CHECK(editorToTell({}) == -1 && editorToTell({ { {}, true } }) == -1);      // of another project
    CHECK(editorToTell({ { {}, true }, { { a } }, { { b } } }) == 1);
    CHECK(editorToTell({ { { a } }, { { b }, true }, { { c }, true } }) == 1);
}

int main()
{
    testRange();
    testCovered();
    testEditors();
    testKept();
    testArming();
    std::printf("cubays.exp.view selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
