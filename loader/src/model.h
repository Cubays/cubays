#pragma once
#include <string>
#include <cubays/cubays.h>
#include "tracks_logic.h"

namespace cucu::model {

void start();      // UI thread, after symbols resolved
void stop();
// Sends ev to the subscriptions of one mod only (UI thread; CU_EVENT_PROJECT_DATA_CLEARED, CU_EVENT_PROJECT_FILE_CHANGED).
void notifyOwner(const std::string& owner, CuEvent ev);

CuTrack  activeTrack();
uint64_t projectGeneration(void* root);  // UI thread. Zero unless root is the committed live project.
// Every track (UI thread; CuHost.trackList / trackInfo / trackWatch). trackList: the tracks the project window lists,
// in project order; the total count (may exceed cap). trackInfo: 1 filled, 0 gone (deleted), not a track, or neither
// listed nor watched. trackWatch: counted per mod; while watched, a track's snapshot reads and live operations work
// like the active track's. Returns the mod's count after the call, -1 when refused (not a listed track, not watched by
// it, no owner, listeners not detachable on this build). `owner`: the calling mod; CU_EVENT_TRACKS_CHANGED goes only
// to mods that called one of the three.
int      trackList(const std::string& owner, CuTrack* out, int cap);
int      trackInfo(const std::string& owner, CuTrack t, CuTrackInfo* out);
int      trackWatch(const std::string& owner, CuTrack t, int on);
int      trackName(CuTrack t, char* buf, int cap);
int      insertCount(CuTrack t);
CuInsert insertAt(CuTrack t, int slot);
int      insertSlotIndex(CuInsert i);
int      insertName(CuInsert i, char* buf, int cap);
int      insertBypassed(CuInsert i);
void     setInsertBypassed(CuInsert i, int on);
int      insertActive(CuInsert i);
void     setInsertActive(CuInsert i, int on);
void     openInsertEditor(CuInsert i);
void*    insertEditController(CuInsert i);
int      insertOpenSelector(CuTrack t, int slot);
int      insertEditorShown(CuInsert i);
void     showInsertEditor(CuInsert i, int show);
// Track modulators (CuHost.modulator*): slots of the channel's Modulators folder, CuInsert handles like inserts.
// modulatorCount / modulatorAt / insertKind are snapshot reads; the rest are live calls (UI thread). Remove and move
// are posted and checked again when they run (0 = accepted).
int      modulatorCount(CuTrack t);
CuInsert modulatorAt(CuTrack t, int slot);
int      insertKind(CuInsert i);
int      modulatorOpenSelector(CuTrack t, int slot);
int      modulatorRemove(CuInsert m);
int      modulatorMove(CuInsert m, int toSlot);
int      modulatorsBypassAll(CuTrack t, int on);
int      modulatorsRemoveAll(CuTrack t);
int      modulatorsOpenWindow(CuTrack t);
// Cubase's Modulators panel of track t in `canvas` (CuHost.trackModPanel): rect NULL closes; 1 shown, 0 closed, -1 not.
int      trackModPanel(const std::string& owner, int id, CuTrack t, CuCanvas canvas, const CuRect* rect, const CuRect* clip, int flags);
bool     modulatorsAvailable();   // the folder is read (cb::modulatorsAvailable() at start)
int      modulatorLearn(const std::string& owner, CuInsert m, int on);   // Cubase's modulation learn from m's output
int      paramTouch(CuInsert i, uint32_t id);                            // beginEdit + endEdit, nothing performed
// Modulation connections (Modulators::Service, read live; UI thread). The owner gets CU_EVENT_MODULATIONS_CHANGED.
int      modulationList(const std::string& owner, CuInsert i, CuModConnection* out, int cap);
int      modulatorOutputs(const std::string& owner, CuInsert m, uint32_t* paramIds, int cap);
int      modulationConnect(const std::string& owner, CuInsert m, int output, CuInsert target, uint32_t paramId, int checkOnly);
int      modulationSet(const std::string& owner, const CuModConnection* c, uint32_t fields);
int      modulationRemove(const std::string& owner, const CuModConnection* c);
int      modulationRetarget(const std::string& owner, const CuModConnection* c, CuInsert target, uint32_t paramId);
int      paramRootValue(const std::string& owner, CuInsert i, uint32_t id, double* out);
void*    slotOfInsert(CuInsert i);          // APluginSlot* while live, else nullptr
bool     resolveInsert(CuInsert i, void** slotOut, void** effectOut);   // live APluginSlot* + VstCtrlEffect*

// Plug-in window top-bar controls (validated against live slots)
int      insertTopbarState(CuInsert i, CuInsertTopbarState* out);
void     setInsertReadEnabled(CuInsert i, int on);
void     setInsertWriteEnabled(CuInsert i, int on);
void     setInsertAB(CuInsert i, int isB);
void     insertCopyAB(CuInsert i);
void     setInsertSidechainActive(CuInsert i, int on);
int      insertOpenSidechainSetup(CuInsert i, CuCanvas canvas, const CuPoint* anchor);
int      insertPresetName(CuInsert i, char* buf, int cap);
int      insertStepPreset(CuInsert i, int delta);
int      insertOpenPresetBrowser(CuInsert i, CuCanvas canvas, const CuPoint* anchor);
int      insertOpenPresetMenu(CuInsert i, CuCanvas canvas, const CuPoint* anchor);
int      insertOpenFunctionsMenu(CuInsert i, CuCanvas canvas, const CuPoint* anchor);
int      insertToggleModulations(const std::string& owner, CuInsert i, CuCanvas canvas, const CuPoint* anchor);
int      insertModDrawerSet(const std::string& owner, CuInsert i, CuCanvas canvas, const CuRect* rect, const CuRect* clip);
void     insertModDrawerClose(const std::string& owner, CuInsert i);
int      insertModDrawerOpen(const std::string& owner, CuInsert i);
int      insertToggleQuickControls(const std::string& owner, CuInsert i, CuCanvas canvas, const CuPoint* anchor);
int      setInsertQcFocusLock(CuInsert i, int locked);
int      insertOpenQcFocusLockMenu(CuInsert i, CuCanvas canvas, const CuPoint* anchor);
int      insertQcFocusLockedName(CuInsert i, char* buf, int cap);

// Quick Controls of an insert (the plug-in's own 8 slots, shared with Cubase) and Cubays-side learn
int      insertQcRead(CuInsert i, CuQcSlot* out, int cap, int* flags);
int      insertQcAssign(CuInsert i, int slot, uint32_t paramId);
int      insertQcClear(CuInsert i, int slot);
int      insertQcGetDefaults(CuInsert i);
int      insertQcRemoveAll(CuInsert i);
int      insertQcLearn(const std::string& owner, CuInsert i, int on);
int      insertQcLearnPoll(const std::string& owner, CuInsert i, uint32_t* paramId);

// Quick Controls of a track (its own 8, the Inspector's), for the active track or a watched one (UI thread; CuHost.trackQc*).
// `owner`: the calling mod; CU_EVENT_TRACK_QC_CHANGED goes to mods that called one of these. Gestures and learn a mod
// started end when it unloads; learn also when the track is no longer the active or a watched one, or the project changes.
int      trackQcRead(const std::string& owner, CuTrack t, CuTrackQcSlot* out, int cap, int* flags);
int      trackQcAssign(const std::string& owner, CuTrack t, int slot, CuInsert i, uint32_t paramId);
int      trackQcClear(const std::string& owner, CuTrack t, int slot);
int      trackQcEdit(const std::string& owner, CuTrack t, int slot, int phase, double normalized);
int      trackQcLearn(const std::string& owner, CuTrack t, int slot, int on);
// One of the Inspector's QC header values (QCActive, QCReadAll, QCWriteAll, resetToDefault, active, supportSetDefaultFactoryQC):
// anything else, a write to a read-only name, a read of resetToDefault and a value it may not take are refused (-1).
int      trackQcHeader(const std::string& owner, CuTrack t, const char* name, int32_t set, int32_t* value);

int      paramCount(CuInsert i);
int      paramInfo(CuInsert i, int index, CuParamInfo* out);
double   paramGet(CuInsert i, uint32_t id);
int      paramToString(CuInsert i, uint32_t id, double v, char* buf, int cap);
void     paramBeginEdit(CuInsert i, uint32_t id);
void     paramPerformEdit(CuInsert i, uint32_t id, double v);
void     paramEndEdit(CuInsert i, uint32_t id);

int  subscribe(CuEventFn fn, void* user, const std::string& owner);
void unsubscribe(int token);
void unsubscribeOwner(const std::string& owner);   // mod unload: its subscriptions, opt-ins and track watches
void endAllEdits();                          // shutdown: close every open begin/endEdit
void endEditsOf(const std::string& owner);   // mod unload: close that mod's gestures only

// Shared VstCtrlInternalEffect::restartComponent detour (for cubays.exp.plugins):
// restartHooked() is true iff model::start() installed the chained detour on this session;
// setRestartPreListener installs/clears a pre-orig UI-thread callback (gated on g_running).
bool restartHooked();
void setRestartPreListener(void (*fn)(void* effect, int32_t flags));
void announceInsertsChanged();               // the next refresh announces CU_EVENT_INSERTS_CHANGED (a view of an insert the core held is gone: mods may embed it again)
void insertEnding(CuInsert i);               // the insert is leaving its slot: live calls on it do nothing until the next snapshot
void broadcast(CuEvent ev);

// --- Step 2 colour service helper (custom-step2) ---
// Resolves a CuTrack handle to its live MTrackEvent* in the active project via a live cb::listedTracks walk
// (works for activeTrack() before trackList() is called, and returns nullptr for deleted/stale tracks). UI thread.
void* resolveTrackEvent(CuTrack t);

} // namespace cucu::model
