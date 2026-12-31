// Core service "cubays.exp.view": what the owner points at besides what is selected (service_view_pointing_host.cpp reads it).
#include <algorithm>
#include <string>
#include <vector>
#include "cubase.h"
#include "service_abi_logic.h"
#include "service_view_internal.h"
#include "service_view_logic.h"
#include "service_view_pointing.h"

namespace cucu::service::view {

namespace {

// `find(project, range)`: false when there is none.
template <class F> int rangeOut(const char* what, CuViewRange* out, F&& find)
{
    if (!abi::sizeOk(out, logic::kRangeV1)) return CU_VIEW_BAD_ARG;
    CuViewRange r{};
    bool there = false;
    const int read = arrange::reading(what, [&](const arrange::Project& project) {
        double start = 0, end = 0;
        if (!find(project, start, end)) return CU_ARR_OK;
        there = true;
        arrange::CubaseTimeMap map(project.iface);
        r.startPpq = arrange::snapTicks(map.toTicks(start)) / arrange::kTicks;
        r.endPpq = arrange::snapTicks(map.toTicks(end)) / arrange::kTicks;
        return CU_ARR_OK;
    });
    if (read != CU_ARR_OK) return statusOf({ read, -1, {} });
    if (!there) return CU_VIEW_NONE;
    abi::copyOut(out, r);
    return CU_VIEW_OK;
}

} // namespace

int selectedRange(CuViewRange* out, CuTrack* tracks, int cap, int* count)
{
    if (cap < 0) return CU_VIEW_BAD_ARG;
    std::vector<CuTrack> handles;
    const int status = rangeOut("selectedRange", out, [&](const arrange::Project& project, double& start, double& end) {
        std::vector<void*> covered;
        if (!windowRange(project.iface, start, end, covered)) return false;
        for (void* track : covered) handles.push_back(arrange::handleOf(track));
        return true;
    });
    if (status != CU_VIEW_OK) return status;
    if (count) *count = static_cast<int>(handles.size());
    if (tracks) std::copy_n(handles.begin(), std::min(handles.size(), static_cast<size_t>(cap)), tracks);
    return status;
}

int editorRange(CuViewRange* out, CuArrPartId* parts, int cap, int* count)
{
    if (cap < 0) return CU_VIEW_BAD_ARG;
    std::vector<CuArrPartId> ids;
    const int status = rangeOut("editorRange", out, [&](const arrange::Project& project, double& start, double& end) {
        std::vector<void*> objects;
        const bool there = keyEditorRange(project.iface, start, end, objects);
        for (void* part : objects) ids.push_back(arrange::giveId(part));
        return there;
    });
    if (status != CU_VIEW_OK && status != CU_VIEW_NONE) return status;
    if (count) *count = static_cast<int>(ids.size());
    if (parts) std::copy_n(ids.begin(), std::min(ids.size(), static_cast<size_t>(cap)), parts);
    return status;
}

int editorParts(CuView view, CuArrPartId* parts, int cap)
{
    if (!view || cap < 0) return CU_VIEW_BAD_ARG;
    std::vector<CuArrPartId> ids;
    const int read = arrange::reading("editorParts", [&](const arrange::Project& project) {
        for (void* part : keyEditorParts(project.iface, view)) ids.push_back(arrange::giveId(part));
        return CU_ARR_OK;
    });
    if (read != CU_ARR_OK) return statusOf({ read, -1, {} });
    if (parts) std::copy_n(ids.begin(), std::min(ids.size(), static_cast<size_t>(cap)), parts);
    return static_cast<int>(ids.size());
}

} // namespace cucu::service::view
