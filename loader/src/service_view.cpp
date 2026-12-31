// Core service "cubays.exp.view" v1 (sdk/include/cubays/service_view.h): the table, and showing a track, a stretch of time
// and the editor of a part. Selecting: service_view_select.cpp. The calls into Cubase: service_view_*_host.cpp.
#include <windows.h>
#include <algorithm>
#include <string>
#include "cubase.h"
#include "log.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_checks.h"
#include "service_logic.h"
#include "service_view_internal.h"
#include "service_view_logic.h"
#include "service_view_pointing.h"
#include "undo.h"

namespace cucu::service::view {

using arrange::guarded;

int statusOf(const arrange::Verdict& v)
{
    switch (v.status) {
    case CU_ARR_OK:         return CU_VIEW_OK;
    case CU_ARR_NO_PROJECT: return CU_VIEW_NO_PROJECT;
    case CU_ARR_GONE:       return CU_VIEW_GONE;
    case CU_ARR_BUSY:       return CU_VIEW_BUSY;
    case CU_ARR_BAD_ARG:    return CU_VIEW_BAD_ARG;
    }
    return CU_VIEW_UNKNOWN;
}

int ready(const CuHost* self, std::string& owner, arrange::Project& project)
{
    if (!onUiThread() || !liveHostId(self, owner)) return CU_VIEW_BAD_ARG;
    if (int r = statusOf(arrange::findProject(owner, project))) return r;
    GUITHREADINFO gui{ sizeof gui };
    GetGUIThreadInfo(GetCurrentThreadId(), &gui);
    constexpr DWORD kHeld = GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE | GUI_INMOVESIZE;
    return dialogOpen() != 0 || popupOpen() != 0 || (gui.flags & kHeld) || gui.hwndCapture || undo::inProgress() ? CU_VIEW_BUSY : CU_VIEW_OK;
}

namespace {

int seen() { return windowHidden() ? CU_VIEW_NOT_SEEN : CU_VIEW_OK; }

int visibleRange(CuViewRange* out)
{
    if (!abi::sizeOk(out, logic::kRangeV1)) return CU_VIEW_BAD_ARG;
    CuViewRange r{};
    bool shown = false;
    const int read = arrange::reading("visibleRange", [&](const arrange::Project& project) {
        double start = 0, end = 0;
        shown = visibleSeconds(start, end);
        arrange::CubaseTimeMap map(project.iface);
        r.startPpq = map.toTicks(start) / arrange::kTicks;
        r.endPpq = map.toTicks(end) / arrange::kTicks;
        return CU_ARR_OK;
    });
    if (read != CU_ARR_OK) return statusOf({ read, -1, {} });
    if (!shown) return CU_VIEW_UNKNOWN;
    abi::copyOut(out, r);
    return CU_VIEW_OK;
}

int showTrack(const CuHost* self, CuTrack track)
{
    std::string owner;
    arrange::Project project;
    if (int r = ready(self, owner, project)) return r;
    int status = CU_VIEW_UNKNOWN;
    guarded([&] {
        arrange::TrackRef t;
        status = statusOf(arrange::findTrack(track, t));
        if (status == CU_VIEW_OK && typesInWindow()) status = CU_VIEW_TYPING;   // a track's name is open: it ends when the list moves
        if (status == CU_VIEW_OK) status = scrollToTrack(t.object) ? seen() : CU_VIEW_NOT_SEEN;
    });
    return status;
}

int showRange(const CuHost* self, double startPpq, double endPpq)
{
    std::string owner;
    arrange::Project project;
    if (!logic::rangeOk(startPpq, endPpq)) return CU_VIEW_OUT_OF_RANGE;
    if (int r = ready(self, owner, project)) return r;
    int status = CU_VIEW_UNKNOWN;
    guarded([&] {
        arrange::CubaseTimeMap map(project.iface);
        if (zoomToSeconds(map.toSeconds(startPpq * arrange::kTicks), map.toSeconds(endPpq * arrange::kTicks))) status = seen();
    });
    return status;
}

int scrollTo(const CuHost* self, double startPpq)
{
    std::string owner;
    arrange::Project project;
    if (!logic::rangeOk(startPpq, startPpq + 1)) return CU_VIEW_OUT_OF_RANGE;
    if (int r = ready(self, owner, project)) return r;
    int status = CU_VIEW_UNKNOWN;
    guarded([&] {
        arrange::CubaseTimeMap map(project.iface);
        if (scrollToSeconds(map.toSeconds(startPpq * arrange::kTicks))) status = seen();
    });
    return status;
}

int showEditor(const CuHost* self, CuArrPartId part)
{
    bool typing = false;
    if (onUiThread() && !guarded([&] { typing = !editorShown() && typesInLowerZone(); })) return CU_VIEW_UNKNOWN;
    if (typing) return CU_VIEW_TYPING;
    if (int r = selectParts(self, &part, 1); r < 0) return r;
    int status = CU_VIEW_UNKNOWN;
    guarded([&] {
        const bool open = editorShown();
        if (open || openEditor()) status = open && !editorFollowsSelection() ? CU_VIEW_KEEPS : seen();
    });
    return status;
}

CuViewApi g_table = {
    CU_VIEW_API_VERSION, sizeof(CuViewApi), 0, 0,
};

// Selecting and showing are there each on its own: a part this Cubase does not have leaves its functions NULL.
const void* init(std::string& why)
{
    if (!arrange::resolveHost(why)) return nullptr;
    std::string whySelect, whyShow;
    const bool show = resolveShow(whyShow) && resolveTyping(whyShow), select = resolveSelect(whySelect);
    if (!show) CU_LOGW("service cubays.exp.view: cannot show: %s", whyShow.c_str());
    if (!select) CU_LOGW("service cubays.exp.view: cannot select: %s", whySelect.c_str());
    if (show && select) {                                   // parts are selected through the project window
        g_table.keepSelection = keepSelection;
        g_table.putSelectionBack = putSelectionBack;
        g_table.selectTracks = selectTracks;
        g_table.selectTracksAsClicked = selectTracksAsClicked;
        g_table.selectParts = selectParts;
        g_table.selectNotes = selectNotes;
        g_table.showEditor = showEditor;
    }
    if (select) {
        g_table.selectedTracks = selectedTracks;
        g_table.selectedParts = selectedParts;
        g_table.selectedNotes = selectedNotes;
    }
    if (show) {
        g_table.visibleRange = visibleRange;
        g_table.showTrack = showTrack;
        g_table.showRange = showRange;
        if (std::string whyScroll; resolveScroll(whyScroll)) g_table.scrollTo = scrollTo;
        else CU_LOGW("service cubays.exp.view: cannot scroll along the time: %s", whyScroll.c_str());
    }
    std::string whyPointing;
    if (show && resolvePointing(whyPointing)) {             // its views are those of the project window
        g_table.selectedRange = selectedRange;
        g_table.editorRange = editorRange;
        g_table.editorParts = editorParts;
    } else {
        CU_LOGW("service cubays.exp.view: cannot tell a range: %s", show ? whyPointing.c_str() : "the project window is not known");
    }
    why = whyShow;
    return show || select ? &g_table : nullptr;
}

void onModGone(const std::string& mod, bool) { forgetSelections(mod); }

} // namespace
} // namespace cucu::service::view

namespace cucu::service {

extern const Desc kViewService = { CU_SVC_VIEW_NAME, CU_VIEW_API_VERSION, true, view::init, view::onModGone, nullptr, nullptr, nullptr };

} // namespace cucu::service
