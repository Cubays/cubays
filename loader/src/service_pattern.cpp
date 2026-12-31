// Core service "cubays.exp.pattern" v1 (sdk/include/cubays/service_pattern.h): the table. It only reads. The calls into Cubase:
// service_pattern_host.cpp; what the numbers in a step say: service_pattern_logic.h.
#include <windows.h>
#include <algorithm>
#include "service_abi_logic.h"
#include "service_logic.h"
#include "service_pattern_internal.h"
#include "symbols.h"

namespace cucu::service::pattern {

using arrange::Project;
using arrange::Verdict;

namespace {

template <class T> bool listOk(const T* out, int cap) { return cap >= 0 && (!out || !cap || abi::sizeOk(out, sizeof(T))); }
template <class T> int listOut(T* out, int cap, int count, const std::vector<T>& all)
{
    const uint32_t size = out && cap ? out->structSize : 0;
    for (size_t i = 0; i < all.size(); ++i) {
        auto* place = reinterpret_cast<T*>(reinterpret_cast<char*>(out) + i * size);
        place->structSize = size;
        abi::copyOut(place, all[i]);
    }
    return count;
}

// The model of a track, and one of its patterns.
int find(CuTrack track, int32_t number, TrackRef& t, void*& model, void*& pattern)
{
    if (const Verdict v = arrange::findPartTrack(track, t); !v.ok()) return v.status;
    model = modelOf(t);
    if (!model || !logic::within(number, patternCount(model))) return CU_ARR_OUT_OF_RANGE;
    pattern = patternAt(model, number);
    return pattern ? CU_ARR_OK : CU_ARR_OUT_OF_RANGE;
}

int svcEventList(CuTrack track, CuPatEvent* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return arrange::reading("eventList", [&](const Project& project) -> int {
        TrackRef t;
        if (const Verdict v = arrange::findPartTrack(track, t); !v.ok()) return v.status;
        std::vector<void*> objects = arrange::childrenOf(t.object);
        std::erase_if(objects, [](void* object) { return !isPatternEvent(object); });
        if (!out || objects.empty()) return static_cast<int>(objects.size());
        const arrange::Ref list = arrange::contextFor(project.iface, t.object);
        arrange::CubaseTimeMap map(project.iface);
        std::vector<CuPatEvent> events;
        for (void* object : objects) {
            const arrange::Span span = arrange::spanOf(map, object, list.p);
            events.push_back({ arrange::giveId(object), span.start, span.end - span.start, patternOf(object),
                               (arrange::isMuted(object) ? CU_PAT_EVENT_MUTED : 0u) | (arrange::isSelected(object) ? CU_PAT_EVENT_SELECTED : 0u) });
        }
        std::stable_sort(events.begin(), events.end(), [](const CuPatEvent& a, const CuPatEvent& b) { return a.startPpq < b.startPpq; });
        std::copy_n(events.begin(), std::min(events.size(), static_cast<size_t>(cap)), out);
        return static_cast<int>(events.size());
    });
}

int svcTrackInfo(CuTrack track, CuPatTrack* out)
{
    if (!abi::sizeOk(out, sizeof(CuPatTrack))) return CU_ARR_BAD_ARG;
    return arrange::reading("trackInfo", [&](const Project&) -> int {
        TrackRef t;
        if (const Verdict v = arrange::findPartTrack(track, t); !v.ok()) return v.status;
        CuPatTrack info{};
        if (void* model = modelOf(t)) {
            info.mode = modeOf(model);
            info.patterns = patternCount(model);
            info.active = activePattern(model);
        }
        abi::copyOut(out, info);
        return CU_ARR_OK;
    });
}

int svcPatternInfo(CuTrack track, int32_t number, CuPatInfo* out)
{
    if (!abi::sizeOk(out, sizeof(CuPatInfo))) return CU_ARR_BAD_ARG;
    return arrange::reading("patternInfo", [&](const Project&) -> int {
        TrackRef t;
        void *model = nullptr, *pattern = nullptr;
        if (const int r = find(track, number, t, model, pattern)) return r;
        CuPatInfo info{};
        readPattern(pattern, info);
        abi::copyOut(out, info);
        return CU_ARR_OK;
    });
}

int svcLaneList(CuTrack track, int32_t number, CuPatLane* out, int cap)
{
    if (!listOk(out, cap)) return CU_ARR_BAD_ARG;
    return arrange::reading("laneList", [&](const Project&) -> int {
        TrackRef t;
        void *model = nullptr, *pattern = nullptr;
        if (const int r = find(track, number, t, model, pattern)) return r;
        const int32_t count = laneCount(pattern);
        std::vector<CuPatLane> lanes(out ? static_cast<size_t>(std::min(count, cap)) : 0);
        for (size_t i = 0; i < lanes.size(); ++i) readLane(t, model, number, static_cast<int32_t>(i), lanes[i]);
        return listOut(out, cap, count, lanes);
    });
}

int svcStepList(CuTrack track, int32_t number, int32_t lane, CuPatStep* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return arrange::reading("stepList", [&](const Project&) -> int {
        TrackRef t;
        void *model = nullptr, *pattern = nullptr;
        if (const int r = find(track, number, t, model, pattern)) return r;
        if (!logic::within(lane, laneCount(pattern))) return CU_ARR_OUT_OF_RANGE;
        const std::vector<CuPatStep> steps = stepsIn(pattern, lane);
        if (out) std::copy_n(steps.begin(), std::min(steps.size(), static_cast<size_t>(cap)), out);
        return static_cast<int>(steps.size());
    });
}

int svcCurveList(CuTrack track, int32_t number, CuPatCurve* out, int cap)
{
    if (!listOk(out, cap)) return CU_ARR_BAD_ARG;
    return arrange::reading("curveList", [&](const Project&) -> int {
        TrackRef t;
        void *model = nullptr, *pattern = nullptr;
        if (const int r = find(track, number, t, model, pattern)) return r;
        std::vector<CuPatCurve> curves = curvesIn(model, number);
        const int count = static_cast<int>(curves.size());
        curves.resize(out ? static_cast<size_t>(std::min(count, cap)) : 0);
        return listOut(out, cap, count, curves);
    });
}

CuPatternApi g_api = {
    CU_PATTERN_API_VERSION, sizeof(CuPatternApi), 0, 0,
    svcEventList, svcTrackInfo, svcPatternInfo, svcLaneList, svcStepList, svcCurveList,
};

const void* initPattern(std::string& why)
{
    if (!sym::trusted()) { why = "symbol map not trusted"; return nullptr; }
    return arrange::resolveHost(why) && resolveHost(why) ? &g_api : nullptr;
}

} // namespace
} // namespace cucu::service::pattern

namespace cucu::service {

extern const Desc kPatternService = {
    CU_SVC_PATTERN_NAME, CU_PATTERN_API_VERSION, true, pattern::initPattern, nullptr, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
