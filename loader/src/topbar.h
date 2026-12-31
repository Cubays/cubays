#pragma once
// Plug-in window top-bar services (Cubase 16 VSTFxHeader controls) for embedded GUIs.
// All calls: UI thread only.
#include <string>
#include <vector>
#include <cubays/cubays.h>

namespace cucu { class Canvas; }

namespace cucu::topbar {

// Shared per-tick snapshot context so global Focus QC resolution runs once per capture()
// rather than once per insert slot.
struct PollContext {
    void* follower = nullptr;
    bool  qcLocked = false;
    bool  qcFollowPlug = false;
    void* focusedDev = nullptr;
};

using LiveCheckFn = bool (*)(void* effect);

bool available();                          // true when symbols + trusted layout are ready
void shutdown();                           // close all open top-bar popups before teardown
void cleanupOwner(const std::string& id);  // mod unload: close popups opened by that mod
void onProjectChanged();
void onTrackChanged();
void pruneLiveInserts(const std::vector<void*>& liveEffects);

PollContext beginPoll();

// Snapshot & readouts (valid for any live effect pointer)
bool        readState(void* effect, CuInsertTopbarState* out, const PollContext* ctx = nullptr);
// The automation switches alone, strictly: false when the plug-in has none or any of the three cannot be read
// (readState reports those as off).
bool        readAutomation(void* effect, bool& read, bool& write, bool& writeActive);
std::string presetName(void* effect);
std::string qcFocusLockedName(void* effect, const PollContext* ctx = nullptr);

// Direct state mutations
void setReadEnabled(void* effect, bool on);
void setWriteEnabled(void* effect, bool on);
void setAB(void* effect, bool isB);
void copyAB(void* effect);
void setSidechainActive(void* effect, bool on);
int  stepPreset(void* effect, int delta);
int  setQcFocusLock(void* effect, bool locked);

// Native Cubase menus & popups anchored at (canvas, anchor) in canvas DIPs (NULL = cursor)
int openSidechainSetup(void* effect, Canvas* canvas, const CuPoint* anchor);
int openPresetBrowser(void* effect, Canvas* canvas, const CuPoint* anchor, LiveCheckFn stillLive = nullptr);
int openPresetMenu(void* effect, Canvas* canvas, const CuPoint* anchor, LiveCheckFn stillLive = nullptr);
int openFunctionsMenu(void* effect, Canvas* canvas, const CuPoint* anchor);
int toggleModulations(const std::string& owner, void* effect, Canvas* canvas, const CuPoint* anchor);
int toggleQuickControls(const std::string& owner, void* effect, Canvas* canvas, const CuPoint* anchor);
int openQcFocusLockMenu(void* effect, Canvas* canvas, const CuPoint* anchor, LiveCheckFn stillLive = nullptr);

// Cubase's Modulation Connections view hosted in a child window of `canvas` (the card's drawer; see CuHost::insertModDrawerSet).
bool drawerAvailable();
int  modDrawerSet(const std::string& owner, void* effect, Canvas* canvas, const CuRect& rect, const CuRect& clip);
void modDrawerClose(const std::string& owner, void* effect);
bool modDrawerOpen(const std::string& owner, void* effect);
// Cubase's own Modulators panel of one track (see CuHost::trackModPanel), keyed by (owner, panelId); panelTrack: the mod's
// CuTrack. 1 shown, -1 not (closed if it was open). Cubase closing one (project close, the controller moved off the track)
// tells its owner (CU_EVENT_MOD_PANEL_CLOSED); the owner's own close, a move to another track / canvas and unload do not.
bool trackModPanelAvailable();
int  trackModPanelSet(const std::string& owner, int panelId, void* panelTrack, void* root, void* trackEvent, Canvas* canvas,
                      const CuRect& rect, const CuRect& clip);
void trackModPanelClose(const std::string& owner, int panelId);
void onCanvasHidden(Canvas* c);           // closes the drawers and panels on that canvas (or one it hosts)
void onCanvasDpiChanged(Canvas* c);       // re-places them at the new scale

} // namespace cucu::topbar
