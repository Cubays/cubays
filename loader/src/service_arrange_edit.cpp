// cubays.exp.arrange: the edits. An edit is one Edit History group of the core (undo.cpp); each call checks everything it
// was given, then writes through Cubase's own edit object, whose steps the open group takes in. The first refusal takes
// the group back. A fault in Cubase while writing is not caught here: the mod call's guard must see it (runtime.h).
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <string_view>
#include <unordered_set>
#include "cubase.h"
#include "log.h"
#include "mixer_jobs.h"
#include "model.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_arrange_edit_internal.h"
#include "undo.h"
#include "undo_logic.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::arrange {

bool caller(const CuHost* self, std::string& mod) { return onUiThread() && self && liveHostId(self, mod); }

Verdict cubaseRefused(const char* what, int item) { return refuse(CU_ARR_FAILED, item, "Cubase refused to %s", what); }

bool textOk(const char* utf8, std::u16string& out)
{
    constexpr size_t kMaxText = 4096;       // bytes, as undoGroupEnd takes
    return utf8 && undologic::utf8ToUtf16(utf8, kMaxText, out) && !out.empty();
}

namespace {

constexpr int    kMaxNested = 16;       // groups the mod may have opened inside the edit

// Why an edit cannot start now.
Verdict checkFree()
{
    if (undo::inProgress()) return refuse(CU_ARR_BUSY, -1, "Cubase is undoing or redoing");
    if (undo::groupOpenNow()) return refuse(CU_ARR_BUSY, -1, "an Edit History group is open");
    if (dialogOpen() != 0) return refuse(CU_ARR_BUSY, -1, "a dialog is open in Cubase");
    // Cubase crashes when the user picks something in the output list of a track that is gone.
    if (popupOpen() != 0) return refuse(CU_ARR_BUSY, -1, "a drop-down list or another popup is open in Cubase");
    GUITHREADINFO gui{ sizeof gui };
    if (GetGUIThreadInfo(GetCurrentThreadId(), &gui)) {
        if (gui.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE)) return refuse(CU_ARR_BUSY, -1, "a menu is open in Cubase");
        if ((gui.flags & GUI_INMOVESIZE) || gui.hwndCapture) return refuse(CU_ARR_BUSY, -1, "the mouse holds something in Cubase");
    }
    if (!model::trackListReady()) return refuse(CU_ARR_BUSY, -1, "Cubase's track list cannot be read now");
    if (recording()) return refuse(CU_ARR_RECORDING, -1, "Cubase is recording");
    return {};
}

// The user types in one of Cubase's text fields. When it closes, Cubase writes the text: the name of a track makes a row of
// its own, also when the track is gone. A search field looks the same from here, so only what may take a track away asks this.
// Asks for the field, which is a window only while it is open, not for the keyboard focus: another program may have that.
bool isTextField(HWND window)
{
    auto is = [](HWND w, std::wstring_view start) {
        wchar_t name[64]{};
        return w && GetClassNameW(w, name, 64) && std::wstring_view(name).starts_with(start);
    };
    const HWND frame = GetParent(window);
    return is(window, L"Edit") && is(frame, L"SMTG Container") && is(GetParent(frame), L"SteinbergPluginWrapper");
}

} // namespace

Verdict checkStart(const std::string& mod, uint64_t projectId, Project& project)
{
    Verdict v;
    const bool ok = guarded([&] {
        v = findProject(mod, project);
        if (v.ok() && projectId && projectId != project.id) v = refuse(CU_ARR_PROJECT_CHANGED, -1, "another project is active now");
        if (v.ok()) v = checkFree();
    });
    return ok ? v : refuse(CU_ARR_FAULT, -1, "Cubase faulted while its state was read");
}

Verdict checkTyping()
{
    bool open = false;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND top, LPARAM out) -> BOOL {
        EnumChildWindows(top, [](HWND child, LPARAM found) -> BOOL {
            if (isTextField(child)) *reinterpret_cast<bool*>(found) = true;
            return !*reinterpret_cast<bool*>(found);
        }, out);
        return !*reinterpret_cast<bool*>(out);
    }, reinterpret_cast<LPARAM>(&open));
    return open ? refuse(CU_ARR_BUSY, -1, "a text field is open in Cubase, for example the name of a track") : Verdict{};
}

Verdict checkLocks(const TrackRef& t, void* part)
{
    void* stack = stackOfMidiTrack(t.object);
    if (isLocked(t.object) || (stack && isLocked(stack))) return refuse(CU_ARR_LOCKED, -1, "the track is locked or frozen");
    if (part && isLocked(part)) return refuse(CU_ARR_LOCKED, -1, "the part is locked");
    return {};
}

bool isOpen(const std::string& mod)
{
    const Edits::Edit* e = g_arr.edits.find(mod);
    return e && e->state == EditState::Open && undo::groupOpenOf(mod) &&
           (undo::openGroupAction() == e->group || model::projectSerial() != e->project);
}

void rollBack(const CuHost* self, const std::string& mod, const Verdict& why)
{
    Edits::Edit* e = g_arr.edits.find(mod);
    const std::vector<uint64_t> made = std::move(e->made);
    bool whole = false;
    for (int i = 0; i < kMaxNested && undo::openGroupAction() == e->group; ++i) whole = undo::groupAbort(self, 1) == CU_UNDO_OK;
    dropIds(made);
    g_arr.edits.refused(mod, why, whole);
    if (!why.ok()) CU_LOGI("[%s] arrange: edit refused at call %d, item %d (%d): %s", mod.c_str(), e->calls, why.item, why.status, why.text.c_str());
    if (!whole) CU_LOGE("[%s] arrange: Cubase could not take the edit back", mod.c_str());
}

bool isChild(void* parent, void* object)
{
    const std::vector<void*> events = childrenOf(parent);
    return std::find(events.begin(), events.end(), object) != events.end();
}

bool sameSpan(const Span& a, const Span& b) { return std::fabs(a.start - b.start) <= kEps && std::fabs(a.end - b.end) <= kEps; }

Verdict findOpenPart(CuArrPartId id, PartRef& part)
{
    const Verdict v = findPart(id, part);
    return v.ok() ? checkLocks(part.track, part.object) : v;
}

uint64_t idOfNew(Edits::Edit& e, void* object)
{
    e.made.push_back(giveId(object));
    return e.made.back();
}

Verdict findNotes(void* part, const std::vector<uint64_t>& ids, std::vector<void*>& out)
{
    if (const int twice = firstDuplicate(ids); twice >= 0) return refuse(CU_ARR_BAD_ARG, twice, "the same note is named twice");
    const std::vector<void*> events = childrenOf(part);
    const std::unordered_set<void*> there(events.begin(), events.end());
    for (size_t i = 0; i < ids.size(); ++i) {
        void* note = g_arr.ids.objectOf(ids[i]);
        const int item = static_cast<int>(i);
        if (!note || !there.count(note) || !isNote(note)) return refuse(CU_ARR_GONE, item, "the note is not in the part");
        if (isLocked(note)) return refuse(CU_ARR_LOCKED, item, "the note is locked");
        out.push_back(note);
    }
    return {};
}

namespace {

// The notes of a part in its own order, their starts counted from `from`.
std::vector<CuArrNote> notesOf(const Project& project, TimeMap& map, void* part, double from)
{
    std::vector<CuArrNote> out;
    const Ref list = contextFor(project.iface, part);
    for (void* object : list ? childrenOf(part) : std::vector<void*>{}) {
        if (!isNote(object)) continue;
        CuArrNote n{};
        readNote(map, object, list.p, n);
        n.startPpq -= from;
        out.push_back(n);
    }
    return out;
}

} // namespace

void editForget(const std::string& mod)
{
    g_arr.edits.forget(mod);
    g_arr.rows.forget(mod);
}

// ------------------------------------------------------------------ begin, commit, abort
int editCan(const CuHost* self, uint64_t projectId)
{
    std::string mod;
    Project project;
    return caller(self, mod) ? checkStart(mod, projectId, project).status : CU_ARR_BAD_ARG;
}

int editBegin(const CuHost* self, uint64_t projectId)
{
    std::string mod;
    if (!caller(self, mod)) return CU_ARR_BAD_ARG;
    if (isOpen(mod)) return CU_ARR_BUSY;                 // the running edit goes on
    g_arr.edits.forget(mod);
    Project project;
    Verdict v = checkStart(mod, projectId, project);
    if (v.ok() && undo::groupBegin(self) != CU_UNDO_OK) v = cubaseRefused("open an Edit History group");
    if (v.ok()) g_arr.edits.begin(mod, project.id, undo::openGroupAction());
    else g_arr.edits.refused(mod, v, /*nothingLeft=*/true);
    return v.status;
}

int editStep(const CuHost* self, const std::function<Verdict(const Project&)>& body)
{
    return editing(self, [&](const Project& project, Edits::Edit&) { return body(project); });
}

int editCommit(const CuHost* self, const char* titleUtf8, uint64_t* rowOut)
{
    if (rowOut) *rowOut = 0;
    const void* group = nullptr;
    int status = editing(self, [&](const Project&, Edits::Edit& e) {
        std::u16string title;
        group = e.group;
        return textOk(titleUtf8, title) ? Verdict{} : refuse(CU_ARR_BAD_ARG, -1, "the edit has no title, or one that is not UTF-8");
    }, Call::Commit);
    std::string mod;
    if (!caller(self, mod)) return status;
    if (status == CU_ARR_OK) {
        bool closed = true;
        for (int i = 0; i < kMaxNested && undo::openGroupAction() == group; ++i) closed = undo::groupEnd(self, titleUtf8) == CU_UNDO_OK;
        if (!closed) {
            const Verdict v = cubaseRefused("close the Edit History group");
            g_arr.edits.refused(mod, v, /*nothingLeft=*/false);
            status = v.status;
        } else {
            g_arr.rows.reused(group);                    // also when nobody asks for this row
            if (rowOut && undo::nextRow(false) == group) *rowOut = g_arr.rows.add(mod, g_arr.project, group, titleUtf8);
        }
    } else if (status == CU_ARR_ROLLED_BACK) {
        status = g_arr.edits.error(mod)->status;
    }
    g_arr.edits.end(mod);
    return status;
}

int editAbort(const CuHost* self)
{
    std::string mod;
    if (!caller(self, mod)) return CU_ARR_BAD_ARG;
    if (isOpen(mod)) rollBack(self, mod, {});
    const Edits::Edit* e = g_arr.edits.find(mod);
    const bool wasOurs = e && e->state == EditState::RolledBack;
    g_arr.edits.end(mod);
    if (!wasOurs) return CU_ARR_NO_EDIT;                 // none, or left open and committed since
    return g_arr.edits.error(mod)->nothingLeft ? CU_ARR_OK : CU_ARR_FAILED;
}

int editLastError(const CuHost* self, CuArrError* out)
{
    std::string mod;
    if (!caller(self, mod) || !abi::sizeOk(out, sizeof(CuArrError))) return CU_ARR_BAD_ARG;
    CuArrError none{};
    none.item = -1;
    const CuArrError* e = g_arr.edits.error(mod);
    abi::copyOut(out, e ? *e : none);
    return CU_ARR_OK;
}

// ------------------------------------------------------------------ track versions
static Verdict findVersions(CuTrack track, TrackRef& t, int32_t& count)
{
    if (Verdict v = findTrack(track, t); !v.ok()) return v;
    count = versionCount(t.object);
    if (count < 1) return refuse(CU_ARR_WRONG_KIND, -1, "this kind of track has no versions");
    if (Verdict v = checkLocks(t, nullptr); !v.ok()) return v;
    return mayChangeVersions(t.object) ? Verdict{} : refuse(CU_ARR_LOCKED, -1, "Cubase does not change the versions of this track now");
}

int editVersionCreate(const CuHost* self, CuTrack track, int32_t copy, int32_t* indexOut)
{
    if (indexOut) *indexOut = -1;
    return editing(self, [&](const Project&, Edits::Edit&) -> Verdict {
        TrackRef t;
        int32_t count = 0;
        if (Verdict v = findVersions(track, t, count); !v.ok()) return v;
        if (!newVersion(t.object, copy != 0) || versionCount(t.object) != count + 1 || activeVersion(t.object) != count)
            return cubaseRefused("make a new version of the track");
        if (indexOut) *indexOut = count;
        return {};
    });
}

int editVersionSwitch(const CuHost* self, CuTrack track, int32_t index)
{
    return editing(self, [&](const Project&, Edits::Edit&) -> Verdict {
        TrackRef t;
        int32_t count = 0;
        if (Verdict v = findVersions(track, t, count); !v.ok()) return v;
        if (index < 0 || index >= count) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the track has %d versions, not number %d", count, index);
        if (index == activeVersion(t.object)) return {};
        return switchVersion(t.object, index) && activeVersion(t.object) == index ? Verdict{} : cubaseRefused("switch to the version");
    });
}

int editVersionDelete(const CuHost* self, CuTrack track, int32_t index)
{
    return editing(self, [&](const Project&, Edits::Edit&) -> Verdict {
        TrackRef t;
        int32_t count = 0;
        if (Verdict v = findVersions(track, t, count); !v.ok()) return v;
        if (index < 0 || index >= count) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the track has %d versions, not number %d", count, index);
        if (index == activeVersion(t.object)) return refuse(CU_ARR_WRONG_KIND, -1, "this is the active version: switch to another one first");
        return removeVersion(t.object, index) && versionCount(t.object) == count - 1 ? Verdict{} : cubaseRefused("delete the version");
    });
}

int editVersionRename(const CuHost* self, CuTrack track, int32_t index, const char* nameUtf8)
{
    return editing(self, [&](const Project&, Edits::Edit&) -> Verdict {
        TrackRef t;
        int32_t count = 0;
        std::u16string name;
        if (!textOk(nameUtf8, name)) return refuse(CU_ARR_BAD_ARG, -1, "the name is empty or not UTF-8");
        if (Verdict v = findVersions(track, t, count); !v.ok()) return v;
        if (count < 2) return refuse(CU_ARR_WRONG_KIND, -1, "the track has no other version: Cubase names them only then");
        if (index < 0 || index >= count) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the track has %d versions, not number %d", count, index);
        std::string now;
        int32_t id = 0;
        if (readVersion(t.object, index, now, id) && now == nameUtf8) return {};
        return renameVersion(t.object, index, name) && readVersion(t.object, index, now, id) && now == nameUtf8 ? Verdict{} : cubaseRefused("name the version");
    });
}

// ------------------------------------------------------------------ parts
int editPartCreate(const CuHost* self, CuTrack track, const CuArrPartNew* spec, CuArrPartId* out)
{
    if (out) *out = 0;
    return editing(self, [&](const Project& project, Edits::Edit& e) -> Verdict {
        CuArrPartNew want{};
        TrackRef t;
        std::u16string name;
        if (!out || !abi::copyIn(spec, sizeof(CuArrPartNew), want)) return refuse(CU_ARR_BAD_ARG, -1, "no spec, or no place for the part");
        if (want.nameUtf8 && !textOk(want.nameUtf8, name)) return refuse(CU_ARR_BAD_ARG, -1, "the name is empty or not UTF-8");
        if (Verdict v = findPartTrack(track, t); !v.ok()) return v;
        if (Verdict v = checkLocks(t, nullptr); !v.ok()) return v;
        const Span span{ want.startPpq, want.endPpq };
        if (Verdict v = checkPart(span, projectEndPpq(project.iface)); !v.ok()) return v;
        if (!want.nameUtf8) textOk(nameOf(t.object).c_str(), name);

        const Ref list = contextFor(project.iface, t.object);
        CubaseTimeMap map(project.iface);
        Ref part = list ? newPart(map, t.object, list.p, span, name) : Ref();
        void* object = part.p;
        ProjectEdit step;
        if (!object || !step || !step.insert(list.p, part)) return cubaseRefused("create the part");
        step.commit(project.iface);
        if (!isChild(t.object, object)) return cubaseRefused("add the part to the track");
        *out = idOfNew(e, object);
        g_arr.ids.setHint(*out, track);
        return {};
    });
}

int editPartDelete(const CuHost* self, CuArrPartId id)
{
    return editing(self, [&](const Project& project, Edits::Edit&) -> Verdict {
        PartRef part;
        if (Verdict v = findOpenPart(id, part); !v.ok()) return v;
        const Ref list = contextFor(project.iface, part.track.object);
        ProjectEdit step;
        if (!list || !step || !step.remove(list.p, part.object)) return cubaseRefused("delete the part");
        step.commit(project.iface);
        return isChild(part.track.object, part.object) ? cubaseRefused("delete the part") : Verdict{};
    });
}

int editPartChange(const CuHost* self, CuArrPartId id, const CuArrPartChange* change)
{
    return editing(self, [&](const Project& project, Edits::Edit&) -> Verdict {
        constexpr uint32_t kAll = CU_ARR_CHANGE_START | CU_ARR_CHANGE_END | CU_ARR_CHANGE_NAME | CU_ARR_CHANGE_MUTED;
        CuArrPartChange want{};
        PartRef part;
        std::u16string name;
        if (!abi::copyIn(change, sizeof(CuArrPartChange), want)) return refuse(CU_ARR_BAD_ARG, -1, "nothing to change");
        if (want.fields & ~kAll) return refuse(CU_ARR_BAD_ARG, -1, "unknown fields 0x%x", want.fields & ~kAll);
        if ((want.fields & CU_ARR_CHANGE_NAME) && !textOk(want.nameUtf8, name)) return refuse(CU_ARR_BAD_ARG, -1, "the name is empty or not UTF-8");
        if (Verdict v = findOpenPart(id, part); !v.ok()) return v;
        const Ref list = contextFor(project.iface, part.track.object);
        if (!list) return cubaseRefused("open the track");
        CubaseTimeMap map(project.iface);
        const Span now = spanOf(map, part.object, list.p);
        Span span = now;
        if (want.fields & CU_ARR_CHANGE_START) span = { want.startPpq, want.startPpq + (now.end - now.start) };
        if (want.fields & CU_ARR_CHANGE_END) span.end = want.endPpq;
        const bool moves = (want.fields & CU_ARR_CHANGE_START) != 0, ends = (want.fields & CU_ARR_CHANGE_END) != 0;
        if (moves || ends)
            if (Verdict v = checkPart(span, projectEndPpq(project.iface)); !v.ok()) return v;

        ProjectEdit step;                                // the end is counted from the start the part has then: a step of its own
        if (!step) return cubaseRefused("change the part");
        if ((want.fields & CU_ARR_CHANGE_NAME) && !step.setName(part.object, list.p, name)) return cubaseRefused("rename the part");
        if ((want.fields & CU_ARR_CHANGE_MUTED) && isMuted(part.object) != (want.muted != 0) &&
            !step.setMuted(part.object, list.p, want.muted != 0)) return cubaseRefused("mute the part");
        if (moves && !step.setStart(part.object, list.p, map.toSeconds(span.start * kTicks))) return cubaseRefused("move the part");
        step.commit(project.iface);
        if (ends) {
            ProjectEdit second;
            if (!second || !second.setEnd(part.object, list.p, map.toSeconds(span.end * kTicks))) return cubaseRefused("change the length of the part");
            second.commit(project.iface);
        }
        const Span after = spanOf(map, part.object, list.p);
        if ((want.fields & CU_ARR_CHANGE_NAME) && nameOf(part.object) != want.nameUtf8) return cubaseRefused("give the part this name");
        if ((want.fields & CU_ARR_CHANGE_MUTED) && isMuted(part.object) != (want.muted != 0)) return cubaseRefused("mute the part");
        if ((moves || ends) && !sameSpan(after, span)) return cubaseRefused("keep the new place of the part");
        return {};
    });
}

int editPartCopy(const CuHost* self, CuArrPartId id, CuTrack track, double startPpq, CuArrPartId* out)
{
    if (out) *out = 0;
    return editing(self, [&](const Project& project, Edits::Edit& e) -> Verdict {
        PartRef part;
        TrackRef t;
        if (!out) return refuse(CU_ARR_BAD_ARG, -1, "no place for the copy");
        if (Verdict v = findPart(id, part); !v.ok()) return v;
        if (Verdict v = findPartTrack(track, t); !v.ok()) return v;
        if (Verdict v = checkLocks(t, nullptr); !v.ok()) return v;
        const Ref from = contextFor(project.iface, part.track.object);
        const Ref list = contextFor(project.iface, t.object);
        if (!from || !list) return cubaseRefused("open the track");
        CubaseTimeMap map(project.iface);
        const Span source = spanOf(map, part.object, from.p);
        const Span span{ startPpq, startPpq + (source.end - source.start) };
        if (Verdict v = checkPart(span, projectEndPpq(project.iface)); !v.ok()) return v;

        Ref copy = copyOfPart(map, part.object, list.p, startPpq);
        void* object = copy.p;
        ProjectEdit step;
        if (!object || !step || !step.insert(list.p, copy)) return cubaseRefused("copy the part");
        step.commit(project.iface);
        if (!isChild(t.object, object)) return cubaseRefused("add the copy to the track");

        // The same bars and the same notes, counted from its own start: not so between a track in seconds and one in bars.
        if (!sameSpan(spanOf(map, object, list.p), span)) return cubaseRefused("keep the length of the part in the copy");
        const std::vector<CuArrNote> was = notesOf(project, map, part.object, source.start), now = notesOf(project, map, object, span.start);
        if (was.size() != now.size()) return cubaseRefused("copy every note of the part");
        for (size_t i = 0; i < was.size(); ++i)
            if (!sameNote(now[i], was[i], kAllNoteFields)) return cubaseRefused("copy the note as it is", static_cast<int>(i));
        *out = idOfNew(e, object);
        g_arr.ids.setHint(*out, track);
        return {};
    });
}

// ------------------------------------------------------------------ notes
int editNotesAdd(const CuHost* self, CuArrPartId id, const CuArrNote* notes, int count, CuArrNoteId* idsOut)
{
    if (idsOut && countOk(notes, count)) std::fill_n(idsOut, count, CuArrNoteId{});
    return editing(self, [&](const Project& project, Edits::Edit& e) -> Verdict {
        PartRef part;
        if (!countOk(notes, count)) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 0 to %d notes", CU_ARR_NOTES_MAX);
        if (Verdict v = findOpenPart(id, part); !v.ok()) return v;
        CubaseTimeMap map(project.iface);
        const Ref onTrack = contextFor(project.iface, part.track.object);
        const Ref list = contextFor(project.iface, part.object);
        if (!onTrack || !list) return cubaseRefused("open the part");
        const Span span = spanOf(map, part.object, onTrack.p);
        const double end = projectEndPpq(project.iface);
        for (int i = 0; i < count; ++i)
            if (Verdict v = checkNote(notes[i], kAllNoteFields, span, end, i); !v.ok()) return v;
        if (!count) return {};

        ProjectEdit step;
        std::vector<void*> added(static_cast<size_t>(count));
        for (int i : byStart(notes, count)) {            // Cubase looks for the place of each new note from the end of the part
            Ref note = newNote(map, list.p, notes[i]);
            added[i] = note.p;
            if (!note || !step || !step.insert(list.p, note)) return cubaseRefused("create the note", i);
        }
        step.commit(project.iface);
        const std::vector<void*> events = childrenOf(part.object);
        const std::unordered_set<void*> there(events.begin(), events.end());
        for (int i = 0; i < count; ++i)
            if (!there.count(added[i])) return cubaseRefused("add the note to the part", i);
        for (int i = 0; i < count; ++i) {
            const uint64_t noteId = idOfNew(e, added[i]);
            if (idsOut) idsOut[i] = noteId;
        }
        return {};
    });
}

int editNotesChange(const CuHost* self, CuArrPartId id, const CuArrNote* notes, int count, uint32_t fields)
{
    return editing(self, [&](const Project& project, Edits::Edit&) -> Verdict {
        PartRef part;
        if (!countOk(notes, count)) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 0 to %d notes", CU_ARR_NOTES_MAX);
        if (fields & ~kAllNoteFields) return refuse(CU_ARR_BAD_ARG, -1, "unknown fields 0x%x", fields & ~kAllNoteFields);
        if (Verdict v = findOpenPart(id, part); !v.ok()) return v;
        std::vector<uint64_t> ids;
        std::vector<void*> objects;
        for (int i = 0; i < count; ++i) ids.push_back(notes[i].id);
        if (Verdict v = findNotes(part.object, ids, objects); !v.ok()) return v;
        CubaseTimeMap map(project.iface);
        const Ref onTrack = contextFor(project.iface, part.track.object);
        const Ref list = contextFor(project.iface, part.object);
        if (!onTrack || !list) return cubaseRefused("open the part");
        const Span span = spanOf(map, part.object, onTrack.p);
        const double end = projectEndPpq(project.iface);
        std::vector<CuArrNote> after;
        for (int i = 0; i < count; ++i) {
            CuArrNote now{};
            readNote(map, objects[i], list.p, now);
            after.push_back(mergeNote(now, notes[i], fields));
            if (Verdict v = checkNote(after.back(), fields, span, end, i); !v.ok()) return v;
        }

        // Three steps, each on what the one before left: a move puts back the pitch the note had when the move was made,
        // and a new end is counted from the start the note has then.
        if (count && (fields & (CU_ARR_NOTE_PITCH | CU_ARR_NOTE_VELOCITY | CU_ARR_NOTE_CHANNEL))) {
            ProjectEdit step;
            for (int i = 0; i < count; ++i)
                if (!step || !step.setNote(objects[i], list.p, after[i], fields)) return cubaseRefused("change the note", i);
            step.commit(project.iface);
        }
        if (count && (fields & CU_ARR_NOTE_START)) {
            ProjectEdit step;
            for (int i = 0; i < count; ++i)
                if (!step || !step.setStart(objects[i], list.p, map.toSeconds(after[i].startPpq * kTicks))) return cubaseRefused("move the note", i);
            step.commit(project.iface);
        }
        if (count && (fields & CU_ARR_NOTE_LENGTH)) {
            ProjectEdit step;
            for (int i = 0; i < count; ++i)
                if (!step || !step.setEnd(objects[i], list.p, map.toSeconds((after[i].startPpq + after[i].lengthPpq) * kTicks)))
                    return cubaseRefused("change the length of the note", i);
            step.commit(project.iface);
        }
        for (int i = 0; i < count; ++i) {
            CuArrNote now{};
            readNote(map, objects[i], list.p, now);
            if (!sameNote(now, after[i], fields)) return cubaseRefused("keep the change of the note", i);
        }
        return {};
    });
}

int editNotesDelete(const CuHost* self, CuArrPartId id, const CuArrNoteId* ids, int count)
{
    return editing(self, [&](const Project& project, Edits::Edit&) -> Verdict {
        PartRef part;
        std::vector<void*> objects;
        if (!countOk(ids, count)) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 0 to %d notes", CU_ARR_NOTES_MAX);
        if (Verdict v = findOpenPart(id, part); !v.ok()) return v;
        if (Verdict v = findNotes(part.object, std::vector<uint64_t>(ids, ids + count), objects); !v.ok()) return v;
        if (!count) return {};
        const Ref list = contextFor(project.iface, part.object);
        ProjectEdit step;
        for (int i = 0; i < count; ++i)
            if (!list || !step || !step.remove(list.p, objects[i])) return cubaseRefused("delete the note", i);
        step.commit(project.iface);
        const std::vector<void*> events = childrenOf(part.object);
        const std::unordered_set<void*> there(events.begin(), events.end());
        for (int i = 0; i < count; ++i)
            if (there.count(objects[i])) return cubaseRefused("delete the note", i);
        return {};
    });
}

// ------------------------------------------------------------------ rows
int editRowState(const CuHost* self, uint64_t row)
{
    std::string mod;
    if (!caller(self, mod)) return CU_ARR_BAD_ARG;
    int answer = CU_ARR_FAULT;
    const bool ok = guarded([&] {
        Project project;
        if (Verdict v = findProject(mod, project); !v.ok()) { answer = v.status; return; }
        const Rows::Row* r = g_arr.rows.find(mod, row);
        if (!r || r->project != project.id) { answer = CU_ARR_GONE; return; }
        std::string undoTitle, redoTitle;
        const void* nextUndo = undo::nextRow(false, &undoTitle);
        const void* nextRedo = undo::nextRow(true, &redoTitle);
        answer = Rows::state(*r, nextUndo, undoTitle, nextRedo, redoTitle);
    });
    return ok ? answer : CU_ARR_FAULT;
}

int editRowUndo(const CuHost* self, uint64_t row)
{
    std::string mod;
    if (!caller(self, mod)) return CU_ARR_BAD_ARG;
    Project project;
    if (const Verdict v = checkStart(mod, 0, project); !v.ok()) return v.status;
    if (const Verdict v = checkTyping(); !v.ok()) return v.status;      // the row may be the one that made a track
    if (const int state = editRowState(self, row); state != CU_ARR_ROW_NEWEST) return state < 0 ? state : CU_ARR_NOT_NEWEST;
    if (!mixer_jobs::runWaiting()) return CU_ARR_BUSY;
    return undo::undoNextRow(g_arr.rows.find(mod, row)->action) ? CU_ARR_OK : CU_ARR_FAILED;
}

// The number of a row of `mod`; one it has pushed itself gets its number here.
static uint64_t numberOf(const std::string& mod, uint64_t project, const undo::HistoryRow& row)
{
    if (const uint64_t id = g_arr.rows.idOf(mod, project, row.action, row.title)) return id;
    return row.pushedBy == mod ? g_arr.rows.add(mod, project, row.action, row.title) : 0;
}

int editRowList(const CuHost* self, CuArrRow* out, int cap)
{
    std::string mod;
    if (!caller(self, mod) || cap < 0 || (out && cap && out[0].structSize < sizeof(CuArrRow))) return CU_ARR_BAD_ARG;
    const size_t stride = out && cap ? out[0].structSize : 0;
    int answer = CU_ARR_FAULT;
    const bool ok = guarded([&] {
        Project project;
        if (Verdict v = findProject(mod, project); !v.ok()) { answer = v.status; return; }
        const std::vector<undo::HistoryRow> rows = undo::historyRows();
        for (size_t i = 0; stride && i < rows.size() && i < static_cast<size_t>(cap); ++i) {
            CuArrRow r{ sizeof(CuArrRow), rows[i].done ? 1 : 0, numberOf(mod, project.id, rows[i]), rows[i].secondOfDay, 0, {} };
            abi::copyUtf8Z(r.titleUtf8, sizeof r.titleUtf8, rows[i].title);
            memcpy(reinterpret_cast<char*>(out) + i * stride, &r, sizeof r);
        }
        answer = static_cast<int>(rows.size());
    });
    return ok ? answer : CU_ARR_FAULT;
}

// With `any` also through rows of others.
static int undoDownTo(const CuHost* self, uint64_t row, bool any, int& undone)
{
    std::string mod;
    if (!caller(self, mod)) return CU_ARR_BAD_ARG;
    Project project;
    if (const Verdict v = checkStart(mod, 0, project); !v.ok()) return v.status;
    if (const Verdict v = checkTyping(); !v.ok()) return v.status;
    int answer = CU_ARR_NOT_NEWEST;
    std::vector<const void*> go;
    const bool ok = guarded([&] {
        const Rows::Row* mine = g_arr.rows.find(mod, row);
        if (!mine || mine->project != project.id) { answer = CU_ARR_GONE; return; }
        for (const undo::HistoryRow& r : undo::historyRows()) {
            if (!r.done) continue;
            const uint64_t number = numberOf(mod, project.id, r);
            if (!any && !number) return;
            go.push_back(r.action);
            if (number != row) continue;
            answer = CU_ARR_OK;
            return;
        }
    });
    if (!ok || answer != CU_ARR_OK) return ok ? answer : CU_ARR_FAULT;
    bool busy = false;
    bool (*const free)() = [] { return !undo::groupOpenNow() && dialogOpen() == 0 && popupOpen() == 0; };
    undone = undo::undoRows(go, busy, any ? free : nullptr);
    if (undone == static_cast<int>(go.size())) return CU_ARR_OK;
    return busy ? CU_ARR_BUSY : CU_ARR_FAILED;
}

int editRowsUndo(const CuHost* self, uint64_t row)
{
    int undone = 0;
    return undoDownTo(self, row, false, undone);
}

int editRowsUndoAll(const CuHost* self, uint64_t row, int* undoneOut)
{
    int undone = 0;
    const int answer = undoDownTo(self, row, true, undone);
    if (undoneOut) *undoneOut = undone;
    return answer;
}

void rowMade(const std::string& mod, uint64_t project, const char* title)
{
    std::string now;
    const void* row = undo::nextRow(false, &now);
    if (row && title && now == title) g_arr.rows.add(mod, project, row, now);
}

} // namespace cucu::service::arrange
