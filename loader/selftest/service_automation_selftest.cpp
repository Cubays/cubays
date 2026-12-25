// Offline selftest for the pure logic of core service "cubays.exp.automation" (service_automation_logic.h): the value of a
// lane as Cubase calculates it, the two halves of a divided curve, the checks of a request, the plan that replaces a range
// (examples, then thousands of random lanes: the curve outside is what it was, inside it is the asked one) and the
// comparison with what was read back. No Cubase.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <vector>
#include "service_automation_logic.h"

using namespace cucu::service::automation::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { if (++g_fail <= 25) std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {

const double kNan = std::numeric_limits<double>::quiet_NaN();
const double kInf = std::numeric_limits<double>::infinity();

bool near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }
bool is(const std::optional<double>& v, double want, double eps = 1e-6) { return v && near(*v, want, eps); }

Point pt(double pos, double value, bool ends = false)
{
    Point p;
    p.pos = pos;
    p.value = value;
    p.ends = ends;
    return p;
}

Point bez(double pos, double value, float x, float y, float weight = 1.0f)
{
    Point p = pt(pos, value);
    p.curved = true;
    p.x = x;
    p.y = y;
    p.weight = weight;
    return p;
}

Lane laneOf(std::vector<Point> points, double present = 0.3)
{
    Lane lane;
    lane.points = std::move(points);
    lane.value = present;
    return lane;
}

// The curve (0,0), (x,y) with `weight`, (1,1) solved in double: y where its x is u. Its own arithmetic, not the library's.
double exactCurve(double x, double y, double weight, double u)
{
    if (u <= 0) return 0;
    if (u >= 1) return 1;                          // by bisection an upright end would be some 1e-6 short
    double lo = 0, hi = 1;
    const auto at = [&](double c, double t) {
        const double b0 = (1 - t) * (1 - t), b1 = 2 * t * (1 - t) * weight, b2 = t * t;
        return (b0 * 0 + b1 * c + b2 * 1) / (b0 + b1 + b2);
    };
    for (int i = 0; i < 70; ++i) {
        const double mid = (lo + hi) / 2;
        if (at(x, mid) < u) lo = mid;
        else hi = mid;
    }
    return at(y, (lo + hi) / 2);
}

// valueAt with every curved segment solved in double instead of read from tables: what the shape itself says.
std::optional<double> shapeAt(const Lane& lane, double x)
{
    const std::vector<Point>& p = lane.points;
    for (size_t i = p.size(); i-- > 1;) {
        const Point& a = p[i - 1];
        const Point& b = p[i];
        if (a.pos > x || b.pos <= x) continue;
        if (lane.stepped || !a.curved || a.ends || b.pos - a.pos <= kJump) break;
        return a.value + (b.value - a.value) * exactCurve(a.x, a.y, a.weight, (x - a.pos) / (b.pos - a.pos));
    }
    return valueAt(lane, x);
}

// What a plan's lane looks like in Cubase: the values are floats there.
Lane written(const Lane& lane, const Plan& plan)
{
    Lane out = lane;
    out.points = applyPlan(lane.points, plan);
    for (Point& p : out.points) p.value = static_cast<float>(p.value);
    return out;
}

bool samePoints(const std::vector<Point>& a, const std::vector<Point>& b) { return compareReadBack(a, b, 1.0).same(); }

// ------------------------------------------------------------------ values
void testValues()
{
    Lane empty = laneOf({}, 0.7);
    CHECK(is(valueAt(empty, 0), 0.7) && is(valueAt(empty, 1e6), 0.7));
    empty.openEnds = true;
    CHECK(!valueAt(empty, 0) && !valueAt(empty, 100));

    Lane lane = laneOf({ pt(100, 0.2), pt(200, 0.6), pt(300, 0.4) });
    CHECK(is(valueAt(lane, 0), 0.2) && is(valueAt(lane, 100), 0.2));       // before the first point: its value
    CHECK(is(valueAt(lane, 150), 0.4) && is(valueAt(lane, 200), 0.6) && is(valueAt(lane, 250), 0.5));
    CHECK(is(valueAt(lane, 300), 0.4) && is(valueAt(lane, 1e9), 0.4));     // after the last one: its value
    lane.openEnds = true;                                                  // only the empty lane asks for Virgin Territory
    CHECK(is(valueAt(lane, 0), 0.2) && is(valueAt(lane, 400), 0.4));
    CHECK(!valueAt(lane, kNan) && !valueAt(lane, kInf));

    // end flags
    lane = laneOf({ pt(100, 0.2, true), pt(200, 0.6, true), pt(300, 0.4), pt(400, 0.8, true) });
    CHECK(is(valueAt(lane, 50), 0.2) && is(valueAt(lane, 100), 0.2));      // at or before the first: a value
    CHECK(!valueAt(lane, 100.5) && !valueAt(lane, 199));
    CHECK(!valueAt(lane, 200) && !valueAt(lane, 250));                     // at an inner end point too
    CHECK(is(valueAt(lane, 300), 0.4) && is(valueAt(lane, 350), 0.6));
    CHECK(is(valueAt(lane, 400), 0.8) && !valueAt(lane, 400.001));         // at the last one there is a value

    // a switch holds, whatever the shape
    lane = laneOf({ pt(100, 0), bez(200, 1, 0.9f, 0.1f), pt(300, 0) });
    lane.stepped = true;
    CHECK(is(valueAt(lane, 199.9), 0) && is(valueAt(lane, 200), 1) && is(valueAt(lane, 299.9), 1) && is(valueAt(lane, 300), 0));

    // two points closer than a jump: the left one holds between them
    lane = laneOf({ pt(100, 0.2), pt(100.0004, 0.9), pt(101, 0.9) });
    CHECK(is(valueAt(lane, 100.0002), 0.2) && is(valueAt(lane, 100.0004), 0.9));
    lane.points[1].pos = 100.002;                                          // further apart: a line
    CHECK(is(valueAt(lane, 100.001), 0.55));
    lane = laneOf({ pt(100, 0.2), pt(100, 0.9), pt(200, 0.5) });
    CHECK(is(valueAt(lane, 100), 0.2) && is(valueAt(lane, 150), 0.7));     // one position twice: the later one leads on

    // curves, against the same curve solved exactly: Cubase's tables are off by up to some 2e-6 of the range
    for (const auto& c : { std::vector<float>{ 0.5f, 0.5f, 1 }, { 0.3f, 0.7f, 1 }, { 0.8f, 0.2f, 1 }, { 0.2f, 0.8f, 2.5f },
                           { 0.9f, 0.6f, 0.4f } }) {
        lane = laneOf({ bez(1000, 0.1, c[0], c[1], c[2]), pt(3000, 0.9) });
        Lane down = laneOf({ bez(1000, 0.9, c[0], c[1], c[2]), pt(3000, 0.1) });
        for (int i = 0; i <= 400; ++i) {
            const double pos = 1000 + i * 5.0, v = exactCurve(c[0], c[1], c[2], i / 400.0);
            CHECK(is(valueAt(lane, pos), 0.1 + 0.8 * v, 2e-6));
            CHECK(is(valueAt(down, pos), 0.9 - 0.8 * v, 2e-6));
        }
    }
    // a vertical start: what Cubase's tables make of it, inside the two values
    lane = laneOf({ bez(0, 0.25, 0.0f, 1.0f), pt(1000, 0.75) });
    double last = 0.25;
    for (int i = 0; i <= 1000; ++i) {
        const auto v = valueAt(lane, i);
        CHECK(v && *v >= last - 1e-12 && *v <= 0.75);
        if (v) last = *v;
    }
    // equal ends: flat whatever the control point
    lane = laneOf({ bez(0, 0.4, 0.1f, 0.9f), pt(1000, 0.4) });
    CHECK(is(valueAt(lane, 333), 0.4, 0));
}

// ------------------------------------------------------------------ halves of a curve
double halved(const CurveHalves& h, double u)
{
    if (u <= h.atX) return h.atY * exactCurve(h.left.x, h.left.y, h.left.weight, u / h.atX);
    return h.atY + (1 - h.atY) * exactCurve(h.right.x, h.right.y, h.right.weight, (u - h.atX) / (1 - h.atX));
}

void testHalves()
{
    std::mt19937 rng(20261223);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    double worstDouble = 0, worstFloat = 0;
    for (int n = 0; n < 3000; ++n) {
        const bool extreme = n % 3 == 0;
        const float x = extreme && unit(rng) < 0.5 ? static_cast<float>(unit(rng) < 0.5) : static_cast<float>(unit(rng));
        const float y = extreme && unit(rng) < 0.5 ? static_cast<float>(unit(rng) < 0.5) : static_cast<float>(unit(rng));
        const float w = static_cast<float>(std::exp((unit(rng) - 0.5) * (extreme ? 8.0 : 3.0)));
        const double share = 0.001 + 0.998 * unit(rng);
        const CurveHalves h = splitCurve({ x, y, w }, share);
        CHECK(near(h.atX, share, 1e-12) && near(h.atY, exactCurve(x, y, w, share), 1e-9));
        for (const CurveShape& s : { h.left, h.right })
            CHECK(s.x >= 0 && s.x <= 1 && s.y >= 0 && s.y <= 1 && s.weight > 0 && std::isfinite(s.weight));
        CurveHalves stored = h;                              // as the point keeps them
        for (CurveShape* s : { &stored.left, &stored.right })
            *s = { static_cast<float>(s->x), static_cast<float>(s->y), static_cast<float>(s->weight) };
        stored.atY = static_cast<float>(h.atY);
        double exact = 0, rounded = 0;
        for (int i = 0; i <= 100; ++i) {
            const double u = i / 100.0, whole = exactCurve(x, y, w, u);
            exact = std::max(exact, std::fabs(halved(h, u) - whole));
            rounded = std::max(rounded, std::fabs(halved(stored, u) - whole));
        }
        CHECK(exact < 1e-9);
        CHECK(rounded < 2e-6);
        worstDouble = std::max(worstDouble, exact);
        worstFloat = std::max(worstFloat, rounded);
    }
    std::printf("  halves of 3000 curves, of the segment's value range: %.1e in double, %.1e with float control points\n",
                worstDouble, worstFloat);
}

// ------------------------------------------------------------------ requests
void testRequests()
{
    Lane lane = laneOf({});
    lane.end = 1000;
    const auto why = [&](double from, double to, std::vector<Point> p) { return checkRequest(lane, from, to, p).why; };
    CHECK(why(0, 100, {}) == Refusal::None && why(0, 0, { pt(0, 0) }) == Refusal::None);
    CHECK(why(900, 1000, { pt(900, 1), pt(1000, 0) }) == Refusal::None);
    CHECK(why(kNan, 1, {}) == Refusal::NotANumber && why(0, kInf, {}) == Refusal::NotANumber);
    CHECK(why(-1, 10, {}) == Refusal::BadRange && why(10, 9, {}) == Refusal::BadRange && why(0, 1001, {}) == Refusal::BadRange);
    CHECK(why(0, 100, std::vector<Point>(kMaxPoints + 1)) == Refusal::TooManyPoints);
    CHECK(why(0, 100, { pt(kNan, 0) }) == Refusal::NotANumber && why(0, 100, { pt(1, kNan) }) == Refusal::NotANumber);
    CHECK(why(0, 100, { pt(1, 1.01) }) == Refusal::ValueOutOfRange && why(0, 100, { pt(1, -0.01) }) == Refusal::ValueOutOfRange);
    CHECK(why(0, 100, { pt(5, 0), pt(5, 1) }) == Refusal::NotRising && why(0, 100, { pt(5, 0), pt(4, 1) }) == Refusal::NotRising);
    CHECK(why(10, 20, { pt(9, 0) }) == Refusal::PointOutsideRange && why(10, 20, { pt(21, 0) }) == Refusal::PointOutsideRange);
    CHECK(why(10, 20, { pt(9.995, 0), pt(20.005, 0) }) == Refusal::None);     // within 1/100 tick
    CHECK(why(0, 100, { bez(1, 0, 1.5f, 0.5f) }) == Refusal::BadCurve && why(0, 100, { bez(1, 0, 0.5f, -0.1f) }) == Refusal::BadCurve);
    CHECK(why(0, 100, { bez(1, 0, 0.5f, 0.5f, 0) }) == Refusal::BadCurve);
    CHECK(why(0, 100, { bez(1, 0, 0.5f, 0.5f, static_cast<float>(kInf)) }) == Refusal::NotANumber);
    const Verdict v = checkRequest(lane, 0, 100, { pt(1, 0), pt(2, 7) });
    CHECK(v.why == Refusal::ValueOutOfRange && v.item == 1 && !v.ok());

    // two at one position: only when the points are written as they are
    CHECK(checkRequest(lane, 0, 100, { pt(5, 0), pt(5, 1) }, After::Nothing).ok());
    CHECK(checkRequest(lane, 0, 100, { pt(5, 0), pt(4, 1) }, After::Nothing).why == Refusal::NotRising);

    lane.curvesWritable = false;
    CHECK(why(0, 100, { bez(1, 0, 0.2f, 0.8f) }) == Refusal::NoCurves && why(0, 100, { pt(1, 0) }) == Refusal::None);
    lane.stepped = true;                                                      // a switch has no curves to write
    CHECK(why(0, 100, { bez(1, 0, 0.2f, 0.8f) }) == Refusal::None);
    CHECK(checkRequest(lane, 0, 100, { bez(1, 0, 0.2f, 0.8f) }, After::Nothing).why == Refusal::NoCurves);

    // a refused request plans nothing
    const Plan plan = planReplace(laneOf({ pt(5, 0.5) }), 0, 100, { pt(1, 2) }, After::Keep);
    CHECK(plan.verdict.why == Refusal::ValueOutOfRange && plan.remove.empty() && plan.insert.empty() && !plan.firstOfEmptyLane);
}

// ------------------------------------------------------------------ plans, one rule at a time
struct Want {
    double pos, value;
    bool   ends = false;
};
bool inserts(const Plan& plan, std::initializer_list<Want> want)
{
    if (plan.insert.size() != want.size()) return false;
    size_t i = 0;
    for (const Want& w : want) {
        const Point& p = plan.insert[i++];
        if (!near(p.pos, w.pos, 1e-9) || !near(p.value, w.value, 1e-6) || p.ends != w.ends) return false;
    }
    return true;
}
bool removes(const Plan& plan, std::initializer_list<int> want) { return plan.remove == std::vector<int>(want); }

void testEmptyLane()
{
    Lane lane = laneOf({}, 0.3);
    const std::vector<Point> ramp{ pt(1000, 0.1), pt(2000, 0.9) };

    // the point at 0, the guard before, the new points, the guard after
    Plan p = planReplace(lane, 1000, 2000, ramp, After::Keep);
    CHECK(p.verdict.ok() && p.firstOfEmptyLane && removes(p, {}));
    CHECK(inserts(p, { { 0, 0.3 }, { 999, 0.3 }, { 1000, 0.1 }, { 2000, 0.9 }, { 2001, 0.3 } }));
    Lane now = written(lane, p);
    CHECK(is(valueAt(now, 0), 0.3) && is(valueAt(now, 999), 0.3) && is(valueAt(now, 1500), 0.5));
    CHECK(is(valueAt(now, 2001), 0.3) && is(valueAt(now, 1e7), 0.3));

    // Hold: no guard after
    p = planReplace(lane, 1000, 2000, ramp, After::Hold);
    CHECK(inserts(p, { { 0, 0.3 }, { 999, 0.3 }, { 1000, 0.1 }, { 2000, 0.9 } }));

    // the first new value is the present one: the point at 0 is enough
    p = planReplace(lane, 1000, 2000, { pt(1000, 0.3), pt(2000, 0.9) }, After::Keep);
    CHECK(inserts(p, { { 0, 0.3 }, { 1000, 0.3 }, { 2000, 0.9 }, { 2001, 0.3 } }));

    // from 0: nothing before
    p = planReplace(lane, 0, 2000, { pt(0, 0.1), pt(2000, 0.9) }, After::Keep);
    CHECK(p.firstOfEmptyLane && inserts(p, { { 0, 0.1 }, { 2000, 0.9 }, { 2001, 0.3 } }));
    p = planReplace(lane, 0.5, 2000, { pt(0.5, 0.1) }, After::Hold);      // nearer to 0 than a tick
    CHECK(inserts(p, { { 0, 0.3 }, { 0.5, 0.1 } }));

    // up to the end of the project: nothing after
    lane.end = 2000;
    p = planReplace(lane, 1000, 2000, ramp, After::Keep);
    CHECK(inserts(p, { { 0, 0.3 }, { 999, 0.3 }, { 1000, 0.1 }, { 2000, 0.9 } }));
    lane.end = kInf;

    // Virgin Territory: the point at 0 ends at once, the last one ends too, no guards
    lane.openEnds = true;
    p = planReplace(lane, 1000, 2000, ramp, After::Keep);
    CHECK(p.firstOfEmptyLane && inserts(p, { { 0, 0.3, true }, { 1000, 0.1 }, { 2000, 0.9, true } }));
    now = written(lane, p);
    CHECK(!valueAt(now, 500) && !valueAt(now, 999) && is(valueAt(now, 1500), 0.5) && !valueAt(now, 2001));
    p = planReplace(lane, 1000, 2000, ramp, After::Hold);
    CHECK(inserts(p, { { 0, 0.3, true }, { 1000, 0.1 }, { 2000, 0.9 } }));

    // nothing to write, nothing to remove
    p = planReplace(lane, 1000, 2000, {}, After::Keep);
    CHECK(p.verdict.ok() && p.remove.empty() && p.insert.empty() && !p.firstOfEmptyLane);
}

void testLines()
{
    const Lane lane = laneOf({ pt(0, 0.2), pt(1000, 0.4), pt(2000, 0.8), pt(3000, 0.6) });
    Plan p = planReplace(lane, 900, 2100, { pt(1500, 1.0) }, After::Keep);
    CHECK(removes(p, { 1, 2 }) && !p.firstOfEmptyLane && p.rewritten == -1);
    CHECK(inserts(p, { { 899, 0.3798 }, { 1500, 1.0 }, { 2101, 0.7798 } }));

    // only remove
    p = planReplace(lane, 900, 2100, {}, After::Keep);
    CHECK(removes(p, { 1, 2 }) && inserts(p, { { 899, 0.3798 }, { 2101, 0.7798 } }));
    CHECK(samePoints(planReplace(lane, 900, 2100, {}, After::Hold).insert, p.insert));

    // a range without points and nothing to write
    p = planReplace(lane, 1100, 1200, {}, After::Keep);
    CHECK(p.verdict.ok() && p.remove.empty() && p.insert.empty());

    // one point, from == to, on an existing one
    p = planReplace(lane, 1000, 1000, { pt(1000, 0.9) }, After::Keep);
    CHECK(removes(p, { 1 }) && inserts(p, { { 999, 0.3998 }, { 1000, 0.9 }, { 1001, 0.4004 } }));

    // the values that are there: the same lane, no guard needed where the point itself is written again
    p = planReplace(lane, 1000, 2000, { pt(1000, 0.4), pt(2000, 0.8) }, After::Keep);
    CHECK(removes(p, { 1, 2 }) && inserts(p, { { 1000, 0.4 }, { 2000, 0.8 } }) && samePoints(written(lane, p).points, lane.points));

    // a point within the tick before or after the range is guard enough
    p = planReplace(lane, 1000.5, 1999.5, { pt(1500, 0.5) }, After::Keep);
    CHECK(removes(p, {}) && inserts(p, { { 1500, 0.5 } }));

    // the whole lane, from 0 to the end: it is empty then
    Lane whole = lane;
    whole.end = 3000;
    p = planReplace(whole, 0, 3000, {}, After::Keep);
    CHECK(removes(p, { 0, 1, 2, 3 }) && p.insert.empty() && !p.firstOfEmptyLane);

    // a flat stretch needs no guards
    const Lane level = laneOf({ pt(0, 0.5), pt(5000, 0.5) });
    p = planReplace(level, 1000, 2000, { pt(1000, 0.5), pt(1500, 0.9), pt(2000, 0.5) }, After::Keep);
    CHECK(inserts(p, { { 1000, 0.5 }, { 1500, 0.9 }, { 2000, 0.5 } }));

    // Hold: the last new value up to just before the next point
    p = planReplace(lane, 900, 2100, { pt(1500, 1.0) }, After::Hold);
    CHECK(inserts(p, { { 899, 0.3798 }, { 1500, 1.0 }, { 2999, 1.0 } }));
    const Lane now = written(lane, p);
    CHECK(is(valueAt(now, 2500), 1.0) && is(valueAt(now, 3000), 0.6));
}

void testEndFlags()
{
    Lane lane = laneOf({ pt(1000, 0.2), pt(2000, 0.4, true), pt(5000, 0.8) });
    lane.openEnds = true;
    // no value after the range before: the last new point ends the curve
    Plan p = planReplace(lane, 1500, 2500, { pt(1500, 0.6), pt(2500, 0.7) }, After::Keep);
    CHECK(inserts(p, { { 1499, 0.2998 }, { 1500, 0.6 }, { 2500, 0.7, true } }));
    Lane now = written(lane, p);
    CHECK(!valueAt(now, 2501) && !valueAt(now, 4999) && is(valueAt(now, 5000), 0.8));
    // Hold: it goes on to the next point
    p = planReplace(lane, 1500, 2500, { pt(1500, 0.6), pt(2500, 0.7) }, After::Hold);
    CHECK(inserts(p, { { 1499, 0.2998 }, { 1500, 0.6 }, { 2500, 0.7 }, { 4999, 0.7 } }));
    // only remove: a point that ends the curve stays at the end of the range
    p = planReplace(lane, 1500, 2500, {}, After::Keep);
    CHECK(removes(p, { 1 }) && inserts(p, { { 1499, 0.2998 }, { 2500, 0.4, true } }));
    now = written(lane, p);
    CHECK(is(valueAt(now, 1499), 0.2998) && !valueAt(now, 2501) && !valueAt(now, 4000));
    // the range begins where there is no value: no guard
    p = planReplace(lane, 3000, 3500, { pt(3000, 0.1), pt(3500, 0.2) }, After::Keep);
    CHECK(inserts(p, { { 3000, 0.1 }, { 3500, 0.2, true } }));
}

void testSteps()
{
    Lane lane = laneOf({ pt(0, 0), pt(1000, 1), pt(3000, 0) });
    lane.stepped = true;
    // values only at the steps: the left one holds, the value returns a tick after the range
    Plan p = planReplace(lane, 1500, 2500, { pt(1500, 0), pt(2000, 1), pt(2500, 0) }, After::Keep);
    CHECK(removes(p, {}) && inserts(p, { { 1500, 0 }, { 2000, 1 }, { 2500, 0 }, { 2501, 1 } }));
    // a ramp or a curve asked of a switch: the values at those positions, no shape
    p = planReplace(lane, 1500, 2500, { bez(1500, 0.25, 0.1f, 0.9f), pt(2500, 1) }, After::Keep);
    CHECK(inserts(p, { { 1500, 0.25 }, { 2500, 1 } }) && !p.insert[0].curved && p.rewritten == -1);
    const Lane now = written(lane, p);
    CHECK(is(valueAt(now, 1499), 1) && is(valueAt(now, 2000), 0.25) && is(valueAt(now, 2500), 1) && is(valueAt(now, 3000), 0));
    // before the first step of all there is its value: kept by a guard
    Lane late = laneOf({ pt(5000, 1) });
    late.stepped = true;
    p = planReplace(late, 1000, 2000, { pt(1000, 0) }, After::Keep);
    CHECK(inserts(p, { { 999, 1 }, { 1000, 0 }, { 2001, 1 } }));
    // Hold on a switch needs no second point
    p = planReplace(lane, 1500, 2500, { pt(1500, 0) }, After::Hold);
    CHECK(inserts(p, { { 1500, 0 } }));
}

void testCurves()
{
    // one curve from 1000 to 3000, a range inside it
    const Lane lane = laneOf({ pt(0, 0.1), bez(1000, 0.1, 0.2f, 0.8f, 1.5f), pt(3000, 0.9), pt(4000, 0.9) });
    Plan p = planReplace(lane, 1800, 2200, { pt(1800, 0.0), pt(2200, 1.0) }, After::Keep);
    CHECK(p.verdict.ok() && p.rewritten == 1 && removes(p, { 1 }) && p.insert.size() == 5);
    if (p.insert.size() == 5) {
        CHECK(p.insert[0].pos == 1000 && p.insert[0].curved && near(p.insert[0].value, 0.1));   // the neighbour again, first
        CHECK(p.insert[1].pos == 1799 && !p.insert[1].curved);                                 // a line into the new values
        CHECK(p.insert[4].pos == 2201 && p.insert[4].curved);                                  // the curve goes on
        const Lane now = written(lane, p);
        for (int pos = 0; pos <= 4500; pos += 7)
            if (pos <= 1799 || pos >= 2201) CHECK(is(valueAt(now, pos), *valueAt(lane, pos), 2e-6));
    }
    // only remove inside a curve: nothing is there, nothing to do
    p = planReplace(lane, 1800, 2200, {}, After::Keep);
    CHECK(p.verdict.ok() && p.remove.empty() && p.insert.empty());

    // Hold: the right half is not needed
    p = planReplace(lane, 1800, 2200, { pt(1800, 0.0) }, After::Hold);
    CHECK(p.rewritten == 1 && p.insert.back().pos == 2999 && !p.insert.back().curved);

    // ranges on the points themselves with their values: the curve is not touched, or goes on from the new point
    p = planReplace(lane, 3000, 3500, { pt(3000, 0.9), pt(3500, 0.2) }, After::Keep);
    CHECK(p.rewritten == -1 && removes(p, { 2 }) && inserts(p, { { 3000, 0.9 }, { 3500, 0.2 }, { 3501, 0.9 } }));
    p = planReplace(lane, 500, 1000, { pt(500, 0.5), pt(1000, 0.1) }, After::Keep);
    CHECK(p.rewritten == -1 && removes(p, { 1 }) && p.insert.size() == 3);
    CHECK(p.insert.size() == 3 && p.insert[2].pos == 1000 && p.insert[2].curved && p.insert[2].weight == 1.5f);
    // with another value at the point, the half before the guard is what stays
    p = planReplace(lane, 3000, 3500, { pt(3000, 0.5) }, After::Keep);
    CHECK(p.rewritten == 1 && p.insert[0].curved);

    // without curve writing: a plan that has to divide one is refused, the others are not
    Lane bare = lane;
    bare.curvesWritable = false;
    p = planReplace(bare, 1800, 2200, { pt(1800, 0.0) }, After::Keep);
    CHECK(p.verdict.why == Refusal::CutsCurve && p.verdict.item == 1 && p.insert.empty() && p.remove.empty() && p.rewritten == -1);
    p = planReplace(bare, 500, 2000, { pt(500, 0.5) }, After::Keep);          // the right border alone
    CHECK(p.verdict.why == Refusal::CutsCurve && p.verdict.item == 1);
    CHECK(planReplace(bare, 500, 2000, { pt(500, 0.5) }, After::Hold).verdict.ok());
    CHECK(planReplace(bare, 500, 1000, { pt(500, 0.5), pt(1000, 0.1) }, After::Keep).verdict.why == Refusal::CutsCurve);
    CHECK(planReplace(bare, 3000, 3500, { pt(3000, 0.9), pt(3500, 0.2) }, After::Keep).verdict.ok());
    CHECK(planReplace(bare, 3500, 3600, { pt(3500, 0.2) }, After::Keep).verdict.ok());

    // a flat curved segment is cut like a line, with or without curve writing
    Lane level = laneOf({ bez(1000, 0.4, 0.2f, 0.8f), pt(3000, 0.4) });
    level.curvesWritable = false;
    p = planReplace(level, 1800, 2200, { pt(2000, 0.9) }, After::Keep);
    CHECK(p.verdict.ok() && p.rewritten == -1 && inserts(p, { { 1799, 0.4 }, { 2000, 0.9 }, { 2201, 0.4 } }));
}

void testPutBack()
{
    const Lane lane = laneOf({ pt(0, 0.1), bez(1000, 0.1, 0.2f, 0.8f), pt(2000, 0.5), pt(2000, 0.9), pt(3000, 0.2, true) });
    const std::vector<Point> old(lane.points.begin() + 1, lane.points.begin() + 4);
    // exactly the given points: no guard, no anchor, nothing divided
    Plan p = planReplace(lane, 900, 2500, { pt(1500, 0.7) }, After::Nothing);
    CHECK(removes(p, { 1, 2, 3 }) && inserts(p, { { 1500, 0.7 } }) && p.rewritten == -1);
    const Lane now = written(lane, p);
    p = planReplace(now, 900, 2500, old, After::Nothing);
    CHECK(p.verdict.ok() && removes(p, { 1 }) && samePoints(written(now, p).points, lane.points));
    p = planReplace(laneOf({}), 900, 2500, old, After::Nothing);
    CHECK(p.firstOfEmptyLane && p.insert.size() == 3 && p.remove.empty());
    p = planReplace(lane, 900, 2500, {}, After::Nothing);
    CHECK(removes(p, { 1, 2, 3 }) && p.insert.empty());
}

// ------------------------------------------------------------------ plans on random lanes
struct Random {
    std::mt19937 rng;
    explicit Random(unsigned seed) : rng(seed) {}
    double unit() { return std::uniform_real_distribution<double>(0.0, 1.0)(rng); }
    int below(int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng); }
    bool one(int in) { return below(in) == 0; }
    double value() { return static_cast<float>(one(2) ? below(5) / 4.0 : unit()); }
    double pos()                                    // of 0 .. 4000 ticks: whole ones, fractions, near each other
    {
        const int kind = below(4);
        return kind == 0   ? below(41) * 100.0
               : kind == 1 ? below(4001) * 1.0
               : kind == 2 ? std::min(below(41) * 100.0 + below(5) * 0.5, 4000.0)
                           : unit() * 4000.0;
    }
    void shape(Point& p, bool extreme)
    {
        p.curved = true;
        p.x = static_cast<float>(extreme && one(2) ? below(2) : extreme ? unit() : 0.15 + 0.7 * unit());
        p.y = static_cast<float>(extreme && one(2) ? below(2) : extreme ? unit() : 0.15 + 0.7 * unit());
        p.weight = static_cast<float>(std::exp((unit() - 0.5) * (extreme ? 6.0 : 2.0)));
    }
};

struct Case {
    Lane               lane;
    double             from = 0, to = 0;
    std::vector<Point> asked;
    After              after = After::Keep;
};

Case randomCase(Random& r, bool stepped, bool openEnds, After after, bool extreme)
{
    Case c;
    c.after = after;
    c.lane.stepped = stepped;
    c.lane.openEnds = openEnds;
    c.lane.value = r.value();
    c.lane.end = r.one(4) ? 4000.0 : 6000.0;
    std::vector<double> at;
    for (int n = r.one(8) ? 0 : 1 + r.below(8); n > 0; --n) at.push_back(r.pos());
    std::sort(at.begin(), at.end());
    for (double pos : at) {
        Point p = pt(pos, r.value(), r.one(7));
        if (r.one(3)) r.shape(p, extreme);
        c.lane.points.push_back(p);
    }
    const auto border = [&]() {
        if (!c.lane.points.empty() && r.one(2)) {
            const double on = c.lane.points[r.below(static_cast<int>(c.lane.points.size()))].pos;
            const double off[] = { 0, 0, 0, 0.005, -0.005, 0.5, -0.5, 1, -1, 1.5, -1.5 };
            return std::clamp(on + off[r.below(11)], 0.0, c.lane.end);
        }
        return r.one(8) ? 0.0 : r.one(8) ? c.lane.end : r.pos();
    };
    c.from = border();
    c.to = r.one(12) ? c.from : border();
    if (c.to < c.from) std::swap(c.from, c.to);

    std::vector<double> where;
    for (int n = r.one(6) ? 0 : 1 + r.below(5); n > 0; --n)
        where.push_back(r.one(4) ? c.from : r.one(4) ? c.to : c.from + r.unit() * (c.to - c.from));
    std::sort(where.begin(), where.end());
    for (double pos : where) {
        if (!c.asked.empty() && pos - c.asked.back().pos < 0.01) continue;
        Point p = pt(pos, r.value(), r.one(9));
        if (r.one(4)) r.shape(p, extreme);
        // sometimes what is there already
        for (const Point& q : c.lane.points)
            if (q.pos == pos && r.one(2)) p.value = q.value;
        c.asked.push_back(p);
    }
    return c;
}

struct Worst {
    double outside = 0, dividedOutside = 0, shape = 0, inside = 0;
    int    plans = 0, refused = 0, divided = 0, samples = 0;
};

// The difference of two answers: 0 when both say "no value", infinity when only one does.
double apart(const std::optional<double>& a, const std::optional<double>& b)
{
    if (a.has_value() != b.has_value()) return kInf;
    return a ? std::fabs(*a - *b) : 0.0;
}

// `loose`: what a plan that writes halves of a curve may differ by; every other plan holds to the values' own precision
void judge(Random& r, const Case& c, double loose, double shapeLimit, Worst& worst)
{
    const Plan plan = planReplace(c.lane, c.from, c.to, c.asked, c.after);
    CHECK(plan.verdict.ok());
    if (!plan.verdict.ok()) return;
    ++worst.plans;
    worst.divided += plan.rewritten >= 0 ? 1 : 0;

    // the shape of the plan
    bool ascending = true;
    for (size_t i = 0; i < plan.remove.size(); ++i)
        ascending = ascending && plan.remove[i] >= 0 && plan.remove[i] < static_cast<int>(c.lane.points.size()) &&
                    (!i || plan.remove[i] > plan.remove[i - 1]);
    CHECK(ascending);
    for (size_t i = 0; i < plan.insert.size(); ++i) {
        CHECK(plan.insert[i].value >= 0 && plan.insert[i].value <= 1 && plan.insert[i].pos >= 0);
        CHECK(!i || plan.insert[i].pos > plan.insert[i - 1].pos);
    }
    CHECK(plan.firstOfEmptyLane == (c.lane.points.empty() && !plan.insert.empty()));
    if (plan.rewritten >= 0)
        CHECK(!plan.remove.empty() && plan.remove[0] == plan.rewritten && plan.insert[0].pos == c.lane.points[plan.rewritten].pos &&
              plan.insert[0].value == c.lane.points[plan.rewritten].value && plan.insert[0].curved);

    // without curve writing: refused exactly when the plan would have to write a curve that was not asked for
    Case bare = c;
    bare.lane.curvesWritable = false;
    for (Point& p : bare.asked) p.curved = false;
    Case full = c;
    full.asked = bare.asked;
    const Plan can = planReplace(full.lane, full.from, full.to, full.asked, full.after);
    const Plan cannot = planReplace(bare.lane, bare.from, bare.to, bare.asked, bare.after);
    const bool needs = std::any_of(can.insert.begin(), can.insert.end(), [](const Point& p) { return p.curved; });
    CHECK(cannot.verdict.ok() != needs);
    if (!cannot.verdict.ok()) {
        ++worst.refused;
        CHECK(cannot.verdict.why == Refusal::CutsCurve && cannot.insert.empty() && cannot.remove.empty());
    } else {
        CHECK(samePoints(cannot.insert, can.insert) && cannot.remove == can.remove);
    }

    const Lane now = written(c.lane, plan);
    const double tick = c.lane.tick, same = kSameTicks * tick;
    for (size_t i = 1; i < now.points.size(); ++i) CHECK(now.points[i].pos >= now.points[i - 1].pos);

    std::vector<double> xs;
    for (int i = 0; i < 60; ++i) xs.push_back(r.unit() * std::min(c.lane.end, 5000.0));
    for (const auto* list : { &c.lane.points, &now.points })
        for (size_t i = 0; i < list->size(); ++i) {
            const double p = (*list)[i].pos;
            for (double d : { -1.0, -0.3, 0.0, 0.3, 1.0 }) xs.push_back(p + d * tick);
            if (i) {
                const double q = (*list)[i - 1].pos;
                for (double share : { 0.02, 0.25, 0.5, 0.75, 0.98 }) xs.push_back(q + share * (p - q));
            }
        }
    for (double b : { 0.0, c.from - tick, c.to + tick, c.from, c.to, c.lane.end }) xs.push_back(b);

    // at the very position of an end flag the answer depends on whether a point follows: not a stretch of the curve
    const auto onEnd = [&](double x) {
        for (const auto* list : { &c.lane.points, &now.points, &c.asked })
            for (const Point& p : *list)
                if (p.ends && p.pos == x) return true;
        for (const Point& p : plan.insert)
            if (p.ends && p.pos == x) return true;
        return false;
    };

    const bool hold = c.after == After::Hold && !c.asked.empty();
    const Point* right = nullptr;                                   // the first point after the range
    for (const Point& p : c.lane.points)
        if (p.pos > c.to + same) {
            right = &p;
            break;
        }
    const bool hasBefore = c.from > same;
    const double beforeTo = std::max(c.from - tick, 0.0);
    const double afterFrom = std::min(c.to + tick, c.lane.end);
    const bool hasAfter = afterFrom > c.to + same;

    // every asked point is written as asked; one at a border may move onto the point that was there (1/100 tick)
    Lane asked = c.lane;
    asked.points = c.asked;
    for (size_t i = 0; i < asked.points.size(); ++i) {
        Point& p = asked.points[i];
        p.value = static_cast<float>(p.value);
        if (c.lane.stepped) p.curved = false;
        const Point* wrote = nullptr;
        for (const Point& q : plan.insert)
            if (std::fabs(q.pos - p.pos) <= same && std::fabs(q.value - p.value) <= 2 * kFlatValue) wrote = &q;
        CHECK(wrote != nullptr);
        if (!wrote) return;
        CHECK(!p.ends || wrote->ends);
        if (i + 1 < asked.points.size())
            CHECK(wrote->curved == p.curved && (!p.curved || (wrote->x == p.x && wrote->y == p.y && wrote->weight == p.weight)));
        p.pos = wrote->pos;
    }
    const bool curves = std::any_of(plan.insert.begin(), plan.insert.end(), [](const Point& p) { return p.curved; });
    const double tolerance = curves ? loose : 2e-6;

    for (double x : xs) {
        if (x < 0 || x > c.lane.end || onEnd(x)) continue;
        // an empty lane in Virgin Territory: at 0 itself the point there has its value
        if (c.lane.points.empty() && c.lane.openEnds && x == 0) continue;
        double off = 0;
        bool kept = true;                               // the old curve is what belongs here
        if (hasBefore && x <= beforeTo)
            off = apart(valueAt(now, x), valueAt(c.lane, x));
        else if (!hold && hasAfter && x >= afterFrom)
            off = apart(valueAt(now, x), valueAt(c.lane, x));
        else if (hold && right && x > right->pos && x >= afterFrom)
            off = apart(valueAt(now, x), valueAt(c.lane, x));
        else if (hold && x >= afterFrom && (!right || x <= right->pos - tick)) {
            kept = false;
            const Point& lastNew = c.asked.back();
            off = apart(valueAt(now, x), lastNew.ends ? std::nullopt : std::optional<double>(static_cast<float>(lastNew.value)));
        } else {
            if (!asked.points.empty() && x > asked.points.front().pos && x < asked.points.back().pos) {
                const double in = apart(valueAt(now, x), valueAt(asked, x));
                worst.inside = std::max(worst.inside, in);
                ++worst.samples;
                CHECK(in <= tolerance);
            }
            continue;
        }
        double& most = curves ? worst.dividedOutside : worst.outside;
        most = std::max(most, off);
        ++worst.samples;
        CHECK(off <= tolerance);
        if (kept) {                                     // the shapes themselves, whatever the tables make of them
            const double exact = apart(shapeAt(now, x), shapeAt(c.lane, x));
            worst.shape = std::max(worst.shape, exact);
            CHECK(exact <= shapeLimit);                 // what float values and control points cost
        }
    }

    // Put back: the old points of everything the plan touched, written as they were
    if (!plan.insert.empty() || !plan.remove.empty()) {
        double lo = kInf, hi = 0;
        for (int i : plan.remove) lo = std::min(lo, c.lane.points[i].pos), hi = std::max(hi, c.lane.points[i].pos);
        for (const Point& p : plan.insert) lo = std::min(lo, p.pos), hi = std::max(hi, p.pos);
        std::vector<Point> old;
        for (const Point& p : c.lane.points)
            if (p.pos >= lo - same && p.pos <= hi + same) old.push_back(p);
        Lane after = now;
        after.end = std::max(after.end, hi);
        const Plan back = planReplace(after, lo, hi, old, After::Nothing);
        CHECK(back.verdict.ok() && samePoints(written(after, back).points, c.lane.points));
    }
}

void testRandom()
{
    // moderate curves hold to what the values allow; halves of upright ones to what Cubase's tables make of them
    for (int extreme = 0; extreme < 2; ++extreme) {
        Random r(4711u + extreme);
        Worst worst;
        for (int stepped = 0; stepped < 2; ++stepped)
            for (int openEnds = 0; openEnds < 2; ++openEnds)
                for (After after : { After::Keep, After::Hold })
                    for (int n = 0; n < (extreme ? 250 : 1000); ++n)
                        judge(r, randomCase(r, stepped != 0, openEnds != 0, after, extreme != 0), extreme ? 1e-2 : 2e-6,
                              extreme ? 4e-6 : 1e-6, worst);
        std::printf("  %s curves: %d plans, %d divide a curve (%d refused without curve writing), %d samples, "
                    "worst outside %.1e (%.1e where curves are written, %.1e of it in the shapes), inside %.1e\n",
                    extreme ? "any" : "moderate", worst.plans, worst.divided, worst.refused, worst.samples, worst.outside,
                    worst.dividedOutside, worst.shape, worst.inside);
        CHECK(worst.plans == (extreme ? 2000 : 8000) && worst.divided > 50 && worst.refused > 50);
    }

    // a linear track: positions in seconds, a tick about a millisecond
    Random r(99);
    Worst worst;
    const double second = 1.0 / 960.0;
    for (int n = 0; n < 1000; ++n) {
        Case c = randomCase(r, r.one(4), r.one(2), r.one(2) ? After::Keep : After::Hold, false);
        c.lane.tick = second;
        for (Point& p : c.lane.points) p.pos *= second;
        for (Point& p : c.asked) p.pos *= second;
        c.from *= second;
        c.to *= second;
        c.lane.end *= second;
        std::vector<Point> apartOnly;                               // two of ours within a jump would be one jump
        for (const Point& p : c.asked)
            if (apartOnly.empty() || p.pos - apartOnly.back().pos > second) apartOnly.push_back(p);
        c.asked = apartOnly;
        // old points that near are jumps already, and a guard next to one would not be told apart
        std::vector<Point> spaced;
        for (const Point& p : c.lane.points)
            if (spaced.empty() || p.pos - spaced.back().pos > second) spaced.push_back(p);
        c.lane.points = spaced;
        const Plan plan = planReplace(c.lane, c.from, c.to, c.asked, c.after);
        CHECK(plan.verdict.ok());
        if (!plan.verdict.ok() || c.after == After::Hold) continue;
        const Lane now = written(c.lane, plan);
        for (int i = 0; i < 200; ++i) {
            const double x = r.unit() * c.lane.end;
            if (!(c.from > 0.01 * second && x <= c.from - second) && !(x >= c.to + second)) continue;
            const double off = apart(valueAt(now, x), valueAt(c.lane, x));
            worst.outside = std::max(worst.outside, off);
            ++worst.samples;
            CHECK(off <= 2e-6);
        }
    }
    std::printf("  linear track: %d samples outside, worst %.1e\n", worst.samples, worst.outside);
}

// Whatever comes in, an answer comes out.
void testNoCrash()
{
    Random r(31);
    const double odd[] = { kNan, kInf, -kInf, -1, 0, 0.5, 1, 2, 1e300, -0.0 };
    for (int n = 0; n < 3000; ++n) {
        Case c = randomCase(r, r.one(2), r.one(2), static_cast<After>(r.below(3)), true);
        switch (r.below(6)) {
        case 0: c.from = odd[r.below(10)]; break;
        case 1: c.to = odd[r.below(10)]; break;
        case 2: if (!c.asked.empty()) c.asked[0].pos = odd[r.below(10)]; break;
        case 3: if (!c.asked.empty()) c.asked.back().value = odd[r.below(10)]; break;
        case 4: c.lane.value = odd[r.below(10)]; break;
        default: c.lane.end = odd[r.below(10)]; break;
        }
        c.lane.curvesWritable = !r.one(3);
        const Plan plan = planReplace(c.lane, c.from, c.to, c.asked, c.after);
        const std::vector<Point> out = applyPlan(c.lane.points, plan);
        (void)valueAt(c.lane, odd[r.below(10)]);
        CHECK(plan.verdict.ok() || (plan.insert.empty() && plan.remove.empty() && out.size() == c.lane.points.size()));
    }
}

// ------------------------------------------------------------------ read back
void testReadBack()
{
    const std::vector<Point> planned{ pt(0, 0.25), bez(480, 0.5, 0.2f, 0.8f), pt(960, 0.75, true) };
    CHECK(compareReadBack(planned, planned, 1).same() && compareReadBack({}, {}, 1).same());
    auto read = planned;
    read.pop_back();
    CHECK(compareReadBack(planned, read, 1).what == Mismatch::Count);
    const auto differs = [&](size_t i, auto change) {
        auto other = planned;
        change(other[i]);
        const Difference d = compareReadBack(planned, other, 1);
        return d.same() ? Mismatch::None : d.index == static_cast<int>(i) ? d.what : Mismatch::Count;
    };
    CHECK(differs(1, [](Point& p) { p.pos += 0.009; }) == Mismatch::None);
    CHECK(differs(1, [](Point& p) { p.pos += 0.011; }) == Mismatch::Position);
    CHECK(differs(2, [](Point& p) { p.pos = kNan; }) == Mismatch::Position);
    CHECK(differs(0, [](Point& p) { p.value = static_cast<float>(0.2500005); }) == Mismatch::None);
    CHECK(differs(0, [](Point& p) { p.value += 2e-6; }) == Mismatch::Value);
    CHECK(differs(2, [](Point& p) { p.ends = false; }) == Mismatch::EndFlag);
    CHECK(differs(1, [](Point& p) { p.curved = false; }) == Mismatch::Curve);
    CHECK(differs(1, [](Point& p) { p.y = 0.7f; }) == Mismatch::Curve);
    CHECK(differs(1, [](Point& p) { p.weight = 2; }) == Mismatch::Curve);
    CHECK(differs(0, [](Point& p) { p.curved = true; }) == Mismatch::None);    // a curve with a line's numbers is a line
    // a linear track: the tick is small
    CHECK(compareReadBack({ pt(1, 0) }, { pt(1.001, 0) }, 1.0 / 960).what == Mismatch::Position);

    // applyPlan: the removed ones go, the new ones are where they belong
    Plan plan;
    plan.remove = { 1 };
    plan.insert = { pt(1200, 1), pt(100, 0) };
    CHECK(samePoints(applyPlan(planned, plan), { planned[0], pt(100, 0), planned[2], pt(1200, 1) }));
}

} // namespace

int main()
{
    testValues();
    testHalves();
    testRequests();
    testEmptyLane();
    testLines();
    testEndFlags();
    testSteps();
    testCurves();
    testPutBack();
    testRandom();
    testNoCrash();
    testReadBack();
    std::printf("service_automation selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
