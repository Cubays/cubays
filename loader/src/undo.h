#pragma once
// Project Edit History for mods (CuHost.undoPush / undoGroupBegin / undoGroupEnd / undoGroupAbort / undoInProgress,
// generation 4): each accepted push is a core-owned GActionTarget clone inside a Cubase GAction, reached hook-free
// through Cubase's vtables. UI thread. See docs/MODS.md "Edit History". Pure parts: undo_logic.h.
#include <string>
#include <vector>
#include <cubays/cubays.h>

namespace cucu {
struct ModInfo;
}

namespace cucu::undo {

// The symbols, vtables and .pdata spans checked out on this build (checked once, at the first call; UI thread). False:
// the host table's five slots are NULL.
bool available();

int push(const CuHost* self, const char* nameUtf8, const void* data, size_t size, CuUndoFn undoFn, CuUndoFn redoFn,
         CuUndoFreeFn freeFn);
int groupBegin(const CuHost* self);
int groupEnd(const CuHost* self, const char* nameUtf8);
int groupAbort(const CuHost* self, int rollback);
// Cubase lists the commands that replaced events (cuts, events added or taken away) until its next deferred update, and an edit of
// crossfaded events or of lanes walks that list. The groups of events (Edit > Group) that such a command ended are listed too, and
// only leave the project with that update: an Undo before it does not bring them back. This empties both lists as the update does;
// due before one of the commands can be freed or undone.
void forgetReplaced();
int inProgress();

// Boundaries where a group a mod left open is committed under the mod's name (logged as an error):
// callGuarded's exit (runtime.cpp, every guard; only levels opened deeper than the depth now), a project change
// (model.cpp; not while the opener's frame still runs, e.g. inside its nested message loop), and the posted check /
// UI tick undo.cpp schedules itself.
void callExited();
void projectChanged();

// The mod goes (unloadMod after its exit and view teardown, disconnect): its groups are committed, deferred frees
// drained, and every live entry becomes a tombstone; freeFn runs for each unless the mod faulted. Before FreeLibrary.
void detachOwner(const ModInfo& m);

// unloadMod: from before CubaysModExit until unloadMod returns, the mod's undo* calls answer CU_UNDO_REENTRANT.
class Unloading {
public:
    explicit Unloading(const std::string& modId);
    ~Unloading();
    Unloading(const Unloading&) = delete;
    Unloading& operator=(const Unloading&) = delete;
private:
    std::string id_;
};

// runtimeStop: groups committed before stopMods (CubaysModExit) and again right after it; after it every live entry is
// a silent tombstone (no freeFn) and a target Cubase destroys later (project close past this point) is only deleted.
void beforeStopMods();
void afterStopMods();

// --- Step 2 colour service helper (custom-step2) ---
// True when any mod currently has an open Edit History group (used to refuse nested paletteDelete / deleteSlot).
bool hasOpenGroup();

// For cubays.exp.arrange, on the active project's Edit History (UI thread). A row is named by its GAction, which is only
// compared, never read: it may be gone.
bool        groupOpenNow();                           // a mod's or one of Cubase's own
bool        groupOpenOf(const std::string& modId);    // that mod's, in whichever project it opened it
const void* openGroupAction();                        // the row the open group becomes; nullptr: none open
const void* nextRow(bool redo, std::string* titleUtf8 = nullptr);   // what Undo / Redo takes next; nullptr: nothing
bool        undoNextRow(const void* row);             // Cubase's own undo of `row`, only while that is what Undo takes next. After mixer_jobs::runWaiting()
// Cubase's own undo of these, the next one first, as a click in its Edit History window does it. goOn: asked between two of them. `busy`: it
// has stopped because that said no or because a change of the mixer still waits (mixer_jobs.h). How many were done.
int         undoRows(const std::vector<const void*>& rows, bool& busy, bool (*goOn)() = nullptr);
struct HistoryRow {
    const void* action = nullptr;
    std::string title;
    int         secondOfDay = 0;
    bool        done = true;        // false: undone, Redo takes it
    std::string pushedBy;           // the mod whose undoPush is in it, "": none
};
void*                   activeManager();              // the IUndoManager of the active project's Edit History; nullptr: none, or not recognised
std::vector<HistoryRow> historyRows();                // the newest first
HistoryRow              rowOf(const void* command);   // the one a command of Cubase's (MCommand*, only compared) is in, wherever it stands by now; no action: none
std::vector<HistoryRow> historyRowsOf(void* iundoManager);   // of another GUndoManager, checked by the caller (the MixConsole History's)
std::vector<HistoryRow> historyEndsOf(void* iundoManager);   // of these only the last one Redo could take, the one it takes next and the one Undo takes: no others are read

} // namespace cucu::undo
