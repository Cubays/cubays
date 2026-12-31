#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "pluginterfaces/base/iupdatehandler.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "com.h"
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "modulated_setting.h"
#include "qc.h"
#include "runtime.h"
#include "symbols.h"

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace cucu::qc {

namespace {

int O(const char* n) { return sym::off(n); }

constexpr int32_t kMsgEditingStarted = 4;      // Binding::Value: a gesture on the value began (live 2026-11-26)
constexpr ULONGLONG kOwnEditMs = 600;          // a mod's own paramBeginEdit: its "editing started" arrives deferred (50-100 ms)
// One gesture is one touch: the first "editing started" is the touch (it names the gesture's control), the rest of the
// gesture is swallowed:
//  - another control reporting while the gesture is young (a control that drives several parameters, a preset load or a
//    randomise): for kGestureMs after the touch, kept open by changes of the touched control but never beyond
//    kGestureCapMs from the touch (a parameter under automation playback keeps changing: it must not keep the window open).
//    A control swallowed this way is not remembered: touched again later it is a touch;
//  - the touched control reporting again, however long it was held: Delay BRIGADE reports at the press and again at the
//    release (seen live 2026-11-28; a drag held longer than the window, or a discrete parameter, which changes only on
//    steps, gave a second touch with the same ParamID in the next slot). Until kRepeatMs after the touch; changes and
//    swallowed repeats do not extend it.
constexpr ULONGLONG kGestureMs = 500;
constexpr ULONGLONG kGestureCapMs = 3000;
constexpr ULONGLONG kRepeatMs = 20000;
constexpr ULONGLONG kParkedGraceMs = 10000;    // a detached listener is reused only after this

// ---------------------------------------------------------------------------
// Isolated SEH wrappers (no C++ objects with destructors inside __try frames)
// ---------------------------------------------------------------------------
void* sehLookup(void* ic, int slot, const char* name)
{
    __try { return cb::vcall<void*>(ic, slot, name); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool sehCount(void* iq, int slot, int& out)
{
    __try { out = cb::vcall<int32_t>(iq, slot); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehGetDest(void* iq, int slot, int index, void*& out)
{
    __try { out = cb::vcall<void*>(iq, slot, (int32_t)index); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { out = nullptr; return false; }
}

bool sehSetDest(void* iq, int slot, int index, void* value, int32_t& hr)
{
    __try { hr = cb::vcall<int32_t>(iq, slot, (int32_t)index, value); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehVoid(void* obj, int slot)
{
    __try { cb::vcall<void>(obj, slot); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void* sehValueByTag(void* effect, int slot, int32_t tag)
{
    __try { return cb::vcall<void*>(effect, slot, tag); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool sehParamExists(IEditController* c, uint32_t id)
{
    __try {
        int32 n = c->getParameterCount();
        for (int32 k = 0; k < n; ++k) {
            ParameterInfo pi{};
            if (c->getParameterInfo(k, pi) == kResultOk && pi.id == id) return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

struct Param { uint32_t id; double value; };

// The ParamIDs of an effect's controller and their values now, collected in one pass (fault: what was read so far).
void sehParams(IEditController* c, std::vector<Param>& params)
{
    __try {
        int32 n = c->getParameterCount();
        params.reserve((size_t)std::max<int32>(n, 0));
        for (int32 k = 0; k < n; ++k) {
            ParameterInfo pi{};
            if (c->getParameterInfo(k, pi) == kResultOk) params.push_back({ pi.id, c->getParamNormalized(pi.id) });
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool sehIntCall(void* obj, int slot, int32_t& out)
{
    __try { out = cb::vcall<int32_t>(obj, slot); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehEdit(void* ivalue, int slot, bool on)
{
    __try { cb::vcall<void>(ivalue, slot, on); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

using SelectSlotFn = void(__fastcall*)(void* node, void* slotValue);
bool sehSelectSlot(SelectSlotFn fn, void* node, void* slotValue)
{
    __try { fn(node, slotValue); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ---------------------------------------------------------------------------
// Node resolution (every call, nothing kept)
// ---------------------------------------------------------------------------
struct Node { void* node = nullptr; void* iq = nullptr; void* ic = nullptr; };

bool resolve(void* effect, Node& n)
{
    if (!effect || !qc::available() || !cb::guard(effect, "VstCtrlInternalEffect")) return false;
    int qcOff = O("Effect.qcNode");
    if (qcOff <= 0) return false;
    void* node = nullptr;
    if (!hooks::safeCopy((char*)effect + qcOff, &node, sizeof node)) return false;
    if (!node) {
        // Cubase makes it at load; a plug-in that has none yet gets it as Cubase's own UI would make it.
        int slot = O("Effect.vslot.createQuickControls");
        if (slot <= 0 || !sehVoid(effect, slot)) return false;
        if (!hooks::safeCopy((char*)effect + qcOff, &node, sizeof node) || !node) return false;
    }
    if (!cb::guard(node, "PPlugQuickControls")) return false;
    int icOff = O("QcNode.icontroller"), iqOff = O("QcNode.iquick");
    if (icOff <= 0 || iqOff <= 0) return false;
    n.node = node;
    n.ic = (char*)node + icOff;
    n.iq = (char*)node + iqOff;
    return true;
}

// Same-tick UI-thread cache for resolveTrack: a single tick calls trackRead + up to 4 trackHeader reads on the same
// channel back-to-back. Revalidating both vtable guards avoids redundant getObject("quickControls") + RTTI className()
// calls while staying safe against teardown (also explicitly cleared on channel end / project change / writes).
struct TrackNodeCache {
    void* channel = nullptr;
    Node  node{};
    ULONGLONG tickMs = 0;
};
TrackNodeCache g_trackCache;

// The track's node: the channel's getObject("quickControls") answers the node's IController (0x29A1970); the node
// must be the base class itself (a plug-in's node is a PPlugQuickControls).
bool resolveTrack(void* channel, Node& n)
{
    if (!channel || !qc::trackAvailable() || !cb::guard(channel, "VSTChannel")) return false;
    const bool ui = onUiThread();
    ULONGLONG now = ui ? GetTickCount64() : 0;
    if (ui && g_trackCache.channel == channel && now >= g_trackCache.tickMs && now - g_trackCache.tickMs <= 16 &&
        g_trackCache.node.node && cb::guard(g_trackCache.node.node, "PQuickControls")) {
        n = g_trackCache.node;
        return true;
    }
    void* nodeIc = sehLookup((char*)channel + O("Channel.icontroller"), O("IController.vslot.getObject"), "quickControls");
    if (!nodeIc) return false;
    void* node = (char*)nodeIc - O("QcNode.icontroller");
    if (cb::className(node) != "PQuickControls" || !cb::guard(node, "PQuickControls")) return false;
    n.node = node;
    n.ic = nodeIc;
    n.iq = (char*)node + O("QcNode.iquick");
    if (ui) g_trackCache = { channel, n, now };
    return true;
}

void* lookupValue(void* ic, const char* name)
{
    int slot = O("IController.vslot.lookupValue");
    return (ic && slot > 0) ? sehLookup(ic, slot, name) : nullptr;
}

void* indexedValue(void* ic, const char* base, int oneBased)
{
    char key[64];
    snprintf(key, sizeof key, "%s%d", base, oneBased);
    return lookupValue(ic, key);
}

void copyText(const std::string& s, char* dst, size_t cap)
{
    size_t n = std::min(s.size(), cap - 1);
    if (n < s.size()) while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;   // never cut a UTF-8 sequence
    memcpy(dst, s.data(), n);
    dst[n] = 0;
}

// ---------------------------------------------------------------------------
// Learn: one listener per parameter value
// ---------------------------------------------------------------------------
struct Session;

// Cubase's UpdateHandler keeps the raw pointer without a reference and calls update() synchronously on whichever
// thread fires changed(), so update() only touches atomics / the session's mutex. A listener is detached at the end
// of a session and parked: it is reused for a later object, never freed while Cubase may still hold it
// (same rules as the model's LifeDep).
class LearnDep final : public IDependent {
public:
    void arm(void* object, const Param& p, Session* s)
    {
        session_.store(s, std::memory_order_release);
        pid_ = p.id;
        before_ = p.value;
        gone_.store(false, std::memory_order_release);
        object_.store(object, std::memory_order_release);
    }
    void* object() const { return object_.load(std::memory_order_acquire); }
    bool gone() const { return gone_.load(std::memory_order_acquire); }
    void release_() { session_.store(nullptr, std::memory_order_release); }

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (iidEq(iid, FUnknown_iid) || iidEq(iid, IDependent_iid)) { *obj = static_cast<IDependent*>(this); return kResultOk; }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }       // the learn code owns it, not Cubase
    uint32 PLUGIN_API release() override { return 1; }
    void PLUGIN_API update(FUnknown* changed, int32 message) override;

private:
    std::atomic<void*> object_{ nullptr };
    std::atomic<Session*> session_{ nullptr };
    std::atomic<bool> gone_{ false };       // the object reported kDestroyed: already detached by update()
    uint32_t pid_ = 0;
    double before_ = 0;
};

struct Session {
    CuInsert handle = nullptr;
    Named named = Named::Insert;
    void* effect = nullptr;
    std::string owner;
    bool active = false;                    // UI thread
    std::vector<LearnDep*> deps;            // UI thread
    std::atomic<bool> dying{ false };       // an object it watches reports its end: finish at the next poll
    unsigned ignored = 0;                              // touches swallowed as the same gesture (under mx; logged at the end)
    std::mutex mx;                          // guards hits, own and the open gesture
    std::atomic<uint32_t> gPidA{ 0xFFFFFFFFu };   // the touched control of the open gesture (a lock-free pre-check for kChanged)
    uint32_t gPid = 0xFFFFFFFFu;            // the same, under mx
    ULONGLONG gStart = 0;                   // when the open gesture was touched; 0: none
    ULONGLONG gOpenUntil = 0;               // other controls still count as part of it until then (kGestureMs / kGestureCapMs)
    ULONGLONG gRepeatUntil = 0;             // the touched control reporting again is the same gesture until then (kRepeatMs)
    std::vector<Param> hits;                // with the value there was when the session began
    std::map<uint32_t, ULONGLONG> own;
};

std::vector<Session*> g_sessions;           // never freed (a listener may still point at one)
struct Parked { LearnDep* dep; ULONGLONG since; };
std::vector<Parked> g_parked;

void LearnDep::update(FUnknown* changed, int32 message)
{
    if (static_cast<void*>(changed) != object_.load(std::memory_order_acquire)) return;   // a reused listener may be called for its old object
    Session* s = session_.load(std::memory_order_acquire);
    if (!s) return;
    if (message == IDependent::kDestroyed || message == IDependent::kWillDestroy) {
        if (message == IDependent::kDestroyed) {
            // Gone for good: detach here (any thread) and drop what Cubase queued for it (see cb::cancelDeferredUpdates).
            if (cb::removeDependentSafe(this)) gone_.store(true, std::memory_order_release);
            cb::cancelDeferredUpdates(changed);
        }
        s->dying.store(true, std::memory_order_release);
        return;
    }
    if (message == IDependent::kChanged) {
        if (s->gPidA.load(std::memory_order_acquire) != pid_) return;   // only the touched control keeps the window open (no lock for the others)
        ULONGLONG now = GetTickCount64();
        std::lock_guard<std::mutex> lock(s->mx);
        if (!s->gStart || s->gPid != pid_) return;
        s->gOpenUntil = std::max(s->gOpenUntil, std::min(now + kGestureMs, s->gStart + kGestureCapMs));
        return;
    }
    if (message != kMsgEditingStarted) return;
    ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> lock(s->mx);
    if (auto it = s->own.find(pid_); it != s->own.end() && now < it->second) return;   // our own gesture
    if (s->gStart) {
        if (pid_ == s->gPid) {
            if (now < s->gRepeatUntil) { ++s->ignored; return; }                        // its release, or a repeat
        } else if (now < s->gOpenUntil) {
            ++s->ignored;                                                                // another control of the same gesture
            return;
        }
    }
    if (s->hits.size() < 16) s->hits.push_back({ pid_, before_ });
    s->gPid = pid_;
    s->gPidA.store(pid_, std::memory_order_release);
    s->gStart = now;
    s->gOpenUntil = now + kGestureMs;
    s->gRepeatUntil = now + kRepeatMs;
}

LearnDep* takeParked()
{
    ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < g_parked.size(); ++i) {
        if (now - g_parked[i].since < kParkedGraceMs) continue;
        LearnDep* d = g_parked[i].dep;
        g_parked.erase(g_parked.begin() + i);
        return d;
    }
    return nullptr;
}

// Sessions belong to the mod that started them: another mod's learn on the same insert is its own session.
Session* sessionOf(CuInsert h, const std::string& owner, Named named = Named::Insert)
{
    for (Session* s : g_sessions)
        if (s->active && s->handle == h && s->named == named && s->owner == owner) return s;
    return nullptr;
}

Session* freeSession()
{
    for (Session* s : g_sessions)
        if (!s->active) return s;
    g_sessions.push_back(new Session());
    return g_sessions.back();
}

const char* noun(Named named) { return named == Named::Device ? "plug-in" : "insert"; }

struct OwnEdit { void* effect; std::string owner; uint32_t paramId; ULONGLONG until; };
std::vector<OwnEdit> g_ownEdits;            // UI thread; for a session that starts before their "editing started" arrives

void noteOwnEdit(void* effect, const std::string& owner, uint32_t paramId)
{
    const ULONGLONG now = GetTickCount64();
    std::erase_if(g_ownEdits, [&](const OwnEdit& e) { return e.until <= now; });
    g_ownEdits.push_back({ effect, owner, paramId, now + kOwnEditMs });
    for (Session* s : g_sessions) {
        if (!s->active || s->effect != effect || s->owner != owner) continue;
        std::lock_guard<std::mutex> lock(s->mx);
        s->own[paramId] = now + kOwnEditMs;
    }
}

// Detaches every listener of `s`. A listener whose object reported kDestroyed is already off. The others sit on
// objects that have not reported an end, so they are alive: Cubase's own removeDependent(obj, dep), which also
// drops the updates it queued for them.
void finish(Session* s, const char* why)
{
    if (!s || !s->active) return;
    size_t total = s->deps.size(), already = 0, failed = 0;
    for (LearnDep* d : s->deps) {
        if (d->gone()) {
            ++already;
        } else if (!cb::removeDependentAlive(d->object(), d)) {
            ++failed;
            cb::removeDependentSafe(d);          // at least off every object it watches
        }
        d->release_();
        g_parked.push_back({ d, GetTickCount64() });
    }
    s->deps.clear();
    {
        std::lock_guard<std::mutex> lock(s->mx);
        s->hits.clear();
        s->own.clear();
        s->gStart = s->gOpenUntil = s->gRepeatUntil = 0;
        s->gPid = 0xFFFFFFFFu;
        s->gPidA.store(0xFFFFFFFFu, std::memory_order_release);
    }
    s->active = false;
    s->dying.store(false, std::memory_order_release);
    CU_LOGI("qc learn ended (%s): %s %llu, owner '%s', %zu listeners detached (%zu had already reported kDestroyed, %zu detach fallbacks), %u touches ignored as the same gesture",
            why, noun(s->named), (unsigned long long)(uintptr_t)s->handle, s->owner.c_str(), total, already, failed, s->ignored);
    s->handle = nullptr;
    s->effect = nullptr;
}

} // namespace

bool available()
{
    static int cached = -1;
    if (cached >= 0) return cached == 1;
    if (!sym::trusted() || !cb::ready() || !cb::dependentsDetachable()) return false;
    bool ok = O("Effect.qcNode") > 0 && O("QcNode.icontroller") > 0 && O("QcNode.iquick") > 0 &&
              O("IQuickControls.vslot.count") > 0 && O("IQuickControls.vslot.getDestination") > 0 &&
              O("IQuickControls.vslot.setDestination") > 0 && O("IController.vslot.lookupValue") > 0 &&
              O("PDeviceNode.vslot.getValueByTag") > 0 && O("VstParam.tagBase") > 0;
    cached = ok ? 1 : 0;
    return ok;
}

int read(void* effect, CuQcSlot* out, int cap, int* flags)
{
    if (flags) *flags = 0;
    Node n;
    // out[0].structSize is the caller's sizeof(CuQcSlot): the slots lie that far apart, and only what fits in it is written
    uint32_t stride = out ? out[0].structSize : 0;
    if (!out || cap <= 0 || stride < offsetof(CuQcSlot, assigned) + sizeof(int32_t) || !resolve(effect, n)) return -1;
    int count = 0;
    if (!sehCount(n.iq, O("IQuickControls.vslot.count"), count) || count < 0) return -1;
    count = std::min(count, cap);
    int base = O("VstParam.tagBase"), tagOff = O("BindingValue.tag"), tagSlot = O("PDeviceNode.vslot.getValueByTag");
    for (int i = 0; i < count; ++i) {
        CuQcSlot full;
        memset(&full, 0, sizeof full);
        full.structSize = stride;
        CuQcSlot& s = full;
        void* dest = nullptr;   // the destination parameter's IValue (Binding::Value + 0x10), null: empty slot
        if (sehGetDest(n.iq, O("IQuickControls.vslot.getDestination"), i, dest) && dest) {
        s.assigned = 1;
        int32_t tag = -1;
        // a plug-in parameter of THIS insert: the value its own tag leads to is the destination (a foreign destination
        // keeps its name but is not a local parameter)
        if (tagOff > 0 && hooks::safeCopy((char*)dest - 0x10 + tagOff, &tag, sizeof tag) && tag >= base) {
            void* own = sehValueByTag(effect, tagSlot, tag);
            if (own && (char*)own + 0x10 == (char*)dest) {
                s.paramKnown = 1;
                s.paramId = (uint32_t)(tag - base);
            }
        }
        copyText(cb::valueToString(indexedValue(n.ic, "QDestination", i + 1)), s.name, sizeof s.name);
        copyText(cb::valueToString(indexedValue(n.ic, "QuickControl", i + 1)), s.value, sizeof s.value);
        if (void* st = indexedValue(n.ic, "QDestVaStyle", i + 1)) s.style = cb::valueGetInt(st);
        }
        memcpy((char*)out + (size_t)i * stride, &full, std::min<size_t>(stride, sizeof full));
    }
    if (flags) {
        void* eic = (char*)effect + O("Effect.controllerSubobj");
        void* sup = lookupValue(eic, "supportSetDefaultFactoryQC");
        if (sup && cb::valueGetInt(sup)) *flags |= CU_QC_FLAG_HAS_DEFAULTS;
    }
    return count;
}

void* destination(void* effect, int slot)
{
    Node n;
    int count = 0;
    void* dest = nullptr;
    if (!resolve(effect, n) || slot < 0 || !sehCount(n.iq, O("IQuickControls.vslot.count"), count) || slot >= count) return nullptr;
    return sehGetDest(n.iq, O("IQuickControls.vslot.getDestination"), slot, dest) ? dest : nullptr;
}

int assign(void* effect, int slot, uint32_t paramId)
{
    Node n;
    if (!resolve(effect, n) || slot < 0) return -1;
    int count = 0;
    if (!sehCount(n.iq, O("IQuickControls.vslot.count"), count) || slot >= count) return -1;
    // Only this insert's own parameters: Cubase stores a foreign value without a word (live 2026-11-26).
    auto* ec = static_cast<IEditController*>(cb::effectEditController(effect));
    if (!ec || !sehParamExists(ec, paramId)) return -1;
    void* v = sehValueByTag(effect, O("PDeviceNode.vslot.getValueByTag"), (int32_t)(paramId + (uint32_t)O("VstParam.tagBase")));
    if (!v) return -1;
    int32_t hr = -1;
    if (!sehSetDest(n.iq, O("IQuickControls.vslot.setDestination"), slot, (char*)v + 0x10, hr)) return -1;
    return hr == 0 ? 0 : -1;
}

int clear(void* effect, int slot)
{
    Node n;
    if (!resolve(effect, n) || slot < 0) return -1;
    int count = 0;
    if (!sehCount(n.iq, O("IQuickControls.vslot.count"), count) || slot >= count) return -1;
    int32_t hr = -1;
    if (!sehSetDest(n.iq, O("IQuickControls.vslot.setDestination"), slot, nullptr, hr)) return -1;
    return hr == 0 ? 0 : -1;
}

int getDefaults(void* effect)
{
    Node n;
    if (!resolve(effect, n)) return -1;
    void* eic = (char*)effect + O("Effect.controllerSubobj");
    void* sup = lookupValue(eic, "supportSetDefaultFactoryQC");
    if (!sup || !cb::valueGetInt(sup)) return 1;
    void* v = lookupValue(eic, "setDefaultFactoryQC");
    return (v && cb::valueSetInt(v, 1)) ? 0 : -1;
}

int removeAll(void* effect)
{
    Node n;
    if (!resolve(effect, n) || O("QcNode.vslot.removeAll") <= 0) return -1;
    return sehVoid(n.node, O("QcNode.vslot.removeAll")) ? 0 : -1;
}

namespace {
// What a modulator moves: the user's setting, not where it is this moment.
void settingsOfModulated(void* effect, std::vector<Param>& params)
{
    uint64_t id = 0;
    std::vector<cb::ModConnRec> moved;
    if (!cb::modConnectionsAvailable() || !cb::deviceInstanceId(effect, &id) || !cb::modConnectionsOf(nullptr, (int64_t)id, moved)) return;
    for (const auto& c : moved)
        for (Param& p : params)
            if ((int32_t)(p.id + (uint32_t)O("VstParam.tagBase")) == c.target.tag) modulated_setting::read(effect, c.target, &p.value);
}
} // namespace

int learnStart(void* effect, CuInsert handle, const std::string& owner, Named named)
{
    if (!onUiThread() || !handle || !effect) return -1;
    Node n;
    if (!resolve(effect, n)) return -1;
    if (Session* old = sessionOf(handle, owner, named)) {
        if (old->effect == effect) return 0;
        finish(old, "insert changed");
    }
    auto* ec = static_cast<IEditController*>(cb::effectEditController(effect));
    if (!ec) return -1;
    std::vector<Param> params;
    sehParams(ec, params);
    if (params.empty()) return -1;
    settingsOfModulated(effect, params);

    Session* s = freeSession();
    s->handle = handle;
    s->named = named;
    s->effect = effect;
    s->owner = owner;
    s->dying.store(false, std::memory_order_release);
    s->ignored = 0;
    {
        std::lock_guard<std::mutex> lock(s->mx);
        s->hits.clear();
        s->own.clear();
        for (const OwnEdit& e : g_ownEdits)
            if (e.effect == effect && e.owner == owner) s->own[e.paramId] = e.until;
        s->gStart = s->gOpenUntil = s->gRepeatUntil = 0;
        s->gPid = 0xFFFFFFFFu;
        s->gPidA.store(0xFFFFFFFFu, std::memory_order_release);
    }
    s->active = true;

    int tagBase = O("VstParam.tagBase"), slotVT = O("PDeviceNode.vslot.getValueByTag");
    std::set<void*> seen;
    for (const Param& p : params) {
        void* v = sehValueByTag(effect, slotVT, (int32_t)(p.id + (uint32_t)tagBase));
        if (!v || !seen.insert(v).second) continue;
        LearnDep* d = takeParked();
        if (!d) d = new LearnDep();
        d->arm(v, p, s);
        if (cb::addDependent(v, d)) {
            s->deps.push_back(d);
        } else {
            // Not registered: make sure of it (null form) and park it.
            d->release_();
            if (cb::removeDependentSafe(d)) g_parked.push_back({ d, GetTickCount64() });
        }
    }
    if (s->deps.empty()) {
        s->active = false;
        s->handle = nullptr;
        s->effect = nullptr;
        CU_LOGW("qc learn: no parameter value of %s %llu accepted a listener", noun(named), (unsigned long long)(uintptr_t)handle);
        return -1;
    }
    CU_LOGI("qc learn started: %s %llu, owner '%s', %zu of %zu parameter values listened to",
            noun(named), (unsigned long long)(uintptr_t)handle, s->owner.c_str(), s->deps.size(), params.size());
    return 0;
}

int learnPoll(CuInsert handle, const std::string& owner, uint32_t* paramId, Named named, double* before)
{
    Session* s = sessionOf(handle, owner, named);
    if (!s) return -1;
    if (s->dying.load(std::memory_order_acquire)) { finish(s, "a watched parameter value is going away"); return -1; }
    std::lock_guard<std::mutex> lock(s->mx);
    if (s->hits.empty()) return 0;
    if (paramId) *paramId = s->hits.front().id;
    if (before) *before = s->hits.front().value;
    s->hits.erase(s->hits.begin());
    return 1;
}

void learnStop(CuInsert handle, const std::string& owner, const char* why, Named named)
{
    if (Session* s = sessionOf(handle, owner, named)) finish(s, why ? why : "stopped");
}

void learnStopAll(CuInsert handle, const char* why)
{
    for (Session* s : g_sessions)
        if (s->active && s->named == Named::Insert && s->handle == handle) finish(s, why ? why : "stopped");
}

void beginOwnEdit(void* effect, const std::string& owner, uint32_t paramId)
{
    noteOwnEdit(effect, owner, paramId);
    cb::effectParamEdit(effect, paramId, true);
}

void cleanupOwner(const std::string& id)
{
    if (!onUiThread()) return;
    for (Session* s : g_sessions)
        if (s->active && s->owner == id) finish(s, "mod unloaded");
}

void invalidateTrackCache(void* channel)
{
    if (!onUiThread()) return;
    if (!channel || g_trackCache.channel == channel) g_trackCache = {};
}

void onProjectChanged()
{
    if (!onUiThread()) return;
    g_trackCache = {};
    for (Session* s : g_sessions) finish(s, "project changed");
}

void onTrackChanged()
{
    if (!onUiThread()) return;
    g_trackCache = {};
    for (Session* s : g_sessions)
        if (s->named == Named::Insert) finish(s, "track changed");
}

void pruneLiveInserts(const std::vector<void*>& liveEffects)
{
    if (!onUiThread()) return;
    for (Session* s : g_sessions) {
        if (!s->active || s->named != Named::Insert) continue;
        if (std::find(liveEffects.begin(), liveEffects.end(), s->effect) == liveEffects.end()) finish(s, "insert gone");
    }
}

void shutdown()
{
    if (!onUiThread()) return;
    g_trackCache = {};
    for (Session* s : g_sessions) finish(s, "shutdown");
}

// ---------------------------------------------------------------------------
// Track Quick Controls
// ---------------------------------------------------------------------------
bool trackAvailable()
{
    static int cached = -1;
    if (cached >= 0) return cached == 1;
    // Lifetime listeners must be detachable (as for the plug-in QC): the model ends gestures and switches learn off only
    // on a channel it knows alive.
    if (!sym::trusted() || !cb::ready() || !cb::dependentsDetachable()) return false;
    bool ok = cb::trackQcLayoutOk() && O("Channel.icontroller") > 0 && O("IController.vslot.getObject") > 0 &&
              O("QcNode.icontroller") > 0 && O("QcNode.iquick") > 0 && O("QcNode.learnSlot") > 0 &&
              O("QcNode.vslot.removeAll") > 0 && O("IQuickControls.vslot.count") > 0 &&
              O("IQuickControls.vslot.getDestination") > 0 && O("IQuickControls.vslot.setDestination") > 0 &&
              O("IController.vslot.lookupValue") > 0 && O("PDeviceNode.vslot.getValueByTag") > 0 &&
              O("VstParam.tagBase") > 0 && O("BindingValue.tag") > 0 && O("BindingValue.owner") > 0 &&
              O("BindingValue.vslot.getMin") > 0 && O("BindingValue.vslot.getMax") > 0 && O("IValue.vslot.edit") > 0;
    cached = ok ? 1 : 0;
    CU_LOGI("track quick controls: %s", ok ? "available" : "unavailable (layout or map)");
    return ok;
}

bool trackLearnAvailable() { return trackAvailable() && sym::get("PQuickControls::selectSlot") != 0; }

namespace {

int trackCount(const Node& n)
{
    int count = 0;
    return sehCount(n.iq, O("IQuickControls.vslot.count"), count) && count >= 0 ? count : -1;
}

// Cubase's learn on the node: on, and the slot it assigns (node + QcNode.learnSlot).
void readLearn(const Node& n, bool& on, int& slot)
{
    on = false;
    slot = -1;
    void* lv = lookupValue(n.ic, "QCLearn");
    if (!lv || cb::valueGetInt(lv) <= 0) return;
    on = true;
    int32_t sel = -1;
    if (hooks::safeCopy((char*)n.node + O("QcNode.learnSlot"), &sel, sizeof sel)) slot = sel;
}

// What a destination that is no insert parameter belongs to: its owner device's name (Binding::Value + owner, a
// PDeviceNode, 0x29963B0; RTTI first, no call on an object of unknown class). A plug-in (the track's instrument, seen
// live) by its plug-in name, as for an insert; the track's own channel (volume, mute) by the track's name, not the
// channel node's own ("Synth 3", seen live); anything else (a panner, a send) by its node name ("Panner").
std::string ownerName(void* value, void* channel, const std::string& channelName)
{
    void* owner = nullptr;
    if (!hooks::safeCopy((char*)value + O("BindingValue.owner"), &owner, sizeof owner) || !owner) return {};
    if (owner == channel) return channelName;
    if (cb::className(owner).empty() || !cb::isTypeOfCached(owner, "PDeviceNode") || !cb::isTypeOfCached(owner, "FNode"))
        return {};
    if (cb::isTypeOfCached(owner, "VstCtrlInternalEffect")) return cb::effectName(owner);
    return cb::nodeName(owner);
}

// The gesture that begins on a slot is one on the parameter it drives.
void noteOwnDestination(void* dest, const std::string& owner)
{
    void* effect = nullptr;
    int32_t tag = 0;
    const char* value = (char*)dest - O("BindingValue.ivalue");
    if (hooks::safeCopy(value + O("BindingValue.owner"), &effect, sizeof effect) && hooks::safeCopy(value + O("BindingValue.tag"), &tag, sizeof tag) && tag >= O("VstParam.tagBase"))
        noteOwnEdit(effect, owner, (uint32_t)(tag - O("VstParam.tagBase")));
}

// The QuickControl<n> value: its proxy (the only class whose slots kTrackQcSlotUses verified), else nullptr.
void* proxyValue(const Node& n, int slot)
{
    void* qv = indexedValue(n.ic, "QuickControl", slot + 1);
    return qv && cb::guard(qv, "QCValueProxy") ? qv : nullptr;
}

// The QuickControl<n> value's min / max (its proxy answers the destination's).
bool valueRange(void* v, int32_t& min, int32_t& max)
{
    if (!cb::guard(v, "QCValueProxy")) return false;
    return sehIntCall(v, O("BindingValue.vslot.getMin"), min) && sehIntCall(v, O("BindingValue.vslot.getMax"), max);
}

} // namespace

int trackRead(void* channel, const std::string& channelName, const std::vector<TrackInsert>& inserts, CuTrackQcSlot* out,
              int cap, int* flags)
{
    if (flags) *flags = 0;
    // out[0].structSize is the caller's sizeof(CuTrackQcSlot): the slots lie that far apart, and only what fits is written
    uint32_t stride = out ? out[0].structSize : 0;
    Node n;
    if (!out || cap <= 0 || stride < offsetof(CuTrackQcSlot, assigned) + sizeof(int32_t) || !resolveTrack(channel, n)) return -1;
    int count = trackCount(n);
    if (count < 0) return -1;
    count = std::min(count, cap);
    bool learning = false;
    int learnSlot = -1;
    readLearn(n, learning, learnSlot);
    if (flags && learning) *flags |= CU_TRACK_QC_FLAG_LEARNING;
    int base = O("VstParam.tagBase"), tagOff = O("BindingValue.tag"), tagSlot = O("PDeviceNode.vslot.getValueByTag");
    for (int i = 0; i < count; ++i) {
        CuTrackQcSlot s;
        memset(&s, 0, sizeof s);
        s.structSize = stride;
        s.learning = learning && learnSlot == i ? 1 : 0;
        void* dest = nullptr;   // the destination parameter's IValue (Binding::Value + 0x10), null: empty slot
        if (sehGetDest(n.iq, O("IQuickControls.vslot.getDestination"), i, dest) && dest) {
            s.assigned = 1;
            void* value = (char*)dest - 0x10;
            int32_t tag = -1;
            // A parameter of one of the track's inserts: the value its own tag leads to in that effect is the destination.
            if (hooks::safeCopy((char*)value + tagOff, &tag, sizeof tag) && tag >= base) {
                for (const TrackInsert& ti : inserts) {
                    void* own = sehValueByTag(ti.effect, tagSlot, tag);
                    if (!own || (char*)own + 0x10 != (char*)dest) continue;
                    s.insert = ti.handle;
                    s.paramId = (uint32_t)(tag - base);
                    copyText(ti.name, s.target, sizeof s.target);
                    break;
                }
            }
            if (!s.insert) copyText(ownerName(value, channel, channelName), s.target, sizeof s.target);
            copyText(cb::valueToString(indexedValue(n.ic, "QDestination", i + 1)), s.name, sizeof s.name);
            void* qv = indexedValue(n.ic, "QuickControl", i + 1);
            copyText(cb::valueToString(qv), s.value, sizeof s.value);
            int32_t min = 0, max = 0;
            if (qv && valueRange(qv, min, max)) s.normalized = tracks::qcToNormalized(cb::valueGetInt(qv), min, max);
            if (void* st = indexedValue(n.ic, "QDestVaStyle", i + 1)) s.style = cb::valueGetInt(st);
        }
        memcpy((char*)out + (size_t)i * stride, &s, std::min<size_t>(stride, sizeof s));
    }
    return count;
}

bool trackState(void* channel, tracks::QcState& out)
{
    out = {};
    Node n;
    if (!resolveTrack(channel, n)) return false;
    int count = std::min(trackCount(n), (int)std::size(out.dest));
    if (count < 0) return false;
    for (int i = 0; i < count; ++i) {
        void* dest = nullptr;
        if (sehGetDest(n.iq, O("IQuickControls.vslot.getDestination"), i, dest)) out.dest[i] = (uintptr_t)dest;
    }
    readLearn(n, out.learning, out.learnSlot);
    out.read = true;
    return true;
}

int trackPoint(void* channel, int slot, void* v)
{
    Node n;
    if (!v || !resolveTrack(channel, n) || slot < 0 || slot >= trackCount(n)) return -1;
    int32_t hr = -1;
    if (!sehSetDest(n.iq, O("IQuickControls.vslot.setDestination"), slot, (char*)v + 0x10, hr)) return -1;
    return hr == 0 ? 0 : -1;
}

int trackAssign(void* channel, int slot, void* effect, uint32_t paramId)
{
    if (!cb::guard(effect, "VstCtrlInternalEffect")) return -1;
    auto* ec = static_cast<IEditController*>(cb::effectEditController(effect));
    if (!ec || !sehParamExists(ec, paramId)) return -1;
    void* v = sehValueByTag(effect, O("PDeviceNode.vslot.getValueByTag"), (int32_t)(paramId + (uint32_t)O("VstParam.tagBase")));
    return trackPoint(channel, slot, v);
}

int trackClear(void* channel, int slot)
{
    Node n;
    if (!resolveTrack(channel, n)) return -1;
    if (slot == CU_TRACK_QC_ALL) return sehVoid(n.node, O("QcNode.vslot.removeAll")) ? 0 : -1;
    if (slot < 0 || slot >= trackCount(n)) return -1;
    int32_t hr = -1;
    if (!sehSetDest(n.iq, O("IQuickControls.vslot.setDestination"), slot, nullptr, hr)) return -1;
    return hr == 0 ? 0 : -1;
}

void* trackDestination(void* channel, int slot)
{
    Node n;
    void* dest = nullptr;
    if (!resolveTrack(channel, n) || slot < 0 || slot >= trackCount(n)) return nullptr;
    return sehGetDest(n.iq, O("IQuickControls.vslot.getDestination"), slot, dest) ? dest : nullptr;
}

int trackEditBegin(void* channel, int slot, const std::string& owner, void** destOut)
{
    Node n;
    void* dest = nullptr;
    if (!resolveTrack(channel, n) || slot < 0 || slot >= trackCount(n) ||
        !sehGetDest(n.iq, O("IQuickControls.vslot.getDestination"), slot, dest) || !dest)
        return -1;
    void* qv = proxyValue(n, slot);
    if (!qv) return -1;
    noteOwnDestination(dest, owner);
    if (!sehEdit((char*)qv + 0x10, O("IValue.vslot.edit"), true)) return -1;
    if (destOut) *destOut = dest;
    return 0;
}

int trackEditPerform(void* channel, int slot, void* dest, double normalized)
{
    Node n;
    void* now = nullptr;
    if (!resolveTrack(channel, n) || slot < 0 || slot >= trackCount(n) ||
        !sehGetDest(n.iq, O("IQuickControls.vslot.getDestination"), slot, now))
        return -1;
    if (!now || now != dest) return -1;   // the slot drives another parameter now: it never began a gesture
    void* qv = proxyValue(n, slot);
    int32_t min = 0, max = 0;
    if (!qv || !valueRange(qv, min, max) || max <= min) return -1;
    return cb::valueSetInt(qv, tracks::qcToInt(normalized, min, max)) ? 0 : -1;
}

int trackEditEnd(void* channel, int slot, void* dest)
{
    Node n;
    void* now = nullptr;
    if (!resolveTrack(channel, n) || slot < 0 || slot >= trackCount(n) ||
        !sehGetDest(n.iq, O("IQuickControls.vslot.getDestination"), slot, now))
        return -1;
    if (!now || now != dest) {
        // The slot drives another parameter now (or none): the proxy would end a gesture that parameter never began.
        CU_LOGD("track qc: gesture on slot %d not ended, the slot drives another parameter now", slot + 1);
        return -1;
    }
    void* qv = proxyValue(n, slot);
    return qv && sehEdit((char*)qv + 0x10, O("IValue.vslot.edit"), false) ? 0 : -1;
}

int trackLearn(void* channel, int slot, bool on)
{
    Node n;
    if (!resolveTrack(channel, n)) return -1;
    void* lv = lookupValue(n.ic, "QCLearn");
    if (!lv) return -1;
    if (!on) {
        if (cb::valueGetInt(lv) > 0) cb::valueSetInt(lv, 0);
        return cb::valueGetInt(lv) > 0 ? -1 : 0;
    }
    auto select = sym::fn<SelectSlotFn>("PQuickControls::selectSlot");
    void* sv = (slot >= 0 && slot < trackCount(n)) ? indexedValue(n.ic, "QDestination", slot + 1) : nullptr;
    if (!select || !sv) return -1;
    if (cb::valueGetInt(lv) <= 0) cb::valueSetInt(lv, 1);
    if (cb::valueGetInt(lv) <= 0) {
        CU_LOGW("track qc: Cubase's learn did not switch on");
        return -1;
    }
    if (sehSelectSlot(select, n.node, sv)) return 0;   // only acts while QCLearn > 0
    cb::valueSetInt(lv, 0);   // no slot to learn into: Cubase's learn (and its app-wide hooks) off again
    CU_LOGW("track qc: selecting slot %d for learn failed, learn switched off again", slot + 1);
    return -1;
}

int trackHeader(void* channel, const char* name, int set, int32_t* value)
{
    Node n;
    if (!name || !resolveTrack(channel, n)) return -1;
    void* v = lookupValue(n.ic, name);
    bool reset = std::strcmp(name, "resetToDefault") == 0;
    if (!set) {
        if (!v) {
            if (std::strcmp(name, "supportSetDefaultFactoryQC") != 0) return -1;
            if (value) *value = 0;
            return 0;
        }
        if (value) *value = cb::valueGetInt(v);
        return 0;
    }
    if (!v || !value) return -1;
    if (reset) {
        void* sup = lookupValue(n.ic, "supportSetDefaultFactoryQC");
        if (!sup || cb::valueGetInt(sup) != 1) return -1;   // the plug-in has no factory Quick Controls: nothing to restore
    }
    if (!cb::valueSetInt(v, *value)) return -1;
    g_trackCache = {};
    *value = cb::valueGetInt(v);
    return 0;
}

} // namespace cucu::qc
