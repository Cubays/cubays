#pragma once
// Project Edit History for mods (CuHost.undoPush / undoGroupBegin / undoGroupEnd / undoGroupAbort / undoInProgress,
// generation 4): each accepted push is a core-owned GActionTarget clone inside a Cubase GAction, reached hook-free
// through Cubase's vtables. UI thread. See docs/MODS.md "Edit History". Pure parts: undo_logic.h.
#include <string>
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

} // namespace cucu::undo
