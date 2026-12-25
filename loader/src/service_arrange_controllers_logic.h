#pragma once
// Pure part of the controllers of cubays.exp.arrange (service_arrange_controllers.cpp): their values as Cubase keeps them,
// what may be written, and which events a range means. No Cubase; exercised by
// loader/selftest/service_arrange_controllers_selftest.cpp.
#include <algorithm>
#include <cmath>
#include <numeric>
#include <unordered_set>
#include <vector>
#include "service_arrange_logic.h"

namespace cucu::service::arrange::logic {

constexpr bool hasNumber(uint32_t kind) { return kind == CU_ARR_CTL_CC || kind == CU_ARR_CTL_POLY_PRESSURE; }
constexpr bool isControllerKind(uint32_t kind) { return kind >= CU_ARR_CTL_CC && kind <= CU_ARR_CTL_PROGRAM; }

// ---- values ----
// Cubase keeps every value as one number, 0..1. The lower half of the MIDI steps is that of the full scale, and the upper
// half is stretched, so that the middle is 0.5 and the highest step is 1.
constexpr double exactOfStep(int step, int middle) { return step <= middle ? step * (0.5 / middle) : (step - middle) * (0.5 / (middle - 1)) + 0.5; }
constexpr int stepOfExact(double exact, int middle)
{
    return exact <= 0.5 ? static_cast<int>(exact * (2 * middle)) : static_cast<int>((exact - 0.5) * (2 * (middle - 1)) + 0.5) + middle;
}
constexpr int kMiddle = 64, kBendMiddle = 8192;

// Not for a program change: it is a number, not a value.
constexpr double exactOf(uint32_t kind, int32_t value)
{
    return kind == CU_ARR_CTL_PITCH_BEND ? exactOfStep(value + kBendMiddle, kBendMiddle) : exactOfStep(value, kMiddle);
}
constexpr int32_t valueOf(uint32_t kind, double exact)
{
    return kind == CU_ARR_CTL_PITCH_BEND ? stepOfExact(exact, kBendMiddle) - kBendMiddle : stepOfExact(exact, kMiddle);
}

// ---- limits ----
inline Verdict checkController(const CuArrController& e, double projectEnd, int item)
{
    if (!isControllerKind(e.kind)) return refuse(CU_ARR_BAD_ARG, item, "there is no kind %d of controller", e.kind);
    if (hasNumber(e.kind) && e.number > 127)
        return refuse(CU_ARR_OUT_OF_RANGE, item, "%s %d is not 0 to 127", e.kind == CU_ARR_CTL_CC ? "controller" : "pitch", e.number);
    const bool bend = e.kind == CU_ARR_CTL_PITCH_BEND;
    if ((e.flags & CU_ARR_CTL_EXACT) && e.kind != CU_ARR_CTL_PROGRAM) {
        if (!(e.exact >= 0 && e.exact <= 1)) return refuse(CU_ARR_OUT_OF_RANGE, item, "the exact value %g is not 0 to 1", e.exact);
    } else if (e.value < (bend ? -kBendMiddle : 0) || e.value > (bend ? kBendMiddle - 1 : 127)) {
        return refuse(CU_ARR_OUT_OF_RANGE, item, bend ? "pitch bend %d is not -8192 to 8191" : "value %d is not 0 to 127", e.value);
    }
    if (e.kind == CU_ARR_CTL_PROGRAM && (e.flags & (CU_ARR_CTL_RAMP | CU_ARR_CTL_CURVED)))      // Cubase would not save it
        return refuse(CU_ARR_BAD_ARG, item, "a program change has no ramp");
    if ((e.flags & CU_ARR_CTL_CURVED) && !(e.curveX >= 0 && e.curveX <= 1 && e.curveY >= 0 && e.curveY <= 1 && e.curveWeight > 0 && std::isfinite(e.curveWeight)))
        return refuse(CU_ARR_OUT_OF_RANGE, item, "the control point of a curve is from 0 to 1, its weight above 0");
    if (e.channel > 15) return refuse(CU_ARR_OUT_OF_RANGE, item, "channel %d is not 0 to 15", e.channel);
    if (!std::isfinite(e.positionPpq)) return refuse(CU_ARR_BAD_ARG, item, "the position is not a number");
    if (e.positionPpq < -kEps || e.positionPpq > projectEnd + kEps)        // the part's borders are not limits
        return refuse(CU_ARR_OUT_OF_RANGE, item, "the event is at %.3f, outside the project (0 to %.3f)", e.positionPpq, projectEnd);
    return {};
}

// ---- ranges ----
inline Verdict checkRange(const CuArrControllerRange& r)
{
    if (r.kind && !isControllerKind(r.kind)) return refuse(CU_ARR_BAD_ARG, -1, "there is no kind %u of controller", r.kind);
    if (!std::isfinite(r.fromPpq) || !std::isfinite(r.toPpq) || r.toPpq < r.fromPpq)
        return refuse(CU_ARR_BAD_ARG, -1, "the range does not go from one position to a later one");
    return {};
}

inline bool isIn(const CuArrControllerRange& r, const CuArrController& e)
{
    return (!r.kind || r.kind == e.kind) && (r.number < 0 || !hasNumber(e.kind) || r.number == e.number) &&
           (r.channel < 0 || r.channel == e.channel) && e.positionPpq >= r.fromPpq - kEps && e.positionPpq < r.toPpq - kEps;
}

// The indices of `events` in the order of their positions; those at the same one stay as they are.
inline std::vector<int> byPosition(const CuArrController* events, int count)
{
    std::vector<int> order(static_cast<size_t>(count));
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return events[a].positionPpq < events[b].positionPpq; });
    return order;
}

// Those of `all`, the events of a part in its order, that are in `gone`: the last one first. Undo puts them back in the opposite
// order, each behind the ones at its position, so two values at one position are in their old order again and the same one counts.
inline std::vector<void*> lastFirst(const std::vector<void*>& all, const std::unordered_set<void*>& gone)
{
    std::vector<void*> out;
    for (auto it = all.rbegin(); it != all.rend(); ++it)
        if (gone.count(*it)) out.push_back(*it);
    return out;
}

} // namespace cucu::service::arrange::logic
