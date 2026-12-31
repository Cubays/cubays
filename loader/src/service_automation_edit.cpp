// cubays.exp.automation: what changes something. A curve is written inside the edit of cubays.exp.arrange that the mod has
// open, by the plan service_automation_logic.h makes; the switches Read and Write need no edit.
#include <algorithm>
#include "log.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_automation_internal.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::automation {

namespace {

Verdict refused(const logic::Verdict& v)
{
    using R = logic::Refusal;
    switch (v.why) {
    case R::None:              return {};
    case R::NotANumber:        return refuse(CU_ARR_BAD_ARG, v.item, "a position, a value or a curve is not a number");
    case R::BadRange:          return refuse(CU_ARR_OUT_OF_RANGE, v.item, "the range is reversed, or it is not inside the project");
    case R::TooManyPoints:     return refuse(CU_ARR_BAD_ARG, v.item, "one call takes 0 to %d points", CU_AUTO_POINTS_MAX);
    case R::ValueOutOfRange:   return refuse(CU_ARR_OUT_OF_RANGE, v.item, "a value is from 0 to 1");
    case R::BadCurve:          return refuse(CU_ARR_OUT_OF_RANGE, v.item, "the control point of a curve is from 0 to 1, its weight above 0");
    case R::NotRising:         return refuse(CU_ARR_BAD_ARG, v.item, "the points are not in the order of their positions");
    case R::PointOutsideRange: return refuse(CU_ARR_OUT_OF_RANGE, v.item, "the point is not in the range");
    case R::NoCurves:          return refuse(CU_AUTO_NO_CURVES, v.item, "curved segments cannot be written on this build of Cubase");
    case R::CutsCurve:         return refuse(CU_AUTO_NO_CURVES, -1, "the range cuts a curved segment, and none can be written on this build of Cubase");
    }
    return refuse(CU_ARR_BAD_ARG, v.item, "the points cannot be written");
}

Verdict cubaseRefused(const char* what, int item = -1) { return refuse(CU_ARR_FAILED, item, "Cubase refused to %s", what); }

std::vector<logic::Point> pointsOf(Positions& at, const CuAutoPoint* points, int count)
{
    std::vector<logic::Point> all;
    all.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        const CuAutoPoint& in = points[i];
        logic::Point p;
        p.pos = at.toLane(in.ppq);
        p.value = in.value;
        p.ends = (in.flags & CU_AUTO_POINT_ENDS) != 0;
        if (in.flags & CU_AUTO_POINT_CURVED) {
            p.curved = true;
            p.x = in.curveX;
            p.y = in.curveY;
            p.weight = in.curveWeight;
        }
        all.push_back(p);
    }
    return all;
}

Verdict replace(const Project& project, const CuAutoTarget& want, double fromPpq, double toPpq, const CuAutoPoint* points, int count,
                logic::After after, CuAutoWritten& written)
{
    Curve c;
    if (Verdict v = findTarget(want, c.target); !v.ok()) return v;
    readCurve(project, c);
    if (Verdict v = checkWritable(c); !v.ok()) return v;
    // Cubase is not asked for the seconds of a position no project has.
    const auto beyond = [](double ppq) { return !(ppq >= 0 && ppq <= arrange::kMaxPpq); };
    if (beyond(fromPpq) || beyond(toPpq)) return refused({ logic::Refusal::BadRange, -1 });
    for (int i = 0; i < count; ++i)
        if (beyond(points[i].ppq)) return refused({ logic::Refusal::PointOutsideRange, i });

    Positions at(project.iface, c.target);
    const double from = at.toLane(fromPpq), to = at.toLane(toPpq);
    c.is.tick = std::min(at.tick(from), at.tick(to));
    const logic::Plan plan = logic::planReplace(c.is, from, to, pointsOf(at, points, count), after);
    if (!plan.verdict.ok()) return refused(plan.verdict);

    written.valueBefore = c.is.value;
    written.removed = static_cast<int32_t>(plan.remove.size());
    written.added = static_cast<int32_t>(plan.insert.size());
    double first = from, last = to;
    for (int i : plan.remove) { first = std::min(first, c.is.points[i].pos); last = std::max(last, c.is.points[i].pos); }
    for (const logic::Point& p : plan.insert) { first = std::min(first, p.pos); last = std::max(last, p.pos); }
    written.fromPpq = std::min(fromPpq, at.toPpq(first));
    written.toPpq = std::max(toPpq, at.toPpq(last));
    if (plan.remove.empty() && plan.insert.empty()) return {};

    if (!c.lane) {
        c.lane = makeLane(c.target);
        if (!c.lane) return refuse(CU_AUTO_CANNOT, -1, "Cubase has no place for this curve on the track");
        written.laneMade = 1;
        if (lockedByUser(c.lane)) return refuse(CU_ARR_LOCKED, -1, "the curve is locked, or its value is not in use");
    }
    PointEdit step(project.iface, c.lane);
    if (!step) return cubaseRefused("open the curve");
    for (int i : plan.remove)
        if (!step.remove(c.objects[i])) return cubaseRefused("take a point out");
    for (size_t i = 0; i < plan.insert.size(); ++i)
        if (!step.insert(at, plan.insert[i], plan.firstOfEmptyLane && i == 0)) return cubaseRefused("put a point in");
    step.commit();

    const logic::Difference d = logic::compareReadBack(logic::applyPlan(c.is.points, plan), readPoints(c.lane), c.is.tick);
    if (d.same()) return {};
    CU_LOGW("cubays.exp.automation: point %d reads back differently (%d)", d.index, static_cast<int>(d.what));
    return cubaseRefused("keep the points as they were given");
}

} // namespace

int editPointsReplace(const CuHost* self, const CuAutoTarget* target, double fromPpq, double toPpq, const CuAutoPoint* points, int count,
                      int after, CuAutoWritten* out)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        CuAutoTarget want{};
        if (!abi::copyIn(target, sizeof(CuAutoTarget), want)) return refuse(CU_ARR_BAD_ARG, -1, "no target");
        if (out && !abi::sizeOk(out, sizeof(CuAutoWritten))) return refuse(CU_ARR_BAD_ARG, -1, "no place for what was written");
        if (count < 0 || count > CU_AUTO_POINTS_MAX || (count && !points)) return refused({ logic::Refusal::TooManyPoints, -1 });
        if (after != CU_AUTO_AFTER_KEEP && after != CU_AUTO_AFTER_HOLD && after != CU_AUTO_AFTER_NOTHING)
            return refuse(CU_ARR_BAD_ARG, -1, "after is not a CuAutoAfter");
        const logic::After what = after == CU_AUTO_AFTER_KEEP ? logic::After::Keep : after == CU_AUTO_AFTER_HOLD ? logic::After::Hold : logic::After::Nothing;
        CuAutoWritten written{};
        const Verdict v = replace(project, want, fromPpq, toPpq, points, count, what, written);
        if (v.ok() && out) abi::copyOut(out, written);
        return v;
    });
}

int editSetSwitches(const CuHost* self, const CuAutoTarget* target, int readOn, int writeOn)
{
    std::string mod;
    CuAutoTarget want{};
    if (!onUiThread() || !self || !liveHostId(self, mod) || !abi::copyIn(target, sizeof(CuAutoTarget), want)) return CU_ARR_BAD_ARG;
    if (readOn < -1 || readOn > 1 || writeOn < -1 || writeOn > 1 || (readOn == 0 && writeOn == 1)) return CU_ARR_BAD_ARG;
    Target t;
    const int found = arrange::reading("setSwitches", [&](const Project&) { return findTarget(want, t).status; });
    if (found != CU_ARR_OK) return found;
    // Not guarded: a fault here is one of a write (runtime.h).
    if (readOn >= 0 && switchesOf(t).read != (readOn != 0)) setRead(t, readOn != 0);
    if (writeOn >= 0 && switchesOf(t).write != (writeOn != 0)) setWrite(t, writeOn != 0);
    const Switches now = switchesOf(t);
    return (readOn < 0 || now.read == (readOn != 0)) && (writeOn < 0 || now.write == (writeOn != 0)) ? CU_ARR_OK : CU_ARR_FAILED;
}

} // namespace cucu::service::automation
