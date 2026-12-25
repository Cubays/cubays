// Core service "cubays.exp.view": what is selected, and selecting tracks, parts and notes.
#include <algorithm>
#include <string>
#include <unordered_set>
#include <vector>
#include "cubase.h"
#include "log.h"
#include "model.h"
#include "service_view_internal.h"
#include "service_view_logic.h"

namespace cucu::service::view {

using arrange::guarded;

namespace {

logic::Kept g_kept;

// Everything that can be selected here, as it is now. Objects are borrowed.
struct Now {
    std::vector<void*> tracks, chosenTracks, chosenEvents, chosenNotes;
};

void look(void* project, Now& now)
{
    now.tracks = arrange::allTracks(project);
    for (void* track : now.tracks) {
        if (isSelected(track)) now.chosenTracks.push_back(track);
        if (arrange::isFolder(track)) continue;
        for (void* event : arrange::childrenOf(track)) {
            if (isSelected(event)) now.chosenEvents.push_back(event);
            if (!arrange::isPart(event)) continue;
            for (void* note : arrange::childrenOf(event)) if (isSelected(note)) now.chosenNotes.push_back(note);
        }
    }
}

using Set = std::unordered_set<void*>;
Set setOf(const std::vector<void*>& all) { return Set(all.begin(), all.end()); }

// A step of selecting, and then the tracks whose selection it changed are not armed.
template <class F> void withoutArming(const Now& before, F&& step)
{
    step();
    const Set were = setOf(before.chosenTracks);
    std::vector<void*> changed;
    for (void* track : before.tracks)
        if (isSelected(track) != were.contains(track)) changed.push_back(track);
    dropArming(changed);
}

// `chosen` are selected, `wanted` shall be.
void choose(const std::vector<void*>& chosen, const std::vector<void*>& wanted)
{
    const Set stay = setOf(wanted);
    for (void* object : chosen) if (!stay.contains(object) && isSelected(object)) setSelected(object, false);
    for (void* object : wanted) if (!isSelected(object)) setSelected(object, true);
}

// Events through the window first, which counts them itself; to scroll there is part of that. It leaves everything as it is
// while a range is selected (the Range tool): then one by one. An open editor follows at once: later it would take the
// selection off the notes chosen since.
void chooseEvents(const Now& before, const std::vector<void*>& wanted, bool scroll)
{
    selectInWindow(scroll ? wanted : std::vector<void*>());
    choose(before.chosenEvents, wanted);
    tellSelection();
}

// The tracks to select after `events` were: `tracks`, or by the preference those that have one of the events. Cubase does that
// itself, but later, when nothing keeps it from arming them; what is so already it leaves alone. Without events it keeps one.
std::vector<void*> tracksWith(const Now& now, const std::vector<void*>& events, std::vector<void*> tracks)
{
    if (!tracksFollowEvents()) return tracks;
    if (events.empty()) {
        if (tracks.size() > 1) tracks.resize(1);
        return tracks;
    }
    const Set chosen = setOf(events);
    tracks.clear();
    for (void* track : now.tracks) {
        if (arrange::isFolder(track)) continue;
        const std::vector<void*> on = arrange::childrenOf(track);
        if (std::any_of(on.begin(), on.end(), [&](void* event) { return chosen.contains(event); })) {
            void* stack = arrange::stackOfMidiTrack(track);        // its own track is no row
            tracks.push_back(stack ? stack : track);
        }
    }
    return tracks;
}

// The project window has a row for each of them now.
bool allListed(const std::vector<void*>& tracks)
{
    std::vector<cb::ListedTrack> list;
    return !cb::listedTracks(list) || std::all_of(tracks.begin(), tracks.end(), [&](void* track) {
        return std::any_of(list.begin(), list.end(), [&](const cb::ListedTrack& t) { return t.trackEvent == arrange::eventOfObject(track); });
    });
}

int fault(const char* what)
{
    CU_LOGE("cubays.exp.view: Cubase faulted in %s", what);
    return CU_VIEW_UNKNOWN;
}

// A list of what is selected: `find` answers a status or fills it.
template <class T, class F> int listed(T* out, int cap, const char* what, F&& find)
{
    if (cap < 0) return CU_VIEW_BAD_ARG;
    std::vector<T> all;
    int status = CU_VIEW_BAD_ARG;
    const int read = arrange::reading(what, [&](const arrange::Project& project) { status = find(project, all); return CU_ARR_OK; });
    if (read != CU_ARR_OK) return statusOf({ read, -1, {} });
    if (status != CU_VIEW_OK) return status;
    for (size_t i = 0; out && i < all.size() && i < static_cast<size_t>(cap); ++i) out[i] = all[i];
    return static_cast<int>(all.size());
}

// selectTracks; `asClicked`: what Cubase does to the record enable because of it stays, as at a click.
int chooseTracks(const CuHost* self, const CuTrack* tracks, int count, bool asClicked)
{
    std::string owner;
    arrange::Project project;
    if (count < 0 || (count && !tracks)) return CU_VIEW_BAD_ARG;
    if (int r = ready(self, owner, project)) return r;
    Now now;
    std::vector<void*> wanted;
    int status = CU_VIEW_OK;
    bool hidden = false, arming = false;
    const bool ok = guarded([&] {
        look(project.iface, now);
        arming = logic::armingFollows(asClicked, arrange::recording());
        for (int i = 0; i < count && status == CU_VIEW_OK; ++i) {
            const auto at = std::find_if(now.tracks.begin(), now.tracks.end(), [&](void* t) { return tracks[i] && arrange::handleOf(t) == tracks[i]; });
            if (at == now.tracks.end()) status = CU_VIEW_GONE;
            else wanted.push_back(*at);
        }
        hidden = windowHidden() || !allListed(wanted);
    });
    if (!ok) return fault("selectTracks");
    if (status != CU_VIEW_OK) return status;
    const auto select = [&] { choose(now.chosenTracks, wanted); };
    if (arming) select();
    else withoutArming(now, select);
    return hidden ? CU_VIEW_NOT_SEEN : CU_VIEW_OK;
}

} // namespace

int selectedTracks(CuTrack* out, int cap)
{
    return listed(out, cap, "selectedTracks", [](const arrange::Project& project, std::vector<CuTrack>& all) {
        for (void* track : arrange::allTracks(project.iface)) if (isSelected(track) && !arrange::isBanned(track)) all.push_back(arrange::handleOf(track));
        return CU_VIEW_OK;
    });
}

int selectedParts(CuArrPartId* out, int cap)
{
    return listed(out, cap, "selectedParts", [](const arrange::Project& project, std::vector<CuArrPartId>& all) {
        for (void* track : arrange::allTracks(project.iface)) {
            if (arrange::isFolder(track)) continue;
            for (void* event : arrange::childrenOf(track)) if (arrange::isPart(event) && isSelected(event)) all.push_back(arrange::giveId(event));
        }
        return CU_VIEW_OK;
    });
}

int selectedNotes(CuArrPartId part, CuArrNoteId* out, int cap)
{
    return listed(out, cap, "selectedNotes", [&](const arrange::Project&, std::vector<CuArrNoteId>& all) {
        arrange::PartRef p;
        if (arrange::Verdict v = arrange::findPart(part, p); !v.ok()) return statusOf(v);
        for (void* note : arrange::childrenOf(p.object)) if (arrange::isNote(note) && isSelected(note)) all.push_back(arrange::giveId(note));
        return static_cast<int>(CU_VIEW_OK);
    });
}

int keepSelection(const CuHost* self, uint64_t* kept)
{
    std::string owner;
    if (!kept || !onUiThread() || !liveHostId(self, owner)) return CU_VIEW_BAD_ARG;
    logic::Selection s;
    const int read = arrange::reading("keepSelection", [&](const arrange::Project& project) {
        Now now;
        look(project.iface, now);
        s.project = project.id;
        for (void* track : now.chosenTracks) s.tracks.push_back(arrange::handleOf(track));
        for (void* event : now.chosenEvents) s.events.push_back(arrange::giveId(event));
        for (void* note : now.chosenNotes) s.notes.push_back(arrange::giveId(note));
        return CU_ARR_OK;
    });
    if (read != CU_ARR_OK) return statusOf({ read, -1, {} });
    *kept = g_kept.add(owner, std::move(s));
    return CU_VIEW_OK;
}

int putSelectionBack(const CuHost* self, uint64_t number)
{
    std::string owner;
    arrange::Project project;
    if (int r = ready(self, owner, project)) return r;
    const logic::Selection* s = g_kept.find(owner, number);
    if (!s) return CU_VIEW_GONE;
    if (s->project != project.id) return CU_VIEW_PROJECT_CHANGED;
    Now now;
    std::vector<void*> tracks, events, notes;
    const bool ok = guarded([&] {
        look(project.iface, now);
        Set ofEvents, ofNotes;
        for (uint64_t id : s->events) ofEvents.insert(arrange::g_arr.ids.objectOf(id));
        for (uint64_t id : s->notes) ofNotes.insert(arrange::g_arr.ids.objectOf(id));
        for (void* track : now.tracks) {
            if (std::find(s->tracks.begin(), s->tracks.end(), arrange::handleOf(track)) != s->tracks.end()) tracks.push_back(track);
            if (arrange::isFolder(track) || (s->events.empty() && s->notes.empty())) continue;
            for (void* event : arrange::childrenOf(track)) {
                if (ofEvents.contains(event)) events.push_back(event);
                if (s->notes.empty() || !arrange::isPart(event)) continue;
                for (void* note : arrange::childrenOf(event)) if (ofNotes.contains(note)) notes.push_back(note);
            }
        }
    });
    if (!ok) return fault("putSelectionBack");
    if ((events != now.chosenEvents || notes != now.chosenNotes) && typesInWindow()) return CU_VIEW_TYPING;
    withoutArming(now, [&] {
        if (events != now.chosenEvents) {
            chooseEvents(now, events, false);
            tracks = tracksWith(now, events, tracks);
        }
        choose(now.chosenNotes, notes);
        choose(now.chosenTracks, tracks);
    });
    return CU_VIEW_OK;
}

int selectTracks(const CuHost* self, const CuTrack* tracks, int count) { return chooseTracks(self, tracks, count, false); }

int selectTracksAsClicked(const CuHost* self, const CuTrack* tracks, int count) { return chooseTracks(self, tracks, count, true); }

int selectParts(const CuHost* self, const CuArrPartId* parts, int count)
{
    std::string owner;
    arrange::Project project;
    if (count < 0 || (count && !parts)) return CU_VIEW_BAD_ARG;
    if (int r = ready(self, owner, project)) return r;
    Now now;
    std::vector<void*> wanted, on;
    int status = CU_VIEW_OK;
    bool hidden = false;
    const bool ok = guarded([&] {
        look(project.iface, now);
        for (int i = 0; i < count && status == CU_VIEW_OK; ++i) {
            arrange::PartRef p;
            status = statusOf(arrange::findPart(parts[i], p));
            wanted.push_back(p.object);
            void* stack = status == CU_VIEW_OK ? arrange::stackOfMidiTrack(p.track.object) : nullptr;
            on.push_back(stack ? stack : p.track.object);
        }
        hidden = status == CU_VIEW_OK && (windowHidden() || !allListed(on));
    });
    if (!ok) return fault("selectParts");
    if (status != CU_VIEW_OK) return status;
    if (typesInWindow()) return CU_VIEW_TYPING;
    withoutArming(now, [&] {
        chooseEvents(now, wanted, true);
        choose(now.chosenTracks, tracksWith(now, wanted, now.chosenTracks));
    });
    bool all = true;
    if (!guarded([&] { for (void* part : wanted) all = all && isSelected(part); })) return fault("selectParts");
    return !all ? CU_VIEW_UNKNOWN : hidden ? CU_VIEW_NOT_SEEN : CU_VIEW_OK;
}

int selectNotes(const CuHost* self, CuArrPartId part, const CuArrNoteId* notes, int count)
{
    std::string owner;
    arrange::Project project;
    if (count < 0 || (count && !notes)) return CU_VIEW_BAD_ARG;
    if (int r = ready(self, owner, project)) return r;
    Now now;
    std::vector<void*> wanted;
    int status = CU_VIEW_OK;
    const bool ok = guarded([&] {
        look(project.iface, now);
        arrange::PartRef p;
        status = statusOf(arrange::findPart(part, p));
        if (status != CU_VIEW_OK) return;
        const Set all = setOf(arrange::childrenOf(p.object));
        for (int i = 0; i < count; ++i) {
            void* note = arrange::g_arr.ids.objectOf(notes[i]);
            if (!note || !all.contains(note)) { status = CU_VIEW_GONE; return; }
            wanted.push_back(note);
        }
    });
    if (!ok) return fault("selectNotes");
    if (status != CU_VIEW_OK) return status;
    if (setOf(wanted) != setOf(now.chosenNotes) && typesInWindow()) return CU_VIEW_TYPING;
    choose(now.chosenNotes, wanted);
    return CU_VIEW_OK;
}

void forgetSelections(const std::string& mod) { g_kept.forget(mod); }

} // namespace cucu::service::view
