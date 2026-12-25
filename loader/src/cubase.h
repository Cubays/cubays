#pragma once
// Typed access to Cubase internals (resolved through symbols.cpp).
// All calls: UI thread only.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace cucu::cb {

bool ready();                 // all required symbols resolved
std::string missing();

// ---- generic object helpers (Steinberg FObject / FNode ABI) ----
template <class R = void*, class... A>
inline R vcall(void* obj, int slot, A... a)
{
    using Fn = R(__fastcall*)(void*, A...);
    return (*reinterpret_cast<Fn**>(obj))[slot](obj, a...);
}
template <class T = void*> inline T at(void* p, int32_t off) { return *reinterpret_cast<T*>((char*)p + off); }

bool        isTypeOf(void* fobject, const char* cls);
bool        isTypeOfCached(void* fobject, const char* cls);  // silent cached isTypeOf for polymorphic branches
bool        guard(void* fobject, const char* cls);           // layout-invariant check (logs once on unexpected type)
std::string fstringText(void* fstring);       // Steinberg::FString -> UTF-8
std::string nodeName(void* fnode);
int         nodeChildCount(void* fnode);
void*       nodeChild(void* fnode, int i);

// ---- skin ----
void* uiWizard();
bool  skinAddXml(const char* utf8);           // true when every <template> it declares is now present
std::vector<std::string> templateNames(const char* xml);
bool  skinHasTemplate(const char* name);
void  skinDefineCondition(const char* name);
void* skinCreateView(const char* templateName, void* icontroller);   // UView*
bool  registerNamedView(const char* name, void* (*factory)(void* viewNode, void* icontroller));

// ---- zone components ----
void* zoneRegistry();          // IZoneComponentsProviderRegistry*
// Marks the registry's bare path node `path` (no provider of its own, e.g. "project:leftzone:inspectoraudio" once an
// Inspector section exists) with flags 1, so tab bars skip it (0x3844B40). A live register of another entry under its
// parent syncs every child node into the parent's tab model, and a bare node shows as an "error: zone-tab..." tab.
// 1 marked, 2 the node is a registered entry (left alone), 0 no such node, -1 layout.
int   zoneNodeNoTab(const char* path);
// The PlugZoneComponentCreator Cubase made for the registered zone path `path` puts its IViewListener on every view the
// path's provider returned (the zone wrapper around an IPlugView, else the view itself) and only its viewRemoved takes it
// off, which unregisterProvider never runs: the creator is freed first, then the zone drops those views and calls the freed
// listener. zoneDetachCreator takes it off the views the creator still lists (its PlugZoneObserverInfo entries) that
// `alive(view, out)` vouches for, `out` being what the provider's createView returned for it. An entry is never touched
// unless vouched for: it can outlive its view (~UView tells the creator nothing) and holds no reference on it. Call it
// before unregisterProvider. layout false: no creator for the path, or its layout does not check out (RTTI per object;
// logged); nothing was touched. skipped: not vouched for. failed: the removal faulted or the symbol is missing (logged).
struct ZoneDetach {
    bool layout = false;
    int observed = 0, detached = 0, skipped = 0, failed = 0;
};
ZoneDetach zoneDetachCreator(const char* path, const std::function<bool(void* view, void* out)>& alive);
// Whether `view` is an ancestor (at most maxHops parents up) of the UPlugView that hosts the canvas (its IPlugView and
// frame): a view above an attached canvas is alive. False for a canvas that is not attached (no UPlugView to climb from).
bool  viewAboveCanvas(void* view, void* canvasIPlugView, void* canvasFrame, int maxHops);
// Takes the item `focusId` out of the Left Zone's tab model (project:leftzone) without telling its views: the item a
// sync made for a bare node outlives the node, and the next tab bar build would show it as "error: zone-tab...".
// Call before the registry change that rebuilds the tab bar. Items removed, -1 unavailable.
int   dropLeftZoneItem(const char* focusId);

// ---- project / tracks / inserts ----
void* activeRoot();                          // MRoot* or nullptr
bool  activeProjectDir(std::string& out);    // active project's folder (UTF-8, no trailing slash unless root)
// Per-project data (projectdata.cpp). activeProjectFile: the active project's saved file (.cpr / .npr, full path); false
// with no project, an unsaved one, or project reads off on this build. projectFile: the same for an open project (MRoot).
// activeProjectPathObject: the FNPath that names it (identity only). fnpathFile: a Cubase FNPath's full path, checked to
// be one.
bool  projectFileAvailable();                // project reads verified on this build
bool  activeProjectFile(std::wstring& path);
bool  projectFile(void* root, std::wstring& path);
// The same, saying why there is no path. None: Cubase names no project file (a new project without a folder or file name yet).
// Unknown: it cannot be told (no project, a read failed, a project opened from an auto save).
enum class ProjectPath { Unknown, None, File };
ProjectPath activeProjectPath(std::wstring& path);
void* activeProjectPathObject();
bool  fnpathFile(void* fnpath, std::wstring& path);
// The name Cubase shows for an open project (MRoot) in its window title, also for one never saved. For display: names repeat.
bool  projectName(void* root, std::wstring& name);
// Which document Cubase writes: the active project's, another open project's, or a copy that belongs to no open project.
// Unknown when the layout does not check out (log it, do nothing).
enum class DocKind { Unknown, Active, OtherProject, Copy };
DocKind documentKind(void* doc, void** rootOut = nullptr);
// The HWND a UWindow of this thread draws in (a project window's is a child of its frame); nullptr while Cubase has not made
// it yet.
void* windowHandle(void* uwindow);
// The project window (top-level HWND) of the active project, found the way Cubase finds it: by the document the window shows. False:
// it cannot be asked (no active project, not mapped). True with nullptr: that project has no window yet.
bool  activeProjectWindow(void*& hwnd);
bool  projectOpen(void* root);               // `root` is in Cubase's list of open projects; false also when it cannot be asked
// Cubase's own question box (the alert service behind Alert::ask, modal, UI thread): 1 = the first button, 2 = the
// second, 3 = the third (only when `third` is given), 0 = closed without a button (Esc, the title bar's X), -1 =
// unavailable on this build.
bool  alertAvailable();
int   alertChoose(const wchar_t* text, const wchar_t* first, const wchar_t* second, const wchar_t* third = nullptr);
void* selectedChannel(void** trackEvent = nullptr, void** trackOut = nullptr);   // trackEvent: MTrackEvent*, trackOut: MTrack*
std::string trackDisplayName(void* trackEvent, void* channel);   // the name the track list shows
// AppUI scene colours (live dark theme): out[i] = role first+i (0xAARRGGBB). false = not mapped / not ready / fault.
bool sceneColors(int first, int count, uint32_t* out, uint32_t* sceneBase);                     // first selected track's VSTChannel (PDeviceNode*)
// The inputs of every scene colour (theme-colors.md section 2): the scene colour (Settings > Appearance),
// the colours positive / negative offsets move towards (white / black in dark mode), mode and contrast.
struct SceneState { uint32_t base = 0, fg = 0, bg = 0; int mode = 0; float contrast = 0.5f; };
int  sceneState(SceneState& out);             // 1 read, 0 scene not set up yet, -1 not mapped / not trusted / fault
// Cubase's per-role offset table (signed percent, role 0..count-1), read from the exe through the code
// that indexes it; nullptr when that code does not match or the map is not trusted.
const int8_t* sceneRoleOffsets(int* count);
// Cubase's UI language index (the language set in Cubase; Windows UI language when none was set):
// 3 ja, 9 zh, 0x11 ko pick the skin's Asian fonts. -1 = not mapped / not trusted / fault.
int uiLanguage();
// ---- every track of the active project ----
// The Track List walk of Tracks::collectSelected without its isSelected filter: the tracks the project window lists,
// in project order (an expanded folder's children after it). Hidden tracks and children of a collapsed folder are
// not in it, though they live on; nor are the rows of open lanes (tracks::isLane). Runs only while collectSelected's
// code is the verified one (the slots and offsets used here are the ones it uses) and checks every object's class
// before a call on it. False = not available on this build, or a step failed or faulted (`out` then holds what was read
// before it; trust none of it).
struct ListedTrack {
    void* trackEvent = nullptr;     // MTrackEvent* (the track's identity: kept across Disable Track and undo of a delete)
    void* track = nullptr;          // its MTrack*
    uintptr_t vtable = 0;           // the event's vtable when listed
    bool laneSelected = false;      // one of its open lanes is selected; Cubase's Inspector then shows this track
    bool upper = false;             // in the upper part of a divided Track List
};
bool trackWalkAvailable();
bool listedTracks(std::vector<ListedTrack>& out);
const char* listedTracksWhy();      // the step the last listedTracks() stopped at when it returned false (static text)
bool listedTracksNotBuilt();        // ... false because the project's track list is null: it is opening or closing, not a failed walk
// Reads of a track event that the walk just listed. Never for one it no longer lists: a deleted track's event is kept
// for undo, then freed.
int  trackSelected(void* trackEvent);                  // 1 selected, 0 not, -1 unknown
bool trackColor(void* trackEvent, uint32_t* argb);     // the colour controller's "colorspec" (0xAARRGGBB); false: none
// The class of a polymorphic object from its RTTI, undecorated ("MAudioTrackEvent"); "" when unreadable. No call into
// the object; cached per vtable.
std::string className(void* object);
std::vector<void*> insertSlots(void* channel);   // APluginSlot* (all slots, empty included)
void* slotDevice(void* slot);                // effect or nullptr
int   slotIndex(void* slot);
bool  slotActive(void* slot);
void  slotSetActive(void* slot, bool on);
bool  slotBypassed(void* slot);
void  slotSetBypassed(void* slot, bool on);
void* effectEditController(void* effect);    // Vst::IEditController* (borrowed) or nullptr
bool  isVst2Controller(void* ec);            // true when ec's vtable lives inside VSTPlugManager.dll
void* effectComponentHandler(void* effect);  // Vst::IComponentHandler*
// Opens (on) or closes an edit of the plug-in's parameter as Cubase's own controls do; false: no such parameter. Between
// the two the value goes to the controller and to the handler's performEdit.
bool  effectParamEdit(void* effect, uint32_t paramId, bool on);
void  effectOpenEditor(void* effect);
bool  effectEditorShown(void* effect);          // the slot's "edit" value (Cubase's e button) is on, or window exists
bool  effectHasEditorWindow(void* effect);      // live UWindow on desktop (visible or hidden)
bool  effectCloseEditor(void* effect);          // closes Cubase's floating window (visible or hidden) without flash
void  effectShowEditor(void* effect, bool show);
std::string effectName(void* effect, void* slot = nullptr);

// The device node (the VSTChannel) an MTrack holds, nullptr for a track that is switched off (Disable Track). A plain
// read of the field Cubase's getDeviceNode returns (MTrack + 0xC8), no call: the track may already be gone (the model
// holds no dependent on it), so the result can be wrong or null but nothing of the track's is ever executed.
void* trackDeviceNode(void* track);

// For the outermost `__except` of a frame that calls mod or host code: EXCEPTION_CONTINUE_SEARCH when this thread
// holds the UpdateHandler's lock (a fault inside Cubase's handler: its tables may be half edited, so the process must
// die with a dump at the real site, not go on), EXCEPTION_EXECUTE_HANDLER otherwise. `__except (cb::faultFilterOuter())`.
long faultFilterOuter();

// ---- Cubase's unstable mode ----
// Once set (process-wide), every save of an existing project becomes save-new-version and auto save stops. Resolved
// once by unstableStart (after sym::load; logs what is missing). The rest is allocation-free, any thread, usable in an
// exception filter.
void unstableStart();
bool unstableAvailable();                    // Cubase's flag functions resolved and checked
bool cubaseUnstable();                       // Cubase is in its unstable mode (false when unavailable)
void setCubaseUnstable();                    // flag only: no dialog, no dump, no CrashNotification.txt
// Cubase's own fault path (the one its UI loop runs): dump, unstable + CrashNotification.txt, then Cubase's "A serious
// problem has occurred" MessageBox (no owner; modal, it pumps messages on the calling stack). Dump and box come once
// per process. False when it is missing. Unguarded: the caller guards it (runtime.cpp cubaseDialog).
bool crashReportAvailable();
bool crashReport(void* exceptionPointers);   // EXCEPTION_POINTERS*

// ---- FObject dependency notifications (IDependent) ----
// Cubase FObject::changed() message IDs verified in Cubase 16.0.5.174.
constexpr int32_t kMsgWillRemove = 0x3EF;   // plug-in about to leave: APluginSlot::setFx / move, effect unload (removeEffect)

bool  addDependent(void* fobject, void* idependent);
bool  removeDependent(void* fobject, void* idependent);
// Whether removeDependentSafe() works on this build: the stub bytes match and a probe on a throwaway FObject
// detached a dependent through it (UI thread; the probe runs once, a failure stays for the session, so every feature
// sees the same answer). A feature that adds dependents requires this, as it could not remove them again otherwise;
// embed::start() asks first, before any mod is loaded. The probe covers the null-object skip and the removal on one
// shard, not a dispatch already in flight. It also requires cancelDeferredUpdates() (below) to work: the update
// manager is found, its vtable names the verified function, and a deferred update queued for the probe object is
// removed again.
bool  dependentsDetachable();
// Detaches `idependent` from every object it watches without touching any of them, so it also works once they
// are gone. False when that cannot be verified (build, stub, probe, fault): the dependent may then still be called.
bool  removeDependentSafe(void* idependent);
// Drops every deferred update Cubase still has queued for `fobject` (IUpdateManager::cancelUpdates). A dependent
// makes UpdateHandler queue deferUpdate() for its object, and detaching it by removeDependentSafe() leaves that queue
// alone, so an object that dies first is later notified through a dangling pointer. Call it from update() of a
// dependent when `changed` reports kDestroyed, after detaching: the object is going for good, so everything queued
// for it is dead (never for an object that may live on: use removeDependentAlive() there). Only an object that is
// valid right now (it is queried for its FObject interface) may be passed, never a stored pointer. Any thread, with
// one known window: the deferred flush (0x3b8c240) reads the queue size outside Cubase's lock and pops without
// re-checking, so a cancel from another thread that empties the queue exactly in between breaks the flush; Cubase's
// own cross-thread removeDependent has the same window, and nothing is called when the queue is empty. Returns the
// entries removed, or -1 when nothing was done (not verified by dependentsDetachable(), or Cubase faulted); logs the
// count at debug level. Entries another thread queues or flushes meanwhile skew the count.
int   cancelDeferredUpdates(void* fobject);
// Runs the view updates Cubase has queued by deferUpdate() now (IUpdateManager::triggerDeferredUpdates(null), what its own idle
// does): a value set from here reaches the views that bind it only then, and the layout that follows from it (the rows that open,
// the range of a scroll view) is not there until then. UI thread, outside an update dispatch. False when it was not done: the
// build is not trusted, or the one-time probe on a throwaway FObject (an entry queued for it is dispatched to its dependent
// exactly once) did not pass, or Cubase faulted.
bool  flushDeferredUpdates();
// removeDependentSafe(), then drops the caller's reference; a dependent that may still be called is kept alive.
template <class D> void dropDependent(D* d) { if (removeDependentSafe(d)) d->release(); }
// Detaches `idependent` from `fobject`, an object that is alive right now (a listener that has not been told that
// the object ends means it is): Cubase's own removeDependent(obj, dep). It zeroes the dependent in a dispatch in
// flight and, when the object is left without any dependent (also when it had none), drops the deferred updates
// queued for it: nobody else's dependent loses an update. Needed whenever the object may die later with entries still
// queued. The null-object form follows, so the dependent is gone in any case. Same result as removeDependentSafe().
// `fobject` may be null (then it is removeDependentSafe()).
bool  removeDependentAlive(void* fobject, void* idependent);
template <class D> void dropDependent(D* d, void* alive) { if (removeDependentAlive(alive, d)) d->release(); }

// ---- Lower Zone height control (UI thread, logical DIPs) ----
struct SizeConstraints {
    double sizeW = 0, sizeH = 0;
    double minW = 0,  minH = 0;
    double maxW = 0,  maxH = 0;
};
struct LowerZoneLayout {
    void* uplugView = nullptr;      // UPlugView* hosting the top Canvas
    void* lowerZone = nullptr;      // TabZoneView* ("item:lowerzone")
    void* content = nullptr;        // UContainer* ("item:content")
    void* editFrame = nullptr;      // UBaseView* ("item:editframe")
};
struct LowerZoneBounds {
    double curLower = 0.0;
    double minLower = 0.0;
    double maxLower = 0.0;
    double totalH   = 0.0;
    double minEdit  = 0.0;
    SizeConstraints scL{};
    SizeConstraints scE{};
};
bool  lowerZoneVtableReady();       // true when Win32PlugView RTTI vtable resolved
void* findUPlugView(void* topCanvasIPlugView, void* topCanvasFrame);  // UPlugView* or nullptr
bool  findLowerZone(void* topCanvasIPlugView, void* topCanvasFrame, LowerZoneLayout& out);
bool  viewLocalToScreen(void* uview, int32_t pt[2]);   // view-local DIPs -> Cubase screen units
bool  mouseScreenPos(int32_t pt[2]);                   // Cubase cursor position in Cubase screen units
bool  viewSetFrame(void* uview, const int32_t rect[4], bool update = true);
// A zone tab's view (Lower / Right Zone): the canvas's UPlugView sits in a PlugZoneComponentIPlugView (the tab's
// wrapper) inside the zone's ContentContainerView. Cubase sizes the UPlugView once, in the wrapper's attached()
// (0x36FCFF0), to the wrapper's local rect, and later only passes the wrapper's size changes on. When a zone is
// reopened that happens before the zone is laid out and a change is lost: the wrapper gets the zone's size, the
// UPlugView keeps the template's (Lower 281x350 in 819x350 / 1213x350 wrappers; Right 385x-38 in 385x608, the width
// change reached it, the height change did not). fitZoneView sets the UPlugView to the wrapper's local rect, the frame
// attached() gives it, when it differs (DIPs, parent coordinates). The vtables come from the startup scan
// (verifyLayout) and the offsets are looked up once, so a call does no image scan; it still does findUPlugView's
// cached type check (a map lookup) and, when a fit is due, the UView::setFrame symbol lookup.
enum class ZoneFit {
    NotZone,    // not a zone tab's view (or the build lacks the classes / symbols): nothing to fit
    Pending,    // a zone view, but the UPlugView not attached (yet, or being removed), a frame unreadable, or the wrapper
                // of no size yet (zone not laid out)
    Settled,    // the wrapper has a size and the UPlugView is already at its local rect (the wrapper may still be at the
                // zone template's size: zonecheck.h)
    Fitted,     // the UPlugView was set
    Faulted,    // UView::setFrame faulted (caught)
};
struct ZoneViewFit {
    // Frames before the fit, filled once all three were read: Settled, Fitted, Faulted, and Pending when the wrapper
    // has no size yet; left as they were for NotZone and the other Pending cases.
    int32_t container[4]{}, wrapper[4]{}, uplug[4]{};
};
ZoneFit fitZoneView(void* topCanvasIPlugView, void* topCanvasFrame, ZoneViewFit* out = nullptr);
bool  readViewMetrics(void* uview, int32_t frame[4], SizeConstraints& sc);
bool  readLowerZoneBounds(const LowerZoneLayout& lz, LowerZoneBounds& out);
bool  applyLowerZoneHeight(const LowerZoneLayout& lz, double targetLowerH, double* appliedLowerH = nullptr);
void* lowerZoneOfPersistency(void* persistency);
void* containerOfResizeHandler(void* resizeHandler);
bool  isResizeHandlerDragging(void* resizeHandler);
// Cubase's own plug-in selector popup for this slot, at the mouse position (what clicking an insert
// cell does). Picking loads or replaces the plug-in through the slot's effectType value
// (MixConsole history, preferences, editor auto-open all as usual). false = not available / faulted.
// `kind`: what the popup lists (0 insert effects, 2 modulators: what Cubase's Modulators zone passes).
bool  slotOpenSelector(void* slot, int kind = 0);
int   slotToggleSelector(void* slot, int kind = 0);   // 0 opened, 1 was open for this slot and closed, -1 failed
bool  selectorAvailable();                   // symbols resolved and no fault so far
void* selectorOpenFor();                     // slot our open selector popup writes into, or nullptr
void  closeSelector();                       // close it (slot / track gone, shutdown)

// ---- track modulators ----
// The Modulators folder of a VSTChannel: APluginSlot* in order (a fixed count made with the channel, empty included);
// empty for a channel without one (MIDI / VCA / folder tracks have no channel; some channels have no folder).
std::vector<void*> modulatorSlots(void* channel);
// Modulators::Service's IService slots, the breakout window calls and their symbols passed the check
// (kModulatorSlotUses: judged on their own, they never fail the core).
bool  modulatorsAvailable();
// Cubase's Remove of the modulator in `slot` (IService vslot 52). checkOnly: only whether it may be removed (the
// device does not refuse it). 1 = removed / removable, 0 = refused (empty slot, the device refuses), -1 = unavailable or faulted.
int   modulatorRemove(void* slot, bool checkOnly);
// Cubase's "move to" of a modulator card (IService vslot 55, duplicate off): the device in `src` goes to `dst`
// (same folder). 1 = done / possible, 0 = refused (same slot, not movable), -1 = unavailable or faulted.
int   modulatorMove(void* src, void* dst, bool checkOnly);
// Cubase's Modulators breakout window pinned to `trackEvent` (MTrackEvent* of the active project `root`): an open
// one of the same track comes to front. The window's own handle (UWindow*) or nullptr.
void* modulatorsOpenWindow(void* root, void* trackEvent);
// Cubase's Modulators panel of one track for the core to host (topbar.cpp).
// modPanelAvailable: the controllers were checked (RTTI, slot code, signatures) on this build. modulatorsPanelCreate: a
// ModulatorsTabZoneView (UView*, one reference: the caller's) driven by a private ModulatorsBreakoutWindowController pinned
// to `trackEvent` with the Lower Zone's card list and open-in-window; *ctrlOut: that controller (the view holds it).
// modulatorsPanelRestore: gives it back the breakout's own vtable (before the core lets go of the view).
// modulatorsPanelTrack: the track it shows now and whether it is pinned. modulatorsPanelBindWindow: the controller's
// window weak ref -> Cubase closes `uwindow` when the project closes, as it does its own Modulators windows.
bool  modPanelAvailable();
void* modulatorsPanelCreate(void* root, void* trackEvent, void** ctrlOut);
void  modulatorsPanelRestore(void* ctrl);
void* modulatorsPanelTrack(void* ctrl, bool* keep = nullptr);
bool  modulatorsPanelBindWindow(void* ctrl, void* uwindow);

// Modulation learn (Modulators::Service, one learn at a time for all of Cubase).
struct ModParam { int64_t device; int32_t tag; int32_t pad; };   // Cubase's DeviceParamID: runtime device id + parameter tag
inline bool same(const ModParam& x, const ModParam& y) { return x.device == y.device && x.tag == y.tag; }
bool  modulationLearnAvailable();                     // the calls below can run (own layout rows)
bool  modulatorDeviceId(void* device, int64_t* out);   // a VstCtrlInternalEffect's runtime id (IInstance vslot 3)
bool  modulatorSources(void* device, std::vector<ModParam>& out);   // all its outputs (IService vslot 30)
bool  modulatorSource(void* device, ModParam* out);     // the modulator's first output (IService vslot 30)
int   modulationLearnState(ModParam* source);           // 1 running (source filled), 0 off, -1 unavailable
int   modulationLearnStart(const ModParam& source);     // Cubase's card "+" learn from `source`; 0 / -1
int   modulationLearnStop();                            // ends the running learn, whoever started it; 0 / -1

// Modulation connections (Modulators::Service, any track; UI thread).
struct ModConnRec { ModParam source, target; double depth; int32_t polarity; bool active; };
bool  modConnectionsAvailable();
int   vstParamTagBase();                                     // a VST3 parameter's value tag = ParamID + this
bool  modConnectionsOf(const ModParam* source, int64_t targetDevice, std::vector<ModConnRec>& out);   // source, else target device
int   modConnect(const ModParam& source, const ModParam& target, bool checkOnly);   // Cubase's result: 6 made / would be
bool  modRemoveConnection(const ModParam& source, const ModParam& target);
bool  modActivateConnection(const ModParam& source, const ModParam& target, bool on);
bool  modUpdateConnection(const ModConnRec& c);                 // depth, polarity, on (one history entry)
int   modRootValue(void* device, const ModParam& p, double* out);   // the target device, a plug-in or a channel; 1 found, 0 no modulator is on it, -1
void  modSetRootValue(void* device, const ModParam& p, double v);   // of a modulated one, else nothing; see modulated_setting.h
bool  modConnListen(void (*onChange)());                       // Cubase's change listener on; onChange: UI thread, under its lock
void  modConnUnlisten();

// ---- track Quick Controls (qc.cpp) ----
// The slots of the track's QC node, its channel's getObject and the QuickControl<n> value proxies passed the layout
// check (kTrackQcSlotUses: judged on their own, they never fail the core).
bool  trackQcLayoutOk();

// ---- track Inspector sections (inspector.cpp) ----
// The section list is a CustomSettings model (focus path project:leftzone:inspectoraudio) that the zone registry fills
// with a dynamic item per registered section. Needs the trusted map and kInspectorSlotUses verified. The calls below
// into Cubase have no fault handler of their own: call them under callCore / callMod (runtime.h).
bool  inspectorAvailable();
// The condition of the dynamic item `focusId` (the section id) in that model: 1 it is `condition` (set to it when
// `set`), 0 the model / item is not there (yet) or differs (not set), -1 unavailable. Cubase evaluates the
// condition against the Inspector's controller whenever it builds the list (track selection change).
int   inspectorItemCondition(const char* focusId, const std::string& condition, bool set);
// The Inspector's IController from a section's createView context (add-ref'd; releaseUnknown), nullptr when the
// context is not the TrackInspectorController.
void* contextController(void* context);
uint32_t releaseUnknown(void* funknown);   // the count release returned (0: that was the last reference), 0 for null
void  addRefUnknown(void* funknown);
// Builds that Inspector again from its template, as a track switch does (every section body is made anew, item
// conditions are read again). false: unavailable.
bool  rebuildInspector(void* inspectorController);
// The track the Inspector shows, read from its controller: the index into `typeNames` whose trackType:<name>
// condition holds (-1 none) and the track's "name" value. False when unavailable.
bool  inspectorTrack(void* inspectorController, const char* const* typeNames, size_t typeCount, int* typeIndex,
                     std::string* name);
// A section canvas's UPlugView sits in its body view (inspector.cpp). fitSectionView sets it to the body's local
// rect and makes it follow the body from then on (ZoneViewFit.wrapper / container = the body's frame); never
// Faulted (no inner handler: a fault in UView::setFrame goes to the caller's guard). sectionBody returns the body view.
ZoneFit fitSectionView(void* canvasIPlugView, void* canvasFrame, ZoneViewFit* out = nullptr);
void* sectionBody(void* canvasIPlugView, void* canvasFrame);
// The single child view of `uview`, nullptr when it has none or several. A template's view is its root's only child:
// Cubase's item views strip such a root (0x358CA00) and show the child.
void* onlyChildView(void* uview);
// A view's FObject reference count (-1 unreadable) and whether it is attached to a window now.
int   viewState(void* uview, bool* attached);
bool  viewRef(void* uview, bool add);                 // FObject addRef / release
// Hosts a canvas in `hostView` (attached by now): Cubase's IPlugView host view (UPlugView::create, the canvas's own
// size from getSize, so the attach-time size request matches) appended as its child, then set to the host's whole
// area and made to follow it. Returns the UPlugView or nullptr; *canvasAdopted: the UPlugView took the caller's
// canvas reference (also when inserting failed afterwards and it was released with it).
void* hostCanvas(void* hostView, void* canvasIPlugView, bool* canvasAdopted);
std::string viewChain(void* uview, int maxHops);   // diagnostics: class [x,y wxh flags hSize/min/max] up the parents

// ---- selection notifications ----
bool addSelectionListener(void* listener);   // object whose vptr[0] = void onChange(this, const void* ev)
bool removeSelectionListener(void* listener);

// ---- controllers (UValueContainer clone) ----
struct ControllerHooks {
    void (*onValue)(void* self, int tag);
    int  (*checkCondition)(void* self, const char* name);   // -1 = defer to base
    void (*destroyed)(void* self);
    void* user;
};
void* controllerCreate(const ControllerHooks& h);   // returns UValueContainer* (FObject*)
void* controllerIController(void* ctrl);            // ctrl + 0x10
ControllerHooks* controllerHooks(void* ctrl);
void  controllerRelease(void* ctrl);
void* controllerAddValue(void* ctrl, int tag, const char* name);   // Binding::Value* (on/off)
void* controllerAddString(void* ctrl, int tag, const char* name);  // Binding::StringValue* (text-search, text-entry)
void* controllerAddInt(void* ctrl, int tag, const char* name, int min, int max);   // Binding::IntValue* (value-box, radio-group)
void* controllerAddInt(void* ctrl, int tag, const char* name,
                       int32_t minVal, int32_t maxVal, int32_t defVal);  // Binding::IntDefValue* (value-box, wheel-box)
void* controllerAddScroll(void* ctrl, int tag, const char* name);  // UScrollValue* (a scroll view's vertical-value: pixels from the top)
std::string valueGetString(void* stringValue);                     // UTF-8
bool  valueSetString(void* stringValue, const std::string& utf8);  // Binding::StringValue::setString (views + onValue follow)
std::string valueToString(void* value);                            // via IValue::toString (UTF-8)
int   valueGetInt(void* value);
bool  valueSetInt(void* value, int v);

// ---- guarded helpers shared with cubays.exp.plugins / cubays.exp.mixer_history ----
// Ungated runtime device id (IInstance at +Effect.instance, vslot Instance.vslot.id) for any PDeviceNode / VSTSynthChannel.
bool  deviceInstanceId(void* device, uint64_t* out);
// Vst::IComponent* of a VstCtrlInternalEffect (guarded with safeCopy on compHost and interface vtable).
void* effectComponent(void* effect);
// Guarded read of both Vst::IComponent* and Vst::IEditController* (checking host + interface vtable pointers via safeCopy).
bool  safeEffectInterfaces(void* effect, void** compOut, void** ctrlOut);
// SEH-guarded Steinberg::FString read with length cap; an empty readable FString returns true with out == L"".
bool  safeReadFString(const void* fstr, std::wstring& out, uint32_t maxChars = 4096);

} // namespace cucu::cb
