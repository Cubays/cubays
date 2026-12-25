// Offline selftest for core service "cubays.exp.expression" v1 pure logic (service_expression_logic.h): which curves are
// refused, what is written for a ramp, what a direction over a range does to the ones before, in and after it. No Cubase.
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>
#include "service_expression_logic.h"

using namespace cucu::service::expression::logic;
using cucu::service::arrange::logic::SigPosition;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {

bool near(double a, double b, double by = 1e-9) { return std::fabs(a - b) <= by; }

// 120 to the minute, from quarter note 8 on 60.
struct Tempo final : TimeMap {
    static constexpr double kChange = 8 * kTicks, kAt = 4;
    SigPosition sigAt(double) override { return {}; }
    double barToTicks(int64_t, int32_t, double) override { return 0; }
    double toSeconds(double t) override { return t <= kChange ? t / kTicks / 2 : kAt + (t - kChange) / kTicks; }
    double toTicks(double s) override { return s <= kAt ? s * 2 * kTicks : kChange + (s - kAt) * kTicks; }
    double bpmAt(double t) override { return t < kChange ? 120 : 60; }
    int32_t firstBar() override { return 1; }
};

void testKeys()
{
    const auto status = [](int32_t kind, int32_t number) { const CuExprKey k{ kind, number }; return checkKey(&k).status; };
    CHECK(status(CU_EXPR_CC, 0) == 0 && status(CU_EXPR_CC, 127) == 0 && status(CU_EXPR_CC, 128) == CU_ARR_OUT_OF_RANGE && status(CU_EXPR_CC, -1) == CU_ARR_OUT_OF_RANGE);
    CHECK(status(CU_EXPR_PITCH_BEND, 0) == 0 && status(CU_EXPR_PITCH_BEND, 1) == CU_ARR_BAD_ARG && status(CU_EXPR_AFTERTOUCH, 0) == 0 && status(CU_EXPR_POLY_PRESSURE, 0) == 0);
    CHECK(status(CU_EXPR_VST3, 0) == 0 && status(CU_EXPR_VST3, 100000) == 0 && status(CU_EXPR_VST3, -1) == CU_ARR_OUT_OF_RANGE);
    CHECK(status(0, 0) == CU_ARR_BAD_ARG && status(6, 0) == CU_ARR_BAD_ARG && checkKey(nullptr).status == CU_ARR_BAD_ARG);
}

void testPoints()
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const auto status = [](CuExprPoint p) { return checkPoints(&p, 1, 2).status; };
    CHECK(status({ 0, 0 }) == 0 && status({ 2, 1 }) == 0 && status({ 2 + 1e-6, 1 }) == 0 && status({ 1, 0.5, CU_EXPR_POINT_RAMP }) == 0);
    CHECK(status({ -0.1, 0 }) == CU_ARR_OUT_OF_RANGE && status({ 2.1, 0 }) == CU_ARR_OUT_OF_RANGE && status({ 1, 1.01 }) == CU_ARR_OUT_OF_RANGE && status({ 1, -0.01 }) == CU_ARR_OUT_OF_RANGE);
    CHECK(status({ nan, 0 }) == CU_ARR_BAD_ARG && status({ 0, nan }) == CU_ARR_BAD_ARG && status({ 0, 0, 2 }) == CU_ARR_BAD_ARG);
    CHECK(checkPoints(nullptr, 0, 2).ok() && checkPoints(nullptr, 1, 2).status == CU_ARR_BAD_ARG && checkPoints(nullptr, -1, 2).status == CU_ARR_BAD_ARG);
    const std::vector<CuExprPoint> many(CU_EXPR_POINTS_MAX + 1);
    CHECK(checkPoints(many.data(), CU_EXPR_POINTS_MAX, 2).ok() && checkPoints(many.data(), CU_EXPR_POINTS_MAX + 1, 2).status == CU_ARR_BAD_ARG);
    const CuExprPoint second[] = { { 0, 0 }, { 3, 0 } };
    CHECK(checkPoints(second, 2, 2).item == 1);
}

void testCurve()
{
    Tempo map;
    std::vector<Point> out;
    // steps: as they are, in order; of two at one position the later one counts
    const CuExprPoint steps[] = { { 1, 0.5 }, { 0, 0.1 }, { 1, 0.7 } };
    CHECK(curveOf(map, 4, steps, 3, out).ok() && out.size() == 2 && out[0].ppq == 0 && out[0].value == 0.1 && out[1].ppq == 1 && out[1].value == 0.7);
    CHECK(curveOf(map, 4, nullptr, 0, out).ok() && out.empty());

    // a ramp over 1 s: a point every 10 ms, the last one is the point itself
    const CuExprPoint ramp[] = { { 0, 0, CU_EXPR_POINT_RAMP }, { 2, 1, CU_EXPR_POINT_RAMP } };
    CHECK(curveOf(map, 0, ramp, 2, out).ok() && out.size() == 102);
    CHECK(out.front().ppq == 0 && out.front().value == 0 && out.back().ppq == 2 && out.back().value == 1);
    bool rising = true, straight = true;
    for (size_t i = 1; i < out.size(); ++i) {
        rising = rising && out[i].ppq > out[i - 1].ppq && out[i].value > out[i - 1].value;
        straight = straight && near(out[i].value, out[i].ppq / 2, 1e-9);
    }
    CHECK(rising && straight);

    // straight in time where the tempo changes: the first beat takes half as long as the second one
    CHECK(curveOf(map, 7, ramp, 2, out).ok() && out.size() == 152);
    for (const Point& p : out)
        if (p.ppq > 1) { CHECK(p.value > 1.0 / 3); break; }
    double atChange = 0;
    for (const Point& p : out)
        if (p.ppq <= 1) atChange = p.value;
    CHECK(near(atChange, 1.0 / 3, 0.01));

    const CuExprPoint level[] = { { 0, 0.5, CU_EXPR_POINT_RAMP }, { 2, 0.5 } };
    CHECK(curveOf(map, 0, level, 2, out).ok() && out.size() == 2);
    const CuExprPoint close[] = { { 0, 0, CU_EXPR_POINT_RAMP }, { 0.01, 1 } };          // 5 ms: nothing in between
    CHECK(curveOf(map, 0, close, 2, out).ok() && out.size() == 2);
    const CuExprPoint endless[] = { { 0, 0, CU_EXPR_POINT_RAMP }, { 400, 1 } };
    CHECK(curveOf(map, 8, endless, 2, out).status == CU_ARR_OUT_OF_RANGE);
}

void testDistance()
{
    Tempo map;
    const Distance ticks(map, 7, false), seconds(map, 7, true);
    CHECK(ticks.rawOf(2) == 960 && ticks.ppqOf(960) == 2);
    CHECK(near(seconds.rawOf(2), 1.5) && near(seconds.ppqOf(1.5), 2, 1e-5) && seconds.rawOf(0) == 0);
}

bool same(const std::vector<Direction>& a, std::initializer_list<Direction> b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const Direction& x, const Direction& y) { return near(x.ppq, y.ppq) && x.number == y.number && x.group == y.group; });
}

// What stands in the part after the plan.
std::vector<Direction> after(std::vector<Direction> there, const DirectionPlan& plan)
{
    for (auto it = plan.gone.rbegin(); it != plan.gone.rend(); ++it) there.erase(there.begin() + static_cast<ptrdiff_t>(*it));
    there.insert(there.end(), plan.made.begin(), plan.made.end());
    return there;
}

void testDirections()
{
    const std::vector<OtherPart> nothing, legatoBefore{ { false, false, { { -4, 1, 0 } } } };
    // nothing there: it starts and ends
    CHECK(same(planDirection({}, nothing, 0, 3, 4, 8).made, { { 4, 3, 0 }, { 8, kNone, 0 } }));
    CHECK(planDirection({}, nothing, 0, kNone, 4, 8).made.empty());

    // legato from 0: staccato for four beats, then legato again
    const std::vector<Direction> legato{ { 0, 1, 0 } };
    CHECK(same(planDirection(legato, nothing, 0, 3, 4, 8).made, { { 4, 3, 0 }, { 8, 1, 0 } }));
    CHECK(planDirection(legato, nothing, 0, 1, 4, 8).made.empty() && planDirection(legato, nothing, 0, 1, 4, 8).gone.empty());
    // from where legato starts on: legato goes and comes back after it
    {
        const DirectionPlan p = planDirection(legato, nothing, 0, 3, 0, 4);
        CHECK(p.gone.size() == 1 && same(p.made, { { 0, 3, 0 }, { 4, 1, 0 } }));
    }
    // it comes from an earlier part
    CHECK(same(planDirection({}, legatoBefore, 0, 3, 4, 8).made, { { 4, 3, 0 }, { 8, 1, 0 } }) && planDirection({}, legatoBefore, 0, 1, 4, 8).made.empty());
    CHECK(same(planDirection({}, legatoBefore, 0, kNone, 4, 8).made, { { 4, kNone, 0 }, { 8, 1, 0 } }));

    // ones in the range go, the last of them holds after it; one at the end of the range stays
    const std::vector<Direction> three{ { 0, 1, 0 }, { 5, 2, 0 }, { 6, 4, 0 }, { 8, 1, 0 } };
    {
        const DirectionPlan p = planDirection(three, nothing, 0, 3, 4, 7);
        CHECK(p.gone == (std::vector<size_t>{ 1, 2 }) && same(p.made, { { 4, 3, 0 }, { 7, 4, 0 } }));
    }
    {
        const DirectionPlan p = planDirection(three, nothing, 0, 3, 4, 8);
        CHECK(p.gone == (std::vector<size_t>{ 1, 2 }) && same(p.made, { { 4, 3, 0 } }));
    }
    // the end of the group is one of them
    const std::vector<Direction> ended{ { 0, 1, 0 }, { 6, kNone, 0 } };
    CHECK(same(after(ended, planDirection(ended, nothing, 0, 3, 4, 8)), { { 0, 1, 0 }, { 4, 3, 0 }, { 8, kNone, 0 } }));
    // clearing one stretch of a direction
    CHECK(same(after(legato, planDirection(legato, nothing, 0, kNone, 4, 8)), { { 0, 1, 0 }, { 4, kNone, 0 }, { 8, 1, 0 } }));

    // other groups are not touched and not asked
    const std::vector<Direction> other{ { 0, 9, 1 }, { 5, 8, 1 }, { 8, 7, 1 } };
    CHECK(planDirection(other, nothing, 0, 3, 4, 8).gone.empty() && same(planDirection(other, nothing, 0, 3, 4, 8).made, { { 4, 3, 0 }, { 8, kNone, 0 } }));

    // the range that was set before, once more
    const std::vector<Direction> set{ { 4, 3, 0 }, { 8, kNone, 0 } };
    CHECK(same(after(set, planDirection(set, nothing, 0, 3, 4, 8)), { { 8, kNone, 0 }, { 4, 3, 0 } }));
    CHECK(holding(set, nothing, 0, 4, false) == kNone && holding(set, nothing, 0, 4, true) == 3 && holding(set, legatoBefore, 0, 9, true) == kNone && holding({}, legatoBefore, 0, 9, true) == 1);
}

void testOtherParts()
{
    const std::vector<OtherPart> other{ { false, false, { { 0, 1, 0 }, { 6, kNone, 0 }, { 2, 9, 1 }, { 12, 3, 0 } } } };
    CHECK(holding({}, other, 0, 4, false) == 1 && holding({}, other, 1, 4, false) == 9 && holding({}, other, 2, 4, false) == kNone);
    // the end of the group counts, also when its part now ends before it (at 4) and hides it: legato is over at 8
    CHECK(holding({}, other, 0, 8, false) == kNone);
    CHECK(same(planDirection({}, other, 0, 3, 8, 10).made, { { 8, 3, 0 }, { 10, kNone, 0 } }));
    CHECK(holding({}, other, 0, 12, false) == 3);                                 // where the part begins
    // what stands hidden in the part itself, before its start: the later one of the two holds
    CHECK(planDirection({ { 3, 2, 0 } }, other, 0, kNone, 8, 10).made.empty());
    CHECK(same(planDirection({ { 7, 2, 0 } }, other, 0, 3, 8, 10).made, { { 8, 3, 0 }, { 10, 2, 0 } }));

    // legato left open in a muted part: Cubase passes it by
    const std::vector<OtherPart> muted{ { false, true, { { 0, 1, 0 } } } };
    CHECK(same(planDirection({}, muted, 0, 1, 4, 8).made, { { 4, 1, 0 }, { 8, kNone, 0 } }));
    CHECK(same(planDirection({}, muted, 0, 3, 4, 8).made, { { 4, 3, 0 }, { 8, kNone, 0 } }) && planDirection({}, muted, 0, kNone, 4, 8).made.empty());

    // staccato (3) in a part 16 to 24, which now ends at 20; its end at 24 still counts in the part from 20 to 28
    const std::vector<OtherPart> cut{ { false, false, { { 16, 3, 0 }, { 24, kNone, 0 } } } };
    CHECK(same(planDirection({}, cut, 0, 3, 20, 28).made, { { 24, 3, 0 }, { 28, kNone, 0 } }));
    CHECK(same(planDirection({}, cut, 0, 1, 20, 28).made, { { 20, 1, 0 }, { 24, 1, 0 }, { 28, kNone, 0 } }));
    CHECK(planDirection({}, cut, 0, kNone, 20, 28).made.size() == 1);                 // off at 20, off anyway from 24
    CHECK(same(planDirection({}, cut, 0, 1, 20, 24).made, { { 20, 1, 0 }, { 24, kNone, 0 } }));
    {
        const std::vector<Direction> once = planDirection({}, cut, 0, 1, 20, 28).made;
        CHECK(same(after(once, planDirection(once, cut, 0, 1, 20, 28)), { { 28, kNone, 0 }, { 20, 1, 0 }, { 24, 1, 0 } }));
        CHECK(holding(once, cut, 0, 24, true) == 1 && holding(once, cut, 0, 27, true) == 1 && holding(once, cut, 0, 28, true) == kNone);
    }

    // hidden in a part behind this one, before its start: at one position that one counts, nothing written here helps
    const std::vector<OtherPart> behind{ { true, false, { { 6, 2, 0 }, { 9, 1, 0 } } } };
    CHECK(planDirection({}, behind, 0, 3, 4, 8).blocked && planDirection({}, behind, 0, 3, 6, 8).blocked);
    CHECK(!planDirection({}, behind, 0, 2, 4, 8).blocked && !planDirection({}, behind, 1, 3, 4, 8).blocked && !planDirection({}, behind, 0, 3, 1, 6).blocked);
    CHECK(same(planDirection({}, behind, 0, 3, 1, 6).made, { { 1, 3, 0 }, { 6, 2, 0 } }));
}

void testEndInPart()
{
    CHECK(endInPart(6, 8) == 6 && endInPart(8, 8) == 8 - 1 / 480.0);
    const double end = endInPart(8, 8);
    const std::vector<Direction> once = planDirection({}, {}, 0, 2, 4, end).made;
    CHECK(same(once, { { 4, 2, 0 }, { end, kNone, 0 } }));
    CHECK(planDirection(once, {}, 0, 2, 4, end).made.size() == 1);                  // again: the end is there
    const DirectionPlan off = planDirection(once, {}, 0, kNone, 4, end);             // taken off: the end that is left does nothing
    CHECK(off.gone.size() == 1 && off.made.empty());
}

} // namespace

int main()
{
    testKeys();
    testPoints();
    testCurve();
    testDistance();
    testDirections();
    testOtherParts();
    testEndInPart();
    std::printf("service_expression selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
