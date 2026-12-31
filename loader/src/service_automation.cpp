// Core service "cubays.exp.automation" v1 (sdk/include/cubays/service_automation.h): the table, and reading curves. Writing:
// service_automation_edit.cpp. The calls into Cubase: service_automation_host.cpp. What a curve is as numbers:
// service_automation_logic.h.
#include <algorithm>
#include <cmath>
#include "service_logic.h"
#include "service_abi_logic.h"
#include "service_automation_internal.h"
#include "service_chain_internal.h"
#include "service_mixer_internal.h"
#include "service_plugins_internal.h"
#include "symbols.h"

namespace cucu::service::automation {

void readCurve(const Project& project, Curve& c)
{
    c.lane = laneOf(c.target);
    Positions at(project.iface, c.target);
    c.objects.clear();
    c.is = {};
    if (c.lane) c.is.points = readPoints(c.lane, &c.objects);
    c.is.stepped = c.lane ? steppedLane(c.lane) : steppedValue(c.target);
    c.is.openEnds = openEnds();
    c.is.curvesWritable = curvesWritable();
    c.is.value = presentValue(c.target);
    c.is.end = at.toLane(arrange::projectEndPpq(project.iface));
    c.is.tick = at.tick(c.is.points.empty() ? 0 : c.is.points.front().pos);
}

Verdict checkWritable(const Curve& c)
{
    if (!automatable(c.target)) return refuse(CU_AUTO_CANNOT, -1, "Cubase does not automate this value on this track");
    if (lockedByUser(c.target.track)) return refuse(CU_ARR_LOCKED, -1, "the track is locked or frozen");
    if (c.lane && lockedByUser(c.lane)) return refuse(CU_ARR_LOCKED, -1, "the curve is locked, or its value is not in use");
    if (c.lane && beingWritten(c.lane)) return refuse(CU_AUTO_WRITING, -1, "Cubase is writing this curve");
    return {};
}

namespace {

bool isPosition(double ppq) { return std::isfinite(ppq) && ppq >= 0 && ppq <= arrange::kMaxPpq; }

// A read of one curve: what `f(project, curve)` answers.
template <class F> int withCurve(const char* what, const CuAutoTarget* target, F&& f)
{
    CuAutoTarget want{};
    if (!abi::copyIn(target, sizeof(CuAutoTarget), want)) return CU_ARR_BAD_ARG;
    return arrange::reading(what, [&](const Project& project) -> int {
        Curve c;
        if (Verdict v = findTarget(want, c.target); !v.ok()) return v.status;
        readCurve(project, c);
        return f(project, c);
    });
}

int svcLaneInfo(const CuAutoTarget* target, CuAutoLane* out)
{
    if (!abi::sizeOk(out, sizeof(CuAutoLane))) return CU_ARR_BAD_ARG;
    return withCurve("laneInfo", target, [&](const Project&, Curve& c) {
        const Switches on = switchesOf(c.target);
        CuAutoLane info{};
        info.exists = c.lane != nullptr;
        info.points = static_cast<int32_t>(c.is.points.size());
        info.stepped = c.is.stepped;
        info.readOn = on.read;
        info.writeOn = on.write;
        info.writable = checkWritable(c).status;
        info.openEnds = c.is.openEnds;
        info.combined = c.lane ? combinedWith(c.lane) : 0;
        info.muted = c.lane && mutedLane(c.lane);
        info.value = c.is.value;
        abi::copyOut(out, info);
        return CU_ARR_OK;
    });
}

int svcLaneList(CuTrack track, CuAutoTarget* out, int cap, int* others)
{
    if (others) *others = 0;
    if (cap < 0 || (out && cap && !abi::sizeOk(out, sizeof(CuAutoTarget)))) return CU_ARR_BAD_ARG;
    return arrange::reading("laneList", [&](const Project&) -> int {
        Target on;
        if (Verdict v = findChannel(track, on); !v.ok()) return v.status;
        int n = 0, unnamed = 0;
        for (void* lane : lanesOf(on.track)) {
            if (!pointCount(lane)) continue;
            CuAutoTarget t{};
            t.structSize = sizeof t;
            if (!nameOf(on, lane, t)) { ++unnamed; continue; }
            if (out && n < cap) out[n] = t;
            ++n;
        }
        if (others) *others = unnamed;
        return n;
    });
}

int svcPointList(const CuAutoTarget* target, double fromPpq, double toPpq, CuAutoPoint* out, int cap)
{
    if (cap < 0 || !isPosition(fromPpq) || !isPosition(toPpq) || toPpq < fromPpq) return CU_ARR_BAD_ARG;
    return withCurve("pointList", target, [&](const Project& project, Curve& c) {
        Positions at(project.iface, c.target);
        const double slack = logic::kSameTicks * c.is.tick, from = at.toLane(fromPpq) - slack, to = at.toLane(toPpq) + slack;
        int n = 0;
        for (const logic::Point& p : c.is.points) {
            if (p.pos < from || p.pos > to) continue;
            if (out && n < cap) {
                CuAutoPoint& o = out[n];
                o = {};
                o.ppq = at.toPpq(p.pos);
                o.value = p.value;
                if (p.curved && !(p.x == 0.5f && p.y == 0.5f)) {
                    o.curveX = p.x;
                    o.curveY = p.y;
                    o.curveWeight = p.weight;
                    o.flags |= CU_AUTO_POINT_CURVED;
                }
                if (p.ends) o.flags |= CU_AUTO_POINT_ENDS;
            }
            ++n;
        }
        return n;
    });
}

int svcValueAt(const CuAutoTarget* target, double ppq, double* out)
{
    if (!out || !isPosition(ppq)) return CU_ARR_BAD_ARG;
    return withCurve("valueAt", target, [&](const Project& project, Curve& c) {
        const std::optional<double> v = logic::valueAt(c.is, Positions(project.iface, c.target).toLane(ppq));
        if (v) *out = *v;
        return v ? CU_ARR_OK : CU_AUTO_NO_VALUE;
    });
}

template <class F> int convert(const char* what, const CuAutoTarget* target, double in, double* out, F&& f)
{
    CuAutoTarget want{};
    if (!out || !std::isfinite(in) || !abi::copyIn(target, sizeof(CuAutoTarget), want)) return CU_ARR_BAD_ARG;
    return arrange::reading(what, [&](const Project&) -> int {
        Target t;
        if (Verdict v = findTarget(want, t); !v.ok()) return v.status;
        if (!decibels(t)) return CU_ARR_WRONG_KIND;
        *out = f(t, in);
        return CU_ARR_OK;
    });
}
int svcNormOfDb(const CuAutoTarget* target, double db, double* out) { return convert("normOfDb", target, db, out, normOfDb); }
int svcDbOfNorm(const CuAutoTarget* target, double norm, double* out)
{
    return norm >= 0 && norm <= 1 ? convert("dbOfNorm", target, norm, out, dbOfNorm) : CU_ARR_BAD_ARG;
}

CuAutomationApi g_api = {
    CU_AUTOMATION_API_VERSION, sizeof(CuAutomationApi), 0, 0,
    svcLaneInfo, svcLaneList, svcPointList, svcValueAt, svcNormOfDb, svcDbOfNorm,
    editPointsReplace, editSetSwitches,
};

const void* initAutomation(std::string& why)
{
    if (!sym::trusted()) { why = "symbol map not trusted"; return nullptr; }
    const bool ok = arrange::resolveHost(why) && plugins_internal::resolveSharedPrereqs(why) && mixer_internal::resolve(why) &&
                    chain_internal::resolveRouting(why) && resolveHost(why);
    if (!ok) return nullptr;
    g_api.flags = curvesWritable() ? CU_AUTO_CAN_CURVE : 0;
    return &g_api;
}

} // namespace
} // namespace cucu::service::automation

namespace cucu::service {

extern const Desc kAutomationService = {
    CU_SVC_AUTOMATION_NAME, CU_AUTOMATION_API_VERSION, true, automation::initAutomation, nullptr, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
