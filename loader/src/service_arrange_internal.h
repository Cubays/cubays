#pragma once
// What the files of the core service cubays.exp.arrange share: the calls into Cubase (service_arrange_host.cpp), the
// functions that read (service_arrange.cpp) and the ones that edit (service_arrange_edit.cpp). UI thread.
// cubays.exp.song uses the calls into Cubase, the edit and what a track handle names as well.
#include <guiddef.h>
#include <cstddef>
#include <functional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#include "runtime.h"
#include "service_arrange_controllers_logic.h"
#include "service_arrange_logic.h"
#include "service_checks.h"
#include "tracks_logic.h"

namespace cucu::service::arrange {

using namespace logic;

// ------------------------------------------------------------------ Cubase (service_arrange_host.cpp)
// Nothing here catches a fault: a read is wrapped by its caller (guarded), an edit must not be (runtime.h).
// "Object": IProjectObject of an event (track, part or note), borrowed. "Context": what an edit of the children of
// something needs; it knows the time format too, so a start is asked with the context of the list it is in.

struct Ref {                     // owns one reference on a Cubase interface
    Ref() = default;
    explicit Ref(void* owned) : p(owned) {}
    Ref(Ref&& r) noexcept : p(std::exchange(r.p, nullptr)) {}
    Ref& operator=(Ref&& r) noexcept { std::swap(p, r.p); return *this; }
    ~Ref();
    explicit operator bool() const { return p != nullptr; }
    void* p = nullptr;
};

Ref query(void* iface, const GUID& iid);      // one reference on that interface of it, or null
Ref createInstance(const GUID& cls);          // of Cubase's own host classes

bool resolveHost(std::string& why);   // every function behind a slot is the one that was read; false: no service

void* activeProject();                // IProject of the active project, nullptr: none
void* arrangement();                  // its PArrangement
bool  recording();
bool  playing();
void* tempoTrackOf(void* project);    // ITempoTrack and ISignatureTrack, borrowed
void* signatureTrackOf(void* project);
bool  tempoFixed(void* project);
double projectEndPpq(void* project);
double projectEndSeconds(void* project);

class CubaseTimeMap final : public TimeMap {
public:
    explicit CubaseTimeMap(void* project);
    SigPosition sigAt(double ticks) override;
    double barToTicks(int64_t bar, int32_t beat, double tick) override;
    double toSeconds(double ticks) override;
    double toTicks(double seconds) override;
    double bpmAt(double ticks) override;
    int32_t firstBar() override;
private:
    void* tempo_;
    void* signature_;
};

void release(void* object);
void* objectOfEvent(void* event);
void* eventOfObject(void* object);
Ref  projectObject(void* iface);                            // of the project (its children are the top-level tracks), or of its tempo or signature track
std::vector<void*> childrenOf(void* object);
Ref  contextFor(void* project, void* objectOrNull);         // null: the Track List's top level
Ref  newContextFor(void* project, void* object);            // not the one Cubase keeps, whose times wait for its next update
bool putOnTop(void* object, const Ref& trackContext);       // an audio event or part that is in no project yet: above all that is on the track
Ref  contextOfTrackList(void* project, void* track);        // the list the track is in: the top level or its folder's
void* folderOf(void* track);                                // the folder it is in, null: the top level
std::vector<void*> tracksBeside(void* project, void* track);   // that list, the track itself with it
bool isPart(void* object);                                  // a MIDI part
bool isNote(void* object);
bool isFolder(void* object);
tracks::Kind kindOfTrack(void* trackEvent);
void* trackOf(void* trackEvent);                            // its MTrack
// Every track that is in the project right now, folders before what is in them. The Track List of the project window
// follows only after the edit: there a new track is missing and a deleted one is still shown.
std::vector<void*> allTracks(void* project);
bool isMuted(void* object);                                 // its own mute
bool isSelected(void* object);
bool isLocked(void* object);                                // its own lock; a track: frozen too
bool belongsToFolder(void* track);                          // the group channel or the MIDI track a folder has for itself
bool mayDeleteTrack(void* track);                           // what Cubase asks before it deletes one: no for a folder's own group channel or MIDI track, and for fixed ones
std::string nameOf(void* object);
Span spanOf(TimeMap& map, void* object, void* context);
void readNote(TimeMap& map, void* object, void* context, CuArrNote& out);   // all but the id
bool isController(void* object);                            // CC, pitch bend, aftertouch, poly pressure, program change
bool readController(TimeMap& map, void* object, void* context, CuArrController& out);   // all but the id; false: it is none
// The object with everything in it as Cubase would save it (service_arrange_content_logic.h reads it); false: it did not.
bool writeXml(void* object, std::string& xml);
void* contentOf(void* part);                                // what the part shows, borrowed: shared copies have the same one
int32_t holdersOf(void* content);                           // how many references are on it
Verdict checkTimeBase(void* part, void* track);             // whether a copy of the part can go there
bool hasVersions(void* track);                              // track versions

// ------------------------------------------------------------------ track versions (service_arrange_versions.cpp)
bool    resolveVersions(std::string& why);
int32_t versionCount(void* track);                          // 1: none made yet, -1: this kind of track has none
int32_t activeVersion(void* track);                         // its index, -1: not found
bool    readVersion(void* track, int32_t index, std::string& name, int32_t& id);   // only with a count of 2 or more
bool    mayChangeVersions(void* track);                     // what Cubase asks first, without its message
bool    newVersion(void* track, bool copy);                 // behind the others, and the active one from now on
bool    switchVersion(void* track, int32_t index);
bool    renameVersion(void* track, int32_t index, const std::u16string& name);     // only with a count of 2 or more
bool    removeVersion(void* track, int32_t index);          // not the active one

// ------------------------------------------------------------------ new tracks (service_arrange_newtrack.cpp)
bool  resolveNewTrack(std::string& why);
bool  canMakeTrack(uint32_t type);                          // one CuTrackType
// In no project yet, null: refused. `channels`: 0 as Cubase makes it, else only for an audio, group or FX track. `name` null: Cubase's.
Ref   newTrack(void* project, uint32_t type, uint32_t channels, void* listContext, const std::u16string* name);
void* folderOfKind(void* project, void* track);             // Cubase's own folder for FX, group or VCA tracks, made when there is none

// ------------------------------------------------------------------ a track put elsewhere (service_arrange_move.cpp)
bool resolveMove(std::string& why);
bool mayGo(void* track, void* folder, void* context);       // what a drag asks Cubase; `context`: of the folder's list
bool mayGoNew(uint32_t type, void* folder);                 // the same for one that is still to be made: a stack takes instrument tracks, up to ten

// ------------------------------------------------------------------ the tree of tracks (service_arrange_tree.cpp)
bool  resolveTree(std::string& why);                        // also gives the model the tracks that are not in sight
bool  isBanned(void* track);                                // Cubase never shows it: what a folder keeps for itself, or what this licence has no feature for
void* midiTrackOf(void* folder);                            // the MIDI track an instrument stack keeps its own parts on, null: no stack
int   layersOf(void* stack);                                // how many of the tracks in it the stack plays
void* stackOfMidiTrack(void* track);                        // the stack it is that track of, else null
int   listAllTracks(CuArrTrack* out, int cap);

// One edit: its steps run at commit. Dropped without one, it leaves nothing.
class ProjectEdit {
public:
    ProjectEdit();
    explicit operator bool() const { return bool(edit_); }
    void* iface() const { return edit_.p; }                 // for a setter of an interface that is not in this file
    bool insert(void* context, Ref& object);                // takes the reference when it answers true
    bool remove(void* context, void* object);
    bool place(void* context, void* track, int index);      // above the track that has the index in the list now, none: to the end
    bool setName(void* object, void* context, const std::u16string& name);
    bool setStart(void* object, void* context, double seconds);   // the length stays, in the time format of its list
    bool setEnd(void* object, void* context, double seconds);
    bool setMuted(void* object, void* context, bool muted);
    bool setNote(void* object, void* context, const CuArrNote& n, uint32_t fields);   // pitch, velocity, channel
    void commit(void* project);
private:
    Ref edit_;
};
// New objects, in no project yet. Null when Cubase refused a step.
Ref makeTrack(void* project, const char* className);         // as the project makes it: newTrack is the function to use
bool setNewName(void* object, void* listContext, const std::u16string& name);
Ref newPart(TimeMap& map, void* track, void* trackContext, const Span& span, const std::u16string& name);
// A copy of a part in its place on the time line `trackContext` belongs to: with content of its own, or `shared` with the same.
Ref copyOfPart(TimeMap& map, void* part, void* trackContext, double startPpq, bool shared = false);
Ref newNote(TimeMap& map, void* partContext, const CuArrNote& n);
Ref newController(TimeMap& map, void* partContext, const CuArrController& e);

// ------------------------------------------------------------------ pieces of parts and events (service_arrange_pieces.cpp)
void resolvePieces();
Verdict canCut();                                           // Cubase's functions for it were found; apart, so that the services go on without them
Verdict canGlue();                                          // the same for addGlue and Preparer
// Cubase's MCommandPreparer: what a function of Cubase gives to it becomes steps of the edit.
class Preparer {
public:
    Preparer(ProjectEdit& step, void* project);
    ~Preparer();
    Preparer(const Preparer&) = delete;
    Preparer& operator=(const Preparer&) = delete;
    void* get() { return room_.data(); }
private:
    std::vector<std::max_align_t> room_;
};
// A part or an audio event, on the track the context is of.
void addCut(ProjectEdit& step, void* trackContext, void* object, double seconds);   // two new ones in its place
bool addGlue(ProjectEdit& step, void* project, void* trackContext, const std::vector<void*>& objects);   // in the order of their start; one new one

// ------------------------------------------------------------------ shared by reads and edits (service_arrange.cpp)
struct Project { void* iface = nullptr; uint64_t id = 0; };
struct TrackRef { CuTrack handle = nullptr; void* event = nullptr; void* object = nullptr; tracks::Kind kind = tracks::Kind::Other; };
struct PartRef { TrackRef track; void* object = nullptr; };

struct State {
    Ids      ids;           // of parts, audio events, notes and controllers. No reference: the object belongs to its list and to Undo
    uint64_t project = 0;   // whose they are
    Edits    edits;
};
extern State g_arr;

// Runs `f`, which only reads; false: Cubase faulted in it. What `f` held then (memory, references) stays allocated.
template <class F> bool guarded(F&& f)
{
    return runGuarded([](void* p) { (*static_cast<std::remove_reference_t<F>*>(p))(); }, &f);
}

Verdict findProject(const std::string& mod, Project& out);  // for a call of `mod`; also ends the ids of another project
Verdict findTrack(CuTrack t, TrackRef& out);
// For parts: a stack stands for its own MIDI track (object and event are that one's, the handle stays the stack's). Refused for
// a kind of track without MIDI parts.
Verdict findPartTrack(CuTrack t, TrackRef& out);
CuTrack handleOf(void* track);                              // of a track that is in the project: a new one gets a new handle
Verdict findPart(CuArrPartId id, PartRef& out);             // on the track it is on now
bool holdsParts(tracks::Kind k);
uint64_t giveId(void* object);                              // ends when Cubase destroys the object
void dropIds(const std::vector<uint64_t>& ids);

// A function that only reads: what `f(project)` answers, or why it cannot be asked.
int readingFault(const char* what);                         // logs it
template <class F> int reading(const char* what, F&& f)
{
    if (!onUiThread()) return CU_ARR_BAD_ARG;
    int answer = CU_ARR_FAULT;
    const bool ok = guarded([&] {
        Project project;
        const Verdict v = findProject(currentOwner(), project);
        answer = v.ok() ? static_cast<int>(f(project)) : v.status;
    });
    return ok ? answer : readingFault(what);
}

// ------------------------------------------------------------------ service_arrange_content.cpp
int contentOfPart(CuArrPartId part, CuArrPartContent* out);
int contentOfTrack(CuTrack track, CuArrTrackContent* out);
int printOfPart(CuArrPartId part, uint64_t* out);
int printOfTrack(CuTrack track, uint64_t* out);
void rememberNewTrack(CuTrack track, uint64_t project);     // what it is like now is new; trackCreate and importAudio of cubays.exp.song call it

// ------------------------------------------------------------------ service_arrange_controllers.cpp
int listControllers(CuArrPartId part, const CuArrControllerRange* range, CuArrController* out, int cap);
int editControllersAdd(const CuHost* self, CuArrPartId part, const CuArrController* events, int count, CuArrControllerId* idsOut);
int editControllersReplace(const CuHost* self, CuArrPartId part, const CuArrControllerRange* range, const CuArrController* events,
                           int count, CuArrControllerId* idsOut);
int editControllersDelete(const CuHost* self, CuArrPartId part, const CuArrControllerId* ids, int count);

// ------------------------------------------------------------------ service_arrange_tracks.cpp
int editTrackCreate(const CuHost* self, const CuArrTrackNew* spec, CuTrack* out);
int editTrackRename(const CuHost* self, CuTrack track, const char* nameUtf8);
int editTrackDelete(const CuHost* self, CuTrack track);
int editTrackMove(const CuHost* self, CuTrack track, CuTrack before);
int editTrackPlace(const CuHost* self, CuTrack track, const CuArrTrackPlace* place);
int editTrackColor(const CuHost* self, CuTrack track, int32_t slot);

// ------------------------------------------------------------------ service_arrange_kept.cpp
int keepPart(const CuHost* self, CuArrPartId part, CuArrKeptPart* out);
int editPartRestore(const CuHost* self, CuArrKeptPart kept, CuTrack track, CuArrPartId* out);
// A copy that is in no project, kept for a mod: one store for the parts of this service and the events of cubays.exp.audio.
struct Kept {
    std::string mod;
    Ref         object;
    uint64_t    of = 0, written = 0;                        // cubays.exp.audio: the event it was made of, and the last one written from it
    Span        ppq, seconds;                               // and where that event was
};
uint64_t keep(Kept what);
Kept* keptOf(const std::string& mod, uint64_t id);          // null: not kept, or by another mod
int  dropKept(const CuHost* self, uint64_t kept);
void dropAllKept();                                         // another project is active
void dropKeptOf(const std::string& mod);
void leaveKept();                                           // Cubase is ending: forgotten, not released

// ------------------------------------------------------------------ service_arrange_pieces.cpp
Verdict glue(const Project& project, void* track, std::vector<void*> objects, void*& made);   // two or more on that track, read back
int editPartCut(const CuHost* self, CuArrPartId part, double ppq, CuArrPartId* beforeOut, CuArrPartId* afterOut);
int editPartsGlue(const CuHost* self, const CuArrPartId* parts, int count, CuArrPartId* out);
int editPartRepeat(const CuHost* self, CuArrPartId part, int times, double everyPpq, int shared, CuArrPartId* idsOut);

// ------------------------------------------------------------------ service_arrange_edit.cpp
void editForget(const std::string& mod);                    // the mod is gone
int editCan(const CuHost* self, uint64_t projectId);
int editBegin(const CuHost* self, uint64_t projectId);
// One step of the edit the caller has open, for another service that writes into it: refused when none is open; what `body`
// refuses takes the whole edit back.
int editStep(const CuHost* self, const std::function<Verdict(const Project&)>& body);
int editPartCreate(const CuHost* self, CuTrack track, const CuArrPartNew* spec, CuArrPartId* out);
int editPartDelete(const CuHost* self, CuArrPartId part);
int editPartChange(const CuHost* self, CuArrPartId part, const CuArrPartChange* change);
int editPartCopy(const CuHost* self, CuArrPartId part, CuTrack track, double startPpq, CuArrPartId* out);
int editPartCopyShared(const CuHost* self, CuArrPartId part, CuTrack track, double startPpq, CuArrPartId* out);
int editVersionCreate(const CuHost* self, CuTrack track, int32_t copy, int32_t* indexOut);
int editVersionSwitch(const CuHost* self, CuTrack track, int32_t index);
int editVersionDelete(const CuHost* self, CuTrack track, int32_t index);
int editVersionRename(const CuHost* self, CuTrack track, int32_t index, const char* nameUtf8);
int editNotesAdd(const CuHost* self, CuArrPartId part, const CuArrNote* notes, int count, CuArrNoteId* idsOut);
int editNotesChange(const CuHost* self, CuArrPartId part, const CuArrNote* notes, int count, uint32_t fields);
int editNotesDelete(const CuHost* self, CuArrPartId part, const CuArrNoteId* ids, int count);
int editCommit(const CuHost* self, const char* titleUtf8, uint64_t* rowOut);
int editAbort(const CuHost* self);
int editLastError(const CuHost* self, CuArrError* out);
int editRowState(const CuHost* self, uint64_t row);
int editRowUndo(const CuHost* self, uint64_t row);
int editRowList(const CuHost* self, CuArrRow* out, int cap);
int editRowsUndo(const CuHost* self, uint64_t row);
int editRowsUndoAll(const CuHost* self, uint64_t row, int* undoneOut);
// A row of the active project's history that `mod` made gets its number (service_arrange_rows.cpp).
uint64_t rowAdd(const std::string& mod, const void* action, const std::string& title);
void rowReused(const void* action);                         // a new row has this address
void rowsForget(const std::string& mod);
// Another service has just made the newest row for `mod`: it gets a number like those of commit. Nothing when its title is another.
void rowMade(const std::string& mod, const char* title);

} // namespace cucu::service::arrange
