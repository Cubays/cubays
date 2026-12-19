// Core service "cubays.exp.color_popup" v1 (sdk/include/cubays/service_color_popup.h):
// Cubase ColorSelectorPopupPanel integration (Entries 1-4), popup-scoped palette ops, core-owned IDependent watchers,
// swatch/Default hit-testing, and popup-scoped live preview. UI thread only; requires verified symbol map.
#include <windows.h>
#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <vector>
#include <cubays/service_color_popup.h>
#include "color_logic.h"
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "runtime.h"
#include "service_color_internal.h"
#include "service_logic.h"
#include "symbols.h"

namespace cucu::colorInternal {

namespace {

constexpr uint8_t kFUnknownIid[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46,
};
constexpr uint8_t kIDependentIid[16] = {
    0xAE, 0x7A, 0x2B, 0xF5, 0x72, 0xDE, 0x6D, 0x41,
    0x8A, 0xF1, 0x8A, 0xCE, 0x9D, 0xD7, 0xBD, 0x5E,
};
constexpr uint8_t kIWin32WindowIid[16] = {
    0x43, 0xBE, 0x06, 0xC4, 0xB9, 0xAD, 0x43, 0xC8,
    0x90, 0xBA, 0x16, 0x14, 0xD9, 0xB9, 0x2B, 0x62,
};
constexpr int32_t kComResultOk       = 0;
constexpr int32_t kComNoInterface    = static_cast<int32_t>(0x80004002u);
constexpr int32_t kDepMsgChanged     = 1;
constexpr int32_t kDepMsgDestroyed   = 2;
constexpr int32_t kDepMsgWillDestroy = 3;

enum class DepSlot : int32_t {
    ColorIndex = 0,
    UseDefault = 1,
    Controller = 2,
};

struct PopupDep;

struct WatchedObj {
    void*     obj = nullptr;       // Binding::Value* (addRef'd for ColorIndex/UseDefault; borrowed ref for Controller)
    PopupDep* dep = nullptr;
    bool      depAttached = false;
    bool      holdsRef = false;
};

} // namespace

} // namespace cucu::colorInternal

struct CuColorPopup_ {
    std::string                      owner;
    int32_t                          kind = CU_COLOR_POPUP_NONE;
    void*                            ctrl = nullptr;
    bool                             ctrlOwned = false;
    bool                             dead = false;
    CuColorPopupEventFn              watchFn = nullptr;
    void*                            watchUser = nullptr;
    cucu::colorInternal::WatchedObj  wColorIndex{};
    cucu::colorInternal::WatchedObj  wUseDefault{};
    cucu::colorInternal::WatchedObj  wCtrl{};
};

namespace cucu::colorInternal {

namespace {

// Minimal Steinberg::IDependent COM object (queryInterface, addRef, release, update). Cubase's UpdateHandler keeps the
// raw pointer without a reference, so the core owns it: addRef / release are no-ops and the core frees it itself, once
// it is verifiably detached.
struct PopupDep {
    void* const*  vtable;
    CuColorPopup_ *popup;
    DepSlot       slot;
};

std::set<CuColorPopup_*> g_popups;

// --- Popup controller accessors ---
void* paletteOfController(void* ctrl)
{
    if (!ctrl) return nullptr;
    const CoreSyms& s = syms();
    void* iface = static_cast<char*>(ctrl) + s.offPopupIfaceSubobj;
    void* ics = nullptr;
    if (!sehCallR(ics, vslotFn(iface, s.slotPopupGetColorSet), iface) || !ics) return nullptr;
    return static_cast<char*>(ics) - s.offUColorSetIface;
}

void* indexValueOfController(int32_t kind, void* ctrl)
{
    if (!ctrl) return nullptr;
    const CoreSyms& s = syms();
    void* iv = nullptr;
    if (kind == CU_COLOR_POPUP_APPLY) {
        sehCallR(iv, s.ctnValueByTag, static_cast<char*>(ctrl) + s.offApplyCtrlValCtn, 1);
    } else if (kind == CU_COLOR_POPUP_TRACK || kind == CU_COLOR_POPUP_EVENT) {
        sehRead(ctrl, s.offEventCtrlColorIndex, iv);
    } else if (kind == CU_COLOR_POPUP_SELECT) {
        sehRead(ctrl, s.offSelectCtrlColorIndex, iv);
    }
    return iv;
}

void* useDefaultValueOfController(int32_t kind, void* ctrl)
{
    if (!ctrl) return nullptr;
    const CoreSyms& s = syms();
    void* val = nullptr;
    if (kind == CU_COLOR_POPUP_APPLY) {
        sehCallR(val, s.ctnValueByTag, static_cast<char*>(ctrl) + s.offApplyCtrlValCtn, 2);
    } else if (kind == CU_COLOR_POPUP_TRACK || kind == CU_COLOR_POPUP_EVENT) {
        sehRead(ctrl, s.offEventCtrlUseDefault, val);
    } else if (kind == CU_COLOR_POPUP_SELECT) {
        sehRead(ctrl, s.offSelectCtrlUseDefault, val);
    }
    return val;
}

bool isWatchedIntValue(void* iv)
{
    if (!iv) return false;
    const CoreSyms& s = syms();
    void* vt = safeVtable(iv);
    return vt && (vt == s.vtIntValue || vt == s.vtIntDefValue);
}

bool isWatchedBindingValue(void* val)
{
    if (!val) return false;
    return safeVtable(val) == syms().vtBindingValue;
}

void* previewRootOfPopup(const CuColorPopup_* p)
{
    if (!p || p->dead || !p->ctrl) return nullptr;
    const CoreSyms& s = syms();
    void* root = nullptr;
    if (p->kind == CU_COLOR_POPUP_APPLY) {
        sehRead(p->ctrl, s.offApplyCtrlRoot, root);
    } else if (p->kind == CU_COLOR_POPUP_TRACK || p->kind == CU_COLOR_POPUP_EVENT) {
        sehRead(p->ctrl, s.offEventCtrlRoot, root);
    }
    return (root && safeVtable(root) == s.vtMRoot) ? root : nullptr;
}

bool collectSelectedTracksInRoot(void* root, std::vector<void*>& outTracks)
{
    outTracks.clear();
    const CoreSyms& s = syms();
    if (!root) return false;
    void* coll = nullptr;
    if (!sehRead(root, s.offMRootTrackList, coll) || safeVtable(coll) != s.vtTrackListColl) return false;
    return sehCallV(s.collectSelected, coll, &outTracks);
}

bool collectSelectedEventsOfView(void* ctrl, std::vector<void*>& outEvents)
{
    outEvents.clear();
    if (!ctrl) return false;
    const CoreSyms& s = syms();
    void* sa = nullptr;
    void* view = nullptr;
    if (!sehRead(ctrl, s.offApplyCtrlSelAcc, sa) || !sa) return false;
    if (!sehRead(sa, s.offSelAccFocusedView, view) || !view) return false;

    void* sel = nullptr;
    uint8_t isEmpty = 1;
    if (!sehCallR(sel, vslotFn(view, s.slotMTimeViewGetSel), view) || !sel) return false;
    if (!sehCallR(isEmpty, vslotFn(sel, s.slotMSelIsEmpty), sel) || isEmpty) return false;

    void* it = nullptr;
    if (!sehCallR(it, vslotFn(sel, s.slotMSelNewIter), sel) || !it) return false;
    for (int count = 0; count < 4096; ++count) {
        uint8_t done = 1;
        if (!sehCallR(done, vslotFn(it, s.slotMIterDone), it) || done) break;
        void* ev = nullptr;
        if (sehCallR(ev, vslotFn(it, s.slotMIterNext), it) && ev) {
            outEvents.push_back(ev);
        }
    }
    sehCallV(vslotFn(it, s.slotMIterDtor), it, 1);
    return !outEvents.empty();
}

void* firstSelectedEventOfView(void* ctrl)
{
    std::vector<void*> evs;
    return collectSelectedEventsOfView(ctrl, evs) ? evs[0] : nullptr;
}

// The preview targets of one popup, as the Colorize / colour popups themselves reach them:
//  - Entries 2 / 3: the controller's own target (no lock check, as before);
//  - Entry 1, event mode (Cubase's 0x2E99570 / 0x2D9BA90): the focused view's non-empty event selection (locked
//    events skipped); a non-empty selection stays in event mode even when every event in it is locked;
//  - Entry 1, track mode, only when the focused view is the Project window's track list (Cubase's 0x2E34CA0 asks
//    isTypeOf("PTrackViewList")): with an editor focused and nothing selected in it Cubase's apply changes nothing, so
//    the preview must not colour the selected tracks either. Track specs carry no parent list.
bool collectPopupPreviewTargets(const CuColorPopup_* p, void* root,
                                std::vector<PreviewTargetSpec>& outSpecs,
                                std::vector<void*>& outKey)
{
    outSpecs.clear();
    outKey.clear();
    if (!p || p->dead || !p->ctrl || !root) return false;
    const CoreSyms& s = syms();

    auto isLocked = [&](void* obj) {
        uint8_t locked = 0;
        return obj && sehCallR(locked, vslotFn(obj, s.slotMEventIsLocked), obj) && locked != 0;
    };
    auto parentOf = [&](void* obj) {
        void* parent = nullptr;
        sehCallR(parent, vslotFn(obj, s.slotMEventGetParent), obj);
        return parent;
    };

    if (p->kind == CU_COLOR_POPUP_TRACK || p->kind == CU_COLOR_POPUP_EVENT) {
        void* target = nullptr;
        if (!sehRead(p->ctrl, s.offEventCtrlTarget, target) || !target) return false;
        outSpecs.push_back(PreviewTargetSpec{ target, parentOf(target) });
        outKey.push_back(target);
        return true;
    }
    if (p->kind != CU_COLOR_POPUP_APPLY) return false;

    // 1. Event mode.
    void* sa = nullptr;
    void* view = nullptr;
    if (sehRead(p->ctrl, s.offApplyCtrlSelAcc, sa) && sa) sehRead(sa, s.offSelAccFocusedView, view);
    if (view) {
        void* sel = nullptr;
        uint8_t isEmpty = 1;
        if (sehCallR(sel, vslotFn(view, s.slotMTimeViewGetSel), view) && sel &&
            sehCallR(isEmpty, vslotFn(sel, s.slotMSelIsEmpty), sel) && !isEmpty) {
            void* it = nullptr;
            if (sehCallR(it, vslotFn(sel, s.slotMSelNewIter), sel) && it) {
                for (int count = 0; count < 4096; ++count) {
                    uint8_t done = 1;
                    if (!sehCallR(done, vslotFn(it, s.slotMIterDone), it) || done) break;
                    void* ev = nullptr;
                    if (!sehCallR(ev, vslotFn(it, s.slotMIterNext), it) || !ev) continue;
                    if (isLocked(ev)) continue;
                    outSpecs.push_back(PreviewTargetSpec{ ev, parentOf(ev) });
                    outKey.push_back(ev);
                }
                sehCallV(vslotFn(it, s.slotMIterDtor), it, 1);
            }
            return !outSpecs.empty();
        }
    }

    // 2. Track mode.
    uint8_t isTrackList = 0;
    if (!view || !sehCallR(isTrackList, vslotFn(view, s.slotFObjectIsTypeOf), view, "PTrackViewList", static_cast<uint8_t>(1)) ||
        !isTrackList) {
        return false;
    }
    std::vector<void*> selTracks;
    if (collectSelectedTracksInRoot(root, selTracks)) {
        for (void* trk : selTracks) {
            if (!trk || isLocked(trk)) continue;
            outSpecs.push_back(PreviewTargetSpec{ trk, nullptr });
            outKey.push_back(trk);
        }
    }
    return !outSpecs.empty();
}

// --- IDependent watcher lifecycle ---
void detachWatchedObj(WatchedObj& w, const char* label)
{
    void* obj = w.obj;
    PopupDep* dep = w.dep;
    const bool attached = w.depAttached;
    const bool holdsRef = w.holdsRef;
    w.obj = nullptr;
    w.dep = nullptr;
    w.depAttached = false;
    w.holdsRef = false;

    if (dep) {
        dep->popup = nullptr;
        bool gone = true;
        if (attached) gone = obj ? cb::removeDependentAlive(obj, dep) : cb::removeDependentSafe(dep);
        // A dependent that Cubase may still call stays allocated: with popup == nullptr its update() only retries
        // the detach and frees it once that is verified (popupDepUpdate).
        if (gone) delete dep;
    }
    if (holdsRef && obj) {
        uint32_t rem = 0;
        sehRelease(obj, &rem);
        CU_LOGD("color_popup: detached %s %p (refs remaining=%u)", label, obj, rem);
    }
}

void detachUserWatchers(CuColorPopup_* p)
{
    if (!p) return;
    p->watchFn = nullptr;
    p->watchUser = nullptr;
    detachWatchedObj(p->wUseDefault, "useDefault");
    detachWatchedObj(p->wColorIndex, "colorIndex");
}

void detachAllWatchersOfPopup(CuColorPopup_* p)
{
    if (!p) return;
    detachUserWatchers(p);
    detachWatchedObj(p->wCtrl, "ctrl");
}

void releasePopupInternal(CuColorPopup_* p, bool shuttingDown)
{
    if (!p) return;
    const bool wasLive = g_popups.erase(p) > 0;
    if (!wasLive) return;

    previewEndOfPopup(p);
    p->dead = true;
    detachAllWatchersOfPopup(p);

    void* ctrl = p->ctrl;
    const bool releaseCtrl = p->ctrlOwned && ctrl != nullptr;
    p->ctrl = nullptr;
    p->ctrlOwned = false;
    delete p;

    if (releaseCtrl && !shuttingDown) {
        // Core-owned postToUi: verified by Batch 0 probe across Entries 1-4 (zero leak, normal close).
        postToUi([ctrl]() {
            uint32_t rem = 0;
            sehRelease(ctrl, &rem);
            CU_LOGD("color_popup: deferred release ctrl %p (refs remaining=%u)", ctrl, rem);
        }, nullptr);
    }
}

int32_t __fastcall popupDepQI(PopupDep* self, const uint8_t* iid, void** obj)
{
    if (!obj) return kComNoInterface;
    if (iid && (std::memcmp(iid, kFUnknownIid, 16) == 0 || std::memcmp(iid, kIDependentIid, 16) == 0)) {
        *obj = self;
        return kComResultOk;
    }
    *obj = nullptr;
    return kComNoInterface;
}

uint32_t __fastcall popupDepAddRef(PopupDep*) { return 1; }
uint32_t __fastcall popupDepRelease(PopupDep*) { return 1; }

void dispatchPopupEvent(CuColorPopup_* p, int32_t ev, int32_t value, int32_t active)
{
    if (!p || !g_popups.count(p) || !p->watchFn) return;
    const CuColorPopupEventFn fn = p->watchFn;
    void* const user = p->watchUser;
    const std::string owner = p->owner;
    callMod(owner, "color_popup event", [&] { fn(user, p, ev, value, active); });
}

void __fastcall popupDepUpdate(PopupDep* self, void* sender, int32_t message)
{
    if (!self) return;
    CuColorPopup_* p = self->popup;
    if (!p || !g_popups.count(p)) {
        // Popup already detached: finish detaching this dependent without touching dead state. popup == nullptr means
        // detachWatchedObj dropped its record (it is the only writer), so nothing else points at it, and Cubase never
        // touches a dependent after its update() returns: it is freed here once the removal is verified; until then it
        // stays and a later update() retries. A popup that is set but no longer live is releasePopupInternal between
        // erasing it and detaching its watchers: the record still holds this dependent and detachWatchedObj frees it
        // there, so it is only removed here.
        const bool gone = sender ? cb::removeDependentAlive(sender, self) : cb::removeDependentSafe(self);
        if (gone && !p) delete self;
        return;
    }

    WatchedObj& w = (self->slot == DepSlot::ColorIndex) ? p->wColorIndex
                  : (self->slot == DepSlot::UseDefault) ? p->wUseDefault
                                                        : p->wCtrl;

    if (message == kDepMsgDestroyed) {
        // Strictly kDestroyed: detach + cancelDeferredUpdates, NEVER release() inside destructor.
        void* dying = sender ? sender : w.obj;
        w.depAttached = false;
        w.obj = nullptr;
        w.holdsRef = false;
        if (dying) {
            cb::removeDependentAlive(dying, self);
            cb::cancelDeferredUpdates(dying);
        }
        if (self->slot == DepSlot::Controller) {
            // Rework 2 review note #1: clear ctrlOwned and ctrl so detach/teardown never posts release on dying ctrl.
            p->dead = true;
            p->ctrlOwned = false;
            p->ctrl = nullptr;
        }
        dispatchPopupEvent(p, CU_COLOR_POPUP_EV_DESTROYED, static_cast<int32_t>(self->slot), 0);
        return;
    }

    if (message == kDepMsgWillDestroy) {
        // Strictly kWillDestroy: removeDependentAlive ONLY — NEVER cancelDeferredUpdates (cubase.h:183), no release() in it.
        if (!w.depAttached) return;
        w.depAttached = false;
        if (void* target = sender ? sender : w.obj) cb::removeDependentAlive(target, self);
        // Not expected for the controller (its destructor sends kDestroyed only, which marks the popup dead): detach only.
        if (self->slot == DepSlot::Controller) return;
        // Step 1's mod answered this message like kDestroyed (the edit row loses its slot) and no kDestroyed reaches a
        // detached dependent, so the mod is told now. The value leaves the record first, so a mod that unwatches or
        // detaches from the event releases nothing inside this dispatch; the core's reference is dropped later.
        void* const obj = w.obj;
        const bool holdsRef = w.holdsRef;
        w.obj = nullptr;
        w.holdsRef = false;
        if (holdsRef && obj) {
            postToUi([obj]() {
                uint32_t rem = 0;
                sehRelease(obj, &rem);
                CU_LOGD("color_popup: deferred release of a value going away %p (refs remaining=%u)", obj, rem);
            }, nullptr);
        }
        dispatchPopupEvent(p, CU_COLOR_POPUP_EV_DESTROYED, static_cast<int32_t>(self->slot), 0);
        return;
    }

    if (message != kDepMsgChanged || p->dead || !w.obj) return;

    if (self->slot == DepSlot::ColorIndex) {
        const int32_t val = ivGetInt(w.obj);
        dispatchPopupEvent(p, CU_COLOR_POPUP_EV_INDEX_CHANGED, val, 0);
    } else if (self->slot == DepSlot::UseDefault) {
        const int32_t val = ivGetInt(w.obj);
        const int32_t act = ivIsActive(w.obj) ? 1 : 0;
        dispatchPopupEvent(p, CU_COLOR_POPUP_EV_USE_DEFAULT, val, act);
    }
}

void* const kPopupDepVtable[4] = {
    reinterpret_cast<void*>(&popupDepQI),
    reinterpret_cast<void*>(&popupDepAddRef),
    reinterpret_cast<void*>(&popupDepRelease),
    reinterpret_cast<void*>(&popupDepUpdate),
};

bool attachWatchedObj(CuColorPopup_* p, WatchedObj& w, DepSlot slot, void* obj, bool addRefObj, const char* label)
{
    if (!p || !obj) return false;
    auto* dep = new PopupDep{ kPopupDepVtable, p, slot };
    uint32_t afterRef = 0;
    if (addRefObj && !sehAddRef(obj, &afterRef)) {
        delete dep;
        return false;
    }
    if (!cb::addDependent(obj, dep)) {
        if (addRefObj) sehRelease(obj);
        delete dep;
        return false;
    }
    w.obj = obj;
    w.dep = dep;
    w.depAttached = true;
    w.holdsRef = addRefObj;
    if (addRefObj) {
        CU_LOGD("color_popup: watching %s %p (refs=%u)", label, obj, afterRef);
    }
    return true;
}

// --- Hit-testing helpers ---
bool readViewBounds(void* uv, int32_t outBnd[4])
{
    const CoreSyms& s = syms();
    if (!uv || !s.viewGetBounds) return false;
    const int32_t* bnd = nullptr;
    if (!sehCallR(bnd, s.viewGetBounds, uv) || !bnd) return false;
    return sehCopy(bnd, outBnd, sizeof(int32_t) * 4);
}

bool isUControlBindingValue(void* uv, void* targetVal)
{
    if (!uv || !targetVal) return false;
    const CoreSyms& s = syms();
    uint8_t isCtrl = 0;
    if (!sehCallR(isCtrl, vslotFn(uv, s.slotFObjectIsTypeOf), uv, "UControl", static_cast<uint8_t>(1)) || !isCtrl)
        return false;
    void* val = nullptr;
    return sehRead(uv, s.offUControlValue, val) && val == targetVal;
}

CuColorPopupHit hitTestNodeRec(void* node, void* skipView, void* useDefaultVal,
                               int32_t parentOrigX, int32_t parentOrigY,
                               const colorlogic::DipRect& parentClip,
                               int32_t dipX, int32_t dipY, int depth)
{
    if (!node || depth > 24) return { CU_COLOR_HIT_NONE, -1 };
    const CoreSyms& s = syms();

    uint32_t nodeFlags = 0;
    if (!sehRead(node, s.offUINodeFlags, nodeFlags) || (nodeFlags & 1u) == 0) return { CU_COLOR_HIT_NONE, -1 };

    void* owner = nullptr;
    sehRead(node, s.offUINodeOwner, owner);
    if (owner) {
        if (owner == skipView) return { CU_COLOR_HIT_NONE, -1 };
        uint32_t uvFlags = 0;
        if (!sehRead(owner, s.offUViewFlags, uvFlags) || (uvFlags & 1u) == 0) return { CU_COLOR_HIT_NONE, -1 };
    }

    colorlogic::DipRect nodeClip = parentClip;
    int32_t childOrigX = parentOrigX;
    int32_t childOrigY = parentOrigY;
    if (depth > 0) {
        int32_t frame[4]{};
        int32_t bounds[4]{};
        if (!sehCopy(static_cast<const char*>(node) + s.offUINodeFrame, frame, sizeof(frame)) ||
            !sehCopy(static_cast<const char*>(node) + s.offUINodeBounds, bounds, sizeof(bounds))) {
            return { CU_COLOR_HIT_NONE, -1 };
        }
        nodeClip = colorlogic::computeNodeViewport(parentOrigX, parentOrigY, frame, bounds,
                                                   parentClip, childOrigX, childOrigY);
    }

    if (!colorlogic::rectContains(nodeClip, dipX, dipY)) return { CU_COLOR_HIT_NONE, -1 };

    if (owner) {
        void* vt = safeVtable(owner);
        if (vt && (vt == s.vtCmdColorCell || vt == s.vtValColorCell)) {
            int32_t slot = -1;
            if (sehRead(owner, s.offIndexCellSlot, slot) && slot >= 0) {
                return { CU_COLOR_HIT_SWATCH, slot };
            }
            return { CU_COLOR_HIT_NONE, -1 };
        }
        if (useDefaultVal && isUControlBindingValue(owner, useDefaultVal)) {
            return { CU_COLOR_HIT_USE_DEFAULT, -1 };
        }
    }

    void** data = nullptr;
    size_t byteLen = 0;
    if (!sehRead(node, s.offUINodeChildren, data) || !sehRead(node, s.offUINodeChildren + 8, byteLen) || !data)
        return { CU_COLOR_HIT_NONE, -1 };
    size_t n = byteLen >> 3;
    if (n > 2048) n = 2048;
    for (size_t i = 0; i < n; ++i) {
        void* chNode = nullptr;
        if (!sehCopy(data + i, &chNode, sizeof(chNode)) || !chNode) continue;
        const CuColorPopupHit hit = hitTestNodeRec(chNode, skipView, useDefaultVal,
                                                   childOrigX, childOrigY, nodeClip,
                                                   dipX, dipY, depth + 1);
        if (hit.kind != CU_COLOR_HIT_NONE) return hit;
    }
    return { CU_COLOR_HIT_NONE, -1 };
}

HWND hwndOfUWindow(void* win)
{
    if (!win) return nullptr;
    const int holderOff = sym::off("UWindow.platformHolder", 0x50);
    const int pwinOff   = sym::off("UWindow.platformWindow", 0x80);
    const int hwndSlot  = sym::off("IWin32Window.vslot.hwnd", 3);
    void* holder = nullptr;
    void* pwin = nullptr;
    if (!sehRead(win, holderOff, holder) || !holder) return nullptr;
    if (!sehRead(holder, pwinOff, pwin) || !pwin) return nullptr;
    void* w32 = nullptr;
    int32_t qr = kComNoInterface;
    HWND hwnd = nullptr;
    if (sehCallR(qr, vslotFn(pwin, 0), pwin, kIWin32WindowIid, &w32) && qr == kComResultOk && w32) {
        sehCallR(hwnd, vslotFn(w32, hwndSlot), w32);
        sehCallV(vslotFn(w32, 2), w32);
    }
    return (hwnd && IsWindow(hwnd) && GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId()) ? hwnd : nullptr;
}

// The first CuColorPopupInfo (before `watched`): a mod built against that header gets the fields it has.
constexpr uint32_t kPopupInfoV1 = offsetof(CuColorPopupInfo, watched);
static_assert(kPopupInfoV1 == 36, "CuColorPopupInfo: the first layout's fields moved");

void fillPopupInfoAll(const CuColorPopup_* p, CuColorPopupInfo& out)
{
    out.kind = p->kind;
    out.slotNow = INT32_MIN;
    out.hasPalette = 0;
    out.paletteCount = -1;
    out.paletteMatchesActive = 1;
    out.hasControllerResolved = 0;
    out.controllerResolvedArgb = 0;
    out.useDefaultActive = 1;
    // What step 1's mod asked of its watchers (`watchedColorIndex.obj != nullptr`): the dependent is attached right now
    // (not attached yet, failed to attach, detached by unwatch, or the value announced its destruction: not watched).
    out.watched = (p->wColorIndex.depAttached ? CU_COLOR_POPUP_WATCH_INDEX : 0) |
                  (p->wUseDefault.depAttached ? CU_COLOR_POPUP_WATCH_DEFAULT : 0);

    if (!p->ctrl || p->dead) return;
    const CoreSyms& s = syms();

    void* iv = p->wColorIndex.obj ? p->wColorIndex.obj : indexValueOfController(p->kind, p->ctrl);
    if (iv) out.slotNow = ivGetInt(iv);

    void* pal = paletteOfController(p->ctrl);
    void* activePal = activeProjectPalette(activeProjectRoot());
    out.hasPalette = pal ? 1 : 0;
    out.paletteCount = pal ? palCount(pal) : -1;
    out.paletteMatchesActive = colorlogic::popupPaletteMatchesActive(pal, activePal) ? 1 : 0;

    // N5: hasControllerResolved is TRACK / EVENT only (0 for APPLY / SELECT).
    if (p->kind == CU_COLOR_POPUP_TRACK || p->kind == CU_COLOR_POPUP_EVENT) {
        uint64_t gtk = 0;
        uint64_t* r = nullptr;
        if (sehCallR(r, s.evGetResolvedColor, p->ctrl, &gtk)) {
            out.hasControllerResolved = 1;
            out.controllerResolvedArgb = colorlogic::gtkColorToArgb(r ? *r : gtk) | 0xFF000000u;
        }
    }

    void* defVal = p->wUseDefault.obj ? p->wUseDefault.obj : useDefaultValueOfController(p->kind, p->ctrl);
    if (isWatchedBindingValue(defVal)) out.useDefaultActive = ivIsActive(defVal) ? 1 : 0;
}

// Writes only the first `out.structSize` bytes (at least kPopupInfoV1, checked by the callers).
void fillPopupInfo(const CuColorPopup_* p, CuColorPopupInfo& out)
{
    CuColorPopupInfo in{};
    in.structSize = out.structSize;
    fillPopupInfoAll(p, in);
    std::memcpy(&out, &in, std::min<size_t>(out.structSize, sizeof in));
}

} // namespace

// --- Teardown hooks called by service_color.cpp ---
void popupDisarmCallbacksOfOwner(const std::string& owner)
{
    for (CuColorPopup_* p : g_popups) {
        if (p->owner == owner) {
            p->watchFn = nullptr;
            p->watchUser = nullptr;
        }
    }
}

void popupDetachWatchersOfOwner(const std::string& owner)
{
    for (CuColorPopup_* p : g_popups) {
        if (p->owner == owner) detachAllWatchersOfPopup(p);
    }
}

void popupReleaseOfOwner(const std::string& owner, bool shuttingDown)
{
    std::vector<CuColorPopup_*> owned;
    for (CuColorPopup_* p : g_popups) {
        if (p->owner == owner) owned.push_back(p);
    }
    for (CuColorPopup_* p : owned) releasePopupInternal(p, shuttingDown);
}

void popupDisarmAllCallbacks()
{
    for (CuColorPopup_* p : g_popups) {
        p->watchFn = nullptr;
        p->watchUser = nullptr;
    }
}

void popupDetachAllWatchers()
{
    for (CuColorPopup_* p : g_popups) detachAllWatchersOfPopup(p);
}

void popupReleaseAll(bool shuttingDown)
{
    std::vector<CuColorPopup_*> all(g_popups.begin(), g_popups.end());
    for (CuColorPopup_* p : all) releasePopupInternal(p, shuttingDown);
}

} // namespace cucu::colorInternal

// ========================================================================= cubays.exp.color_popup v1 service table
namespace cucu::service {

using namespace cucu::colorInternal;

namespace {

bool validLivePopup(CuColorPopup popup)
{
    return popup && g_popups.count(popup) > 0 && !popup->dead && popup->ctrl != nullptr;
}

CuColorPopup svcAttach(const CuHost* self, void* siteController, CuColorPopupInfo* outInfo)
{
    if (!onUiThread() || !self || !siteController) return nullptr;
    if (outInfo && outInfo->structSize < kPopupInfoV1) return nullptr;
    std::string owner;
    if (!liveHostId(self, owner)) return nullptr;

    const CoreSyms& s = syms();
    void* ctrl = static_cast<char*>(siteController) - s.offPopupIControllerSubobj;
    const auto kindEnum = colorlogic::classifyEntryByVtable(safeVtable(ctrl), s.vtApplyCtrl, s.vtTrackCtrl,
                                                            s.vtEventCtrl, s.vtSelectCtrl);
    if (kindEnum == colorlogic::PopupKind::None) return nullptr;

    if (!paletteOfController(ctrl)) return nullptr;

    uint32_t afterRef = 0;
    if (!sehAddRef(ctrl, &afterRef)) return nullptr;

    auto* p = new CuColorPopup_();
    p->owner = std::move(owner);
    p->kind = static_cast<int32_t>(kindEnum);
    p->ctrl = ctrl;
    p->ctrlOwned = true;
    p->dead = false;
    g_popups.insert(p);

    // Entries 2 & 3 (MEventColorControllerBase) emit kDestroyed (0x277D6AD); attach a lifetime watcher.
    // Entries 1 & 4 do NOT emit kDestroyed — never attach IDependent to them (N1).
    if (p->kind == CU_COLOR_POPUP_TRACK || p->kind == CU_COLOR_POPUP_EVENT) {
        attachWatchedObj(p, p->wCtrl, DepSlot::Controller, ctrl, /*addRefObj=*/false, "ctrl");
    }

    if (outInfo) fillPopupInfo(p, *outInfo);
    return p;
}

void svcDetach(CuColorPopup popup)
{
    if (!onUiThread() || !popup) return;
    if (!g_popups.count(popup)) return;
    releasePopupInternal(popup, false);
}

int svcInfo(CuColorPopup popup, CuColorPopupInfo* outInfo)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!popup || !outInfo || outInfo->structSize < kPopupInfoV1) return CU_COLOR_BAD_ARG;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;
    fillPopupInfo(popup, *outInfo);
    return CU_COLOR_OK;
}

int svcReadTargetColor(CuColorPopup popup, int32_t role, CuColorPopupTargetColor* out)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!popup || !out || out->structSize < sizeof(CuColorPopupTargetColor)) return CU_COLOR_BAD_ARG;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;

    out->exists = 0;
    out->hasDirect = 0;
    out->directArgb = 0;
    out->hasSlot = 0;
    out->slot = -1;
    out->hasControllerColor = 0;
    out->controllerColorArgb = 0;
    out->hasDefaultColor = 0;
    out->defaultColorArgb = 0;

    const CoreSyms& s = syms();
    void* targetObj = nullptr;
    bool isTrackRole = false;

    switch (role) {
    case CU_POPUP_TARGET_FIRST_EVENT:
        if (popup->kind == CU_COLOR_POPUP_APPLY) targetObj = firstSelectedEventOfView(popup->ctrl);
        break;
    case CU_POPUP_TARGET_FIRST_EVENT_TRACK:
        isTrackRole = true;
        if (popup->kind == CU_COLOR_POPUP_APPLY) {
            if (void* ev = firstSelectedEventOfView(popup->ctrl)) {
                sehCallR(targetObj, s.evGetTrack, ev);
            }
        }
        break;
    case CU_POPUP_TARGET_FIRST_TRACK:
        isTrackRole = true;
        if (popup->kind == CU_COLOR_POPUP_APPLY) {
            void* root = previewRootOfPopup(popup);
            std::vector<void*> selTracks;
            if (root && collectSelectedTracksInRoot(root, selTracks) && !selTracks.empty()) {
                targetObj = selTracks[0];
            }
        }
        break;
    case CU_POPUP_TARGET_CTRL_EVENT:
        if (popup->kind == CU_COLOR_POPUP_TRACK || popup->kind == CU_COLOR_POPUP_EVENT) {
            sehRead(popup->ctrl, s.offEventCtrlTarget, targetObj);
        }
        break;
    case CU_POPUP_TARGET_CTRL_EVENT_TRACK:
        isTrackRole = true;
        if (popup->kind == CU_COLOR_POPUP_EVENT) {
            void* ev = nullptr;
            if (sehRead(popup->ctrl, s.offEventCtrlTarget, ev) && ev) {
                sehCallR(targetObj, s.evGetTrack, ev);
            }
        }
        break;
    default:
        return CU_COLOR_BAD_ARG;
    }

    if (!targetObj) return CU_COLOR_OK;
    out->exists = 1;

    uint32_t directArgb = 0;
    if (colrOfObject(targetObj, directArgb)) {
        out->hasDirect = 1;
        out->directArgb = directArgb;
    }
    int32_t slotIdx = -1;
    if (farbOfObject(targetObj, slotIdx)) {
        out->hasSlot = 1;
        out->slot = slotIdx;
    }
    if (isTrackRole) {
        uint32_t cArgb = 0;
        if (trackControllerResolvedColor(targetObj, cArgb)) {
            out->hasControllerColor = 1;
            out->controllerColorArgb = cArgb;
        }
        uint32_t dArgb = 0;
        if (defaultColorOfTrack(targetObj, dArgb)) {
            out->hasDefaultColor = 1;
            out->defaultColorArgb = dArgb;
        }
    }
    return CU_COLOR_OK;
}

int svcSelectColorAt(CuColorPopup popup, int32_t index, uint32_t* outArgb)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!popup || !outArgb) return CU_COLOR_BAD_ARG;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;
    void* pal = paletteOfController(popup->ctrl);
    if (!pal) return CU_COLOR_FAILED;
    const CoreSyms& s = syms();
    void* ics = static_cast<char*>(pal) + s.offUColorSetIface;
    uint32_t argb = 0;
    if (!sehCallR(argb, vslotFn(ics, s.slotIColorSetGetColor), ics, index)) return CU_COLOR_FAILED;
    *outArgb = argb;
    return CU_COLOR_OK;
}

int svcPopupPaletteGet(CuColorPopup popup, int32_t index, CuColorSlot* out)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!popup || !out || out->structSize < sizeof(CuColorSlot)) return CU_COLOR_BAD_ARG;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;
    out->argb = 0;
    out->name[0] = '\0';
    void* pal = paletteOfController(popup->ctrl);
    if (!pal) return CU_COLOR_NO_PROJECT;
    const int32_t count = palCount(pal);
    if (index < 0 || index >= count) return CU_COLOR_OUT_OF_RANGE;
    uint32_t argb = 0;
    if (!palGetArgbChecked(pal, index, argb)) return CU_COLOR_FAILED;
    std::string name;
    palGetNameUtf8(pal, index, name);
    out->argb = argb;
    colorlogic::copyUtf8Truncated(name, out->name, sizeof(out->name));
    return CU_COLOR_OK;
}

int svcPopupPaletteFind(CuColorPopup popup, uint32_t argb, const char* nameUtf8, uint32_t matchFlags, int32_t* outIndex)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!popup) return CU_COLOR_BAD_ARG;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;
    void* pal = paletteOfController(popup->ctrl);
    return palFindCore(pal, argb, nameUtf8, matchFlags, outIndex);
}

int svcPopupPaletteAppend(const CuHost* self, CuColorPopup popup, const char* nameUtf8, uint32_t argb, int32_t* outIndex)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    std::string owner;
    if (!self || !liveHostId(self, owner) || !popup) return CU_COLOR_BAD_ARG;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;
    void* pal = paletteOfController(popup->ctrl);
    return palAppendCore(pal, nameUtf8, argb, outIndex);
}

int svcApplySlot(CuColorPopup popup, int32_t slot, int wasAppended)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!popup || slot < 0) return CU_COLOR_BAD_ARG;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;

    const CoreSyms& s = syms();
    void* pal = paletteOfController(popup->ctrl);
    const auto kindEnum = static_cast<colorlogic::PopupKind>(popup->kind);

    switch (colorlogic::applyPathOfEntry(kindEnum)) {
    case colorlogic::ApplyPath::ApplyIndex:
        if (safeVtable(popup->ctrl) != s.vtApplyCtrl) return CU_COLOR_STALE;
        return sehCallV(s.applyIndex, popup->ctrl, slot) ? CU_COLOR_OK : CU_COLOR_FAILED;

    case colorlogic::ApplyPath::SetIndexRaisingMax: {
        void* expectedVt = (popup->kind == CU_COLOR_POPUP_TRACK) ? s.vtTrackCtrl : s.vtEventCtrl;
        if (safeVtable(popup->ctrl) != expectedVt) return CU_COLOR_STALE;
        void* iv = indexValueOfController(popup->kind, popup->ctrl);
        if (!iv) return CU_COLOR_FAILED;
        const int32_t mx = ivGetMax(iv);
        if (colorlogic::shouldRaiseIndexMax(wasAppended != 0, slot, mx)) {
            const int32_t count = pal ? palCount(pal) : -1;
            ivSetMax(iv, colorlogic::raisedIndexMax(slot, count));
        }
        return ivSetIntNotify(iv, slot) ? CU_COLOR_OK : CU_COLOR_FAILED;
    }

    case colorlogic::ApplyPath::SetIndex: {
        if (safeVtable(popup->ctrl) != s.vtSelectCtrl) return CU_COLOR_STALE;
        void* iv = indexValueOfController(popup->kind, popup->ctrl);
        if (!iv) return CU_COLOR_FAILED;
        return ivSetIntNotify(iv, slot) ? CU_COLOR_OK : CU_COLOR_FAILED;
    }

    case colorlogic::ApplyPath::None:
        return CU_COLOR_BAD_ARG;
    }
    return CU_COLOR_FAILED;
}

int svcDeleteSlot(const CuHost* self, CuColorPopup popup, int32_t index, const char* undoTitleUtf8)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!self || !popup) return CU_COLOR_BAD_ARG;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;
    void* pal = paletteOfController(popup->ctrl);
    void* entry4ResetVal = nullptr;
    if (popup->kind == CU_COLOR_POPUP_SELECT && safeVtable(popup->ctrl) == syms().vtSelectCtrl) {
        entry4ResetVal = indexValueOfController(popup->kind, popup->ctrl);
    }
    return palDeleteUndoableCore(self, pal, index, undoTitleUtf8, entry4ResetVal);
}

int svcRaiseMaxOnOpen(CuColorPopup popup, int32_t* outPriorIndex)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!popup) return CU_COLOR_BAD_ARG;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;
    if (popup->kind != CU_COLOR_POPUP_APPLY) return 0;

    void* iv = popup->wColorIndex.obj ? popup->wColorIndex.obj : indexValueOfController(popup->kind, popup->ctrl);
    void* pal = paletteOfController(popup->ctrl);
    if (!isWatchedIntValue(iv)) return 0;
    const int32_t count = pal ? palCount(pal) : 0;
    const int32_t curMax = ivGetMax(iv);
    if (!colorlogic::shouldRaiseMaxOnOpen(count, curMax)) return 0;
    const int32_t prior = ivGetInt(iv);
    if (!ivSetMax(iv, count - 1)) return CU_COLOR_FAILED;
    if (outPriorIndex) *outPriorIndex = prior;
    return 1;
}

int svcWatch(CuColorPopup popup, CuColorPopupEventFn fn, void* user)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!popup || !fn) return CU_COLOR_BAD_ARG;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;

    detachUserWatchers(popup);
    popup->watchFn = fn;
    popup->watchUser = user;

    if (void* iv = indexValueOfController(popup->kind, popup->ctrl)) {
        if (isWatchedIntValue(iv)) {
            attachWatchedObj(popup, popup->wColorIndex, DepSlot::ColorIndex, iv, /*addRefObj=*/true, "colorIndex");
        }
    }
    if (void* defVal = useDefaultValueOfController(popup->kind, popup->ctrl)) {
        if (isWatchedBindingValue(defVal)) {
            attachWatchedObj(popup, popup->wUseDefault, DepSlot::UseDefault, defVal, /*addRefObj=*/true, "useDefault");
        }
    }
    // A popup whose colorIndex cannot be followed still works; the mod reads CuColorPopupInfo::watched and warns itself.
    if (!popup->wColorIndex.obj) {
        CU_LOGD("color_popup: popup %p: colorIndex is not followed (no value of the expected class, or it could not be attached)",
                static_cast<const void*>(popup));
    }
    return CU_COLOR_OK;
}

void svcUnwatch(CuColorPopup popup)
{
    if (!onUiThread() || !popup) return;
    if (!g_popups.count(popup)) return;
    detachUserWatchers(popup);
}

int svcHitTest(CuColorPopup popup, CuView anyView, CuView skipView, int32_t clientX, int32_t clientY,
               CuColorPopupHit* outHit)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!popup || !anyView || !outHit) return CU_COLOR_BAD_ARG;
    outHit->kind = CU_COLOR_HIT_NONE;
    outHit->slot = -1;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;

    const CoreSyms& s = syms();
    void* win = nullptr;
    if (!sehCallR(win, vslotFn(anyView, s.slotUViewGetWindow), anyView) || !win) return CU_COLOR_OK;
    void* winVt = safeVtable(win);
    if (winVt != s.vtUPanel && winVt != s.vtUPopupWindow) return CU_COLOR_OK;

    HWND hwnd = hwndOfUWindow(win);
    if (!hwnd) return CU_COLOR_OK;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return CU_COLOR_OK;

    int32_t wb[4]{};
    if (!readViewBounds(win, wb)) return CU_COLOR_OK;
    const int32_t winDipW = wb[2] - wb[0];
    const int32_t winDipH = wb[3] - wb[1];
    int32_t dipX = 0, dipY = 0;
    if (!colorlogic::clientPxToDip(clientX, clientY, rc.right - rc.left, rc.bottom - rc.top,
                                   winDipW, winDipH, dipX, dipY)) {
        return CU_COLOR_OK;
    }

    void* rootNode = nullptr;
    if (!sehRead(win, s.offUViewNode, rootNode) || !rootNode) return CU_COLOR_OK;
    void* defVal = popup->wUseDefault.obj ? popup->wUseDefault.obj : useDefaultValueOfController(popup->kind, popup->ctrl);
    const colorlogic::DipRect rootClip{ 0, 0, winDipW, winDipH };
    *outHit = hitTestNodeRec(rootNode, skipView, defVal, 0, 0, rootClip, dipX, dipY, 0);
    return CU_COLOR_OK;
}

int svcPreviewPreflight(CuColorPopup popup, int32_t* outHasRoot, int32_t* outRootIsActive, int32_t* outRootIsOpen)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!popup) return CU_COLOR_BAD_ARG;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;
    void* root = previewRootOfPopup(popup);
    if (outHasRoot) *outHasRoot = root ? 1 : 0;
    if (outRootIsActive) *outRootIsActive = (root && root == activeProjectRoot()) ? 1 : 0;
    if (outRootIsOpen) *outRootIsOpen = (root && projectRootOpen(root)) ? 1 : 0;
    return CU_COLOR_OK;
}

CuColorPreview svcPopupPreviewBegin(const CuHost* self, CuColorPopup popup, uint32_t argb, int* outTargetCount)
{
    if (outTargetCount) *outTargetCount = 0;
    if (!onUiThread() || !self || !popup) return 0;
    std::string owner;
    if (!liveHostId(self, owner)) return 0;
    if (!validLivePopup(popup)) return 0;
    if (popup->kind != CU_COLOR_POPUP_APPLY && popup->kind != CU_COLOR_POPUP_TRACK && popup->kind != CU_COLOR_POPUP_EVENT)
        return 0;

    void* root = previewRootOfPopup(popup);
    if (!root || root != activeProjectRoot() || !projectRootOpen(root)) return 0;

    std::vector<PreviewTargetSpec> specs;
    std::vector<void*> selKey;
    if (!collectPopupPreviewTargets(popup, root, specs, selKey) || specs.empty()) return 0;

    return beginPreviewSession(owner, PreviewKind::Popup, root, popup, popup->ctrl, popup->kind,
                               specs, std::move(selKey), argb, outTargetCount);
}

int svcPopupPreviewSet(CuColorPreview token, uint32_t argb, int runListNotifies)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    return setPreviewSession(token, PreviewKind::Popup, argb, runListNotifies);
}

int svcPopupPreviewFlush(CuColorPreview token)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    return flushPreviewSession(token, PreviewKind::Popup);
}

int svcPopupPreviewEnd(CuColorPopup popup, CuColorPreview token, CuColorPopupPreviewEndInfo* outInfo)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!popup) return CU_COLOR_BAD_ARG;
    return endPreviewSession(token, PreviewKind::Popup, popup, outInfo);
}

int svcPopupPreviewCheck(CuColorPopup popup, CuColorPreview token, uint32_t checkFlags)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    constexpr uint32_t kKnownFlags = CU_COLOR_PREVIEW_CHECK_ACTIVE_PROJECT |
                                     CU_COLOR_PREVIEW_CHECK_POPUP_ROOT |
                                     CU_COLOR_PREVIEW_CHECK_SELECTION;
    // Rework 2 review note #2: checkFlags == 0 or unknown bits -> CU_COLOR_BAD_ARG.
    if (!popup || !token || checkFlags == 0 || (checkFlags & ~kKnownFlags) != 0) return CU_COLOR_BAD_ARG;
    if (!validLivePopup(popup)) return CU_COLOR_STALE;

    bool wrongKind = false;
    const PreviewSession* sess = findPreviewSession(token, PreviewKind::Popup, popup, &wrongKind);
    if (!sess) return wrongKind ? CU_COLOR_BAD_ARG : CU_COLOR_STALE;

    if (checkFlags & CU_COLOR_PREVIEW_CHECK_ACTIVE_PROJECT) {
        if (activeProjectRoot() != sess->root) return 1;
    }
    if (checkFlags & CU_COLOR_PREVIEW_CHECK_POPUP_ROOT) {
        void* pr = previewRootOfPopup(popup);
        if (!pr || pr != sess->root) return 1;
    }
    if (checkFlags & CU_COLOR_PREVIEW_CHECK_SELECTION) {
        if (popup->kind == CU_COLOR_POPUP_APPLY) {
            std::vector<PreviewTargetSpec> curSpecs;
            std::vector<void*> curKey;
            collectPopupPreviewTargets(popup, sess->root, curSpecs, curKey);
            if (curKey != sess->selectionKey) return 2;
        }
    }
    return 0;
}

const CuColorPopupApi kTable = {
    CU_COLOR_POPUP_API_VERSION, (uint32_t)sizeof(CuColorPopupApi), 0, 0,
    svcAttach,
    svcDetach,
    svcInfo,
    svcReadTargetColor,
    svcSelectColorAt,
    svcPopupPaletteGet,
    svcPopupPaletteFind,
    svcPopupPaletteAppend,
    svcApplySlot,
    svcDeleteSlot,
    svcRaiseMaxOnOpen,
    svcWatch,
    svcUnwatch,
    svcHitTest,
    svcPreviewPreflight,
    svcPopupPreviewBegin,
    svcPopupPreviewSet,
    svcPopupPreviewFlush,
    svcPopupPreviewEnd,
    svcPopupPreviewCheck,
};

const void* initColorPopup(std::string& why)
{
    if (!ensureCoreSyms(/*needPopupAndDependents=*/true, why)) return nullptr;
    return &kTable;
}

void onPopupModDisconnect(const std::string& modId, bool faulted)
{
    teardownOwner(modId, faulted);
}

void onPopupBeforeStopMods()
{
    teardownAll(/*shuttingDown=*/true);
}

void onPopupShutdown()
{
    teardownAll(/*shuttingDown=*/true);
}

} // namespace

extern const Desc kColorPopupService = {
    CU_SVC_COLOR_POPUP_NAME, CU_COLOR_POPUP_API_VERSION, true,
    initColorPopup, onPopupModDisconnect, onPopupBeforeStopMods, onPopupShutdown,
};

} // namespace cucu::service
