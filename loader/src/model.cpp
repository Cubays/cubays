#include <windows.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <climits>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <vector>
#include "pluginterfaces/base/iupdatehandler.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "canvas.h"
#include "childview.h"
#include "com.h"
#include "cubase.h"
#include "embed.h"
#include "hooks.h"
#include "log.h"
#include "modulated_setting.h"
#include "model.h"
#include "mods.h"
#include "product.h"
#include "qc.h"
#include "runtime.h"
#include "service_marks_host.h"
#include "service_meters_host.h"
#include "symbols.h"
#include "topbar.h"
#include "tracks_logic.h"
#include "undo.h"

using namespace Steinberg;
using namespace Steinberg::Vst;

// Handles: CuTrack / CuInsert are opaque and monotonic. A CuInsert is issued once per live VstCtrlEffect instance; a
// CuTrack once per track (its MTrackEvent, which Cubase keeps across Disable / Enable Track and the undo of a delete).
// Both stay valid across track switches while the Cubase object lives. Channels get an internal id of the same kind
// (Snapshot::channelId), so a channel Cubase re-creates (Disable / Enable Track) or a plug-in it swaps is a new object
// to the model, also at a reused heap address.
// Every model function belongs to one of two classes (docs/MODS.md, "Model"):
//   1. Committed-snapshot reads (activeTrack, trackList, trackInfo, trackName, insertCount, insertAt,
//      insertSlotIndex, insertName, insertActive, insertBypassed): read only the committed state (g_snap, the
//      watched tracks' snapshots, the track list), which advances inside refresh() right before broadcasting CU_EVENT_*.
//   2. Live-validated operations (everything else): check Cubase through find() / channelStillLive() /
//      watchedStillLive() and no-op (0, empty, -1, NULL) once the target is gone or is leaving its slot
//      (insertEnding()); paramEndEdit of an open gesture always goes through.
// The active track is the first selected track with a mixer channel; any other track works through trackWatch(),
// which keeps a snapshot of it (with the same listeners as the active track's) for as long as a mod watches it.

namespace cucu::model {

namespace {

struct TopbarSnap {
    CuInsertTopbarState st{};
    std::string preset;
    std::string qcLockedName;
    bool valid = false;
    bool operator==(const TopbarSnap& o) const
    {
        return valid == o.valid && memcmp(&st, &o.st, sizeof st) == 0 &&
               preset == o.preset && qcLockedName == o.qcLockedName;
    }
};

struct SlotState {
    void* slot = nullptr;
    void* device = nullptr;
    void* editCtrl = nullptr;      // IEditController*: null while the plug-in is unloaded; also the fingerprint for unwatched handles
    CuInsert handle = nullptr;
    bool  watched = false;         // true when a LifeDep is attached in g_liveEffects
    bool  dead = false;
    bool  modulator = false;       // a slot of the channel's Modulators folder (after the inserts in Snapshot::slots)
    int   index = -1;
    std::string name;
    bool  active = false, bypassed = false;
    TopbarSnap topbar;
    bool sameInsert(const SlotState& o) const
    {
        return slot == o.slot && device == o.device && handle == o.handle && editCtrl == o.editCtrl &&
               !dead && !o.dead && modulator == o.modulator && index == o.index && name == o.name &&
               active == o.active && bypassed == o.bypassed;
    }
};

struct Snapshot {
    void* root = nullptr;
    void* channel = nullptr;
    void* trackEvent = nullptr;   // MTrackEvent of the channel (track name)
    void* track = nullptr;        // MTrack* of the channel (trackDeviceNode: Disable Track)
    CuTrack trackHandle = nullptr;   // the track (its MTrackEvent)
    void* channelId = nullptr;    // the channel's internal id (g_liveChannels): a re-created channel gets a new one
    bool  channelWatched = false; // true when a LifeDep is attached in g_liveChannels
    std::string trackName;
    std::vector<SlotState> slots;   // the inserts, then the modulators (SlotState::modulator)
    size_t inserts = 0;             // how many of `slots` are inserts
};

// Committed, announced snapshot: ONLY advances inside refresh() right before broadcasting
// CU_EVENT_*. Every mod therefore reads project/track/insert state that agrees with the
// events it has already received, and never observes a change ahead of its event.
Snapshot g_snap;
uint64_t g_projectActivation = 0;   // counts the projects that became active (the same one again counts again)

// Every track the model has named (the active one, the listed ones, the watched ones) by its CuTrack. A record lives
// until the project changes: a track that leaves the list (hidden, folder collapsed, deleted) and comes back (shown,
// expanded, undo) keeps its handle. Its event is only read while the last walk lists it (a deleted track's event is
// kept for undo, then freed). Committed like g_snap.
struct TrackRec {
    CuTrack handle = nullptr;
    void* trackEvent = nullptr;
    uintptr_t vtable = 0;          // the event's vtable when it was named: another class at a freed event's address is a new track
    void* track = nullptr;         // its MTrack* when last listed
    void* device = nullptr;        // its device node when last listed (hasInserts is read again only when it changes)
    bool listed = false;           // in g_list
    tracks::Info info;             // as last listed (a track off the list keeps its last name, colour and kind)
};
std::map<CuTrack, TrackRec> g_tracks;
std::map<void*, CuTrack> g_trackOfEvent;   // MTrackEvent* -> handle
std::vector<CuTrack> g_list;               // committed trackList(), project order
bool g_listPrimed = false;                 // g_list was read once in this project
bool g_listFailed = false;                 // the last walk failed: trackList() keeps the last good list
ULONGLONG g_listFailedSince = 0;           // tick of the first failure in a row, for a project that has no track list
bool g_listFailLogged = false;             // this run of failures has had its Warning
constexpr ULONGLONG kNotBuiltWarnMs = 30000;

// Tracks mods watch (trackWatch): a committed snapshot each, refreshed with g_snap and validated like it.
struct Watched {
    Snapshot snap;
    tracks::Life life = tracks::Life::Listed;
};
std::map<CuTrack, Watched> g_watched;
tracks::WatchCounts g_watchCounts;
std::set<std::string> g_trackOwners;       // owners that called trackList / trackInfo / trackWatch (opt-in polling + CU_EVENT_TRACKS_CHANGED)
std::atomic<bool> g_dirty{ true };
// Something may have changed a track (name, colour, list, selection, a channel or effect ended): the next refresh walks
// the Track List again. Set from Cubase's notifications on whichever thread they come.
std::atomic<bool> g_tracksDirty{ true };
std::atomic<bool> g_channelDead{ false };
std::atomic<void*> g_activeChannel{ nullptr };
std::atomic<bool> g_running{ false };
std::atomic<bool> g_refreshQueued{ false };
std::atomic<bool> g_paramsChanged{ false };
std::atomic<ULONGLONG> g_lastParamsEventMs{ 0 };
constexpr ULONGLONG kParamsCoalesceMs = 100;
int g_compHandlerOff = 0;   // cached from sym::offset("Effect.componentHandler") in start()
constexpr size_t kParamSlotCount = 256;
std::atomic<void*> g_pendingParamSlots[kParamSlotCount]{};
std::atomic<bool> g_pendingParamOverflow{ false };
std::set<CuInsert> g_coalescedParamInserts;
std::map<CuInsert, int> g_paramGen;
std::set<std::string> g_paramOwners;
using RestartComponentFn = int32_t(__fastcall*)(void* handler, int32_t flags);
RestartComponentFn g_origRestart = nullptr;
bool g_restartHooked = false;
constexpr int32_t kRestartParamMetaMask = (1 << 0) | (1 << 4) | (1 << 11);   // kReloadComponent | kParamTitlesChanged | kParamIDMappingChanged

void scheduleRefresh();

bool recordParamEffect(void* eff)
{
    // Wait-/lock-free and allocation-free so hkRestartComponent stays safe if a plug-in calls it off the UI thread.
    size_t emptyIdx = kParamSlotCount;
    for (size_t i = 0; i < kParamSlotCount; ++i) {
        void* cur = g_pendingParamSlots[i].load(std::memory_order_acquire);
        if (cur == eff) return false;
        if (!cur && emptyIdx == kParamSlotCount) emptyIdx = i;
    }
    for (size_t i = emptyIdx; i < kParamSlotCount; ++i) {
        void* expected = nullptr;
        if (g_pendingParamSlots[i].compare_exchange_strong(expected, eff, std::memory_order_acq_rel, std::memory_order_acquire))
            return true;
        if (expected == eff) return false;
    }
    g_pendingParamOverflow.store(true, std::memory_order_release);
    return true;
}

void clearPendingParamEffects()
{
    g_pendingParamOverflow.store(false, std::memory_order_release);
    for (auto& slot : g_pendingParamSlots) slot.store(nullptr, std::memory_order_release);
}

std::atomic<void (*)(void*, int32_t)> g_restartPreListener{ nullptr };

__declspec(noinline) int32_t __fastcall hkRestartComponent(void* handler, int32_t flags)
{
    if (g_running.load(std::memory_order_acquire) && handler && g_compHandlerOff > 0) {
        if (auto fn = g_restartPreListener.load(std::memory_order_acquire))
            fn(static_cast<char*>(handler) - g_compHandlerOff, flags);
    }
    int32_t r = g_origRestart(handler, flags);
    if (g_running.load(std::memory_order_acquire) && (flags & kRestartParamMetaMask) && handler && g_compHandlerOff > 0) {
        void* eff = static_cast<char*>(handler) - g_compHandlerOff;
        if (recordParamEffect(eff)) {
            g_paramsChanged.store(true, std::memory_order_release);
            // Only post to the UI thread when already on it (avoids mutex/allocation in postToUi off the UI thread;
            // the 30 Hz UI ticker drains g_pendingParamSlots within <= 33 ms).
            if (onUiThread()) {
                ULONGLONG now = GetTickCount64();
                ULONGLONG last = g_lastParamsEventMs.load(std::memory_order_acquire);
                if (last == 0 || now - last >= kParamsCoalesceMs) scheduleRefresh();
            }
        }
    }
    return r;
}
bool g_inRefresh = false;
bool g_topbarPrimed = false;
bool g_topbarMutationPending = false;
bool g_announceInserts = false;       // announceInsertsChanged(): the next refresh announces CU_EVENT_INSERTS_CHANGED
bool g_modulators = false;            // cb::modulatorsAvailable() at start(): snapshots also take the Modulators folder
int  g_ticker = 0;

struct Sub { int token; CuEventFn fn; void* user; std::string owner; };
std::vector<Sub> g_subs;
std::set<std::string> g_topbarOwners;   // owners that have called a top-bar API (opt-in polling)
int g_nextToken = 1;

// Open begin/endEdit gestures per mod (currentOwner()): deduplicates beginEdit, ignores
// unmatched endEdit, and lets mod unload / shutdown / a project switch close gestures still open.
// An effect stays tracked once the model has issued a handle for it (only the selected track's
// inserts get one), so a gesture ends properly after a track switch too.
using EditKey = std::tuple<CuInsert, uint32_t, std::string>;   // handle, param id, owner
struct OpenEdit { void* effect; void* controller; };           // the effect and the controller beginEdit went to
std::map<EditKey, OpenEdit> g_edits;

// Track Quick Controls (trackQc*, qc.cpp): the mods that use them (polling and CU_EVENT_TRACK_QC_CHANGED), what the last
// refresh read per track, Cubase's learn as mods switched it on (per channel id), and the mods' open gestures. Nothing
// of Cubase's is kept but the channel a gesture or learn began on, which is only used while the model knows it lives.
std::set<std::string> g_qcOwners;
std::map<CuTrack, tracks::QcState> g_qcStates;
tracks::QcLearns g_qcLearns;
using QcEditKey = std::tuple<CuTrack, int, std::string>;      // track, slot, owner
struct QcEdit { void* channel; void* channelId; void* dest; };  // the channel and the parameter the gesture began on
std::map<QcEditKey, QcEdit> g_qcEdits;

// The modulation learn a mod switched on (modulatorLearn): one at a time, as Cubase's. Only bookkeeping: whether Cubase's
// learn runs, and from which output, is always read from Cubase.
struct ModLearn { bool on = false; CuInsert m = nullptr; void* device = nullptr; cb::ModParam src{}; std::string owner; };
ModLearn g_modLearn;

// Modulation connections: the mods that use them (CU_EVENT_MODULATIONS_CHANGED), and Cubase's change note waiting for the
// UI thread. Cubase's listener runs under its service lock: it only sets these and posts.
std::set<std::string> g_modConnOwners;
std::atomic<bool> g_modConnDirty{ false };
std::atomic<bool> g_modConnQueued{ false };

void refresh();
void scheduleRefresh();
void pruneQcLearns(const char* why);
void endAllQcLearns(const char* why);
void pruneModLearn();
void endModLearn(const char* why);
bool pollTrackQc();
const Snapshot* snapHolding(const SlotState* s);   // track modulators

void markDirty()
{
    g_dirty.store(true, std::memory_order_release);
    scheduleRefresh();
}

// Lifetime listener on one Cubase object: an effect (VstCtrlEffect) or a channel (VSTChannel). There is none on
// the MTrack: it never sends kWillDestroy / kDestroyed (~MTrack, 0x2773420, releases some members but sends no
// changed(); its turnOff sends 0x3EF / 0x3EA and turnOn defers 0x3EA), so nothing would tell us when it is freed, and
// a dependent that is detached from a freed object, or left on one, is exactly what leaves stale entries in Cubase's
// deferred queue. Disable Track is found by reading the track's device-node field instead (channelStillLive()).
// Cubase's UpdateHandler keeps the raw pointer without a reference and calls update() synchronously on whichever
// thread fires changed(), so update() only sets atomics and leaves the bookkeeping to the UI thread. A LifeDep may be called until
// Cubase has verifiably dropped it, so detach() parks it, attach() reuses it for a later object
// and stop() frees it; one that cannot be detached would stay allocated, so none is attached then.
// An effect ends at kWillDestroy / kDestroyed only: 0x3EF is also sent when a plug-in is unloaded
// (APluginSlot::setDeactivated(.., true); no UI action for it found, Deactivate Plug-in does not unload)
// while the effect stays in its slot.
class LifeDep final : public IDependent {
public:
    enum Kind { Effect, Channel, Root };   // Root: the project (MRoot), heard for every message (track list changes)
    LifeDep(Kind kind, void* object, void* handle) { rearm(kind, object, handle); }
    void rearm(Kind kind, void* object, void* handle)
    {
        kind_ = kind;
        object_ = object;
        handle_ = handle;
        dying_.store(false, std::memory_order_release);
        dyingSince_.store(0, std::memory_order_release);
        detached_.store(false, std::memory_order_release);
    }
    void* object() const { return object_; }
    bool detached() const { return detached_.load(std::memory_order_acquire); }   // already removed from Cubase by update()
    void markDetached() { detached_.store(true, std::memory_order_release); }
    bool isDying() const { return dying_.load(std::memory_order_acquire); }
    ULONGLONG dyingSince() const { return dyingSince_.load(std::memory_order_acquire); }
    void markDying()
    {
        if (!dying_.exchange(true, std::memory_order_acq_rel)) dyingSince_.store(GetTickCount64(), std::memory_order_release);
    }

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (iidEq(iid, FUnknown_iid) || iidEq(iid, IDependent_iid)) {
            *obj = static_cast<IDependent*>(this); return kResultOk;
        }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }      // the model owns it, not Cubase
    uint32 PLUGIN_API release() override { return 1; }

    void PLUGIN_API update(FUnknown* changed, int32 message) override;

private:
    Kind kind_;
    void* object_;
    void* handle_;
    std::atomic<bool> dying_{ false };
    std::atomic<ULONGLONG> dyingSince_{ 0 };
    std::atomic<bool> detached_{ false };
};

struct Live { void* handle = nullptr; LifeDep* dep = nullptr; };
using LiveMap = std::map<void*, Live>;      // watched Cubase object -> its handle and listener
LiveMap g_liveEffects, g_liveChannels;
uintptr_t g_nextHandle = 1;
struct Parked { LifeDep* dep; ULONGLONG since; };
std::vector<Parked> g_parked;               // detached, reused by attach(), freed in stop()
constexpr ULONGLONG kParkedGraceMs = 10000;
constexpr ULONGLONG kDyingGraceMs = 2000;   // kWillDestroy without kDestroyed for this long: the object survived

// Handles of inserts that are leaving their slot (CU_EMBED_CLOSED_INSERT_GONE): live calls on them do nothing until
// the first refresh after the mark (settleEnding()); no timeout. Value: the refresh sequence number at the mark.
// Marked from whichever thread Cubase notifies on, hence the mutex.
std::map<CuInsert, uint64_t> g_ending;
LoaderMutex g_endingMx;
std::atomic<uint64_t> g_refreshSeq{ 0 };

LifeDep* attach(LifeDep::Kind kind, void* object, void* handle);
void detach(LifeDep* d);

// UI thread: the object behind `handle` is going away (kWillDestroy) or gone (kDestroyed). Between kWillDestroy and kDestroyed the record stays and is dying, so
// no refresh (nested pumps included) hands out a handle for the object or listens to it; a record
// still dying after kDyingGraceMs means the object survived and is retired (retireDying()): it is
// a new object to the model then and gets a new handle.
void rootEnded(void* root, bool destroyed);

void lifeEnded(LifeDep::Kind kind, void* object, void* handle, bool destroyed)
{
    g_tracksDirty.store(true, std::memory_order_release);
    if (kind == LifeDep::Root) { rootEnded(object, destroyed); return; }
    CU_LOGD("model: %s %p (handle %llu) %s", kind == LifeDep::Effect ? "effect" : "channel",
            object, (unsigned long long)(uintptr_t)handle, destroyed ? "kDestroyed / ended" : "kWillDestroy / ending");
    if (kind == LifeDep::Channel) qc::invalidateTrackCache(object);
    if (kind == LifeDep::Effect) {
        for (auto& s : g_snap.slots)
            if (s.handle == handle) s.dead = true;
        for (auto& [t, w] : g_watched)
            for (auto& s : w.snap.slots)
                if (s.handle == handle) s.dead = true;
    }
    if (destroyed) {
        if (kind == LifeDep::Effect) {
            CuInsert ins = static_cast<CuInsert>(handle);
            g_paramGen.erase(ins);
            g_coalescedParamInserts.erase(ins);
        }
        LiveMap& live = kind == LifeDep::Effect ? g_liveEffects : g_liveChannels;
        if (auto it = live.find(object); it != live.end() && it->second.handle == handle) {
            detach(it->second.dep);
            live.erase(it);
        }
    }
    markDirty();
}

void LifeDep::update(FUnknown* changed, int32 message)
{
    if (static_cast<void*>(changed) != object_) return;   // a dependent reused for another object may still be called for its old one
    bool ends = message == IDependent::kDestroyed || message == IDependent::kWillDestroy;
    if (kind_ == Root) g_tracksDirty.store(true, std::memory_order_release);   // rename, colour, add / remove / hide / fold
    if (!ends) return;

    bool destroyed = message == IDependent::kDestroyed;
    // Detach here, on whichever thread this arrives and not posted: Cubase defers updates for an object that has
    // dependents (e.g. 0x3F8 on a channel while it is torn down), and a detached dependent leaves them queued, to be
    // flushed against the freed object later.
    if (destroyed) {
        // The object is gone for good: drop everything queued for it.
        if (!onUiThread()) CU_LOGD("model: kDestroyed for %p arrived off the UI thread, detached in the callback", changed);
        if (cb::removeDependentSafe(this)) markDetached();
        cb::cancelDeferredUpdates(changed);
    }

    markDying();
    if (kind_ == Channel && object_ == g_activeChannel.load(std::memory_order_acquire))
        g_channelDead.store(true, std::memory_order_release);
    g_dirty.store(true, std::memory_order_release);
    if (onUiThread()) lifeEnded(kind_, object_, handle_, destroyed);
    else postToUi([k = kind_, o = object_, h = handle_, destroyed] { lifeEnded(k, o, h, destroyed); });
}

// A parked LifeDep that has been detached for kParkedGraceMs, or nullptr. It is reused rather than freed: nothing
// proves Cubase has dropped every pointer to it, and update() ignores events about another object. That keeps the
// parked state bounded by the peak number of watched objects.
LifeDep* takeParked()
{
    ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < g_parked.size(); ++i) {
        if (now - g_parked[i].since < kParkedGraceMs) continue;
        LifeDep* d = g_parked[i].dep;
        g_parked.erase(g_parked.begin() + i);
        return d;
    }
    return nullptr;
}

// Starts watching `object`; nullptr when Cubase refuses the listener or it could not be dropped again.
LifeDep* attach(LifeDep::Kind kind, void* object, void* handle)
{
    if (!cb::dependentsDetachable()) return nullptr;
    LifeDep* d = takeParked();
    if (d) d->rearm(kind, object, handle);
    else d = new LifeDep(kind, object, handle);
    if (cb::addDependent(object, d)) return d;
    // Not registered: only make sure of it (null form; the with-object form would cancel queued updates of an object
    // we never listened to) and park it.
    if (cb::removeDependentSafe(d)) g_parked.push_back({ d, GetTickCount64() });
    return nullptr;
}

// Detaches `d` and parks it. A record still in the live maps is an object that has not reported its end, so it is
// alive: Cubase's own removeDependent(obj, dep) then also drops what was deferred for it once it has no dependent left.
// One that update() already detached (kDestroyed) is only parked.
void detach(LifeDep* d)
{
    if (d->detached() || cb::removeDependentAlive(d->object(), d)) g_parked.push_back({ d, GetTickCount64() });
}

// A retired effect is alive: close the gestures mods still have open on it, they would never be ended otherwise.
void endEditsOfSurvivor(void* effect)
{
    for (auto it = g_edits.begin(); it != g_edits.end();) {
        if (it->second.effect != effect) { ++it; continue; }
        if (cb::effectEditController(effect) == it->second.controller) {
            cb::effectParamEdit(effect, std::get<1>(it->first), false);
            modulated_setting::ended(effect, std::get<1>(it->first));
        }
        it = g_edits.erase(it);
    }
}

// Drops the records of objects that broadcast kWillDestroy and are still there after kDyingGraceMs.
void retireDying()
{
    ULONGLONG now = GetTickCount64();
    for (LiveMap* live : { &g_liveEffects, &g_liveChannels }) {
        for (auto it = live->begin(); it != live->end();) {
            LifeDep* d = it->second.dep;
            if (d->isDying() && now - d->dyingSince() >= kDyingGraceMs) {
                CU_LOGW("model: %p (handle %llu) still there %llu ms after kWillDestroy: it survived, retired",
                        it->first, (unsigned long long)(uintptr_t)it->second.handle, (unsigned long long)(now - d->dyingSince()));
                if (live == &g_liveEffects) {
                    endEditsOfSurvivor(it->first);
                    CuInsert ins = static_cast<CuInsert>(it->second.handle);
                    g_paramGen.erase(ins);
                    g_coalescedParamInserts.erase(ins);
                }
                detach(d);
                it = live->erase(it);
                markDirty();
            } else {
                ++it;
            }
        }
    }
}

void warnUnwatched(const char* what, void* object)
{
    static bool warned = false;
    if (warned) return;
    warned = true;
    CU_LOGW("model: no listener on %s %p (addDependent failed, or listeners cannot be detached); its end is found by polling",
            what, object);
}

// The handle of `object`: the watched one, else (only without a listener) one that
// `unwatched` recognises, else, if allowed, a new one. 0 for an object already dying.
template <class Unwatched>
void* handleFor(LiveMap& live, LifeDep::Kind kind, void* object, bool assignNew, bool& watched,
                const char* what, Unwatched unwatched)
{
    watched = false;
    if (!object) return nullptr;
    if (auto it = live.find(object); it != live.end()) {
        if (it->second.dep->isDying()) return nullptr;
        watched = true;
        return it->second.handle;
    }
    if (void* h = unwatched()) return h;
    if (!assignNew) return nullptr;
    void* h = reinterpret_cast<void*>(g_nextHandle++);
    CU_LOGD("model: new handle %llu for %s %p", (unsigned long long)(uintptr_t)h, kind == LifeDep::Effect ? "effect" : "channel", object);
    if (LifeDep* d = attach(kind, object, h)) {
        live[object] = { h, d };
        watched = true;
    } else {
        warnUnwatched(what, object);
    }
    return h;
}

// `prev`: the committed snapshot of the same track, where an unwatched handle is recognised.
CuInsert handleForDevice(void* dev, void* editCtrl, const std::string& name, bool assignNew, bool& watched,
                         const Snapshot& prev)
{
    // An unwatched effect reused at the same address must not inherit a stale handle:
    // require the same controller and name.
    auto unwatched = [&]() -> void* {
        for (const auto& s : prev.slots)
            if (!s.dead && !s.watched && s.device == dev && s.editCtrl == editCtrl && s.name == name && s.handle)
                return s.handle;
        return nullptr;
    };
    return static_cast<CuInsert>(handleFor(g_liveEffects, LifeDep::Effect, dev, assignNew, watched, "effect", unwatched));
}

// The channel's internal id (not a CuTrack: a track keeps its handle when Cubase re-creates its channel).
void* channelIdFor(void* ch, const std::vector<void*>& slots, bool assignNew, bool& watched, const Snapshot& prev,
                   bool prevDead)
{
    // A re-created channel at the same address gets new slot objects: require the same ones.
    auto unwatched = [&]() -> void* {
        bool same = !prevDead && !prev.channelWatched &&
                    prev.channel == ch && prev.slots.size() == slots.size() &&
                    std::equal(slots.begin(), slots.end(), prev.slots.begin(),
                               [](void* s, const SlotState& o) { return s == o.slot; });
        return same ? prev.channelId : nullptr;
    };
    return handleFor(g_liveChannels, LifeDep::Channel, ch, assignNew, watched, "VSTChannel", unwatched);
}

// The CuTrack of a track event the walk (or collectSelected) lists right now; nullptr when it has none and
// `assignNew` is false. A track is its event object plus that event's MTrack: Disable / Enable Track and undo of a
// delete give back the same event with the same MTrack (seen live: no MTrack change in either), so an event at a
// known address with another class, or with another MTrack, is a freed event's successor: a new track, and the old
// handle stays with the old record (not listed any more: gone, or watched until its channel says otherwise).
CuTrack trackHandleFor(void* trackEvent, void* track, bool assignNew)
{
    if (!trackEvent) return nullptr;
    uintptr_t vt = 0;
    if (!hooks::safeCopy(trackEvent, &vt, sizeof vt) || !vt) return nullptr;
    if (auto it = g_trackOfEvent.find(trackEvent); it != g_trackOfEvent.end()) {
        auto rit = g_tracks.find(it->second);
        bool sameClass = rit != g_tracks.end() && rit->second.vtable == vt;
        bool sameTrack = sameClass && (!track || !rit->second.track || rit->second.track == track);
        if (sameTrack) {
            if (track && !rit->second.track) rit->second.track = track;
            return it->second;
        }
        if (!assignNew) return nullptr;
        CU_LOGI("model: track event %p is another track now (%s): track %llu ends there, a new handle follows", trackEvent,
                !sameClass ? "another class" : "another MTrack", (unsigned long long)(uintptr_t)it->second);
        g_trackOfEvent.erase(it);
    }
    if (!assignNew) return nullptr;
    CuTrack h = reinterpret_cast<CuTrack>(g_nextHandle++);
    TrackRec r;
    r.handle = h;
    r.trackEvent = trackEvent;
    r.vtable = vt;
    r.track = track;
    g_tracks[h] = r;
    g_trackOfEvent[trackEvent] = h;
    CU_LOGD("model: new track handle %llu for event %p (%s)", (unsigned long long)(uintptr_t)h, trackEvent,
            cb::className(trackEvent).c_str());
    return h;
}

void clearLive(LiveMap& live)
{
    for (auto& [object, l] : live) detach(l.dep);
    live.clear();
}

// --- MSelection change listener: raw object, vptr[0] = onChange(this, const ChangeEvent&)
struct SelectionListener { void** vt; };
void __fastcall selOnChange(SelectionListener*, const void*)
{
    g_dirty.store(true, std::memory_order_release);
    g_tracksDirty.store(true, std::memory_order_release);   // CU_TRACK_SELECTED
    scheduleRefresh();
}
void __fastcall selNoop(SelectionListener*) {}
void* g_selVt[8] = { (void*)&selOnChange, (void*)&selNoop, (void*)&selNoop, (void*)&selNoop,
                     (void*)&selNoop, (void*)&selNoop, (void*)&selNoop, (void*)&selNoop };
SelectionListener g_sel{ g_selVt };
bool g_selAdded = false;

bool topbarPollingWanted()
{
    if (g_subs.empty() || g_topbarOwners.empty() || !topbar::available()) return false;
    return std::any_of(g_subs.begin(), g_subs.end(), [](const Sub& s) {
        return !s.owner.empty() && g_topbarOwners.count(s.owner) != 0;
    });
}

void markTopbarUsed()
{
    const std::string& owner = currentOwner();
    if (!owner.empty()) g_topbarOwners.insert(owner);
}

// One refresh's top-bar polling, shared by every snapshot it captures.
struct TopbarPoll {
    bool want = false;
    topbar::PollContext ctx;
    std::string lockedName;
    bool lockedNameRead = false;
};

TopbarPoll beginTopbarPoll()
{
    TopbarPoll p;
    p.want = topbarPollingWanted();
    if (p.want) p.ctx = topbar::beginPoll();
    return p;
}

// Fills s.channelId, s.channelWatched and s.slots for s.channel (nullptr: no slots). `prev`: the committed snapshot
// of the same track (`prevDead`: its channel ended since), where handles of unwatched objects are recognised.
void captureChannel(Snapshot& s, const Snapshot& prev, bool prevDead, bool assignHandles, TopbarPoll& poll)
{
    std::vector<void*> slots = cb::insertSlots(s.channel);
    s.inserts = slots.size();
    if (s.channel && g_modulators) {
        std::vector<void*> mods = cb::modulatorSlots(s.channel);
        slots.insert(slots.end(), mods.begin(), mods.end());
    }
    if (s.channel) s.channelId = channelIdFor(s.channel, slots, assignHandles, s.channelWatched, prev, prevDead);
    for (size_t k = 0; k < slots.size(); ++k) {
        void* slot = slots[k];
        SlotState st;
        st.slot = slot;
        st.modulator = k >= s.inserts;
        void* dev = cb::slotDevice(slot);
        // No handle for an effect between kWillDestroy and kDestroyed (a nested pump may run this while it is still in the slot).
        if (auto eit = g_liveEffects.find(dev); eit != g_liveEffects.end() && eit->second.dep->isDying())
            dev = nullptr;
        st.device = dev;
        st.index = cb::slotIndex(slot);
        if (st.device) {
            st.name = cb::effectName(st.device, slot);
            st.editCtrl = cb::effectEditController(st.device);
            st.handle = handleForDevice(st.device, st.editCtrl, st.name, assignHandles, st.watched, prev);
        }
        st.active = cb::slotActive(slot);
        st.bypassed = cb::slotBypassed(slot);
        if (poll.want && st.device && !st.modulator) {   // modulators: no top-bar polling (insertTopbarState still reads live)
            st.topbar.st.structSize = sizeof(CuInsertTopbarState);
            if (topbar::readState(st.device, &st.topbar.st, &poll.ctx)) {
                st.topbar.valid = true;
                st.topbar.preset = topbar::presetName(st.device);
                if (st.topbar.st.qcFocusLock == CU_QC_FOCUS_LOCKED_OTHER) {
                    if (!poll.lockedNameRead) {
                        poll.lockedName = topbar::qcFocusLockedName(st.device, &poll.ctx);
                        poll.lockedNameRead = true;
                    }
                    st.topbar.qcLockedName = poll.lockedName;
                }
            }
        }
        s.slots.push_back(std::move(st));
    }
}

// A channel between kWillDestroy and kDestroyed: no snapshot takes it (a nested pump may run a capture meanwhile).
bool channelDying(void* ch)
{
    auto cit = g_liveChannels.find(ch);
    return cit != g_liveChannels.end() && cit->second.dep->isDying();
}

// The active track: the first selected track with a mixer channel.
Snapshot capture(TopbarPoll& poll, bool assignHandles = true, bool channelDeadNow = false)
{
    Snapshot s;
    s.root = cb::activeRoot();
    if (!s.root) return s;
    s.channel = cb::selectedChannel(&s.trackEvent, &s.track);
    if (s.channel && channelDying(s.channel)) {
        s.channel = nullptr;
        s.trackEvent = nullptr;
        s.track = nullptr;
    }
    captureChannel(s, g_snap, channelDeadNow, assignHandles, poll);
    if (s.channel) {
        // The event collectSelected just listed: alive. Its name is read every time (a rename shows at once).
        s.trackHandle = trackHandleFor(s.trackEvent, s.track, assignHandles);
        s.trackName = cb::trackDisplayName(s.trackEvent, s.channel);
    }
    return s;
}

bool sameInserts(const std::vector<SlotState>& a, const std::vector<SlotState>& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (!a[i].sameInsert(b[i])) return false;
    return true;
}

bool sameTopbars(const std::vector<SlotState>& a, const std::vector<SlotState>& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (!(a[i].topbar == b[i].topbar)) return false;
    return true;
}

// Coalesced post-handler refresh: thread-safe; runs through runtime::drain() only once the
// outermost ModCall unwinds, so no host accessor or mutation ever re-enters mod callbacks.
void scheduleRefresh()
{
    if (!g_running.load(std::memory_order_acquire)) return;
    if (g_refreshQueued.exchange(true, std::memory_order_acq_rel)) return;
    postToUi([] {
        g_refreshQueued.store(false, std::memory_order_release);
        if (g_running.load(std::memory_order_acquire)) refresh();
    });
}

// What differs between `next` and the committed snapshot.
struct Changes { bool project, track, inserts, topbar; };

Changes compare(const Snapshot& next, bool channelDead, bool polledTopbar, bool mutationPending)
{
    Changes c;
    c.project = next.root != g_snap.root;
    c.track = (next.channel != g_snap.channel) || (next.channelId != g_snap.channelId) ||
              (next.trackHandle != g_snap.trackHandle) || (channelDead && g_snap.channel != nullptr);
    c.inserts = !sameInserts(next.slots, g_snap.slots);
    c.topbar = polledTopbar && !c.inserts &&
               ((g_topbarPrimed && !sameTopbars(next.slots, g_snap.slots)) ||
                (!g_topbarPrimed && mutationPending));
    return c;
}

// ---------------------------------------------------------------- every track: list, info, watched snapshots
bool tracksWanted() { return !g_trackOwners.empty() || !g_watched.empty(); }

// One refresh's reading of the tracks, committed with g_snap.
struct TracksNext {
    bool walkTried = false;                  // the list is wanted and a walk ran
    bool walked = false;                     // ... and succeeded: list / infos are current
    std::vector<CuTrack> list;
    struct Listed { tracks::Info info; void* track = nullptr; void* device = nullptr; };
    std::map<CuTrack, Listed> listed;
    std::map<CuTrack, Watched> watched;      // every watched track's new snapshot
};

// A track's device node is a mixer channel: its RTTI class is read first (no call on an object of unknown class), then
// its own isTypeOf (cached per vtable).
bool isChannel(void* dev) { return dev && !cb::className(dev).empty() && cb::isTypeOfCached(dev, "VSTChannel"); }

// A listed track's state; its event is in the walk that just ran.
tracks::Info readInfo(const TrackRec& rec, void* trackEvent, void* track, void*& deviceOut)
{
    tracks::Info in;
    void* dev = cb::trackDeviceNode(track);
    deviceOut = dev;
    void* ch = isChannel(dev) ? dev : nullptr;
    in.enabled = dev != nullptr;
    in.kind = tracks::classify(cb::className(trackEvent), dev ? cb::className(dev) : std::string(), rec.info.kind);
    in.name = cb::trackDisplayName(trackEvent, ch);
    in.hasColor = cb::trackColor(trackEvent, &in.color);
    in.selected = cb::trackSelected(trackEvent) == 1;
    if (ch) in.hasInserts = (rec.listed && dev == rec.device) ? rec.info.hasInserts : !cb::insertSlots(ch).empty();
    return in;
}

// The channel `snap` holds is still the live one: its listener has not reported its end and the track still holds
// it (Disable Track). The MTrack is only read (no call): it has no dependent and may be gone.
bool channelHeld(const Snapshot& snap)
{
    if (!snap.channel || !snap.channelWatched) return false;
    auto it = g_liveChannels.find(snap.channel);
    if (it == g_liveChannels.end() || it->second.handle != snap.channelId || it->second.dep->isDying()) return false;
    return !snap.track || cb::trackDeviceNode(snap.track) == snap.channel;
}

// A watched track's next snapshot. Listed now: its channel is read from its track; not listed: it keeps the channel it
// had while that is provably alive (hidden, folder collapsed), else it is gone (deleted, or not provably alive).
Watched captureWatched(CuTrack h, const Watched& w, void* root, const TracksNext& tn, TopbarPoll& poll)
{
    Watched nw;
    Snapshot& s = nw.snap;
    const Snapshot& prev = w.snap;
    s.root = root;
    s.trackHandle = h;
    auto rit = g_tracks.find(h);
    if (!root || rit == g_tracks.end()) { nw.life = tracks::Life::Gone; return nw; }
    const TrackRec& rec = rit->second;
    s.trackEvent = rec.trackEvent;
    auto lit = tn.listed.find(h);
    bool alive = channelHeld(prev);
    if (tn.walked && lit != tn.listed.end()) {
        nw.life = tracks::Life::Listed;
        s.track = lit->second.track;
        void* dev = lit->second.device;
        if (isChannel(dev) && !channelDying(dev)) s.channel = dev;
        s.trackName = lit->second.info.name;
    } else if (!tn.walkTried) {
        // No walk this refresh (nothing reported a change; walkDue() walks when its channel is not provably held).
        nw.life = w.life;
        s.track = prev.track;
        s.trackName = prev.trackName;
        s.channel = prev.channel;
    } else {
        // Not listed now (or the walk failed): nothing of the event is read, its channel decides.
        if (tn.walked) nw.life = tracks::lifeOf(false, prev.channel != nullptr, alive, alive);
        else nw.life = alive ? w.life : tracks::Life::Gone;
        s.track = prev.track;
        s.trackName = prev.trackName;
        if (nw.life != tracks::Life::Gone) s.channel = prev.channel;
    }
    if (s.trackName.empty()) s.trackName = prev.trackName;
    // A channel without a listener (addDependent refused it) is never "provably alive", but it must not count as ended
    // either: its id is then recognised by its slots (channelIdFor), not renewed on every refresh.
    captureChannel(s, prev, prev.channelWatched && !alive, /*assignHandles=*/true, poll);
    return nw;
}

// What the track polling costs, at debug level: per minute when a walk or a refresh's track part took 2 ms or more,
// else every 10 minutes. A walk = the Track List walk + every listed track's info; a tick = the whole track part of
// one refresh (walk or not, plus the watched tracks' snapshots).
struct PollCost {
    LARGE_INTEGER freq{};
    struct Span { double sumUs = 0, maxUs = 0; int n = 0; void add(double us) { sumUs += us; maxUs = std::max(maxUs, us); ++n; } };
    Span walk, tick;
    int byNotice = 0, byFallback = 0;
    size_t tracks = 0;
    ULONGLONG since = 0;
    double us(LONGLONG ticks)
    {
        if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
        return 1e6 * (double)ticks / (double)freq.QuadPart;
    }
    void report()
    {
        ULONGLONG now = GetTickCount64();
        if (!since) since = now;
        ULONGLONG span = now - since;
        bool slow = walk.maxUs >= 2000 || tick.maxUs >= 2000;
        if (span < (slow ? 60000ull : 600000ull)) return;
        CU_LOGD("model: track polling, %llu s: %d ticks avg %.0f / max %.0f us; %d walks (%d notified, %d fallback) avg %.0f / "
                "max %.0f us; %zu tracks listed, %zu watched", (unsigned long long)(span / 1000), tick.n,
                tick.n ? tick.sumUs / tick.n : 0.0, tick.maxUs, walk.n, byNotice, byFallback, walk.n ? walk.sumUs / walk.n : 0.0,
                walk.maxUs, tracks, g_watched.size());
        walk = {};
        tick = {};
        byNotice = byFallback = 0;
        since = now;
    }
} g_pollCost;

// Walks of the Track List happen after a notification (g_tracksDirty: the project's listener for rename / colour /
// list / hide / fold, the selection listener, a channel or effect ending) and otherwise only as a fallback, every
// kWalkFallbackMs while the project's listener is on, every kWalkUnheardMs without it.
constexpr ULONGLONG kWalkFallbackMs = 2000;
constexpr ULONGLONG kWalkUnheardMs = 250;
ULONGLONG g_lastWalk = 0;
LifeDep* g_rootDep = nullptr;   // on the active project's MRoot while the track API is in use
uint64_t g_projectSerial = 1;   // one more for every change of the active project (projectSerial)

// The project's listener: on `root` while tracks are wanted, else off. Only ever detached from a root that is alive:
// the active one, or one that has not reported its end (it then lives on beside the active project).
void listenToRoot(void* root)
{
    bool want = root && tracksWanted();
    if (g_rootDep && (!want || g_rootDep->object() != root)) {
        if (!g_rootDep->isDying()) detach(g_rootDep);   // alive: Cubase's own removeDependent(root, dep)
        else if (g_rootDep->detached() || cb::removeDependentSafe(g_rootDep))
            g_parked.push_back({ g_rootDep, GetTickCount64() });   // sent kWillDestroy: the root is not touched again
        g_rootDep = nullptr;                             // (one that cannot be detached stays allocated)
    }
    if (!want || g_rootDep) return;
    g_rootDep = attach(LifeDep::Root, root, nullptr);
    if (g_rootDep) CU_LOGD("model: listening to project %p for track changes", root);
    else {
        static bool warned = false;
        if (!warned) { warned = true; CU_LOGW("model: no listener on project %p: the track list is walked every %llu ms", root, kWalkUnheardMs); }
    }
}

// The project's listener heard its root end. Seen live at project close: kDestroyed (no kWillDestroy) after every
// channel's end, before CU_EVENT_PROJECT_CHANGED; update() detached the listener and cancelled what was queued for the
// root, so only the record goes. kWillDestroy (not seen) would mark it dying: nothing more is attached to it then.
void rootEnded(void* root, bool destroyed)
{
    CU_LOGD("model: project %p %s", root, destroyed ? "kDestroyed: listener dropped" : "kWillDestroy");
    if (destroyed) ++g_projectSerial;   // the next one may sit at the same address
    if (destroyed && g_rootDep && g_rootDep->object() == root) {
        detach(g_rootDep);   // already detached by update(): parked only
        g_rootDep = nullptr;
    }
    markDirty();
}

// Whether this refresh walks the Track List; `notified` tells why.
bool walkDue(void* root, bool& notified)
{
    notified = g_tracksDirty.exchange(false, std::memory_order_acq_rel);
    if (notified || !g_listPrimed) return true;
    // A watched track whose channel is not provably held any more (or has no listener to tell) is placed by a walk.
    for (const auto& [h, w] : g_watched)
        if (w.life != tracks::Life::Gone && w.snap.channel && (!w.snap.channelWatched || !channelHeld(w.snap))) return true;
    bool heard = g_rootDep && g_rootDep->object() == root && !g_rootDep->isDying();
    return GetTickCount64() - g_lastWalk >= (heard ? kWalkFallbackMs : kWalkUnheardMs);
}

// A Track List walk failed: one clock for the whole run of failures, whichever walk it was (the poll's or the first read of a
// mod that starts using the track API). A project that has no track list while it opens or closes is Info once, a Warning only
// when that lasts kNotBuiltWarnMs; every other reason is a Warning once per run. A successful walk ends the run (commitTracks).
void noteListFailure()
{
    const bool notBuilt = cb::listedTracksNotBuilt();
    const ULONGLONG now = GetTickCount64();
    const bool first = g_listFailedSince == 0;
    if (first) { g_listFailedSince = now; g_listFailLogged = false; }
    if (notBuilt) {
        if (first) {
            CU_LOGI("model: the project has no track list yet (opening or closing): trackList keeps the last list, watched tracks stand on their channels");
        } else if (!g_listFailLogged && now - g_listFailedSince >= kNotBuiltWarnMs) {
            g_listFailLogged = true;
            CU_LOGW("model: the project still has no track list after %llu s: trackList keeps the last list, watched tracks stand on their channels",
                    (unsigned long long)((now - g_listFailedSince) / 1000));
        }
    } else if (!g_listFailLogged) {
        g_listFailLogged = true;
        CU_LOGW("model: the Track List walk failed (%s): trackList keeps the last list, watched tracks stand on their channels", cb::listedTracksWhy());
    }
}

void captureTracks(TracksNext& tn, void* root, TopbarPoll& poll)
{
    listenToRoot(root);
    if (!tracksWanted() || !root) return;
    LARGE_INTEGER t0, t1, t2;
    QueryPerformanceCounter(&t0);
    bool notified = false;
    if (walkDue(root, notified)) {
        tn.walkTried = true;
        g_lastWalk = GetTickCount64();
        std::vector<cb::ListedTrack> walk;
        tn.walked = cb::listedTracks(walk);
        if (!tn.walked) {
            noteListFailure();            // trackList keeps the last list
        } else {
            for (const auto& e : walk) {
                CuTrack h = trackHandleFor(e.trackEvent, e.track, /*assignNew=*/true);
                if (!h || tn.listed.count(h)) continue;
                TracksNext::Listed& l = tn.listed[h];
                l.track = e.track;
                l.info = readInfo(g_tracks[h], e.trackEvent, e.track, l.device);
                l.info.selected |= e.laneSelected;
                tn.list.push_back(h);
            }
            g_pollCost.tracks = tn.list.size();
        }
        QueryPerformanceCounter(&t1);
        g_pollCost.walk.add(g_pollCost.us(t1.QuadPart - t0.QuadPart));
        ++(notified ? g_pollCost.byNotice : g_pollCost.byFallback);
    }
    for (const auto& [h, w] : g_watched) tn.watched[h] = captureWatched(h, w, root, tn, poll);
    QueryPerformanceCounter(&t2);
    g_pollCost.tick.add(g_pollCost.us(t2.QuadPart - t0.QuadPart));
    g_pollCost.report();
}

struct TrackChanges { bool tracks = false, inserts = false, topbar = false; };

const char* lifeName(tracks::Life l)
{
    return l == tracks::Life::Listed ? "listed" : l == tracks::Life::Unlisted ? "not listed (alive)" : "gone";
}

TrackChanges compareTracks(const TracksNext& tn, bool polledTopbar, bool mutationPending)
{
    TrackChanges c;
    if (tn.walked) {
        std::vector<uintptr_t> a, b;
        for (CuTrack h : g_list) a.push_back((uintptr_t)h);
        for (CuTrack h : tn.list) b.push_back((uintptr_t)h);
        tracks::ListDiff d = tracks::diffLists(a, b);
        if (d.any() && g_listPrimed) {
            c.tracks = true;
            CU_LOGI("model: track list: %d added, %d removed, %d moved (%zu listed)", d.added, d.removed, d.moved, tn.list.size());
        }
        for (const auto& [h, l] : tn.listed) {
            auto rit = g_tracks.find(h);
            if (rit == g_tracks.end() || !rit->second.listed) continue;
            const tracks::Info& o = rit->second.info;
            if (!tracks::infoChanged(o, l.info)) continue;
            c.tracks = true;
            CU_LOGI("model: track %llu \"%s\" -> \"%s\" colour %s%08X -> %s%08X enabled %d -> %d inserts %d -> %d kind %s -> %s",
                    (unsigned long long)(uintptr_t)h, o.name.c_str(), l.info.name.c_str(), o.hasColor ? "#" : "none ",
                    o.color, l.info.hasColor ? "#" : "none ", l.info.color, o.enabled, l.info.enabled, o.hasInserts,
                    l.info.hasInserts, tracks::kindName(o.kind), tracks::kindName(l.info.kind));
        }
    }
    for (const auto& [h, nw] : tn.watched) {
        auto it = g_watched.find(h);
        if (it == g_watched.end()) continue;
        const Watched& w = it->second;
        if (nw.life != w.life || nw.snap.channelId != w.snap.channelId || nw.snap.trackName != w.snap.trackName) {
            c.tracks = true;
            CU_LOGI("model: watched track %llu \"%s\": %s -> %s, channel %p -> %p (id %llu -> %llu)", (unsigned long long)(uintptr_t)h,
                    nw.snap.trackName.c_str(), lifeName(w.life), lifeName(nw.life), w.snap.channel, nw.snap.channel,
                    (unsigned long long)(uintptr_t)w.snap.channelId, (unsigned long long)(uintptr_t)nw.snap.channelId);
        }
        bool ins = !sameInserts(nw.snap.slots, w.snap.slots);
        if (ins) c.inserts = true;
        if (polledTopbar && !ins &&
            ((g_topbarPrimed && !sameTopbars(nw.snap.slots, w.snap.slots)) || (!g_topbarPrimed && mutationPending)))
            c.topbar = true;
    }
    return c;
}

void commitTracks(TracksNext& tn)
{
    if (tn.walkTried) g_listFailed = !tn.walked;
    if (tn.walked) { g_listFailedSince = 0; g_listFailLogged = false; }       // the run of failures is over
    if (tn.walked) {
        for (CuTrack h : g_list)
            if (auto it = g_tracks.find(h); it != g_tracks.end()) { it->second.listed = false; it->second.info.selected = false; }
        for (CuTrack h : tn.list) {
            TrackRec& r = g_tracks[h];
            const TracksNext::Listed& l = tn.listed[h];
            r.listed = true;
            r.info = l.info;
            r.track = l.track;
            r.device = l.device;
        }
        g_list = std::move(tn.list);
        g_listPrimed = true;
    }
    for (auto& [h, nw] : tn.watched)
        if (auto it = g_watched.find(h); it != g_watched.end()) it->second = std::move(nw);
}

// Everything track-related of the old project ends here (its watches too: trackWatch is per project).
void dropTracks()
{
    g_qcStates.clear();
    g_watched.clear();
    g_watchCounts.clear();
    g_tracks.clear();
    g_trackOfEvent.clear();
    g_list.clear();
    g_listPrimed = false;
    g_listFailed = false;
    g_listFailedSince = 0;
    g_listFailLogged = false;
    g_tracksDirty.store(true, std::memory_order_release);
}

// The effects of every snapshot in `snaps` (the active track's and the watched ones').
std::vector<void*> liveDevices(const std::vector<const Snapshot*>& snaps)
{
    std::vector<void*> live;
    for (const Snapshot* sn : snaps)
        for (const auto& s : sn->slots) if (s.device) live.push_back(s.device);
    return live;
}

std::vector<const Snapshot*> committedSnaps()
{
    std::vector<const Snapshot*> v{ &g_snap };
    for (const auto& [h, w] : g_watched) v.push_back(&w.snap);
    return v;
}

// The active track changed: top-bar popups and Quick Controls learn of the old one end. While tracks are watched only
// what no snapshot holds any more ends (a watched track's popups stay).
void onActiveTrackChanged(const Snapshot& active)
{
    if (g_watched.empty()) {
        topbar::onTrackChanged();
        qc::onTrackChanged();
        return;
    }
    std::vector<const Snapshot*> snaps{ &active };
    for (const auto& [h, w] : g_watched) snaps.push_back(&w.snap);
    std::vector<void*> live = liveDevices(snaps);
    topbar::pruneLiveInserts(live);
    qc::pruneLiveInserts(live);
}

// A selector popup we opened writes into its slot when the user picks: close it once that slot is no longer one of
// a snapshot's (track switched or deleted, watch dropped, project closed), as Cubase's own insert cells do when they
// are rebound.
void closeSelectorIfSlotGone(const std::vector<const Snapshot*>& snaps)
{
    void* open = cb::selectorOpenFor();
    if (!open) return;
    for (const Snapshot* sn : snaps)
        if (std::any_of(sn->slots.begin(), sn->slots.end(), [&](const SlotState& x) { return x.slot == open; })) return;
    cb::closeSelector();
}

// A watch ended (trackWatch off, mod unload): what only that track's snapshot held ends now, as on a track switch:
// the top-bar popups, Quick Control learn and plug-in selector of its inserts.
void endUnwatched()
{
    std::vector<const Snapshot*> snaps = committedSnaps();
    closeSelectorIfSlotGone(snaps);
    std::vector<void*> live = liveDevices(snaps);
    topbar::pruneLiveInserts(live);
    qc::pruneLiveInserts(live);
    pruneQcLearns("track no longer watched");
}

// An insert marked as ending is live again at the first refresh after the mark, whatever that refresh sees. True when
// it saw no change for one of them (0x3EF without a change, a plug-in loaded again with the same controller): mods
// were told it was leaving, so refresh() announces CU_EVENT_INSERTS_CHANGED anyway and they can look again.
// `pairs`: the committed and next snapshot of each track.
bool settleEnding(const std::vector<std::pair<const Snapshot*, const Snapshot*>>& pairs)
{
    bool unchanged = false;
    uint64_t seq = g_refreshSeq.load(std::memory_order_acquire);
    std::lock_guard<LoaderMutex> lock(g_endingMx);
    for (auto it = g_ending.begin(); it != g_ending.end();) {
        if (it->second >= seq) { ++it; continue; }   // marked during this refresh (a broadcast): the next one settles it
        auto locate = [&](const Snapshot& sn) {
            return std::find_if(sn.slots.begin(), sn.slots.end(), [&](const SlotState& x) { return x.handle == it->first; });
        };
        for (const auto& [prev, next] : pairs) {
            auto p = locate(*prev), n = locate(*next);
            if (n != next->slots.end() && p != prev->slots.end() && p->sameInsert(*n)) {
                CU_LOGD("model: insert %llu was announced as leaving but shows no change", (unsigned long long)(uintptr_t)it->first);
                unchanged = true;
                break;
            }
        }
        it = g_ending.erase(it);
    }
    return unchanged;
}

void broadcastOptIn(const std::set<std::string>& owners, CuEvent ev);
bool isEnding(CuInsert i);

// The committed part of refresh(): advance the snapshot, then announce what changed.
void commitAndAnnounce()
{
    g_refreshSeq.fetch_add(1, std::memory_order_acq_rel);

    g_dirty.store(false, std::memory_order_release);
    bool channelWasDead = g_channelDead.load(std::memory_order_acquire);
    bool mutationPending = g_topbarMutationPending;
    g_topbarMutationPending = false;
    retireDying();
    if (cb::activeRoot() != g_snap.root) {
        ++g_projectSerial;
        { std::lock_guard<LoaderMutex> lock(g_endingMx); g_ending.clear(); }
        endAllEdits();   // the old project's handles end here, so close their gestures while they are known
        endAllQcLearns("project changed");   // while its channels are still known (a closed project's are gone already)
        endModLearn("project changed");
        undo::projectChanged();   // an Edit History group left open on the old project is committed (unless its opener still runs)
        dropTracks();
        clearLive(g_liveChannels);
        clearLive(g_liveEffects);
    }
    TopbarPoll poll = beginTopbarPoll();
    Snapshot next = capture(poll, /*assignHandles=*/true, channelWasDead);
    TracksNext tn;
    captureTracks(tn, next.root, poll);
    {
        std::vector<const Snapshot*> snaps{ &next };
        for (const auto& [h, w] : tn.watched) snaps.push_back(&w.snap);
        closeSelectorIfSlotGone(snaps);
    }
    Changes ch = compare(next, channelWasDead, poll.want, mutationPending);
    TrackChanges tc = compareTracks(tn, poll.want, mutationPending);
    g_topbarPrimed = poll.want;
    bool reattachTrack = ch.project || ch.track || channelWasDead || (next.track != g_snap.track);
    if (reattachTrack) g_channelDead.store(false, std::memory_order_release);
    {
        std::vector<std::pair<const Snapshot*, const Snapshot*>> pairs{ { &g_snap, &next } };
        for (const auto& [h, nw] : tn.watched)
            if (auto it = g_watched.find(h); it != g_watched.end()) pairs.emplace_back(&it->second.snap, &nw.snap);
        if (settleEnding(pairs)) ch.inserts = true;
    }
    if (g_announceInserts) { g_announceInserts = false; ch.inserts = true; }
    g_snap = std::move(next);
    if (ch.project && g_snap.root) ++g_projectActivation;
    g_activeChannel.store(g_snap.channel, std::memory_order_release);
    commitTracks(tn);
    pruneQcLearns("the track no longer has that channel live: not active nor watched, switched off or deleted");
    pruneModLearn();
    bool qcChanged = !ch.project && pollTrackQc();
    bool fireParamsChanged = false;
    if (ch.project) {
        clearPendingParamEffects();
        g_paramsChanged.store(false, std::memory_order_release);
        g_coalescedParamInserts.clear();
        g_paramGen.clear();
        childview::onProjectChanged();   // editor windows first: they go with their project, then the embeds of the rest
        topbar::onProjectChanged();
        qc::onProjectChanged();
        embed::onProjectChanged();
        service::marks::onProjectChanged();
        service::meters::onProjectChanged();
        broadcast(CU_EVENT_PROJECT_CHANGED);
    } else {
        auto snaps = committedSnaps();
        if (!g_paramGen.empty() && (ch.track || ch.inserts || tc.inserts)) {
            for (auto it = g_paramGen.begin(); it != g_paramGen.end();) {
                CuInsert ins = it->first;
                bool alive = false;
                for (const auto& [dev, l] : g_liveEffects)
                    if (l.handle == ins) { alive = true; break; }
                if (!alive) {
                    for (const Snapshot* sn : snaps) {
                        for (const auto& s : sn->slots)
                            if (s.handle == ins && !s.dead) { alive = true; break; }
                        if (alive) break;
                    }
                }
                if (alive) {
                    ++it;
                } else {
                    g_coalescedParamInserts.erase(ins);
                    it = g_paramGen.erase(it);
                }
            }
        }
        std::vector<void*> pending;
        bool overflow = false;
        if (g_paramsChanged.exchange(false, std::memory_order_acq_rel)) {
            overflow = g_pendingParamOverflow.exchange(false, std::memory_order_acq_rel);
            for (auto& slot : g_pendingParamSlots) {
                if (void* eff = slot.exchange(nullptr, std::memory_order_acq_rel))
                    pending.push_back(eff);
            }
        }
        if (overflow) {
            for (const Snapshot* sn : snaps)
                for (const auto& s : sn->slots)
                    if (s.handle && s.device && !s.dead && !isEnding(s.handle))
                        g_coalescedParamInserts.insert(s.handle);
        }
        for (void* eff : pending) {
            if (auto eit = g_liveEffects.find(eff); eit != g_liveEffects.end() && eit->second.dep->isDying())
                continue;
            for (const Snapshot* sn : snaps) {
                for (const auto& s : sn->slots) {
                    if (s.device == eff && s.handle && !s.dead && !isEnding(s.handle)) {
                        g_coalescedParamInserts.insert(s.handle);
                        break;
                    }
                }
            }
        }
        for (auto it = g_coalescedParamInserts.begin(); it != g_coalescedParamInserts.end();) {
            bool live = false;
            for (const Snapshot* sn : snaps) {
                for (const auto& s : sn->slots) {
                    if (s.handle == *it && s.device && !s.dead && !isEnding(s.handle)) { live = true; break; }
                }
                if (live) break;
            }
            it = live ? std::next(it) : g_coalescedParamInserts.erase(it);
        }
        if (!g_coalescedParamInserts.empty()) {
            ULONGLONG now = GetTickCount64();
            ULONGLONG last = g_lastParamsEventMs.load(std::memory_order_acquire);
            if (last == 0 || now - last >= kParamsCoalesceMs) {
                for (CuInsert ins : g_coalescedParamInserts) {
                    int& g = g_paramGen[ins];
                    g = (g <= 1 || g == INT_MAX) ? 2 : g + 1;
                }
                g_coalescedParamInserts.clear();
                g_lastParamsEventMs.store(now, std::memory_order_release);
                fireParamsChanged = !g_paramOwners.empty();
            }
        }
    }
    // Without watched tracks this is the order and choice of events as before them: the active track's event, else its
    // inserts', else its top bar's. A watched track's inserts or top bar also announce after a track event.
    bool insertsEvent = (ch.inserts && !ch.track) || tc.inserts;
    if (ch.track) {
        onActiveTrackChanged(g_snap);
        broadcast(CU_EVENT_ACTIVE_TRACK_CHANGED);
    }
    if (tc.tracks && !ch.project) broadcastOptIn(g_trackOwners, CU_EVENT_TRACKS_CHANGED);
    if (insertsEvent) {
        std::vector<void*> live = liveDevices(committedSnaps());
        topbar::pruneLiveInserts(live);
        qc::pruneLiveInserts(live);
        broadcast(CU_EVENT_INSERTS_CHANGED);
    } else if ((ch.topbar && !ch.track) || tc.topbar) {
        broadcast(CU_EVENT_INSERT_TOPBAR_CHANGED);
    }
    if (fireParamsChanged) broadcastOptIn(g_paramOwners, CU_EVENT_PARAMS_CHANGED);
    if (qcChanged) broadcastOptIn(g_qcOwners, CU_EVENT_TRACK_QC_CHANGED);
    embed::tick();
}

// Capture, advance the committed snapshot, then announce what changed.
void refresh()
{
    if (g_inRefresh) { markDirty(); return; }
    if (inModCall()) {
        // Never advance g_snap, broadcast mod events, or run embed::tick() while a mod
        // callback is on the stack (e.g. during modal menus or COM nested message pumps).
        // Probe live Cubase state into a local snapshot so orphaned native selectors/popups
        // and modal menus still dismiss immediately; schedule refresh only if something changed.
        // (Watched tracks are not probed here: their popups and selectors end with the next refresh.)
        TopbarPoll poll = beginTopbarPoll();
        bool deadNow = g_channelDead.load(std::memory_order_acquire);
        Snapshot live = capture(poll, /*assignHandles=*/false, deadNow);
        {
            std::vector<const Snapshot*> snaps{ &live };
            for (const auto& [h, w] : g_watched) snaps.push_back(&w.snap);
            closeSelectorIfSlotGone(snaps);
        }
        Changes ch = compare(live, deadNow, poll.want, g_topbarMutationPending);
        if (ch.project) {
            topbar::onProjectChanged();
            qc::onProjectChanged();
        } else if (ch.track) {
            onActiveTrackChanged(live);
        } else if (ch.inserts) {
            std::vector<const Snapshot*> snaps{ &live };
            for (const auto& [h, w] : g_watched) snaps.push_back(&w.snap);
            std::vector<void*> liveDevs = liveDevices(snaps);
            topbar::pruneLiveInserts(liveDevs);
            qc::pruneLiveInserts(liveDevs);
        }
        if (ch.project || ch.track || ch.inserts || ch.topbar || g_dirty.load(std::memory_order_acquire) ||
            g_paramsChanged.load(std::memory_order_acquire))
            markDirty();
        return;
    }
    g_inRefresh = true;
    struct Reset { bool& f; ~Reset() { f = false; } } guard{ g_inRefresh };
    // A core fault inside stops at this guard, so the flag is cleared: left set it would end every event. (The
    // Reset also covers a fault every guard passes on but something further up swallows.)
    callCore("model refresh", [] { commitAndAnnounce(); });
}

// Coalesced post-handler refresh for top-bar mutations.
void scheduleTopbarRefresh()
{
    if (!topbarPollingWanted()) return;
    g_topbarMutationPending = true;
    scheduleRefresh();
}

void zeroTopbarStateOut(CuInsertTopbarState* out)
{
    if (!out) return;
    uint32_t cap = out->structSize;
    size_t n = (cap == 0 || cap > sizeof(CuInsertTopbarState))
        ? sizeof(CuInsertTopbarState)
        : (size_t)cap;
    if (n > 0) memset(out, 0, n);
    if (n >= sizeof(uint32_t)) out->structSize = (uint32_t)n;
}

// Schedules a deferred refresh if Cubase state looks stale, without ever advancing g_snap
// ahead of its CU_EVENT_* announcement.
void noteIfStale()
{
    if (g_dirty.load(std::memory_order_acquire) ||
        g_channelDead.load(std::memory_order_acquire) ||
        cb::activeRoot() != g_snap.root)
        markDirty();
}

// True only while g_snap's active project and channel are still the live ones in Cubase.
// O(1) in steady state (no per-call Tracks::collectSelected() walk or heap allocation):
// MSelection notifies track switches, a LifeDep on the channel catches ~VSTChannel and the track's device-node
// field is read for Disable Track (after the project check). Falls back to cb::selectedChannel() whenever dirty or
// any listener is missing.
bool channelStillLive()
{
    if (!g_snap.root || !g_snap.channel) return false;
    auto dead = [] { g_channelDead.store(true, std::memory_order_release); markDirty(); return false; };
    if (g_channelDead.load(std::memory_order_acquire)) { markDirty(); return false; }
    if (g_snap.channelWatched) {
        auto it = g_liveChannels.find(g_snap.channel);
        if (it == g_liveChannels.end() || it->second.handle != g_snap.channelId || it->second.dep->isDying())
            return dead();
    }
    // g_snap may be stale (project closed or switched, track deleted, not yet refreshed): nothing of it is trusted
    // once the active project is another one.
    if (cb::activeRoot() != g_snap.root) { markDirty(); return false; }
    // Disable Track: the track lets go of the channel (the channel is released, or an outside reference keeps it
    // alive). A plain read of the track's device-node field: the stored MTrack has no dependent and may already be
    // gone (it does not release its device-node field when it dies, and a pinned channel outlives it), so the value can
    // be stale or wrong, which only ever gives a wrong dead() or a match, and no code of the track's is run.
    if (g_snap.channelWatched && g_snap.track && cb::trackDeviceNode(g_snap.track) != g_snap.channel) {
        CU_LOGD("model: track %p no longer holds channel %p (Disable Track)", g_snap.track, g_snap.channel);
        return dead();
    }
    if ((g_dirty.load(std::memory_order_acquire) || !g_selAdded || !g_snap.channelWatched) &&
        cb::selectedChannel() != g_snap.channel) {
        markDirty();
        return false;
    }
    return true;
}

bool slotStillLive(const SlotState& s)
{
    if (s.dead) return false;
    if (s.watched) {
        auto it = g_liveEffects.find(s.device);
        if (it == g_liveEffects.end() || it->second.handle != s.handle || it->second.dep->isDying())
            return false;
    }
    return cb::slotDevice(s.slot) == s.device;
}

// True only while a watched track's committed snapshot still names its live channel: the same project, the channel's
// listener has not reported its end and the track still holds it (Disable Track; delete lets go of it too). A watched
// snapshot without a listener on its channel is never live.
bool watchedStillLive(const Watched& w)
{
    const Snapshot& s = w.snap;
    if (w.life == tracks::Life::Gone || !s.root || !s.channel) return false;
    if (cb::activeRoot() != s.root) { markDirty(); return false; }
    if (!channelHeld(s)) {
        CU_LOGD("model: watched track %llu no longer holds channel %p", (unsigned long long)(uintptr_t)s.trackHandle, s.channel);
        markDirty();
        return false;
    }
    return true;
}

Watched* watchedOf(CuTrack t)
{
    auto it = t ? g_watched.find(t) : g_watched.end();
    return it == g_watched.end() ? nullptr : &it->second;
}

// The committed snapshot of track `t`: the active track's, else a watched track's; nullptr for any other.
const Snapshot* snapOf(CuTrack t)
{
    if (!t) return nullptr;
    if (t == g_snap.trackHandle) return &g_snap;
    if (const Watched* w = watchedOf(t)) return &w->snap;
    return nullptr;
}

const SlotState* findInSnap(CuInsert i)
{
    if (!i) return nullptr;
    noteIfStale();
    for (const auto& s : g_snap.slots)
        if (s.handle == i) return &s;
    for (const auto& [t, w] : g_watched)
        for (const auto& s : w.snap.slots)
            if (s.handle == i) return &s;
    return nullptr;
}

bool isEnding(CuInsert i)
{
    std::lock_guard<LoaderMutex> lock(g_endingMx);
    return g_ending.count(i) != 0;
}

// The model's class-2 calls are UI-thread only (cubays.h; docs/MODS.md): off it they fail like a gone target, and the
// first one is logged.
bool onUiOrLog()
{
    if (onUiThread()) return true;
    static std::atomic<bool> logged{ false };
    if (!logged.exchange(true)) CU_LOGW("model: a live call from a thread that is not the UI thread was refused (they are UI-thread only)");
    return false;
}

// The first snapshot slot `pick` accepts, provided its insert and its track (the active one, else a watched one) are
// still live in Cubase.
template <class Pick>
const SlotState* findLive(Pick pick, bool honourEnding = true)
{
    if (!onUiOrLog()) return nullptr;
    noteIfStale();
    if (channelStillLive()) {
        for (const auto& s : g_snap.slots) {
            if (!pick(s)) continue;
            if (honourEnding && isEnding(s.handle)) return nullptr;
            if (slotStillLive(s)) return &s;
            markDirty();
            return nullptr;
        }
    }
    for (const auto& [t, w] : g_watched) {
        auto it = std::find_if(w.snap.slots.begin(), w.snap.slots.end(), pick);
        if (it == w.snap.slots.end()) continue;
        if (!watchedStillLive(w)) return nullptr;
        if (honourEnding && isEnding(it->handle)) return nullptr;
        if (slotStillLive(*it)) return &*it;
        markDirty();
        return nullptr;
    }
    return nullptr;
}

const SlotState* find(CuInsert i)
{
    return i ? findLive([&](const SlotState& s) { return s.handle == i; }) : nullptr;
}

// Like find(), also for an insert that is leaving its slot: only to end a gesture, which must always get through.
const SlotState* findToEndEdit(CuInsert i)
{
    return i ? findLive([&](const SlotState& s) { return s.handle == i; }, /*honourEnding=*/false) : nullptr;
}

const SlotState* findLiveByDevice(void* effect)
{
    return effect ? findLive([&](const SlotState& s) { return s.device == effect; }) : nullptr;
}

IEditController* ec(CuInsert i)
{
    auto* s = find(i);
    return s ? static_cast<IEditController*>(cb::effectEditController(s->device)) : nullptr;
}

int copyOut(const std::string& s, char* buf, int cap)
{
    if (!buf || cap <= 0) return (int)s.size();
    size_t n = std::min<size_t>(s.size(), (size_t)cap - 1);
    // never cut a UTF-8 sequence in half
    if (n < s.size()) while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
    memcpy(buf, s.data(), n);
    buf[n] = 0;
    return (int)n;
}

std::string u8(const TChar* w)
{
    if (!w || !*w) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, (const wchar_t*)w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, (const wchar_t*)w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

// Ends a gesture if its handle still names a living effect, on any track, that still has the
// controller beginEdit went to. A plug-in unloaded in between has none, one loaded again has a
// new controller that never saw the beginEdit: nothing to end in either case.
void endEdit(const EditKey& key, const OpenEdit& edit)
{
    auto it = g_liveEffects.find(edit.effect);
    bool alive = it != g_liveEffects.end() ? it->second.handle == std::get<0>(key) && !it->second.dep->isDying()
                                           : findToEndEdit(std::get<0>(key)) != nullptr;   // unwatched: active track only
    if (!alive || cb::effectEditController(edit.effect) != edit.controller) return;
    cb::effectParamEdit(edit.effect, std::get<1>(key), false);
    modulated_setting::ended(edit.effect, std::get<1>(key));
}

// ---------------------------------------------------------------- track Quick Controls: liveness
// The channel the model knows as `id` is alive: its listener has not reported its end. Only then is it called.
bool channelAlive(void* channel, void* id)
{
    auto it = channel ? g_liveChannels.find(channel) : g_liveChannels.end();
    return it != g_liveChannels.end() && it->second.handle == id && !it->second.dep->isDying();
}

// channelAlive, or for a channel Cubase refused a listener for: still the active track's live channel (as findToEndEdit
// for an insert), so a gesture's end and learn's switch-off still reach Cubase while the track is selected.
bool channelReachable(void* channel, void* id)
{
    if (channelAlive(channel, id)) return true;
    if (!channel || g_liveChannels.count(channel)) return false;   // its listener reported the end, or it is another channel's now
    return g_snap.channel == channel && g_snap.channelId == id && !g_snap.channelWatched && channelStillLive();
}

// The committed snapshot of track `t` while its channel is the live one in Cubase: the active track's, else a watched
// track's; nullptr for any other.
const Snapshot* liveTrackSnap(CuTrack t)
{
    if (!t || !onUiOrLog()) return nullptr;
    noteIfStale();
    if (t == g_snap.trackHandle && channelStillLive()) return &g_snap;
    if (const Watched* w = watchedOf(t); w && watchedStillLive(*w)) return &w->snap;
    return nullptr;
}

// The track's inserts that are live now (a slot of the track QC that drives one of their parameters names it).
std::vector<qc::TrackInsert> liveInserts(const Snapshot& sn)
{
    std::vector<qc::TrackInsert> v;
    for (const auto& s : sn.slots)
        if (s.handle && s.device && !isEnding(s.handle) && slotStillLive(s)) v.push_back({ s.handle, s.device, s.name });
    return v;
}

// Cubase's learn on the channel the model knows as `id` goes off, if that channel still lives (a channel that ended
// took its node, and the node's hooks, with it).
void qcLearnOff(uintptr_t id, const char* why)
{
    for (const auto& [ch, l] : g_liveChannels) {
        if ((uintptr_t)l.handle != id) continue;
        int r = l.dep->isDying() ? -1 : qc::trackLearn(ch, -1, false);
        CU_LOGI("track qc learn ended (%s): channel %p %s", why, ch, r == 0 ? "switched off" : "ending or unreachable, left alone");
        return;
    }
    if ((uintptr_t)g_snap.channelId == id && channelReachable(g_snap.channel, g_snap.channelId)) {   // no listener on it
        int r = qc::trackLearn(g_snap.channel, -1, false);
        CU_LOGI("track qc learn ended (%s): active channel %p (no listener) %s", why, g_snap.channel, r == 0 ? "switched off" : "unreachable");
        return;
    }
    CU_LOGI("track qc learn ended (%s): its channel is gone or no longer reachable", why);
}

// Learn sessions whose track no longer holds the channel they began on (not the active nor a watched track any more,
// switched off, deleted) end; Cubase's learn there goes off.
void pruneQcLearns(const char* why)
{
    if (g_qcLearns.empty()) return;
    auto holds = [](uintptr_t t, uintptr_t id) {
        const Snapshot* sn = snapOf(reinterpret_cast<CuTrack>(t));
        return sn && sn->channel && (uintptr_t)sn->channelId == id && channelReachable(sn->channel, sn->channelId);
    };
    for (uintptr_t id : g_qcLearns.prune(holds)) qcLearnOff(id, why);
}

void endAllQcLearns(const char* why)
{
    for (uintptr_t id : g_qcLearns.prune([](uintptr_t, uintptr_t) { return false; })) qcLearnOff(id, why);
}

// Cubase's modulation learn runs now from output `src`.
bool modLearnRunsFrom(const cb::ModParam& src)
{
    cb::ModParam now{};
    return cb::modulationLearnState(&now) == 1 && now.device == src.device && now.tag == src.tag;
}

// The learn a mod switched on ends: Cubase's goes off while it still runs from that modulator's output.
void endModLearn(const char* why)
{
    if (!g_modLearn.on) return;
    ModLearn l = g_modLearn;
    g_modLearn = {};
    int r = modLearnRunsFrom(l.src) ? cb::modulationLearnStop() : 1;
    CU_LOGI("modulation learn ended (%s): modulator %llu, by %s: %s", why, (unsigned long long)(uintptr_t)l.m, l.owner.c_str(),
            r == 0 ? "switched off" : r == 1 ? "already off in Cubase" : "could not be switched off");
}

// Cubase's modulation learn goes off, whoever started it (another learn is about to take the next touch). 0 / -1.
int stopAnyModLearn(const char* why)
{
    endModLearn(why);
    if (cb::modulationLearnState(nullptr) != 1) return 0;
    int r = cb::modulationLearnStop();
    CU_LOGI("modulation learn (not a mod's) ended (%s): %s", why, r == 0 ? "switched off" : "could not be switched off");
    return r;
}

// After a refresh: Cubase ended the learn itself (a connection made, Esc, another learn), or its modulator is no longer
// in a committed snapshot (removed, replaced, its track no longer active nor watched, the project changed).
void pruneModLearn()
{
    if (!g_modLearn.on) return;
    if (!modLearnRunsFrom(g_modLearn.src)) {
        CU_LOGI("modulation learn ended in Cubase (a connection made, Esc or another learn): modulator %llu, by %s",
                (unsigned long long)(uintptr_t)g_modLearn.m, g_modLearn.owner.c_str());
        g_modLearn = {};
        return;
    }
    auto holds = [](const Snapshot& sn) {
        for (const auto& sl : sn.slots)
            if (sl.handle == g_modLearn.m) return sl.modulator && sl.device == g_modLearn.device;
        return false;
    };
    bool held = holds(g_snap);
    for (const auto& [t, w] : g_watched)
        if (!held) held = holds(w.snap);
    if (!held) endModLearn("its modulator is gone or its track is not active nor watched");
}

// Cubase's track Quick Controls learn goes off on every track a mod reaches (the active one, the watched ones).
void endQcLearnsEverywhere(const char* why)
{
    if (!qc::trackLearnAvailable()) return;
    auto off = [&](CuTrack t, const Snapshot& sn) {
        tracks::QcState st;
        if (!sn.channel || !qc::trackState(sn.channel, st) || !st.learning) return;
        int r = qc::trackLearn(sn.channel, -1, false);
        g_qcLearns.dropChannel((uintptr_t)sn.channelId);
        CU_LOGI("track qc learn ended (%s): track %llu (%d)", why, (unsigned long long)(uintptr_t)t, r);
    };
    if (g_snap.channel && channelStillLive()) off(g_snap.trackHandle, g_snap);
    for (const auto& [t, w] : g_watched)
        if (watchedStillLive(w)) off(t, w.snap);
}

// Ends a mod's track QC gesture on the channel it began on, while that channel lives and the slot still drives the
// parameter the gesture began on.
int endQcEdit(const QcEditKey& key, const QcEdit& e)
{
    if (!channelReachable(e.channel, e.channelId)) return -1;   // the channel ended: the gesture went with its parameters
    return qc::trackEditEnd(e.channel, std::get<1>(key), e.dest);
}

// A slot about to drive another parameter (or none): the gestures open on it end first, on the parameter they began on
// (its value stays where the gesture left it). slot CU_TRACK_QC_ALL: every slot of the track.
void endQcEditsOn(CuTrack t, int slot)
{
    for (auto it = g_qcEdits.begin(); it != g_qcEdits.end();) {
        if (std::get<0>(it->first) != t || (slot != CU_TRACK_QC_ALL && std::get<1>(it->first) != slot)) { ++it; continue; }
        QcEditKey key = it->first;
        QcEdit e = it->second;
        it = g_qcEdits.erase(it);
        int r = endQcEdit(key, e);
        CU_LOGD("track qc: gesture on track %llu slot %d ended before its slot changed (%d)", (unsigned long long)(uintptr_t)t,
                std::get<1>(key) + 1, r);
    }
}

// Reads every live track the mods' Quick Controls can reach (the active one, the watched ones) and tells whether an
// assignment or learn changed since the last refresh (a track seen for the first time is not a change). Cubase's
// learn found off (Esc, the Inspector's button) ends the sessions on that channel.
bool pollTrackQc()
{
    if (g_qcOwners.empty()) { g_qcStates.clear(); return false; }
    std::map<CuTrack, tracks::QcState> next;
    bool changed = false;
    auto poll = [&](CuTrack t, const Snapshot& sn) {
        if (!t || !sn.channel || next.count(t)) return;
        tracks::QcState st;
        qc::trackState(sn.channel, st);
        if (auto it = g_qcStates.find(t); it != g_qcStates.end() && tracks::qcStateChanged(it->second, st)) {
            changed = true;
            CU_LOGD("model: track %llu quick controls changed (learn %d slot %d)", (unsigned long long)(uintptr_t)t,
                    st.learning, st.learnSlot + 1);
        }
        if (st.read && !st.learning && g_qcLearns.on((uintptr_t)sn.channelId) && g_qcLearns.dropChannel((uintptr_t)sn.channelId))
            CU_LOGI("track qc learn ended (switched off in Cubase): track %llu", (unsigned long long)(uintptr_t)t);
        next[t] = st;
    };
    if (g_snap.channel && channelStillLive()) poll(g_snap.trackHandle, g_snap);
    for (const auto& [t, w] : g_watched)
        if (watchedStillLive(w)) poll(t, w.snap);
    g_qcStates = std::move(next);
    return changed;
}

} // namespace

void endAllEdits()
{
    auto edits = std::move(g_edits);
    g_edits.clear();
    for (auto& [key, edit] : edits) endEdit(key, edit);
    auto qcEdits = std::move(g_qcEdits);
    g_qcEdits.clear();
    for (auto& [key, edit] : qcEdits) endQcEdit(key, edit);
}

void endEditsOf(const std::string& owner)
{
    std::vector<std::pair<EditKey, OpenEdit>> mine;
    for (auto it = g_edits.begin(); it != g_edits.end();) {
        if (std::get<2>(it->first) == owner) { mine.emplace_back(*it); it = g_edits.erase(it); }
        else ++it;
    }
    for (auto& [key, edit] : mine) endEdit(key, edit);
    std::vector<std::pair<QcEditKey, QcEdit>> qcMine;
    for (auto it = g_qcEdits.begin(); it != g_qcEdits.end();) {
        if (std::get<2>(it->first) == owner) { qcMine.emplace_back(*it); it = g_qcEdits.erase(it); }
        else ++it;
    }
    for (auto& [key, edit] : qcMine) endQcEdit(key, edit);
}

void start()
{
    g_running.store(true, std::memory_order_release);
    g_modulators = cb::modulatorsAvailable();
    if (!g_modulators) CU_LOGW("model: track modulators unavailable on this build (modulator API off)");
    g_selAdded = cb::addSelectionListener(&g_sel);
    if (!g_selAdded) CU_LOGW("model: selection listener not installed, polling only");
    if (!g_restartHooked && sym::trusted()) {
        g_compHandlerOff = sym::off("Effect.componentHandler");
        if (uintptr_t a = g_compHandlerOff > 0 ? sym::get("VstCtrlInternalEffect::restartComponent") : 0) {
            g_restartHooked = hooks::hookChained(a, (void*)&hkRestartComponent, (void**)&g_origRestart,
                                                 "VstCtrlInternalEffect::restartComponent", product::kId, true);
            if (!g_restartHooked)
                CU_LOGW("model: restartComponent hook unavailable (parameter list updates will poll only)");
        }
    }
    g_ticker = addTicker([] { refresh(); }, "model poll");   // ~30 Hz revalidation
}

void stop()
{
    cb::closeSelector();
    endAllEdits();
    broadcast(CU_EVENT_SHUTDOWN);
    g_running.store(false, std::memory_order_release);
    g_paramsChanged.store(false, std::memory_order_release);
    g_lastParamsEventMs.store(0, std::memory_order_release);
    clearPendingParamEffects();
    g_coalescedParamInserts.clear();
    g_paramGen.clear();
    g_paramOwners.clear();
    if (g_ticker) { removeTicker(g_ticker); g_ticker = 0; }
    if (g_selAdded) { cb::removeSelectionListener(&g_sel); g_selAdded = false; }
    endAllQcLearns("shutdown");
    endModLearn("shutdown");
    cb::modConnUnlisten();   // while Cubase's service is still there
    g_modConnOwners.clear();
    g_qcOwners.clear();
    clearLive(g_liveChannels);
    clearLive(g_liveEffects);
    if (g_rootDep) {
        // The project may be closing already: detached without touching it; one that cannot be detached stays allocated.
        if (g_rootDep->detached() || cb::removeDependentSafe(g_rootDep)) g_parked.push_back({ g_rootDep, GetTickCount64() });
        g_rootDep = nullptr;
    }
    for (const Parked& p : g_parked) delete p.dep;
    g_parked.clear();
    { std::lock_guard<LoaderMutex> lock(g_endingMx); g_ending.clear(); }
    g_channelDead.store(false, std::memory_order_release);
    g_activeChannel.store(nullptr, std::memory_order_release);
    g_snap = {};
    dropTracks();
    g_trackOwners.clear();
    g_subs.clear();
    g_topbarOwners.clear();
    g_topbarPrimed = false;
    g_topbarMutationPending = false;
    g_refreshQueued.store(false, std::memory_order_release);
}

// --- Class 1: Committed-snapshot structural & metadata reads -------------------
// All read solely from the committed state (g_snap, the watched snapshots, the track list) so they agree with the
// last announced CU_EVENT_*.
uint64_t projectActivation(void* root)
{
    return root && root == g_snap.root && g_running.load(std::memory_order_acquire) ? g_projectActivation : 0;
}

CuTrack activeTrack()
{
    noteIfStale();
    return g_snap.trackHandle;
}

int trackName(CuTrack t, char* buf, int cap)
{
    noteIfStale();
    if (const Snapshot* sn = snapOf(t); sn && sn->channel) return copyOut(sn->trackName, buf, cap);
    if (auto it = t ? g_tracks.find(t) : g_tracks.end(); it != g_tracks.end()) {
        const Watched* w = watchedOf(t);
        if (it->second.listed || (w && w->life != tracks::Life::Gone)) return copyOut(it->second.info.name, buf, cap);
    }
    return copyOut({}, buf, cap);
}

int insertCount(CuTrack t)
{
    noteIfStale();
    const Snapshot* sn = snapOf(t);
    return sn ? (int)sn->inserts : 0;
}

CuInsert insertAt(CuTrack t, int i)
{
    noteIfStale();
    const Snapshot* sn = snapOf(t);
    if (!sn || i < 0 || i >= (int)sn->inserts) return nullptr;
    return sn->slots[i].handle;
}

namespace {
bool (*g_projectTracks)(std::vector<cb::ListedTrack>& out) = nullptr;     // see setProjectTracks

// Where a track's event is in the active project now: in the Track List, else anywhere in the project. Nowhere while the Track
// List cannot be read: the project is opening or closing then. `listed`: it is in the Track List.
bool findLive(void* trackEvent, cb::ListedTrack& out, bool* listed = nullptr)
{
    std::vector<cb::ListedTrack> walk;
    auto found = [&] {
        const auto e = std::find_if(walk.begin(), walk.end(), [&](const cb::ListedTrack& x) { return x.trackEvent == trackEvent; });
        if (e != walk.end()) out = *e;
        return e != walk.end();
    };
    if (!cb::listedTracks(walk)) return false;
    const bool there = found();
    if (listed) *listed = there;
    return there || (g_projectTracks && g_projectTracks(walk) && found());
}

// A mod that uses the track API polls the track list from now on (and hears CU_EVENT_TRACKS_CHANGED). The first one
// in a project reads the list at once, so its first call already answers.
void noteTrackUser(const std::string& owner)
{
    if (!owner.empty()) g_trackOwners.insert(owner);
    if (g_listPrimed || g_inRefresh || !g_running.load(std::memory_order_acquire) || !onUiThread()) return;
    if (cb::activeRoot() != g_snap.root || !g_snap.root) { markDirty(); return; }   // the next refresh starts the project
    std::vector<cb::ListedTrack> walk;
    if (!cb::listedTracks(walk)) { g_listFailed = true; noteListFailure(); markDirty(); return; }
    TracksNext tn;
    tn.walkTried = tn.walked = true;
    for (const auto& e : walk) {
        CuTrack h = trackHandleFor(e.trackEvent, e.track, /*assignNew=*/true);
        if (!h || tn.listed.count(h)) continue;
        TracksNext::Listed& l = tn.listed[h];
        l.track = e.track;
        l.info = readInfo(g_tracks[h], e.trackEvent, e.track, l.device);
        l.info.selected |= e.laneSelected;
        tn.list.push_back(h);
    }
    commitTracks(tn);
    CU_LOGI("model: track list read for %s: %zu tracks", owner.empty() ? "the core" : owner.c_str(), g_list.size());
}
} // namespace

int trackList(const std::string& owner, CuTrack* out, int cap)
{
    if (!onUiOrLog()) return 0;
    noteIfStale();
    noteTrackUser(owner);
    for (int i = 0; out && i < cap && i < (int)g_list.size(); ++i) out[i] = g_list[i];
    return (int)g_list.size();
}

namespace {
// CuTrackType bit of a kind (Kind follows CuTrackType's order).
int32_t typeBit(tracks::Kind k)
{
    switch (k) {
    case tracks::Kind::Audio: return CU_TRACK_AUDIO;
    case tracks::Kind::Instrument: return CU_TRACK_INSTRUMENT;
    case tracks::Kind::Midi: return CU_TRACK_MIDI;
    case tracks::Kind::Sampler: return CU_TRACK_SAMPLER;
    case tracks::Kind::Drum: return CU_TRACK_DRUM;
    case tracks::Kind::Group: return CU_TRACK_GROUP;
    case tracks::Kind::Fx: return CU_TRACK_FX;
    case tracks::Kind::Vca: return CU_TRACK_VCA;
    case tracks::Kind::Folder: return CU_TRACK_FOLDER;
    case tracks::Kind::Other: return CU_TRACK_OTHER;
    }
    return CU_TRACK_OTHER;
}

int32_t flagsOf(const tracks::Info& in)
{
    return (in.enabled ? CU_TRACK_ENABLED : 0) | (in.hasInserts ? CU_TRACK_HAS_INSERTS : 0) | (in.selected ? CU_TRACK_SELECTED : 0) |
           (in.hasColor ? CU_TRACK_HAS_COLOR : 0);
}

// The first CuTrackInfo (0.7.0): a mod built against a later, bigger one gets the fields known here.
constexpr int32_t kTrackInfoV1 = 16;
static_assert(sizeof(CuTrackInfo) >= kTrackInfoV1 && offsetof(CuTrackInfo, type) + sizeof(int32_t) <= kTrackInfoV1,
              "CuTrackInfo: 0.7.0's fields moved");
} // namespace

int trackInfo(const std::string& owner, CuTrack t, CuTrackInfo* out)
{
    int32_t size = out ? (out->structSize ? out->structSize : (int32_t)sizeof(CuTrackInfo)) : 0;
    if (out && size < kTrackInfoV1) return 0;
    CuTrackInfo in{};
    in.structSize = out ? out->structSize : 0;
    auto fill = [&] { if (out) memcpy(out, &in, std::min<size_t>((size_t)size, sizeof in)); };
    fill();
    if (!onUiOrLog()) return 0;
    noteIfStale();
    noteTrackUser(owner);
    auto it = t ? g_tracks.find(t) : g_tracks.end();
    if (it == g_tracks.end()) return 0;
    const TrackRec& r = it->second;
    const Watched* w = watchedOf(t);
    bool unlistedAlive = !r.listed && w && w->life == tracks::Life::Unlisted;
    if (!r.listed && !unlistedAlive) return 0;
    in.type = typeBit(r.info.kind);
    if (r.listed) {
        in.flags |= CU_TRACK_LISTED | flagsOf(r.info);
    } else {
        in.flags |= CU_TRACK_ENABLED;                      // it lives on the channel it holds
        if (w->snap.inserts != 0) in.flags |= CU_TRACK_HAS_INSERTS;
    }
    if (r.info.hasColor) { in.flags |= CU_TRACK_HAS_COLOR; in.colorArgb = r.info.color; }
    fill();
    return 1;
}

int trackWatch(const std::string& owner, CuTrack t, int on)
{
    if (!onUiOrLog() || !t) return -1;
    if (owner.empty()) {   // counted per mod: a call from outside any mod callback has no one to count it for
        static bool logged = false;
        if (!logged) { logged = true; CU_LOGW("model: trackWatch from code of no loaded mod refused"); }
        return -1;
    }
    noteIfStale();
    if (!owner.empty()) g_trackOwners.insert(owner);
    if (!on) {
        int left = g_watchCounts.remove((uintptr_t)t, owner);
        if (left < 0) return -1;
        if (!g_watchCounts.watched((uintptr_t)t) && g_watched.erase(t)) {
            CU_LOGI("model: track %llu no longer watched", (unsigned long long)(uintptr_t)t);
            endUnwatched();
            markDirty();
        }
        return left;
    }
    noteTrackUser(owner);
    if (!g_watched.count(t)) {
        // Only a track that is in the active project now, with listeners that can be dropped again.
        auto it = g_tracks.find(t);
        if (it == g_tracks.end() || g_listFailed || !g_snap.root || cb::activeRoot() != g_snap.root)
            return -1;
        if (!cb::dependentsDetachable()) {
            static bool logged = false;
            if (!logged) { logged = true; CU_LOGW("model: trackWatch refused: listeners cannot be detached on this build"); }
            return -1;
        }
        // Its first snapshot is taken now (handles, listeners), so its reads answer at once; later ones advance with
        // the refresh like the active track's. The project is walked again first: the track may have gone since the last
        // refresh, and nothing of a track no walk finds is read.
        TrackRec& r = it->second;
        cb::ListedTrack e;
        bool listed = false;
        if (!findLive(r.trackEvent, e, &listed) || trackHandleFor(e.trackEvent, e.track, /*assignNew=*/false) != t) return -1;
        listed = listed && r.listed;            // else trackInfo does not answer from the list, or stops at the next refresh
        // Off the list only its channel tells that a track is alive (captureWatched), so one without cannot be watched there.
        if (void* dev = cb::trackDeviceNode(e.track); !listed && (!isChannel(dev) || channelDying(dev))) return -1;
        TracksNext tn;
        TopbarPoll poll = beginTopbarPoll();
        TracksNext::Listed& l = tn.listed[t];
        l.track = e.track;
        l.device = cb::trackDeviceNode(e.track);
        if (!r.listed) r.info = readInfo(r, e.trackEvent, e.track, l.device);      // no walk of the Track List keeps it up to date
        l.info = r.info;
        tn.walked = true;
        Watched none;
        Watched w = captureWatched(t, none, g_snap.root, tn, poll);
        w.snap.trackName = r.info.name;
        const bool held = channelHeld(w.snap);
        w.life = tracks::lifeOf(listed, w.snap.channel != nullptr, held, held);
        if (w.life == tracks::Life::Gone) { endUnwatched(); markDirty(); return -1; }       // its channel took no listener
        g_watched[t] = std::move(w);
        CU_LOGI("model: track %llu \"%s\" watched by %s: channel %p, %zu slots", (unsigned long long)(uintptr_t)t,
                r.info.name.c_str(), owner.c_str(), g_watched[t].snap.channel, g_watched[t].snap.slots.size());
    }
    return g_watchCounts.add((uintptr_t)t, owner);
}

int insertSlotIndex(CuInsert i)
{
    auto* s = findInSnap(i);
    if (!s) return -1;
    if (s->modulator)   // its place in the Modulators folder (the snapshot keeps the folder's order)
        if (const Snapshot* sn = snapHolding(s)) return (int)(s - &sn->slots[sn->inserts]);
    return s->index;
}

int insertName(CuInsert i, char* buf, int cap)
{
    auto* s = findInSnap(i);
    return copyOut(s ? s->name : std::string(), buf, cap);
}

int insertBypassed(CuInsert i)
{
    auto* s = findInSnap(i);
    return (s && s->bypassed) ? 1 : 0;
}

int insertActive(CuInsert i)
{
    auto* s = findInSnap(i);
    return (s && s->active) ? 1 : 0;
}

// --- Class 2: Live-validated operations on live Cubase objects -----------------
void setInsertBypassed(CuInsert i, int on) { if (auto* s = find(i)) { cb::slotSetBypassed(s->slot, on != 0); markDirty(); } }
void setInsertActive(CuInsert i, int on) { if (auto* s = find(i)) { cb::slotSetActive(s->slot, on != 0); markDirty(); } }
void openInsertEditor(CuInsert i) { if (auto* s = find(i)) cb::effectOpenEditor(s->device); }
void* insertEditController(CuInsert i) { return ec(i); }

int insertOpenSelector(CuTrack t, int i)
{
    if (!onUiOrLog()) return -1;
    noteIfStale();
    const Snapshot* sn = nullptr;
    if (t && t == g_snap.trackHandle && channelStillLive()) sn = &g_snap;
    else if (const Watched* w = watchedOf(t); w && watchedStillLive(*w)) sn = &w->snap;
    if (!sn || i < 0 || i >= (int)sn->inserts) return -1;
    if (isEnding(sn->slots[i].handle)) return -1;
    int r = cb::slotToggleSelector(sn->slots[i].slot);
    if (r < 0) return -2;
    markDirty();
    return r;
}

// ---------------------------------------------------------------- track modulators
// A modulator is a SlotState of the channel's Modulators folder, after the inserts in Snapshot::slots: every CuInsert
// call works on it as on an insert. Remove and move are posted (they run when no mod code is on the stack, as Cubase's
// own card menu defers its remove), and are checked against Cubase first and again when they run.
namespace {
size_t modulatorN(const Snapshot& sn) { return sn.slots.size() - sn.inserts; }

// The committed snapshot that holds slot state `s` (the active track's or a watched one's).
const Snapshot* snapHolding(const SlotState* s)
{
    auto holds = [&](const Snapshot& sn) { return !sn.slots.empty() && s >= &sn.slots.front() && s <= &sn.slots.back(); };
    if (holds(g_snap)) return &g_snap;
    for (const auto& [t, w] : g_watched)
        if (holds(w.snap)) return &w.snap;
    return nullptr;
}

const SlotState* findModulator(CuInsert m)
{
    const SlotState* s = find(m);
    return s && s->modulator && s->slot && s->device ? s : nullptr;
}

// The posted remove of modulator `m`, still in `slot` with `device`; `why` names the caller in the log.
void removeLater(CuInsert m, void* slot, void* device, const char* why)
{
    postToUi([m, slot, device, why] {
        if (!g_running.load(std::memory_order_acquire)) return;
        callCore("modulator remove", [&] {
            const SlotState* now = findModulator(m);
            if (!now || now->slot != slot || now->device != device) {
                CU_LOGI("modulators: %s of modulator %llu dropped: it is gone or moved", why, (unsigned long long)(uintptr_t)m);
                return;
            }
            int r = cb::modulatorRemove(slot, /*checkOnly=*/false);
            CU_LOGI("modulators: %s of modulator %llu \"%s\": %s", why, (unsigned long long)(uintptr_t)m, now->name.c_str(),
                    r == 1 ? "removed" : r == 0 ? "refused by Cubase" : "failed");
            markDirty();
        });
    });
}
} // namespace

bool modulatorsAvailable() { return cb::modulatorsAvailable(); }

int modulatorCount(CuTrack t)
{
    noteIfStale();
    const Snapshot* sn = snapOf(t);
    return sn ? (int)modulatorN(*sn) : 0;
}

CuInsert modulatorAt(CuTrack t, int i)
{
    noteIfStale();
    const Snapshot* sn = snapOf(t);
    if (!sn || i < 0 || i >= (int)modulatorN(*sn)) return nullptr;
    return sn->slots[sn->inserts + i].handle;
}

int insertKind(CuInsert i)
{
    auto* s = findInSnap(i);
    return s ? (s->modulator ? CU_INSERT_KIND_MODULATOR : CU_INSERT_KIND_INSERT) : -1;
}

int modulatorOpenSelector(CuTrack t, int i)
{
    const Snapshot* sn = liveTrackSnap(t);
    if (!sn || i < 0 || i >= (int)modulatorN(*sn)) return -1;
    const SlotState& st = sn->slots[sn->inserts + i];
    if (isEnding(st.handle)) return -1;
    int r = cb::slotToggleSelector(st.slot, /*kind: modulators*/ 2);
    if (r < 0) return -2;
    markDirty();
    return r;
}

int modulatorRemove(CuInsert m)
{
    const SlotState* s = findModulator(m);
    if (!s || cb::modulatorRemove(s->slot, /*checkOnly=*/true) != 1) return -1;
    removeLater(m, s->slot, s->device, "remove");
    return 0;
}

int modulatorMove(CuInsert m, int to)
{
    const SlotState* s = findModulator(m);
    const Snapshot* sn = s ? snapHolding(s) : nullptr;
    if (!sn || to < 0 || to >= (int)modulatorN(*sn)) return -1;
    void* src = s->slot;
    void* dst = sn->slots[sn->inserts + to].slot;
    void* device = s->device;
    if (src == dst || cb::modulatorMove(src, dst, /*checkOnly=*/true) != 1) return -1;
    postToUi([m, src, dst, device, to] {
        if (!g_running.load(std::memory_order_acquire)) return;
        callCore("modulator move", [&] {
            const SlotState* now = findModulator(m);
            const Snapshot* nsn = now ? snapHolding(now) : nullptr;
            bool dstHeld = nsn && std::any_of(nsn->slots.begin() + nsn->inserts, nsn->slots.end(),
                                              [&](const SlotState& x) { return x.slot == dst; });
            if (!now || now->slot != src || now->device != device || !dstHeld) {
                CU_LOGI("modulators: move of modulator %llu dropped: it or its target slot changed", (unsigned long long)(uintptr_t)m);
                return;
            }
            int r = cb::modulatorMove(src, dst, /*checkOnly=*/false);
            CU_LOGI("modulators: move of modulator %llu \"%s\" to slot %d: %s", (unsigned long long)(uintptr_t)m, now->name.c_str(),
                    to + 1, r == 1 ? "accepted (Cubase moves it a moment later)" : r == 0 ? "refused by Cubase" : "failed");
            markDirty();
        });
    });
    return 0;
}

int modulatorsBypassAll(CuTrack t, int on)
{
    const Snapshot* sn = liveTrackSnap(t);
    if (!sn) return -1;
    for (size_t k = sn->inserts; k < sn->slots.size(); ++k) {
        const SlotState& st = sn->slots[k];
        if (st.handle && st.device && !isEnding(st.handle) && slotStillLive(st)) cb::slotSetBypassed(st.slot, on != 0);
    }
    markDirty();
    return 0;
}

int modulatorsRemoveAll(CuTrack t)
{
    const Snapshot* sn = liveTrackSnap(t);
    if (!sn) return -1;
    int n = 0;
    for (size_t k = sn->inserts; k < sn->slots.size(); ++k) {
        const SlotState& st = sn->slots[k];
        if (!st.handle || !st.device || isEnding(st.handle) || !slotStillLive(st)) continue;
        if (cb::modulatorRemove(st.slot, /*checkOnly=*/true) != 1) continue;
        removeLater(st.handle, st.slot, st.device, "remove all");
        ++n;
    }
    CU_LOGI("modulators: remove all on track %llu: %d posted", (unsigned long long)(uintptr_t)t, n);
    return 0;
}

int modulatorsOpenWindow(CuTrack t)
{
    const Snapshot* sn = liveTrackSnap(t);
    if (!sn || !sn->trackEvent || !g_modulators) return -1;
    // Cubase keeps the event: only one known alive now. The active track's comes from collectSelected in this refresh;
    // a watched track's only while the committed list shows it (hidden / collapsed / a failed walk: nothing of it is read).
    if (sn != &g_snap) {
        auto it = g_tracks.find(t);
        if (it == g_tracks.end() || !it->second.listed || g_listFailed || it->second.trackEvent != sn->trackEvent) {
            CU_LOGI("modulators: Modulators window for track %llu refused: the track is not listed now", (unsigned long long)(uintptr_t)t);
            return -1;
        }
    }
    void* w = cb::modulatorsOpenWindow(sn->root, sn->trackEvent);
    CU_LOGI("modulators: Modulators window for track %llu \"%s\": %s", (unsigned long long)(uintptr_t)t, sn->trackName.c_str(),
            w ? "open" : "failed");
    return w ? 0 : -1;
}

int trackModPanel(const std::string& owner, int id, CuTrack t, CuCanvas canvas, const CuRect* rect, const CuRect* clip, int flags)
{
    if (!onUiOrLog()) return -1;
    if (!rect) { topbar::trackModPanelClose(owner, id); return 0; }
    if (!clip || flags != 0) { topbar::trackModPanelClose(owner, id); return -1; }
    // As modulatorsOpenWindow: the track's event only while it is known alive (the active track, or a watched one the
    // committed list shows); Cubase's own pin rule then refuses a track without modulators (disabled, no mixer channel).
    const Snapshot* sn = g_modulators ? liveTrackSnap(t) : nullptr;
    bool ok = sn && sn->trackEvent && sn->root;
    if (ok && sn != &g_snap) {
        auto it = g_tracks.find(t);
        ok = it != g_tracks.end() && it->second.listed && !g_listFailed && it->second.trackEvent == sn->trackEvent;
    }
    if (!ok) { topbar::trackModPanelClose(owner, id); return -1; }
    return topbar::trackModPanelSet(owner, id, (void*)t, sn->root, sn->trackEvent, reinterpret_cast<Canvas*>(canvas), *rect, *clip);
}

int modulatorLearn(const std::string& owner, CuInsert m, int on)
{
    if (!onUiOrLog() || !cb::modulationLearnAvailable()) return -1;
    const SlotState* s = findModulator(m);
    int64_t dev = 0;
    if (!s || !cb::modulatorDeviceId(s->device, &dev)) return -1;
    // Cubase's learn source is keyed by the device id: no walk of the service's sources to answer a poll.
    cb::ModParam now{};
    int state = cb::modulationLearnState(&now);
    if (state < 0) return -1;
    bool fromM = state == 1 && now.device == dev;
    if (on < 0) return fromM ? 1 : 0;
    if (!on) {
        if (g_modLearn.on && g_modLearn.m == m) g_modLearn = {};
        if (!fromM) return 0;
        int r = cb::modulationLearnStop();
        CU_LOGI("modulation learn off: modulator %llu \"%s\", by %s (%d)", (unsigned long long)(uintptr_t)m, s->name.c_str(),
                owner.c_str(), r);
        return r;
    }
    if (owner.empty()) return -1;   // a learn a mod switched on ends with the mod
    cb::ModParam src = now;           // a learn already running from m becomes the caller's
    if (!fromM) {
        if (!cb::modulatorSource(s->device, &src)) return -1;   // a modulator without an output
        if (stopAnyModLearn("another modulator's learn switched on") != 0) return -1;
        // One touch would feed both learns: Cubase's track Quick Controls learn goes off first.
        endQcLearnsEverywhere("modulation learn switched on");
        if (cb::modulationLearnStart(src) != 0) {
            CU_LOGW("modulation learn on: modulator %llu \"%s\" failed", (unsigned long long)(uintptr_t)m, s->name.c_str());
            return -1;
        }
    }
    g_modLearn = { true, m, s->device, src, owner };
    CU_LOGI("modulation learn on: modulator %llu \"%s\" (output %d), by %s", (unsigned long long)(uintptr_t)m, s->name.c_str(),
            src.tag, owner.c_str());
    return 0;
}

int paramTouch(CuInsert i, uint32_t id)
{
    if (!onUiOrLog()) return -1;
    auto* s = find(i);
    auto* c = s ? static_cast<IEditController*>(cb::effectEditController(s->device)) : nullptr;
    auto* h = s ? static_cast<IComponentHandler*>(cb::effectComponentHandler(s->device)) : nullptr;
    if (!c || !h) return -1;
    // A gesture open on the parameter (any mod's) is a touch already: a second begin inside it would nest.
    for (const auto& [k, e] : g_edits)
        if (std::get<0>(k) == i && std::get<1>(k) == id) return -1;
    bool known = false;
    ParameterInfo pi{};
    for (int32 k = 0, n = c->getParameterCount(); k < n && !known; ++k)
        known = c->getParameterInfo(k, pi) == kResultOk && pi.id == id;
    if (!known) return -1;
    // Not noted as the mod's own edit (qc::beginOwnEdit): a touch is meant for every learn, the calling mod's own too.
    h->beginEdit(id);
    h->endEdit(id);
    CU_LOGD("model: param touch insert %llu param %u", (unsigned long long)(uintptr_t)i, id);
    return 0;
}

// ---------------------------------------------------------------- modulation connections
namespace {
void announceModConnections()
{
    g_modConnQueued.store(false, std::memory_order_release);
    if (!g_running.load(std::memory_order_acquire) || !g_modConnDirty.exchange(false, std::memory_order_acq_rel)) return;
    broadcastOptIn(g_modConnOwners, CU_EVENT_MODULATIONS_CHANGED);
}

// Cubase's IListener: UI thread, its service lock held. Nothing of Cubase's is called from here.
void onModConnChanged()
{
    g_modConnDirty.store(true, std::memory_order_release);
    if (!g_running.load(std::memory_order_acquire) || g_modConnQueued.exchange(true, std::memory_order_acq_rel)) return;
    postToUi([] { callCore("modulations changed", [] { announceModConnections(); }); });
}

// A mod that calls one of the connection functions gets CU_EVENT_MODULATIONS_CHANGED; the first one turns the listener on.
bool modConnUser(const std::string& owner)
{
    if (!onUiOrLog() || !cb::modConnectionsAvailable()) return false;
    if (!owner.empty()) g_modConnOwners.insert(owner);
    cb::modConnListen(onModConnChanged);
    return true;
}

int64_t liveDeviceId(const SlotState* s)
{
    int64_t id = 0;
    return s && s->device && cb::modulatorDeviceId(s->device, &id) ? id : 0;
}

// Every live slot of the active and watched tracks, with Cubase's runtime device id (read now: ids change on load,
// undo and replace).
std::vector<std::pair<int64_t, const SlotState*>> liveDeviceIds()
{
    std::vector<std::pair<int64_t, const SlotState*>> out;
    auto add = [&](const Snapshot& sn) {
        for (const auto& sl : sn.slots) {
            if (!sl.handle || !sl.device || isEnding(sl.handle) || !slotStillLive(sl)) continue;
            if (int64_t id = liveDeviceId(&sl)) out.emplace_back(id, &sl);
        }
    };
    if (channelStillLive()) add(g_snap);
    for (const auto& [t, w] : g_watched)
        if (watchedStillLive(w)) add(w.snap);
    return out;
}

const SlotState* slotOfDevice(const std::vector<std::pair<int64_t, const SlotState*>>& ids, int64_t id)
{
    for (const auto& [d, s] : ids)
        if (d == id) return s;
    return nullptr;
}

void fillConnection(CuModConnection& c, const cb::ModConnRec& r, CuInsert modulator, int output,
                    const std::vector<std::pair<int64_t, const SlotState*>>& ids)
{
    int base = cb::vstParamTagBase();
    const SlotState* t = slotOfDevice(ids, r.target.device);
    c.output = output;
    c.modulator = modulator;
    c.target = t ? t->handle : nullptr;
    c.targetKey = (uint64_t)r.target.device;
    c.tag = (uint32_t)r.target.tag;
    if (r.target.tag >= base) { c.paramId = (uint32_t)(r.target.tag - base); c.flags |= CU_MOD_VST_PARAM; }
    c.depth = r.depth;
    c.polarity = r.polarity;
    c.active = r.active ? 1 : 0;
}

bool vstTag(uint32_t paramId, int32_t& tag)
{
    int base = cb::vstParamTagBase();
    if (base <= 0 || paramId > (uint32_t)(INT32_MAX - base)) return false;
    tag = (int32_t)(paramId + (uint32_t)base);
    return true;
}

// The connection `c` names, as Cubase holds it now; false = none (or its modulator / output is gone).
bool locateConnection(const CuModConnection* c, cb::ModConnRec& out)
{
    if (!c) return false;
    const SlotState* m = findModulator(c->modulator);
    std::vector<cb::ModParam> sources;
    if (!m || !cb::modulatorSources(m->device, sources) || c->output < 0 || c->output >= (int)sources.size()) return false;
    int64_t target = 0;
    if (c->target) {
        target = liveDeviceId(find(c->target));
        if (!target) return false;
    } else {
        target = (int64_t)c->targetKey;
    }
    std::vector<cb::ModConnRec> list;
    if (!cb::modConnectionsOf(&sources[c->output], 0, list)) return false;
    for (const auto& r : list) {
        if (r.target.device == target && r.target.tag == (int32_t)c->tag) { out = r; return true; }
    }
    return false;
}

int connectResult(int r)
{
    switch (r) {
    case 6: return CU_MOD_OK;
    case 1: return CU_MOD_EXISTS;
    case 2: return CU_MOD_OTHER_TRACK;
    case 3: return CU_MOD_NOT_MODULATABLE;
    case 5: return CU_MOD_TARGET_IS_MODULATOR;
    default: return CU_MOD_ERR;
    }
}
} // namespace

int modulationList(const std::string& owner, CuInsert i, CuModConnection* out, int cap)
{
    if (!modConnUser(owner)) return -1;
    const SlotState* s = find(i);
    if (!s || !s->device) return -1;
    uint32_t stride = out && cap > 0 ? out[0].structSize : 0;
    if (out && cap > 0 && (stride < offsetof(CuModConnection, depth) || stride > 4096)) return -1;   // unset / garbage: nothing written
    auto ids = liveDeviceIds();
    std::map<int64_t, std::vector<cb::ModParam>> sourcesOf;   // per modulator device, read once per call
    std::vector<CuModConnection> all;
    auto add = [&](const std::vector<cb::ModConnRec>& list, CuInsert modulator, int output, bool fromTarget) {
        for (const auto& r : list) {
            CuModConnection c;
            memset(&c, 0, sizeof c);
            CuInsert mod = modulator;
            int outIdx = output;
            if (fromTarget) {   // the modulator and which of its outputs, from the source id
                const SlotState* ms = slotOfDevice(ids, r.source.device);
                mod = ms && ms->modulator ? ms->handle : nullptr;
                outIdx = 0;
                if (ms && !sourcesOf.count(r.source.device)) cb::modulatorSources(ms->device, sourcesOf[r.source.device]);
                if (ms)
                    for (size_t k = 0, n = sourcesOf[r.source.device].size(); k < n; ++k)
                        if (sourcesOf[r.source.device][k].tag == r.source.tag) outIdx = (int)k;
            }
            fillConnection(c, r, mod, outIdx, ids);
            all.push_back(c);
        }
    };
    if (s->modulator) {
        std::vector<cb::ModParam> sources;
        if (!cb::modulatorSources(s->device, sources)) return -1;
        for (size_t k = 0; k < sources.size(); ++k) {
            std::vector<cb::ModConnRec> list;
            if (!cb::modConnectionsOf(&sources[k], 0, list)) return -1;
            add(list, i, (int)k, false);
        }
    } else {
        int64_t id = liveDeviceId(s);
        std::vector<cb::ModConnRec> list;
        if (!id || !cb::modConnectionsOf(nullptr, id, list)) return -1;
        add(list, nullptr, 0, true);
    }
    int n = std::min((int)all.size(), out ? cap : 0);
    for (int k = 0; k < n; ++k) {
        all[k].structSize = stride;
        memcpy((char*)out + (size_t)k * stride, &all[k], std::min<size_t>(stride, sizeof(CuModConnection)));
    }
    return (int)all.size();
}

int modulatorOutputs(const std::string& owner, CuInsert m, uint32_t* paramIds, int cap)
{
    if (!modConnUser(owner)) return -1;
    const SlotState* s = findModulator(m);
    std::vector<cb::ModParam> sources;
    if (!s || !cb::modulatorSources(s->device, sources)) return -1;
    int base = cb::vstParamTagBase();
    for (int k = 0; paramIds && k < cap && k < (int)sources.size(); ++k)
        paramIds[k] = sources[k].tag >= base ? (uint32_t)(sources[k].tag - base) : 0xFFFFFFFFu;
    return (int)sources.size();
}

int modulationConnect(const std::string& owner, CuInsert m, int output, CuInsert target, uint32_t paramId, int checkOnly)
{
    if (!modConnUser(owner)) return CU_MOD_ERR;
    const SlotState* ms = findModulator(m);
    std::vector<cb::ModParam> sources;
    if (!ms || !cb::modulatorSources(ms->device, sources) || output < 0 || output >= (int)sources.size()) return CU_MOD_ERR;
    cb::ModParam tgt{ liveDeviceId(find(target)), 0, 0 };
    if (!tgt.device || !vstTag(paramId, tgt.tag)) return CU_MOD_ERR;
    int r = connectResult(cb::modConnect(sources[output], tgt, checkOnly != 0));
    if (!checkOnly)
        CU_LOGI("modulations: connect modulator %llu \"%s\" output %d -> insert %llu param %u, by %s: %d",
                (unsigned long long)(uintptr_t)m, ms->name.c_str(), output, (unsigned long long)(uintptr_t)target, paramId,
                owner.c_str(), r);
    return r;
}

int modulationSet(const std::string& owner, const CuModConnection* c, uint32_t fields)
{
    if (!modConnUser(owner) || !c || !fields || (fields & ~(uint32_t)(CU_MOD_SET_DEPTH | CU_MOD_SET_POLARITY | CU_MOD_SET_ACTIVE)))
        return -1;
    if ((fields & CU_MOD_SET_DEPTH) && !(c->depth >= -1.0 && c->depth <= 1.0)) return -1;   // NaN too
    if ((fields & CU_MOD_SET_POLARITY) && c->polarity != CU_MOD_BIPOLAR && c->polarity != CU_MOD_UNIPOLAR) return -1;
    cb::ModConnRec r{};
    if (!locateConnection(c, r)) return -1;
    if (fields == CU_MOD_SET_ACTIVE) {   // as the connection's own switch does
        if (!cb::modActivateConnection(r.source, r.target, c->active != 0)) return -1;
    } else {
        if (fields & CU_MOD_SET_DEPTH) r.depth = c->depth;
        if (fields & CU_MOD_SET_POLARITY) r.polarity = c->polarity;
        if (fields & CU_MOD_SET_ACTIVE) r.active = c->active != 0;
        if (!cb::modUpdateConnection(r)) return -1;
    }
    cb::ModConnRec now{};
    bool ok = locateConnection(c, now) && (!(fields & CU_MOD_SET_DEPTH) || now.depth == c->depth) &&
              (!(fields & CU_MOD_SET_POLARITY) || now.polarity == c->polarity) &&
              (!(fields & CU_MOD_SET_ACTIVE) || now.active == (c->active != 0));
    CU_LOGD("modulations: set fields %u on modulator %llu output %d -> tag %u, by %s: %s", fields,
            (unsigned long long)(uintptr_t)c->modulator, c->output, c->tag, owner.c_str(), ok ? "done" : "not taken");
    return ok ? 0 : -1;
}

int modulationRemove(const std::string& owner, const CuModConnection* c)
{
    if (!modConnUser(owner)) return -1;
    cb::ModConnRec r{};
    if (!locateConnection(c, r) || !cb::modRemoveConnection(r.source, r.target)) return -1;
    bool gone = !locateConnection(c, r);
    CU_LOGI("modulations: remove modulator %llu output %d -> tag %u, by %s: %s", (unsigned long long)(uintptr_t)c->modulator,
            c->output, c->tag, owner.c_str(), gone ? "removed" : "still there");
    return gone ? 0 : -1;
}

int modulationRetarget(const std::string& owner, const CuModConnection* c, CuInsert target, uint32_t paramId)
{
    if (!modConnUser(owner)) return CU_MOD_ERR;
    cb::ModConnRec old{};
    if (!locateConnection(c, old)) return CU_MOD_ERR;
    cb::ModParam tgt{ liveDeviceId(find(target)), 0, 0 };
    if (!tgt.device || !vstTag(paramId, tgt.tag)) return CU_MOD_ERR;
    // Cubase has no checked retarget (its updateConnectionTargetID trusts the caller): asked first, then made anew with
    // the old settings, then the old one goes.
    int r = connectResult(cb::modConnect(old.source, tgt, true));
    if (r != CU_MOD_OK) return r;
    r = connectResult(cb::modConnect(old.source, tgt, false));
    if (r != CU_MOD_OK) return r;
    cb::ModConnRec moved = old;
    moved.target = tgt;
    // Either step failing leaves things as they were: the new connection goes again, the old one stays.
    bool kept = cb::modUpdateConnection(moved);
    bool removed = kept && cb::modRemoveConnection(old.source, old.target);
    if (!removed) cb::modRemoveConnection(old.source, tgt);
    CU_LOGI("modulations: retarget modulator %llu output %d tag %u -> insert %llu param %u, by %s: %s",
            (unsigned long long)(uintptr_t)c->modulator, c->output, c->tag, (unsigned long long)(uintptr_t)target, paramId,
            owner.c_str(), removed ? "moved" : kept ? "old one not removed: undone" : "settings not taken: undone");
    return removed ? CU_MOD_OK : CU_MOD_ERR;
}

int paramRootValue(const std::string& owner, CuInsert i, uint32_t id, double* out)
{
    if (!modConnUser(owner) || !out) return -1;
    const SlotState* s = find(i);
    cb::ModParam p{ liveDeviceId(s), 0, 0 };
    if (!p.device || !vstTag(id, p.tag)) return -1;
    return modulated_setting::read(s->device, p, out);
}

int  insertEditorShown(CuInsert i) { auto* s = find(i); return s && cb::effectEditorShown(s->device) ? 1 : 0; }
void showInsertEditor(CuInsert i, int show) { if (auto* s = find(i)) cb::effectShowEditor(s->device, show != 0); }
void* slotOfInsert(CuInsert i) { auto* s = find(i); return s ? s->slot : nullptr; }

bool resolveInsert(CuInsert i, void** slotOut, void** effectOut)
{
    auto* s = find(i);
    if (!s || !s->slot || !s->device) {
        if (slotOut) *slotOut = nullptr;
        if (effectOut) *effectOut = nullptr;
        return false;
    }
    if (slotOut) *slotOut = s->slot;
    if (effectOut) *effectOut = s->device;
    return true;
}

// ---------------------------------------------------------------- plug-in top-bar controls
static Canvas* asCanvas(CuCanvas c) { return reinterpret_cast<Canvas*>(c); }
static bool isEffectLive(void* effect) { return onUiThread() && findLiveByDevice(effect) != nullptr; }

int insertTopbarState(CuInsert i, CuInsertTopbarState* out)
{
    if (!out) return -1;
    if (!onUiThread()) { zeroTopbarStateOut(out); return -1; }
    markTopbarUsed();
    auto* s = find(i);
    if (!s) {
        zeroTopbarStateOut(out);
        return -1;
    }
    return topbar::readState(s->device, out) ? 0 : -1;
}

void setInsertReadEnabled(CuInsert i, int on)
{
    if (!onUiThread()) return;
    markTopbarUsed();
    if (auto* s = find(i)) { topbar::setReadEnabled(s->device, on != 0); scheduleTopbarRefresh(); }
}

void setInsertWriteEnabled(CuInsert i, int on)
{
    if (!onUiThread()) return;
    markTopbarUsed();
    if (auto* s = find(i)) { topbar::setWriteEnabled(s->device, on != 0); scheduleTopbarRefresh(); }
}

void setInsertAB(CuInsert i, int isB)
{
    if (!onUiThread()) return;
    markTopbarUsed();
    if (auto* s = find(i)) { topbar::setAB(s->device, isB != 0); scheduleTopbarRefresh(); }
}

void insertCopyAB(CuInsert i)
{
    if (!onUiThread()) return;
    markTopbarUsed();
    if (auto* s = find(i)) { topbar::copyAB(s->device); scheduleTopbarRefresh(); }
}

void setInsertSidechainActive(CuInsert i, int on)
{
    if (!onUiThread()) return;
    markTopbarUsed();
    if (auto* s = find(i)) { topbar::setSidechainActive(s->device, on != 0); scheduleTopbarRefresh(); }
}

int insertOpenSidechainSetup(CuInsert i, CuCanvas canvas, const CuPoint* anchor)
{
    if (!onUiThread()) return -1;
    markTopbarUsed();
    auto* s = find(i);
    if (!s) return -1;
    int r = topbar::openSidechainSetup(s->device, asCanvas(canvas), anchor);
    scheduleTopbarRefresh();
    return r;
}

int insertPresetName(CuInsert i, char* buf, int cap)
{
    if (!onUiThread()) return copyOut({}, buf, cap);
    markTopbarUsed();
    auto* s = find(i);
    return copyOut(s ? topbar::presetName(s->device) : std::string(), buf, cap);
}

int insertStepPreset(CuInsert i, int delta)
{
    if (!onUiThread()) return -1;
    markTopbarUsed();
    auto* s = find(i);
    if (!s) return -1;
    int r = topbar::stepPreset(s->device, delta);
    scheduleTopbarRefresh();
    return r;
}

int insertOpenPresetBrowser(CuInsert i, CuCanvas canvas, const CuPoint* anchor)
{
    if (!onUiThread()) return -1;
    markTopbarUsed();
    auto* s = find(i);
    if (!s) return -1;
    int r = topbar::openPresetBrowser(s->device, asCanvas(canvas), anchor, &isEffectLive);
    scheduleTopbarRefresh();
    return r;
}

int insertOpenPresetMenu(CuInsert i, CuCanvas canvas, const CuPoint* anchor)
{
    if (!onUiThread()) return -1;
    markTopbarUsed();
    auto* s = find(i);
    if (!s) return -1;
    int r = topbar::openPresetMenu(s->device, asCanvas(canvas), anchor, &isEffectLive);
    scheduleTopbarRefresh();
    return r;
}

int insertOpenFunctionsMenu(CuInsert i, CuCanvas canvas, const CuPoint* anchor)
{
    if (!onUiThread()) return -1;
    markTopbarUsed();
    auto* s = find(i);
    if (!s) return -1;
    int r = topbar::openFunctionsMenu(s->device, asCanvas(canvas), anchor);
    scheduleTopbarRefresh();
    return r;
}

int insertToggleModulations(const std::string& owner, CuInsert i, CuCanvas canvas, const CuPoint* anchor)
{
    if (!onUiThread()) return -1;
    markTopbarUsed();
    auto* s = find(i);
    if (!s) return -1;
    int r = topbar::toggleModulations(owner, s->device, asCanvas(canvas), anchor);
    scheduleTopbarRefresh();
    return r;
}

int insertModDrawerSet(const std::string& owner, CuInsert i, CuCanvas canvas, const CuRect* rect, const CuRect* clip)
{
    if (!onUiThread() || !rect || !clip) return -1;
    auto* s = find(i);
    if (!s) return -1;
    return topbar::modDrawerSet(owner, s->device, asCanvas(canvas), *rect, *clip);
}

void insertModDrawerClose(const std::string& owner, CuInsert i)
{
    if (!onUiThread()) return;
    if (auto* s = find(i)) topbar::modDrawerClose(owner, s->device);
}

int insertModDrawerOpen(const std::string& owner, CuInsert i)
{
    if (!onUiThread()) return 0;
    auto* s = find(i);
    return s && topbar::modDrawerOpen(owner, s->device) ? 1 : 0;
}

int insertToggleQuickControls(const std::string& owner, CuInsert i, CuCanvas canvas, const CuPoint* anchor)
{
    if (!onUiThread()) return -1;
    markTopbarUsed();
    auto* s = find(i);
    if (!s) return -1;
    int r = topbar::toggleQuickControls(owner, s->device, asCanvas(canvas), anchor);
    scheduleTopbarRefresh();
    return r;
}

int setInsertQcFocusLock(CuInsert i, int locked)
{
    if (!onUiThread()) return -1;
    markTopbarUsed();
    auto* s = find(i);
    if (!s) return -1;
    int r = topbar::setQcFocusLock(s->device, locked != 0);
    scheduleTopbarRefresh();
    return r;
}

int insertOpenQcFocusLockMenu(CuInsert i, CuCanvas canvas, const CuPoint* anchor)
{
    if (!onUiThread()) return -1;
    markTopbarUsed();
    auto* s = find(i);
    if (!s) return -1;
    int r = topbar::openQcFocusLockMenu(s->device, asCanvas(canvas), anchor, &isEffectLive);
    scheduleTopbarRefresh();
    return r;
}

int insertQcFocusLockedName(CuInsert i, char* buf, int cap)
{
    if (!onUiThread()) return copyOut({}, buf, cap);
    markTopbarUsed();
    auto* s = find(i);
    return copyOut(s ? topbar::qcFocusLockedName(s->device) : std::string(), buf, cap);
}

// ---------------------------------------------------------------- Quick Controls
// Every call resolves the insert and its QC node again (qc.cpp); nothing of Cubase's is kept between calls.
int insertQcRead(CuInsert i, CuQcSlot* out, int cap, int* flags)
{
    if (flags) *flags = 0;
    if (!out || cap <= 0 || !onUiThread()) return -1;
    auto* s = find(i);
    return s ? qc::read(s->device, out, cap, flags) : -1;
}

int insertQcAssign(CuInsert i, int slot, uint32_t paramId)
{
    if (!onUiThread()) return -1;
    auto* s = find(i);
    return s ? qc::assign(s->device, slot, paramId) : -1;
}

int insertQcClear(CuInsert i, int slot)
{
    if (!onUiThread()) return -1;
    auto* s = find(i);
    return s ? qc::clear(s->device, slot) : -1;
}

int insertQcGetDefaults(CuInsert i)
{
    if (!onUiThread()) return -1;
    auto* s = find(i);
    return s ? qc::getDefaults(s->device) : -1;
}

int insertQcRemoveAll(CuInsert i)
{
    if (!onUiThread()) return -1;
    auto* s = find(i);
    return s ? qc::removeAll(s->device) : -1;
}

int insertQcLearn(const std::string& owner, CuInsert i, int on)
{
    if (!onUiThread()) return -1;
    if (!on) {
        qc::learnStop(i, owner, "stopped by the mod");   // also for an insert that is already leaving
        return 0;
    }
    auto* s = find(i);
    return s ? qc::learnStart(s->device, i, owner) : -1;
}

int insertQcLearnPoll(const std::string& owner, CuInsert i, uint32_t* paramId)
{
    if (!onUiThread()) return -1;
    auto* s = find(i);
    if (!s) { qc::learnStopAll(i, "insert not live"); return -1; }
    return qc::learnPoll(i, owner, paramId);
}

// ---------------------------------------------------------------- track Quick Controls
// The track's own 8 (the Inspector's), for the active track or a watched one: every call resolves the track's live
// channel and its QC node again (qc.cpp). A mod that calls one of these is polled for CU_EVENT_TRACK_QC_CHANGED.
namespace {
void noteQcUser(const std::string& owner)
{
    if (!owner.empty() && g_qcOwners.insert(owner).second) markDirty();   // its first poll reads every track
}
} // namespace

int trackQcRead(const std::string& owner, CuTrack t, CuTrackQcSlot* out, int cap, int* flags)
{
    if (flags) *flags = 0;
    if (!onUiOrLog() || !out || cap <= 0) return -1;
    const Snapshot* sn = liveTrackSnap(t);
    noteQcUser(owner);
    return sn ? qc::trackRead(sn->channel, sn->trackName, liveInserts(*sn), out, cap, flags) : -1;
}

int trackQcAssign(const std::string& owner, CuTrack t, int slot, CuInsert i, uint32_t paramId)
{
    if (!onUiOrLog()) return -1;
    const Snapshot* sn = liveTrackSnap(t);
    noteQcUser(owner);
    if (!sn || !i) return -1;
    // Only an insert of this track (Cubase itself would store any parameter, with an absolute path).
    auto s = std::find_if(sn->slots.begin(), sn->slots.end(), [&](const SlotState& x) { return x.handle == i; });
    if (s == sn->slots.end() || !s->device || isEnding(i) || !slotStillLive(*s)) return -1;
    endQcEditsOn(t, slot);
    return qc::trackAssign(sn->channel, slot, s->device, paramId);
}

int trackQcClear(const std::string& owner, CuTrack t, int slot)
{
    if (!onUiOrLog()) return -1;
    const Snapshot* sn = liveTrackSnap(t);
    noteQcUser(owner);
    if (!sn) return -1;
    endQcEditsOn(t, slot);
    return qc::trackClear(sn->channel, slot);
}

int trackQcEdit(const std::string& owner, CuTrack t, int slot, int phase, double normalized)
{
    if (!onUiOrLog() || owner.empty()) return -1;   // a gesture belongs to a mod: it ends when the mod goes
    noteQcUser(owner);
    QcEditKey key{ t, slot, owner };
    auto it = g_qcEdits.find(key);
    if (phase == CU_QC_EDIT_END) {
        if (it == g_qcEdits.end()) return -1;
        QcEdit e = it->second;
        g_qcEdits.erase(it);
        return endQcEdit(key, e);
    }
    const Snapshot* sn = liveTrackSnap(t);
    if (!sn) return -1;
    if (phase == CU_QC_EDIT_PERFORM) {
        if (it == g_qcEdits.end() || it->second.channelId != sn->channelId) return -1;   // only inside a gesture
        return qc::trackEditPerform(sn->channel, slot, it->second.dest, normalized);
    }
    if (phase != CU_QC_EDIT_BEGIN) return -1;
    if (it != g_qcEdits.end()) {
        if (it->second.channelId == sn->channelId) return 0;   // already open
        g_qcEdits.erase(it);                                  // began on a channel the track no longer has: gone with it
    }
    void* dest = nullptr;
    if (qc::trackEditBegin(sn->channel, slot, owner, &dest) != 0) return -1;
    g_qcEdits[key] = { sn->channel, sn->channelId, dest };
    return 0;
}

int trackQcLearn(const std::string& owner, CuTrack t, int slot, int on)
{
    if (!onUiOrLog() || owner.empty()) return -1;   // learn a mod switched on ends with the mod
    noteQcUser(owner);
    const Snapshot* sn = liveTrackSnap(t);
    if (!sn) return -1;
    if (!on) {
        int r = qc::trackLearn(sn->channel, -1, false);
        g_qcLearns.dropChannel((uintptr_t)sn->channelId);
        CU_LOGI("track qc learn off: track %llu, by %s (%d)", (unsigned long long)(uintptr_t)t, owner.c_str(), r);
        return r;
    }
    // One touch would feed both learns: a running modulation learn (whoever started it) goes off first.
    if (cb::modulationLearnAvailable()) stopAnyModLearn("track Quick Controls learn switched on");
    if (qc::trackLearn(sn->channel, slot, true) != 0) return -1;
    g_qcLearns.start((uintptr_t)t, (uintptr_t)sn->channelId, owner);
    CU_LOGI("track qc learn on: track %llu slot %d, by %s", (unsigned long long)(uintptr_t)t, slot + 1, owner.c_str());
    return 0;
}

int trackQcHeader(const std::string& owner, CuTrack t, const char* name, int32_t set, int32_t* value)
{
    if (!onUiOrLog()) return -1;
    tracks::QcHeaderVerdict why = tracks::qcHeaderCheck(name, set != 0, value && set ? *value : 1);
    if (why != tracks::QcHeaderVerdict::Ok || !value) {
        static const char* const kWhy[] = { "ok", "unknown name", "read-only name", "write-only name", "value not allowed" };
        CU_LOGW("track qc header: '%s' %s refused (%s), by %s", name ? name : "(null)", set ? "write" : "read",
                value ? kWhy[(int)why] : "no value pointer", owner.c_str());
        return -1;
    }
    noteQcUser(owner);
    const Snapshot* sn = liveTrackSnap(t);
    if (!sn) return -1;
    if (set && std::strcmp(name, "resetToDefault") == 0) {
        // Every slot is assigned anew: gestures end first, but only when the reset will run (qc.cpp refuses it without factory QCs).
        int32_t sup = 0;
        if (qc::trackHeader(sn->channel, "supportSetDefaultFactoryQC", 0, &sup) == 0 && sup == 1) endQcEditsOn(t, CU_TRACK_QC_ALL);
    }
    int32_t asked = set ? *value : 0;
    int r = qc::trackHeader(sn->channel, name, set, value);
    if (set) CU_LOGI("track qc header: %s = %d on track %llu (%s, reads %d), by %s", name, (int)asked, (unsigned long long)(uintptr_t)t,
                     r == 0 ? "ok" : "refused", r == 0 ? (int)*value : -1, owner.c_str());
    return r;
}

int paramCount(CuInsert i) { auto* c = ec(i); return c ? c->getParameterCount() : 0; }

namespace {
std::string paramCallerOwner(void* retAddr)
{
    if (!onUiThread()) return {};
    if (!currentOwner().empty()) return currentOwner();
    HMODULE m = nullptr;
    if (retAddr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      static_cast<LPCWSTR>(retAddr), &m) && m) {
        for (const auto& mod : mods())
            if (mod.module == m) return mod.id;
    }
    return {};
}
} // namespace

int paramInfo(CuInsert i, int index, CuParamInfo* out)
{
    if (index == CU_PARAM_GENERATION && !out) {
        if (!onUiOrLog()) return -1;
        std::string owner = paramCallerOwner(_ReturnAddress());
        if (!owner.empty()) g_paramOwners.insert(owner);
        auto* s = find(i);
        if (!s || !s->device) return -1;
        auto it = g_paramGen.find(i);
        return it != g_paramGen.end() ? it->second : 1;
    }
    auto* c = ec(i);
    if (!c || !out) return -1;
    ParameterInfo pi{};
    if (c->getParameterInfo(index, pi) != kResultOk) return -1;
    memset(out, 0, sizeof *out);
    out->id = pi.id;
    copyOut(u8(pi.title), out->title, sizeof out->title);
    copyOut(u8(pi.shortTitle), out->shortTitle, sizeof out->shortTitle);
    copyOut(u8(pi.units), out->units, sizeof out->units);
    out->stepCount = pi.stepCount;
    out->defaultNormalized = pi.defaultNormalizedValue;
    out->flags = pi.flags;
    return 0;
}

double paramGet(CuInsert i, uint32_t id) { auto* c = ec(i); return c ? c->getParamNormalized(id) : 0.0; }

int paramToString(CuInsert i, uint32_t id, double v, char* buf, int cap)
{
    auto* c = ec(i);
    String128 s{};
    if (!c || c->getParamStringByValue(id, v, s) != kResultOk) return copyOut({}, buf, cap);
    return copyOut(u8(s), buf, cap);
}

void paramBeginEdit(CuInsert i, uint32_t id)
{
    if (!onUiOrLog()) return;
    EditKey key{ i, id, currentOwner() };
    if (g_edits.count(key)) return;            // already open
    auto* s = find(i);
    void* ctrl = s ? cb::effectEditController(s->device) : nullptr;
    if (!ctrl) return;
    qc::beginOwnEdit(s->device, currentOwner(), id);
    g_edits[key] = { s->device, ctrl };
}

void paramPerformEdit(CuInsert i, uint32_t id, double v)
{
    auto* s = find(i);
    if (!s) return;
    auto* c = static_cast<IEditController*>(cb::effectEditController(s->device));
    auto* h = static_cast<IComponentHandler*>(cb::effectComponentHandler(s->device));
    if (!c || !h) return;
    v = std::clamp(v, 0.0, 1.0);
    c->setParamNormalized(id, v);   // keep controller + plugin GUI in sync
    h->performEdit(id, v);          // processor, automation write, history
    modulated_setting::performed(s->device, id, v);
}

void paramEndEdit(CuInsert i, uint32_t id)
{
    if (!onUiOrLog()) return;
    auto it = g_edits.find(EditKey{ i, id, currentOwner() });
    if (it == g_edits.end()) return;
    endEdit(it->first, it->second);
    g_edits.erase(it);
}

void announceInsertsChanged()
{
    g_announceInserts = true;
    markDirty();
}

void insertEnding(CuInsert i)
{
    if (!i) return;
    std::lock_guard<LoaderMutex> lock(g_endingMx);
    g_ending[i] = g_refreshSeq.load(std::memory_order_acquire);
}

int subscribe(CuEventFn fn, void* user, const std::string& owner)
{
    if (!fn) return 0;
    g_subs.push_back({ g_nextToken, fn, user, owner });
    return g_nextToken++;
}

void unsubscribeOwner(const std::string& owner)
{
    g_subs.erase(std::remove_if(g_subs.begin(), g_subs.end(), [&](const Sub& s) { return s.owner == owner; }), g_subs.end());
    g_topbarOwners.erase(owner);
    g_paramOwners.erase(owner);
    // Its track Quick Controls learn ends (Cubase's learn goes off unless another mod's is on the same track).
    g_qcOwners.erase(owner);
    for (uintptr_t id : g_qcLearns.dropOwner(owner)) qcLearnOff(id, "mod unloaded");
    if (g_modLearn.on && g_modLearn.owner == owner) endModLearn("mod unloaded");
    g_modConnOwners.erase(owner);
    // Its tracks are no longer watched for it (mod unload); a track no mod watches any more drops its snapshot.
    g_trackOwners.erase(owner);
    bool unwatched = false;
    for (uintptr_t t : g_watchCounts.dropOwner(owner)) {
        if (g_watched.erase(reinterpret_cast<CuTrack>(t))) {
            CU_LOGI("model: track %llu no longer watched (%s unloaded)", (unsigned long long)t, owner.c_str());
            unwatched = true;
        }
        markDirty();
    }
    if (unwatched) endUnwatched();
    if (g_subs.empty()) g_topbarOwners.clear();
    if (!topbarPollingWanted()) {
        g_topbarPrimed = false;
        g_topbarMutationPending = false;
    }
}

void unsubscribe(int token)
{
    std::string removedOwner;
    for (const auto& s : g_subs) if (s.token == token) { removedOwner = s.owner; break; }
    g_subs.erase(std::remove_if(g_subs.begin(), g_subs.end(), [&](const Sub& s) { return s.token == token; }), g_subs.end());
    if (!removedOwner.empty()) {
        bool stillSub = std::any_of(g_subs.begin(), g_subs.end(), [&](const Sub& s) { return s.owner == removedOwner; });
        if (!stillSub) {
            g_topbarOwners.erase(removedOwner);
            g_paramOwners.erase(removedOwner);
        }
    }
    if (g_subs.empty()) {
        g_topbarOwners.clear();
        g_paramOwners.clear();
    }
    if (!topbarPollingWanted()) {
        g_topbarPrimed = false;
        g_topbarMutationPending = false;
    }
}

namespace {
// CU_EVENT_TRACKS_CHANGED goes to the mods that use the track API, CU_EVENT_TRACK_QC_CHANGED to those that use the track
// Quick Controls (a mod built before them never sees the value).
void broadcastOptIn(const std::set<std::string>& owners, CuEvent ev)
{
    auto copy = g_subs;
    for (auto& s : copy) {
        if (!owners.count(s.owner)) continue;
        bool still = std::any_of(g_subs.begin(), g_subs.end(), [&](const Sub& x) { return x.token == s.token; });
        if (!still) continue;
        callMod(s.owner, "event", [&] { s.fn(s.user, ev); });
    }
}
} // namespace

void notifyOwner(const std::string& owner, CuEvent ev) { broadcastOptIn({ owner }, ev); }

void broadcast(CuEvent ev)
{
    auto copy = g_subs;   // handlers may (un)subscribe
    for (auto& s : copy) {
        bool still = std::any_of(g_subs.begin(), g_subs.end(), [&](const Sub& x) { return x.token == s.token; });
        if (!still) continue;
        callMod(s.owner, "event", [&] { s.fn(s.user, ev); });   // the copy lives for the whole call
    }
}

bool restartHooked() { return g_restartHooked; }

void setRestartPreListener(void (*fn)(void* effect, int32_t flags))
{
    g_restartPreListener.store(fn, std::memory_order_release);
}

// --- Step 2 colour service helper (custom-step2) ---
void* resolveTrackEvent(CuTrack t)
{
    if (!onUiThread() || !t) return nullptr;
    if (!g_snap.root || cb::activeRoot() != g_snap.root) return nullptr;
    auto it = g_tracks.find(t);
    if (it == g_tracks.end() || !it->second.trackEvent) return nullptr;
    cb::ListedTrack e;
    if (!findLive(it->second.trackEvent, e) || trackHandleFor(e.trackEvent, e.track, /*assignNew=*/false) != t) return nullptr;
    return e.trackEvent;
}

void setProjectTracks(bool (*walk)(std::vector<cb::ListedTrack>& out)) { g_projectTracks = walk; }

bool everyTrack(std::vector<cb::ListedTrack>& out)
{
    if (!cb::listedTracks(out)) return false;
    std::vector<cb::ListedTrack> all;
    if (!g_projectTracks || !g_projectTracks(all)) return true;
    const size_t known = out.size();
    for (const cb::ListedTrack& t : all)
        if (std::none_of(out.begin(), out.begin() + (ptrdiff_t)known, [&](const cb::ListedTrack& x) { return x.trackEvent == t.trackEvent; })) out.push_back(t);
    return true;
}

void* channelOfTrack(CuTrack t)
{
    if (!onUiThread() || !t) return nullptr;
    if (const Snapshot* sn = liveTrackSnap(t)) return sn->channel;
    if (!resolveTrackEvent(t)) return nullptr;
    void* dev = cb::trackDeviceNode(g_tracks[t].track);   // in the project right now with this MTrack (resolveTrackEvent)
    return isChannel(dev) && !channelDying(dev) ? dev : nullptr;
}

CuTrack trackOfChannel(void* channel)
{
    if (!onUiThread() || !channel || !g_snap.root || cb::activeRoot() != g_snap.root) return nullptr;
    std::vector<cb::ListedTrack> walk;
    const bool listed = cb::listedTracks(walk);
    if (listed)
        for (const auto& e : walk)
            if (cb::trackDeviceNode(e.track) == channel) return trackHandleFor(e.trackEvent, e.track, /*assignNew=*/false);
    for (const auto& [t, w] : g_watched)
        if (w.snap.channel == channel && watchedStillLive(w)) return t;
    if (listed && g_projectTracks && g_projectTracks(walk))
        for (const auto& e : walk)
            if (cb::trackDeviceNode(e.track) == channel) return trackHandleFor(e.trackEvent, e.track, /*assignNew=*/false);
    return nullptr;
}

bool trackListReady()
{
    return onUiThread() && g_snap.root && cb::activeRoot() == g_snap.root && g_listPrimed && !g_listFailed;
}

CuTrack trackOfEvent(void* trackEvent, void* track)
{
    return trackListReady() ? trackHandleFor(trackEvent, track, /*assignNew=*/true) : nullptr;
}

tracks::Info infoOfEvent(CuTrack t, void* trackEvent, void* track)
{
    const auto it = g_tracks.find(t);
    void* device = nullptr;
    return readInfo(it == g_tracks.end() ? TrackRec() : it->second, trackEvent, track, device);
}

int32_t trackType(tracks::Kind kind) { return typeBit(kind); }
int32_t trackFlags(const tracks::Info& info) { return flagsOf(info); }

const void* eventOfTrack(CuTrack t)
{
    if (!trackListReady()) return nullptr;
    auto it = g_tracks.find(t);
    return it == g_tracks.end() ? nullptr : it->second.trackEvent;
}

uint64_t projectSerial()
{
    return onUiThread() && g_snap.root && cb::activeRoot() == g_snap.root ? g_projectSerial : 0;
}

} // namespace cucu::model
