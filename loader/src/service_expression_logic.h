#pragma once
// Pure part of the core service cubays.exp.expression (service_expression*.cpp): which curves may be written, the points of a
// ramp, and what a direction over a range changes in a part. No Cubase, no Windows calls; exercised by
// loader/selftest/service_expression_selftest.cpp (links service_arrange_logic.cpp).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>
#include <cubays/service_expression.h>
#include "service_arrange_logic.h"

namespace cucu::service::expression::logic {

using arrange::logic::kEps;
using arrange::logic::kTicks;
using arrange::logic::refuse;
using arrange::logic::TimeMap;
using arrange::logic::Verdict;

// ------------------------------------------------------------------ curves
inline bool sameKey(const CuExprKey& a, const CuExprKey& b) { return a.kind == b.kind && a.number == b.number; }

inline Verdict checkKey(const CuExprKey* key)
{
    if (!key) return refuse(CU_ARR_BAD_ARG, -1, "no expression is named");
    switch (key->kind) {
    case CU_EXPR_CC:
        return key->number >= 0 && key->number <= 127 ? Verdict{} : refuse(CU_ARR_OUT_OF_RANGE, -1, "there is no controller %d", key->number);
    case CU_EXPR_PITCH_BEND: case CU_EXPR_AFTERTOUCH: case CU_EXPR_POLY_PRESSURE:
        return key->number == 0 ? Verdict{} : refuse(CU_ARR_BAD_ARG, -1, "this expression has no number: 0");
    case CU_EXPR_VST3:
        return key->number >= 0 ? Verdict{} : refuse(CU_ARR_OUT_OF_RANGE, -1, "there is no expression %d", key->number);
    }
    return refuse(CU_ARR_BAD_ARG, -1, "%d is no kind of expression", key->kind);
}

// `end`: of the note's release part, in quarter notes from its start.
inline Verdict checkPoints(const CuExprPoint* points, int count, double end)
{
    if (count < 0 || count > CU_EXPR_POINTS_MAX || (count && !points)) return refuse(CU_ARR_BAD_ARG, -1, "a curve takes 0 to %d points", CU_EXPR_POINTS_MAX);
    for (int i = 0; i < count; ++i) {
        const CuExprPoint& p = points[i];
        if (!std::isfinite(p.ppq) || !std::isfinite(p.value)) return refuse(CU_ARR_BAD_ARG, i, "a position or value is no number");
        if (p.flags & ~uint32_t(CU_EXPR_POINT_RAMP)) return refuse(CU_ARR_BAD_ARG, i, "unknown flags of a point");
        if (p.ppq < -kEps || p.ppq > end + kEps) return refuse(CU_ARR_OUT_OF_RANGE, i, "the point at %.3f is outside of the note and its release part (0 to %.3f)", p.ppq, end);
        if (p.value < 0 || p.value > 1) return refuse(CU_ARR_OUT_OF_RANGE, i, "the value %.3f is not in 0 to 1", p.value);
    }
    return {};
}

struct Point { double ppq = 0, value = 0; };

// A distance from a position (the start of a note, for its release part the end) as Cubase keeps it: in ticks, or in seconds in
// a part with linear time base.
class Distance {
public:
    Distance(TimeMap& map, double fromPpq, bool seconds) : map_(map), from_(fromPpq), seconds_(seconds) {}
    double ppqOf(double raw) const
    {
        return arrange::logic::snapTicks(seconds_ ? map_.toTicks(map_.toSeconds(from_ * kTicks) + raw) - from_ * kTicks : raw) / kTicks;
    }
    double rawOf(double ppq) const
    {
        return seconds_ ? map_.toSeconds((from_ + ppq) * kTicks) - map_.toSeconds(from_ * kTicks) : arrange::logic::snapTicks(ppq * kTicks);
    }
private:
    TimeMap& map_;
    double   from_;
    bool     seconds_;
};

constexpr double kRampStep = 0.0099;     // seconds: what Cubase's line tool uses

// What is written for `points`: in order, one per position, ramps as steps. `start`: of the note in the project, quarter notes.
inline Verdict curveOf(TimeMap& map, double start, const CuExprPoint* points, int count, std::vector<Point>& out)
{
    std::vector<CuExprPoint> sorted;
    {
        std::vector<CuExprPoint> all(points, points + count);
        std::stable_sort(all.begin(), all.end(), [](const CuExprPoint& a, const CuExprPoint& b) { return a.ppq < b.ppq; });
        for (const CuExprPoint& p : all) {
            if (!sorted.empty() && p.ppq - sorted.back().ppq <= kEps) sorted.pop_back();
            sorted.push_back(p);
        }
    }
    const auto seconds = [&](double ppq) { return map.toSeconds((start + ppq) * kTicks); };
    out.clear();
    for (size_t i = 0; i < sorted.size(); ++i) {
        const CuExprPoint& a = sorted[i];
        out.push_back({ std::max(0.0, a.ppq), a.value });
        if (!(a.flags & CU_EXPR_POINT_RAMP) || i + 1 == sorted.size() || a.value == sorted[i + 1].value) continue;
        const CuExprPoint& b = sorted[i + 1];
        const double from = seconds(a.ppq), length = seconds(b.ppq) - from;
        const double steps = std::floor(length / kRampStep);
        if (steps + static_cast<double>(out.size()) > CU_EXPR_POINTS_MAX) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the ramps have more than %d points", CU_EXPR_POINTS_MAX);
        for (int k = 1; k < steps; ++k) {
            const double by = k / steps;
            out.push_back({ map.toTicks(from + by * length) / kTicks - start, a.value + by * (b.value - a.value) });
        }
    }
    return {};
}

// ------------------------------------------------------------------ directions
constexpr int kNone = -1;                // instead of a number: the group has ended

struct Direction { double ppq = 0; int32_t number = kNone, group = kNone; };

// Another part of the track. Cubase looks at all its directions, also those outside of its borders, unless it is muted. Of two at
// one position the one in the part further behind counts.
struct OtherPart { bool behind = false, muted = false; std::vector<Direction> has; };

// The one of `group` that holds just before `ppq`, or at it (`at`), in the part and the others. Of the others one at `ppq` always counts.
inline int32_t holding(const std::vector<Direction>& there, const std::vector<OtherPart>& others, int32_t group, double ppq, bool at)
{
    const Direction* last = nullptr;
    const auto look = [&](const std::vector<Direction>& all, bool with) {
        for (const Direction& d : all)
            if (d.group == group && (with ? d.ppq <= ppq + kEps : d.ppq < ppq - kEps) && (!last || d.ppq >= last->ppq - kEps)) last = &d;
    };
    for (const OtherPart& p : others) if (!p.behind && !p.muted) look(p.has, true);
    look(there, at);
    for (const OtherPart& p : others) if (p.behind && !p.muted) look(p.has, true);
    return last ? last->number : kNone;
}

struct DirectionPlan {
    std::vector<size_t>      gone;       // indices in `there`
    std::vector<Direction>   made;
    std::optional<Direction> blocked;    // stands in a part behind this one and would still count in the range
};
// Where a direction ends that holds until `to`. Playback leaves out an event exactly at the end of its part (the lane shows it), and
// the direction would go on in the next part: a tick before.
inline double endInPart(double to, double partEnd) { return std::min(to, partEnd - 1 / arrange::logic::kTicks); }

// `number` (kNone: none of the group) from `from` until `to`; before and after it all stays as it is.
inline DirectionPlan planDirection(const std::vector<Direction>& there, const std::vector<OtherPart>& others, int32_t group, int32_t number, double from, double to)
{
    DirectionPlan plan;
    bool atEnd = false;
    for (size_t i = 0; i < there.size(); ++i) {
        const Direction& d = there[i];
        if (d.group != group) continue;
        if (std::fabs(d.ppq - to) <= kEps) atEnd = true;
        else if (d.ppq >= from - kEps && d.ppq < to) plan.gone.push_back(i);
    }
    if (holding(there, others, group, from, false) != number) plan.made.push_back({ from, number, group });
    // One of another part in the range stays, and `number` is written once more where it stands.
    for (const OtherPart& p : others) {
        if (p.muted) continue;
        for (const Direction& d : p.has) {
            if (d.group != group || d.number == number || d.ppq < from - kEps || d.ppq >= to - kEps) continue;
            if (p.behind) plan.blocked = d;
            else if (std::none_of(plan.made.begin(), plan.made.end(), [&](const Direction& m) { return std::fabs(m.ppq - d.ppq) <= kEps; })) plan.made.push_back({ d.ppq, number, group });
        }
    }
    std::sort(plan.made.begin(), plan.made.end(), [](const Direction& a, const Direction& b) { return a.ppq < b.ppq; });
    const int32_t after = holding(there, others, group, to, true);
    if (!atEnd && after != number) plan.made.push_back({ to, after, group });
    return plan;
}

} // namespace cucu::service::expression::logic
