// Core service "cubays.exp.marks" v1 (sdk/include/cubays/service_marks.h): the function table and what is marked. Which frame
// is drawn: service_marks_logic.h. Drawing and repainting in Cubase: service_marks_host.cpp. Nothing is hooked before a mod
// marks something for the first time.
//
// A mark is the address of an event and its id of cubays.exp.arrange. The address finds the mark in a paint; the id says that
// the event there is still the one that was marked: it ends in the destructor of the event, before the address can be used again.
#include <windows.h>
#include <string>
#include <unordered_map>
#include <vector>
#include <cubays/service_marks.h>
#include "cubase.h"
#include "log.h"
#include "model.h"
#include "runtime.h"
#include "service_arrange_internal.h"
#include "service_logic.h"
#include "service_marks_host.h"
#include "service_marks_logic.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::marks {
namespace {

struct Colors { CuColor events = CU_MARKS_EVENT_COLOR, tracks = CU_MARKS_TRACK_COLOR; };

Marks g_events, g_tracks;
std::unordered_map<std::string, Colors> g_colors;
bool g_hooked[2] = {};
bool g_stopped = false;

bool lives(const Mark& m) { return arrange::g_arr.ids.objectOf(m.id) == arrange::objectOfEvent(const_cast<void*>(m.event)); }

template <Marks& of> CuColor colorOf(const void* event)
{
    if (!onUiThread() || !of.any()) return 0;
    const Marks::Shown* s = of.find(event);
    return s && lives(s->mark) ? s->color : 0;
}

void show(Kind kind, const std::vector<const void*>& other)
{
    if (other.empty() || !g_hooked[(int)kind] || broken(kind)) return;
    if (kind == Kind::Event) repaintEvents();
    else repaintRows(other);
}

bool ready(Kind kind)
{
    bool& hooked = g_hooked[(int)kind];
    if (!hooked && !broken(kind)) hooked = install(kind, kind == Kind::Event ? colorOf<g_events> : colorOf<g_tracks>);
    return hooked && !broken(kind);
}

int check(const CuHost* self, const void* list, int count, int how, std::string& mod)
{
    if (!onUiThread() || count < 0 || (count && !list) || how < CU_MARKS_REPLACE || how > CU_MARKS_REMOVE || !liveHostId(self, mod)) return CU_MARKS_BAD_ARG;
    return g_stopped ? CU_MARKS_UNAVAILABLE : CU_MARKS_OK;
}

int apply(Kind kind, const std::string& mod, const std::vector<Mark>& found, int how)
{
    if (!found.empty() && how != CU_MARKS_REMOVE && !ready(kind)) return CU_MARKS_UNAVAILABLE;
    Marks& of = kind == Kind::Event ? g_events : g_tracks;
    const Colors& c = g_colors[mod];
    std::vector<const void*> other = of.forget([](uint64_t id) { return arrange::g_arr.ids.objectOf(id) == nullptr; });
    const std::vector<const void*> now = of.change(mod, found, how, kind == Kind::Event ? c.events : c.tracks);
    other.insert(other.end(), now.begin(), now.end());
    show(kind, other);
    return (int)found.size();
}

int svcEvents(const CuHost* self, const uint64_t* ids, int count, int how)
{
    std::string mod;
    if (const int r = check(self, ids, count, how, mod)) return r;
    arrange::Project project;
    if (count && !arrange::findProject(mod, project).ok()) return CU_MARKS_NO_PROJECT;
    std::vector<Mark> found;
    for (int i = 0; i < count; ++i)
        if (void* object = arrange::g_arr.ids.objectOf(ids[i])) found.push_back({ arrange::eventOfObject(object), ids[i] });
    return apply(Kind::Event, mod, found, how);
}

int svcTracks(const CuHost* self, const CuTrack* tracks, int count, int how)
{
    std::string mod;
    if (const int r = check(self, tracks, count, how, mod)) return r;
    arrange::Project project;
    if (count && !arrange::findProject(mod, project).ok()) return CU_MARKS_NO_PROJECT;
    std::vector<Mark> found;
    const bool read = !count || arrange::guarded([&] {
        std::unordered_map<const void*, void*> objects;      // MTrackEvent* -> IProjectObject*, of the tracks that are in the project
        for (void* object : arrange::allTracks(project.iface)) objects.emplace(arrange::eventOfObject(object), object);
        for (int i = 0; i < count; ++i) {
            const auto at = objects.find(model::eventOfTrack(tracks[i]));
            if (at != objects.end() && arrange::handleOf(at->second) == tracks[i]) found.push_back({ at->first, arrange::giveId(at->second) });
        }
    });
    return read ? apply(Kind::Track, mod, found, how) : CU_MARKS_UNAVAILABLE;
}

int svcColors(const CuHost* self, CuColor events, CuColor tracks)
{
    std::string mod;
    if (const int r = check(self, nullptr, 0, CU_MARKS_REPLACE, mod)) return r;
    g_colors[mod] = { events, tracks };
    show(Kind::Event, g_events.recolor(mod, events));
    show(Kind::Track, g_tracks.recolor(mod, tracks));
    return CU_MARKS_OK;
}

int svcOnTrack(CuTrack track, uint64_t* out, int cap)
{
    if (!onUiThread() || cap < 0) return CU_MARKS_BAD_ARG;
    if (g_stopped) return CU_MARKS_UNAVAILABLE;
    arrange::Project project;
    if (!arrange::findProject(currentOwner(), project).ok()) return CU_MARKS_NO_PROJECT;
    int count = CU_MARKS_BAD_ARG;                            // no such track
    const bool read = arrange::guarded([&] {
        arrange::TrackRef t;                                 // an instrument stack stands for the MIDI track it keeps for itself
        if (!arrange::findPartTrack(track, t).ok() && !arrange::findTrack(track, t).ok()) return;   // audio tracks: the second
        count = 0;
        for (void* object : arrange::childrenOf(t.object)) {
            const std::string kind = cb::className(arrange::eventOfObject(object));
            if (kind != "MMidiPartEvent" && kind != "MPatternEvent" && kind != "MAudioEvent" && kind != "MAudioPartEvent") continue;
            if (out && count < cap) out[count] = arrange::giveId(object);
            ++count;
        }
    });
    return read ? count : CU_MARKS_UNAVAILABLE;
}

CuMarksApi g_table = { CU_MARKS_API_VERSION, (uint32_t)sizeof(CuMarksApi), 0, 0 };

const void* init(std::string& why)
{
    if (!arrange::resolveHost(why)) return nullptr;
    std::string whyEvents, whyTracks;
    if (resolve(Kind::Event, whyEvents)) g_table.events = svcEvents;
    else CU_LOGW("service cubays.exp.marks: no frames around events: %s", whyEvents.c_str());
    if (resolve(Kind::Track, whyTracks)) g_table.tracks = svcTracks;
    else CU_LOGW("service cubays.exp.marks: no frames around tracks: %s", whyTracks.c_str());
    g_table.colors = svcColors;
    if (g_table.events) g_table.onTrack = svcOnTrack;
    why = whyEvents;
    return g_table.events || g_table.tracks ? &g_table : nullptr;
}

void modGone(const std::string& mod, bool)
{
    g_colors.erase(mod);
    show(Kind::Event, g_events.drop(mod));
    show(Kind::Track, g_tracks.drop(mod));
}

// Cubase quits: its windows go next, and nothing asks for a repaint any more.
void stop()
{
    g_stopped = true;
    g_events.clear();
    g_tracks.clear();
}

} // namespace

// The ids have ended with the project that was active, and the marks with them. That one gets no repaint while another is
// active, so its window can still show frames when it comes back: what comes is painted anew, whether anything is marked or not.
void onProjectChanged()
{
    if (g_stopped) return;
    g_events.clear();
    g_tracks.clear();
    for (const Kind kind : { Kind::Event, Kind::Track })
        if (g_hooked[(int)kind] && !broken(kind)) repaintAll(kind);
}

} // namespace cucu::service::marks

namespace cucu::service {

extern const Desc kMarksService = {
    CU_SVC_MARKS_NAME, CU_MARKS_API_VERSION, true, marks::init, marks::modGone, marks::stop, nullptr, nullptr,
};

} // namespace cucu::service
