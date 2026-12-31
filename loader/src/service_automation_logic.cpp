#include "service_automation_logic.h"

#include <algorithm>
#include <cmath>

namespace cucu::service::automation::logic {
namespace {

// ------------------------------------------------------------------ Cubase's curve arithmetic
// Cubase does not solve a curved segment where it reads it: it keeps x(t) and y(t) at 4096 even steps of t, and t at
// 4096 even steps of x found between those, and reads all of them by linear interpolation. The same here, one entry at a
// time, so that our numbers are its numbers.
constexpr int    kLast = 4095;                    // the last entry: the tables hold 0 .. 1 in kLast steps
constexpr double kStep = 0.0002442002442002442;   // 1 / kLast
constexpr double kTiny = 1e-7;                    // Cubase's "these two are one number" in the tables

// One coordinate of the curve (0,0) .. (c) .. (1,1) with the control point's weight, at t.
double coordinate(double c, double weight, double t)
{
    const double a = 1.0 - t, mid = 2.0 * t * a * weight;
    return (mid * c + t * t) / (a * a + mid + t * t);
}

// Table t(x), entry i: t between the two entries of x(t) around i / kLast.
double tOfX(const Point& p, int i)
{
    if (i >= kLast) return 1.0;
    const double want = i * kStep;
    int lo = 0, hi = kLast - 1;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (coordinate(p.x, p.weight, (mid + 1) * kStep) >= want) hi = mid;
        else lo = mid + 1;
    }
    const double x0 = coordinate(p.x, p.weight, lo * kStep), x1 = coordinate(p.x, p.weight, (lo + 1) * kStep);
    const double t0 = lo / static_cast<double>(kLast), t1 = (lo + 1) / static_cast<double>(kLast);
    if (std::fabs(x1 - x0) < kTiny) return t1;
    return (t1 - t0) / (x1 - x0) * (want - x0) + t0;
}

double yOfT(const Point& p, int i)
{
    return i >= kLast ? 1.0 : coordinate(p.y, p.weight, i * kStep);
}

template <class Table> double lookUp(Table entry, double at)
{
    const double i = std::clamp(at * kLast, 0.0, static_cast<double>(kLast));
    const int lo = static_cast<int>(std::floor(i)), hi = static_cast<int>(std::ceil(i));
    const double upper = entry(hi);
    if (hi == lo) return upper;
    const double lower = entry(lo);
    return (upper - lower) * (i - lo) + lower;
}

// Between two points of a moving lane that are more than a jump apart, the left one without an end flag.
double between(const Point& a, const Point& b, double pos)
{
    if (!a.curved) return (b.value - a.value) * (pos - a.pos) / (b.pos - a.pos) + a.value;
    const double u = (pos - a.pos) / (b.pos - a.pos);
    const double t = lookUp([&](int i) { return tOfX(a, i); }, u);
    const double v = lookUp([&](int i) { return yOfT(a, i); }, t);
    if (v < 0) return std::min(a.value, b.value);
    if (v > 1) return std::max(a.value, b.value);
    return (b.value - a.value) * v + a.value;
}

// ------------------------------------------------------------------ helpers
bool flat(double a, double b) { return std::fabs(a - b) <= kFlatValue; }

// The segment from a to b has a shape that moving one of its ends would change.
bool bends(const Lane& lane, const Point& a, const Point& b)
{
    return !lane.stepped && a.curved && a.x != a.y && !a.ends && b.pos - a.pos > kJump && !flat(a.value, b.value);
}

void straighten(Point& p)
{
    p.curved = false;
    p.x = p.y = 0.5f;
    p.weight = 1.0f;
}

void shapeAs(Point& p, const CurveShape& s)
{
    p.curved = true;
    p.x = static_cast<float>(s.x);
    p.y = static_cast<float>(s.y);
    p.weight = static_cast<float>(s.weight);
}

void shapeAs(Point& p, const Point& from)
{
    p.curved = from.curved;
    p.x = from.x;
    p.y = from.y;
    p.weight = from.weight;
}

// The point at `pos` inside the curved segment a .. b, and both halves of its shape.
struct Cut {
    Point       at;       // its curve is the right half
    CurveShape  left;     // what `a` takes on
};
Cut cutAt(const Point& a, const Point& b, double pos)
{
    const CurveHalves h = splitCurve({ a.x, a.y, a.weight }, (pos - a.pos) / (b.pos - a.pos));
    Cut cut{ {}, h.left };
    cut.at.pos = pos;
    cut.at.value = a.value + (b.value - a.value) * h.atY;
    if (!flat(cut.at.value, b.value)) shapeAs(cut.at, h.right);
    return cut;
}

Plan refused(Refusal why, int item)
{
    Plan plan;
    plan.verdict = { why, item };
    return plan;
}

} // namespace

// ------------------------------------------------------------------ values
std::optional<double> valueAt(const Lane& lane, double pos)
{
    const std::vector<Point>& p = lane.points;
    if (!std::isfinite(pos)) return std::nullopt;
    if (p.empty()) return lane.openEnds ? std::nullopt : std::optional<double>(lane.value);
    if (pos <= p.front().pos) return p.front().value;          // also with an end flag
    if (p.back().pos <= pos) {
        if (p.back().pos < pos && p.back().ends) return std::nullopt;
        return p.back().value;
    }
    const auto next = std::upper_bound(p.begin(), p.end(), pos, [](double at, const Point& q) { return at < q.pos; });
    const Point& a = *(next - 1);
    if (a.ends) return std::nullopt;                            // at its own position too, unless it is the last
    if (lane.stepped || next->pos - a.pos <= kJump) return a.value;
    return between(a, *next, pos);
}

// ------------------------------------------------------------------ curves
CurveHalves splitCurve(const CurveShape& whole, double share)
{
    // the t of the cut: x(t) rises with t
    double lo = 0, hi = 1;
    for (int i = 0; i < 64; ++i) {
        const double mid = 0.5 * (lo + hi);
        if (coordinate(whole.x, whole.weight, mid) < share) lo = mid;
        else hi = mid;
    }
    const double s = 0.5 * (lo + hi);

    // de Casteljau on (x w, y w, w)
    struct H { double x, y, w; };
    const auto lerp = [s](const H& a, const H& b) { return H{ a.x + (b.x - a.x) * s, a.y + (b.y - a.y) * s, a.w + (b.w - a.w) * s }; };
    const H control{ whole.x * whole.weight, whole.y * whole.weight, whole.weight };
    const H l = lerp({ 0, 0, 1 }, control), r = lerp(control, { 1, 1, 1 }), m = lerp(l, r);

    CurveHalves h;
    h.atX = m.x / m.w;
    h.atY = m.y / m.w;
    // each half in its own square; a half that does not rise at all keeps the middle
    const auto within = [](double v, double from, double to) { return to - from > 0 ? std::clamp((v - from) / (to - from), 0.0, 1.0) : 0.5; };
    // weights (1, w, W) and (1, w / sqrt(W), 1) are the same curve
    const double end = std::sqrt(m.w);
    h.left = { within(l.x / l.w, 0, h.atX), within(l.y / l.w, 0, h.atY), l.w / end };
    h.right = { within(r.x / r.w, h.atX, 1), within(r.y / r.w, h.atY, 1), r.w / end };
    return h;
}

// ------------------------------------------------------------------ requests
Verdict checkRequest(const Lane& lane, double from, double to, const std::vector<Point>& points, After after)
{
    const double same = kSameTicks * lane.tick;
    if (!std::isfinite(from) || !std::isfinite(to)) return { Refusal::NotANumber, -1 };
    if (from < 0 || to < from || to > lane.end + same) return { Refusal::BadRange, -1 };
    if (points.size() > kMaxPoints) return { Refusal::TooManyPoints, -1 };
    for (size_t i = 0; i < points.size(); ++i) {
        const Point& p = points[i];
        const int item = static_cast<int>(i);
        if (!std::isfinite(p.pos) || !std::isfinite(p.value)) return { Refusal::NotANumber, item };
        if (p.value < 0 || p.value > 1) return { Refusal::ValueOutOfRange, item };
        if (p.curved) {
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.weight)) return { Refusal::NotANumber, item };
            if (p.x < 0 || p.x > 1 || p.y < 0 || p.y > 1 || !(p.weight > 0)) return { Refusal::BadCurve, item };
            if (!lane.curvesWritable && (!lane.stepped || after == After::Nothing)) return { Refusal::NoCurves, item };
        }
        if (i) {
            const double prev = points[i - 1].pos;
            if (p.pos < prev || (p.pos == prev && after != After::Nothing)) return { Refusal::NotRising, item };
        }
        if (p.pos < from - same || p.pos > to + same) return { Refusal::PointOutsideRange, item };
    }
    return {};
}

// ------------------------------------------------------------------ the plan
Plan planReplace(const Lane& lane, double from, double to, const std::vector<Point>& points, After after)
{
    Plan plan;
    plan.verdict = checkRequest(lane, from, to, points, after);
    if (!plan.verdict.ok()) return plan;

    const std::vector<Point>& old = lane.points;
    const double same = kSameTicks * lane.tick;
    size_t first = 0;                                   // old[first, last) lie in the range
    while (first < old.size() && old[first].pos < from - same) ++first;
    size_t last = first;
    while (last < old.size() && old[last].pos <= to + same) ++last;
    if (first == last && points.empty()) return plan;
    if (after == After::Nothing) {
        for (size_t i = first; i < last; ++i) plan.remove.push_back(static_cast<int>(i));
        plan.insert = points;
        plan.firstOfEmptyLane = old.empty() && !points.empty();
        return plan;
    }

    std::vector<Point> fresh = points;
    if (lane.stepped)
        for (Point& p : fresh) straighten(p);

    // what stays next to the range; an empty lane gets a point at 0 that holds what it stood for
    const bool emptyLane = old.empty();
    Point anchor;
    anchor.value = std::clamp(lane.value, 0.0, 1.0);
    anchor.ends = lane.openEnds;                        // Virgin Territory: no value from here to the range
    const bool anchored = emptyLane && from > same;
    const Point* left = anchored ? &anchor : first > 0 ? &old[first - 1] : nullptr;
    const Point* right = last < old.size() ? &old[last] : nullptr;

    // ---- after the range: at most one point, made before the left side because it may be the new points' next one
    std::optional<Point> tail;
    if (after == After::Keep || fresh.empty()) {
        const double at = std::min(to + lane.tick, lane.end);
        const bool pointNear = right && right->pos <= to + lane.tick + same;
        if (!pointNear && at > to + same) {
            const auto before = valueAt(lane, at);
            if (!before) {
                // the curve had ended there: it still has to
                if (!fresh.empty()) fresh.back().ends = true;
                else if (!(left && left->ends)) {
                    tail.emplace();                     // last > first here, or `left` would have ended
                    tail->pos = to;
                    tail->value = old[last - 1].value;
                    tail->ends = true;
                }
            } else {
                const Point* a = last > 0 ? &old[last - 1] : nullptr;     // whose segment `at` lies in
                const bool curve = a && right && bends(lane, *a, *right);
                // a new point where `a` was, with its value, takes over its segment as it is
                const bool joins = a && last > first && !fresh.empty() && !fresh.back().ends &&
                                   std::fabs(fresh.back().pos - a->pos) <= same && flat(fresh.back().value, a->value) && !a->ends;
                const bool held = !fresh.empty() && !fresh.back().ends && flat(fresh.back().value, *before) &&
                                  (!right || lane.stepped || flat(right->value, *before));
                if (joins) {
                    if (curve && !lane.curvesWritable) return refused(Refusal::CutsCurve, static_cast<int>(last - 1));
                    fresh.back().pos = a->pos;
                    fresh.back().value = a->value;
                    if (curve) shapeAs(fresh.back(), *a);
                    else straighten(fresh.back());
                } else if (!held) {
                    if (curve) {
                        tail = cutAt(*a, *right, at).at;
                        if (tail->curved && !lane.curvesWritable) return refused(Refusal::CutsCurve, static_cast<int>(last - 1));
                    } else {
                        tail.emplace();
                        tail->pos = at;
                        tail->value = *before;
                    }
                }
            }
        }
    } else if (right && !lane.stepped && !fresh.back().ends) {
        // Hold: the last value up to just before the next point
        const double at = right->pos - lane.tick;
        if (at > fresh.back().pos + same && !flat(right->value, fresh.back().value)) {
            tail.emplace();
            tail->pos = at;
            tail->value = fresh.back().value;
        }
    }

    // ---- before the range: at most one point, and the left neighbour again when its curve is divided
    std::optional<Point> head, neighbour;
    const bool leftNear = left && left->pos >= from - lane.tick - same;
    if (from > same && !leftNear) {
        const double at = std::max(from - lane.tick, 0.0);
        if (const auto before = valueAt(lane, at)) {
            const Point* next = !fresh.empty() ? &fresh.front() : tail ? &*tail : right;
            const Point* b = left && !anchored && first < old.size() ? &old[first] : nullptr;   // where `left` led
            if (b && !fresh.empty() && std::fabs(fresh.front().pos - b->pos) <= same && flat(fresh.front().value, b->value)) {
                // the same segment as before
                fresh.front().pos = b->pos;
                fresh.front().value = b->value;
            } else {
                const bool held = left ? lane.stepped || (flat(left->value, *before) && (!next || flat(next->value, *before)))
                                       : next && flat(next->value, *before);
                if (!held) {
                    if (b && bends(lane, *left, *b)) {
                        const Cut cut = cutAt(*left, *b, at);
                        head = cut.at;
                        straighten(*head);              // from here it goes over to the new values
                        // a half that does not rise is flat with any curve: the neighbour stays as it is then
                        if (!flat(left->value, head->value)) {
                            if (!lane.curvesWritable) return refused(Refusal::CutsCurve, static_cast<int>(first - 1));
                            neighbour = *left;
                            shapeAs(*neighbour, cut.left);
                            plan.rewritten = static_cast<int>(first - 1);
                        }
                    } else {
                        head.emplace();
                        head->pos = at;
                        head->value = *before;
                    }
                }
            }
        }
    }

    if (neighbour) {
        plan.remove.push_back(plan.rewritten);
        plan.insert.push_back(*neighbour);
    }
    for (size_t i = first; i < last; ++i) plan.remove.push_back(static_cast<int>(i));
    if (anchored) plan.insert.push_back(anchor);
    if (head) plan.insert.push_back(*head);
    plan.insert.insert(plan.insert.end(), fresh.begin(), fresh.end());
    if (tail) plan.insert.push_back(*tail);
    plan.firstOfEmptyLane = emptyLane && !plan.insert.empty();
    return plan;
}

// ------------------------------------------------------------------ reading back
std::vector<Point> applyPlan(const std::vector<Point>& points, const Plan& plan)
{
    std::vector<Point> out;
    size_t gone = 0;
    for (size_t i = 0; i < points.size(); ++i) {
        if (gone < plan.remove.size() && plan.remove[gone] == static_cast<int>(i)) ++gone;
        else out.push_back(points[i]);
    }
    out.insert(out.end(), plan.insert.begin(), plan.insert.end());
    std::stable_sort(out.begin(), out.end(), [](const Point& a, const Point& b) { return a.pos < b.pos; });
    return out;
}

Difference compareReadBack(const std::vector<Point>& planned, const std::vector<Point>& read, double tick)
{
    if (planned.size() != read.size()) return { Mismatch::Count, -1 };
    const auto near = [](double a, double b, double by) { return std::fabs(a - b) <= by; };   // false for a NaN
    for (size_t i = 0; i < planned.size(); ++i) {
        const Point& p = planned[i];
        const Point& r = read[i];
        const int index = static_cast<int>(i);
        if (!near(p.pos, r.pos, kSameTicks * tick)) return { Mismatch::Position, index };
        if (!near(p.value, r.value, kSameValue)) return { Mismatch::Value, index };
        if (p.ends != r.ends) return { Mismatch::EndFlag, index };
        // a curve with the numbers of a line is a line
        const auto line = [](const Point& q) { return !q.curved || (q.x == 0.5f && q.y == 0.5f && q.weight == 1.0f); };
        if (line(p) != line(r) ||
            (!line(p) && !(near(p.x, r.x, kSameValue) && near(p.y, r.y, kSameValue) && near(p.weight, r.weight, kSameValue))))
            return { Mismatch::Curve, index };
    }
    return {};
}

} // namespace cucu::service::automation::logic
