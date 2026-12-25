#include <windows.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/iupdatehandler.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "canvas.h"
#include "com.h"
#include "cubase.h"
#include "hooks.h"
#include "i18n.h"
#include "log.h"
#include "model.h"
#include "runtime.h"
#include "symbols.h"
#include "topbar.h"

using namespace Steinberg;

namespace cucu::topbar {

namespace {

constexpr int32_t kMenuNoSelectedCmd = -99999999;   // 0xFA0A1F01 in Cubase UMenu::popup

int O(const char* n) { return sym::off(n); }

void writeTopbarState(CuInsertTopbarState* out, const CuInsertTopbarState& src)
{
    if (!out) return;
    uint32_t cap = out->structSize;
    size_t n = (cap == 0 || cap > sizeof(CuInsertTopbarState))
        ? sizeof(CuInsertTopbarState)
        : (size_t)cap;
    if (n >= sizeof(uint32_t)) {
        memcpy(out, &src, n);
        out->structSize = (uint32_t)n;
    } else if (n > 0) {
        memset(out, 0, n);
    }
}

// Converts (canvas, anchorDip) into Cubase screen units (and optionally Win32 screen px + DPI
// scale for monitor work-area clamping). Falls back to Cubase's current cursor position when
// canvas or anchor is NULL or unavailable.
bool resolveAnchor(Canvas* c, const CuPoint* anchor, int32_t outPt[2], POINT* outWinPx = nullptr, float* outScale = nullptr)
{
    outPt[0] = outPt[1] = 0;
    if (outWinPx) { outWinPx->x = 0; outWinPx->y = 0; }
    if (outScale) *outScale = 1.f;

    if (c && anchor && std::isfinite(anchor->x) && std::isfinite(anchor->y) && Canvas::isAlive(c) && c->hwnd()) {
        float sc = Canvas::safeScale(c);
        POINT winPx{ (LONG)std::lround(anchor->x * sc), (LONG)std::lround(anchor->y * sc) };
        ClientToScreen(c->hwnd(), &winPx);
        if (outWinPx) *outWinPx = winPx;
        if (outScale) *outScale = sc;

        // Primary path: UPlugView + Cubase's own UView::localToScreen (exact across all DPI/monitor setups).
        if (Canvas* top = Canvas::topHost(c); top && top->frame()) {
            if (void* upv = cb::findUPlugView(static_cast<IPlugView*>(top), top->frame())) {
                double dx = anchor->x, dy = anchor->y;
                if (c != top && top->hwnd()) {
                    POINT rel{ (LONG)std::lround(anchor->x * sc), (LONG)std::lround(anchor->y * sc) };
                    MapWindowPoints(c->hwnd(), top->hwnd(), &rel, 1);
                    float tsc = Canvas::safeScale(top);
                    dx = rel.x / (double)tsc;
                    dy = rel.y / (double)tsc;
                }
                int32_t pt[2] = { (int32_t)std::lround(dx), (int32_t)std::lround(dy) };
                if (cb::viewLocalToScreen(upv, pt)) {
                    outPt[0] = pt[0];
                    outPt[1] = pt[1];
                    return true;
                }
            }
        }

        // Fallback (e.g. popup canvas without a UPlugView): offset from Cubase's cursor position.
        int32_t curCb[2] = {};
        POINT curWin{};
        if (cb::mouseScreenPos(curCb) && GetCursorPos(&curWin)) {
            outPt[0] = curCb[0] + (int32_t)std::lround((winPx.x - curWin.x) / sc);
            outPt[1] = curCb[1] + (int32_t)std::lround((winPx.y - curWin.y) / sc);
            return true;
        }
    }

    POINT curPx{};
    bool haveCur = GetCursorPos(&curPx) != FALSE;
    if (outWinPx) *outWinPx = curPx;
    if (outScale) *outScale = haveCur ? Canvas::monitorScaleForPoint(curPx) : 1.f;
    return cb::mouseScreenPos(outPt);
}

uintptr_t fstringVtable()
{
    static uintptr_t vt = hooks::vtableOf(".?AVFString@Steinberg@@", 0);
    return vt;
}

// ---------------------------------------------------------------------------
// Isolated SEH wrappers (no C++ objects with destructors inside __try frames)
// ---------------------------------------------------------------------------
using UMenuCtorFn = void* (__fastcall*)(void*, const wchar_t*, uint32_t, const void*);
using UMenuAddItemFn = void* (__fastcall*)(void*, const wchar_t*, int32_t, void*, const void*, uint32_t);
using UMenuCleanupFn = bool (__fastcall*)(void*);
using UMenuPopupFn = int32_t (__fastcall*)(void*, const int32_t*, int32_t, int32_t*, int32_t, void**, void*);
using FMessageCtorFn = void* (__fastcall*)(void*, const char*);
using FMessageDtorFn = void (__fastcall*)(void*);
using FMessageSetObjFn = void (__fastcall*)(void*, const char*, void*, bool);
using FMessageSetIntFn = void (__fastcall*)(void*, const char*, int64_t);
using FStringCtorFn = void* (__fastcall*)(void*);
using FStringDtorFn = void (__fastcall*)(void*);
using UPopupCtorFn = void* (__fastcall*)(void*, const int32_t*, uint32_t, const wchar_t*);
using UWinSetFlagFn = void (__fastcall*)(void*, uint32_t, bool);
using UWinSetCloseDeactFn = void (__fastcall*)(void*, bool);
using UWinCloseFn = void (__fastcall*)(void*);
using OpenPresetBrowserFn = void (__fastcall*)(void*, const int32_t*);
using PresetCtrlCtorFn = void* (__fastcall*)(void*, void*, int32_t, void*);
using PresetCtrlOpenFn = bool (__fastcall*)(void*, const int32_t*);
using PresetCtrlWalkFn = bool (__fastcall*)(void*, void*, void*, int32_t*, int32_t, void*, int32_t*);
using CreateViewForEffectFn = void* (__fastcall*)(void*);
using ResolveFocusedDevFn = void* (__fastcall*)(void*);
using SetFocusedLockedFn = void (__fastcall*)(void*, bool, int32_t);
using StringValueSetFn = void (__fastcall*)(void*, const wchar_t*);
using UHostPlugViewCreateFn = void* (__fastcall*)(void*, bool, bool);

void* sehLookupValue(void* ictrl, int slot, const char* name)
{
    __try { return cb::vcall<void*>(ictrl, slot, name); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool sehCheckCondition(void* ictrl, int slot, const char* name)
{
    __try { return cb::vcall<bool>(ictrl, slot, name); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void* sehGetUnitNode(void* effect, int slot, int32_t idx)
{
    __try { return cb::vcall<void*>(effect, slot, idx); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

void* sehGetPresetChoiceValue(void* node, int slot)
{
    __try { return cb::vcall<void*>(node, slot); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

const char* sehDevicePath(void* devSubobj, int slot)
{
    __try { return cb::vcall<const char*>(devSubobj, slot); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool sehChanged(void* obj, int slot, int32_t msg)
{
    __try { cb::vcall<void>(obj, slot, msg); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehAddRef(void* obj)
{
    __try { if (!obj) return false; cb::vcall<uint32_t>(obj, 1); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void sehRelease(void* obj)
{
    __try { if (obj) cb::vcall<uint32_t>(obj, 2); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void* sehMenuCtor(UMenuCtorFn fn, void* mem, uint32_t flags)
{
    alignas(16) unsigned char emptyIcon[0x68] = {};
    __try { return fn(mem, nullptr, flags, emptyIcon); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool sehMenuAddItem(UMenuAddItemFn fn, void* menu, const wchar_t* text, int32_t tag, void* target, uint32_t flags)
{
    alignas(16) unsigned char emptyIcon[0x68] = {};
    __try { return fn(menu, text, tag, target, emptyIcon, flags) != nullptr; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

int sehMenuCount(void* menu, int subOff, int slot)
{
    __try { return cb::vcall<int32_t>((char*)menu + subOff, slot); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

void sehMenuRemoveAll(void* menu, int subOff, int slot)
{
    __try { cb::vcall<int32_t>((char*)menu + subOff, slot); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool sehMenuCleanup(UMenuCleanupFn fn, void* menu)
{
    __try { return fn(menu); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

int32_t sehMenuPopup(UMenuPopupFn fn, void* menu, const int32_t pt[2], int32_t checkItem, int32_t* outTag,
                     int32_t defaultCmd = kMenuNoSelectedCmd)
{
    __try { return fn(menu, pt, checkItem, outTag, defaultCmd, nullptr, nullptr); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

bool sehGetRange(void* val, int minSlot, int maxSlot, int32_t& outMin, int32_t& outMax)
{
    __try {
        outMin = cb::vcall<int32_t>(val, minSlot);
        outMax = cb::vcall<int32_t>(val, maxSlot);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outMin = 0; outMax = -1;
        return false;
    }
}

void sehValueAtIndexInner(void* val, int slot, int32_t idx, FStringCtorFn fctor, FStringDtorFn fdtor,
                          uintptr_t fstrVt, void* fstrBuf, void (*readCb)(void* fstr, void* ctx), void* ctx)
{
    bool constructed = false;
    __try {
        fctor(fstrBuf);
        *reinterpret_cast<uintptr_t*>(fstrBuf) = fstrVt;
        constructed = true;
        cb::vcall<void>(val, slot, idx, fstrBuf);
        readCb(fstrBuf, ctx);
    } __finally {
        if (constructed) fdtor(fstrBuf);
    }
}

bool sehValueAtIndex(void* val, int slot, int32_t idx, FStringCtorFn fctor, FStringDtorFn fdtor,
                     uintptr_t fstrVt, void* fstrBuf, void (*readCb)(void* fstr, void* ctx), void* ctx)
{
    __try {
        sehValueAtIndexInner(val, slot, idx, fctor, fdtor, fstrVt, fstrBuf, readCb, ctx);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void sehBuildContextMenuInner(void* effect, void* menu, int notifySlot, int attrOff,
                              FMessageCtorFn ctor, FMessageDtorFn dtor,
                              FMessageSetObjFn setObj, FMessageSetIntFn setInt)
{
    alignas(16) unsigned char msg[0x40] = {};
    bool constructed = false;
    __try {
        ctor(msg, "ContextMenu");
        constructed = true;
        setObj(msg + attrOff, "Menu", menu, false);
        setInt(msg, "Global Wanted", 1);
        cb::vcall<int32_t>(effect, notifySlot, msg);
    } __finally {
        if (constructed) dtor(msg);
    }
}

bool sehBuildContextMenu(void* effect, void* menu, int notifySlot, int attrOff,
                         FMessageCtorFn ctor, FMessageDtorFn dtor,
                         FMessageSetObjFn setObj, FMessageSetIntFn setInt)
{
    __try {
        sehBuildContextMenuInner(effect, menu, notifySlot, attrOff, ctor, dtor, setObj, setInt);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool sehOpenPresetBrowser(OpenPresetBrowserFn fn, void* effect, const int32_t pt[2])
{
    __try { fn(effect, pt); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void* sehCreatePresetCtrl(PresetCtrlCtorFn ctor, void* mem, void* effect)
{
    __try { return ctor(mem, nullptr, 0, effect); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool sehOpenPresetCtrlPopup(PresetCtrlOpenFn fn, void* ctrl, const int32_t pt[2])
{
    __try { return fn(ctrl, pt); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehProbePresetList(void* ctrl, int provOff, int unitNodeSlot, int progListSlot,
                        int unitCountSlot, int subListCountSlot, int progCountSlot,
                        void*& outUnitNode, void*& outProgList, bool& outUsePopupWindow)
{
    outUnitNode = nullptr;
    outProgList = nullptr;
    outUsePopupWindow = false;
    __try {
        void* prov = *reinterpret_cast<void**>((char*)ctrl + provOff);
        if (!prov) return false;
        void* unit = cb::vcall<void*>(prov, unitNodeSlot, (int32_t)0);
        if (!unit) unit = prov;
        void* list = cb::vcall<void*>(unit, progListSlot, (int32_t)0);
        if (!list) return false;
        int32_t units = cb::vcall<int32_t>(prov, unitCountSlot);
        int32_t subs = cb::vcall<int32_t>(list, subListCountSlot);
        int32_t progs = cb::vcall<int32_t>(list, progCountSlot);
        outUnitNode = unit;
        outProgList = list;
        outUsePopupWindow = (units > 1) || (subs > 0) || (progs > 30);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outUnitNode = nullptr;
        outProgList = nullptr;
        outUsePopupWindow = false;
        return false;
    }
}

bool sehWalkPrograms(PresetCtrlWalkFn fn, void* ctrl, void* menu, void* progList,
                     int32_t* nextTag, int32_t targetTag, void* unitNode, int32_t* outCheckedTag)
{
    __try { return fn(ctrl, menu, progList, nextTag, targetTag, unitNode, outCheckedTag); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void* sehCreateViewForEffect(CreateViewForEffectFn fn, void* effect)
{
    __try { return fn(effect); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

void* sehPopupCtor(UPopupCtorFn ctor, void* mem, const int32_t screenRect[4])
{
    __try { return ctor(mem, screenRect, 0x400u, nullptr); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool sehConfigurePopup(UWinSetFlagFn setFlag, UWinSetCloseDeactFn setDeact, void* win, int flagsOff)
{
    __try {
        setFlag(win, 0x20000u, true);
        setFlag(win, 0x40000u, true);
        setDeact(win, true);
        *reinterpret_cast<uint32_t*>((char*)win + flagsOff) |= 0x8000u;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- UHostPlugView: Cubase's view-in-an-HWND wrapper, driven as a VST3 host drives a plug-in's IPlugView ----
IPlugView* sehCreateHostPlugView(UHostPlugViewCreateFn fn, void* view)
{
    __try { return static_cast<IPlugView*>(fn(view, false, false)); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool sehPvSetScale(IPlugView* pv, float scale)
{
    __try {
        IPlugViewContentScaleSupport* ss = nullptr;
        if (pv->queryInterface(IPlugViewContentScaleSupport_iid, reinterpret_cast<void**>(&ss)) != kResultOk || !ss) return false;
        ss->setContentScaleFactor(scale);
        ss->release();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool sehPvAttached(IPlugView* pv, HWND parent)
{
    __try { return pv->attached(parent, kPlatformTypeHWND) == kResultOk; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehPvOnSize(IPlugView* pv, ViewRect* r)
{
    __try { return pv->onSize(r) == kResultOk; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void sehPvRemoved(IPlugView* pv)
{
    __try { pv->removed(); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void sehPvRelease(IPlugView* pv)
{
    __try { pv->release(); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// UHostPlugView::attached (0x35C3970) hands the hosted view (IPlugView+0x40) to the window without taking a reference of
// its own; the window's teardown releases it, so the view is already gone (measured: reference count -1000) when Cubase
// destroys the window first. removed() (0x35C7350) takes the missing reference before it closes the window, and works on
// the window pointer at IPlugView+0x38 without asking whether it is still alive (null: it does nothing at all). The
// destructor (0x35C3350) releases the view at +0x40 and the frame at +0x48 (not +0x38). After Cubase's own teardown both
// pointers are cleared, so the release that follows neither releases the view a second time nor touches the dead window.
// The hosted UView is at IPlugView+0x40 (symbols.cpp "UHostPlugView.window" 0x38, +8).
constexpr int kPvViewOff = 0x40;

void sehClearPvViewAndWindow(IPlugView* pv, int winOff)
{
    __try {
        *reinterpret_cast<void**>(reinterpret_cast<char*>(pv) + kPvViewOff) = nullptr;
        *reinterpret_cast<void**>(reinterpret_cast<char*>(pv) + winOff) = nullptr;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

bool sehAddView(void* win, int addViewSlot, void* view)
{
    __try { cb::vcall<void>(win, addViewSlot, view); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehShowWindow(void* win, int showSlot)
{
    __try { cb::vcall<void>(win, showSlot); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehCloseWindow(UWinCloseFn fn, void* win)
{
    __try { fn(win); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void* sehResolveFocusedDevice(ResolveFocusedDevFn fn, void* follower)
{
    __try { return fn(follower); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool sehSetFocusedLocked(SetFocusedLockedFn fn, void* follower, bool locked, int32_t mode)
{
    __try { fn(follower, locked, mode); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehSetStringValue(StringValueSetFn fn, void* strVal, const wchar_t* text)
{
    __try { fn(strVal, text); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehReadInt32(const void* addr, int32_t& out)
{
    __try { out = *reinterpret_cast<const int32_t*>(addr); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehWriteInt32(void* addr, int32_t val)
{
    __try { *reinterpret_cast<int32_t*>(addr) = val; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehWriteUint8(void* addr, uint8_t val)
{
    __try { *reinterpret_cast<uint8_t*>(addr) = val; return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ---------------------------------------------------------------------------
// Effect IController helpers (use cached cb::guard to avoid repeated vcalls)
// ---------------------------------------------------------------------------
void* effectICtrl(void* effect)
{
    if (!effect || !sym::trusted() || !cb::guard(effect, "VstCtrlEffect")) return nullptr;
    int off = O("Effect.controllerSubobj");
    return off > 0 ? (char*)effect + off : nullptr;
}

void* icLookupVal(void* ic, const char* name)
{
    int slot = O("IController.vslot.lookupValue");
    return (ic && slot > 0 && name) ? sehLookupValue(ic, slot, name) : nullptr;
}

bool icCheckCond(void* ic, const char* name)
{
    int slot = O("IController.vslot.checkCondition");
    return (ic && slot > 0 && name) && sehCheckCondition(ic, slot, name);
}

void* lookupVal(void* effect, const char* name) { return icLookupVal(effectICtrl(effect), name); }
bool  checkCond(void* effect, const char* name) { return icCheckCond(effectICtrl(effect), name); }

void* focusedFollower()
{
    if (!sym::trusted()) return nullptr;
    auto pp = reinterpret_cast<void**>(sym::get("gFocusedQuickControlsFollower"));
    if (!pp || !*pp) return nullptr;
    return cb::guard(*pp, "PFocusedQuickControlsFollower") ? *pp : nullptr;
}

void* resolvedFocusedDevice(void* follower)
{
    if (!follower) return nullptr;
    auto fn = sym::fn<ResolveFocusedDevFn>("PFocusedQuickControlsFollower::resolveFocusedDevice");
    return fn ? sehResolveFocusedDevice(fn, follower) : nullptr;
}

std::string deviceDisplayName(void* dev)
{
    if (!dev || !sym::trusted()) return {};
    if (cb::isTypeOfCached(dev, "VstCtrlInternalEffect")) return cb::effectName(dev);
    if (cb::isTypeOfCached(dev, "PDeviceNode")) {
        int devNameOff = O("PDeviceNode.deviceName");
        int strOff = O("StringValue.string");
        if (devNameOff > 0 && strOff > 0) {
            std::string n = cb::fstringText((char*)dev + devNameOff + strOff);
            if (!n.empty()) return n;
        }
    }
    return cb::nodeName(dev);
}

// ---------------------------------------------------------------------------
// Modal menu / browser lifetime guard:
// Pins `effect` via FObject::addRef/release, watches kWillDestroy/kDestroyed/0x3EF,
// and registers in g_modalMenus so project/track/insert/shutdown changes also abort.
// For UMenu::popup calls, invalidate() calls IMenuItems::removeAllItems() (UMenu+0xD0
// vslot 6, 0x366AE50) + Win32 EndMenu(), which empties itemList so even a queued
// WM_COMMAND cannot dispatch onSelect on any item type (UCommandMenuItem, SimpleMenuItem
// Render Scale lambdas, or plug-in submenus).
// ---------------------------------------------------------------------------
struct ModalMenuGuard;
std::vector<ModalMenuGuard*> g_modalMenus;

class ModalDep final : public IDependent, public RefCounted {
public:
    explicit ModalDep(ModalMenuGuard* owner) : owner_(owner) {}
    void detach() { owner_ = nullptr; }

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (iidEq(iid, FUnknown_iid) || iidEq(iid, IDependent_iid)) {
            addRef(); *obj = static_cast<IDependent*>(this); return kResultOk;
        }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return addRefImpl(); }
    uint32 PLUGIN_API release() override { return releaseImpl(); }
    void PLUGIN_API update(FUnknown*, int32 message) override;

private:
    ModalMenuGuard* owner_ = nullptr;
};

struct ModalMenuGuard {
    void* effect = nullptr;
    void* menu = nullptr;
    ModalDep* dep = nullptr;
    bool alive = false;
    bool pinned = false;
    bool guarded = false;

    ModalMenuGuard(void* eff, void* m) : effect(eff), menu(m)
    {
        if (!effect) return;
        pinned = sehAddRef(effect);
        if (!pinned) {
            effect = nullptr;
            menu = nullptr;
            return;
        }
        dep = new ModalDep(this);
        if (!cb::addDependent(effect, dep)) {
            dep->detach();
            dep->release();
            dep = nullptr;
            sehRelease(effect);
            effect = nullptr;
            menu = nullptr;
            pinned = false;
            CU_LOGW("topbar: addDependent failed for modal menu on %p", eff);
            return;
        }
        alive = true;
        guarded = true;
        g_modalMenus.push_back(this);
    }

    void clearMenu() { menu = nullptr; }

    void detachDep()
    {
        if (!dep) return;
        ModalDep* d = dep;
        dep = nullptr;
        d->detach();
        cb::dropDependent(d, effect);     // pinned by this guard, alive: Cubase's own removeDependent(obj, dep)
    }

    void invalidate()
    {
        if (!alive) return;
        alive = false;
        void* m = menu;
        menu = nullptr;
        if (m) {
            int itemsOff = O("UMenu.itemsSubobj");
            int removeAllSlot = O("UMenu.vslot.removeAll");
            if (itemsOff > 0 && removeAllSlot > 0)
                sehMenuRemoveAll(m, itemsOff, removeAllSlot);
        }
        EndMenu();
    }

    ~ModalMenuGuard()
    {
        auto it = std::find(g_modalMenus.begin(), g_modalMenus.end(), this);
        if (it != g_modalMenus.end()) g_modalMenus.erase(it);
        detachDep();
        if (pinned && effect) sehRelease(effect);
    }

    ModalMenuGuard(const ModalMenuGuard&) = delete;
    ModalMenuGuard& operator=(const ModalMenuGuard&) = delete;
};

void ModalDep::update(FUnknown*, int32 message)
{
    addRef();
    ModalMenuGuard* g = owner_;
    if (g && (message == IDependent::kWillDestroy || message == IDependent::kDestroyed ||
              message == cb::kMsgWillRemove)) {
        if (message == IDependent::kWillDestroy || message == IDependent::kDestroyed) {
            g->detachDep();
            if (!g->pinned) g->effect = nullptr;
        }
        g->invalidate();
    }
    release();
}

void invalidateModalMenusMatching(auto pred)
{
    auto copy = g_modalMenus;
    for (ModalMenuGuard* g : copy)
        if (g && g->alive && pred(*g)) g->invalidate();
}

// ---------------------------------------------------------------------------
// Tracked native UPopupWindows (Quick Controls, Modulations, multiProgram browser)
// ---------------------------------------------------------------------------
enum class PopupKind { QuickControls = 0, Modulations = 1, PresetBrowser = 2, ModulationsDrawer = 3, TrackModPanel = 4 };

struct TrackedPopup;
class PopupDep;

void detachAndReleaseTracked(TrackedPopup* p, bool closeWindow, bool deferCtrlRelease = true);

class PopupDep final : public IDependent, public RefCounted {
public:
    PopupDep(TrackedPopup* owner, bool isWindow) : owner_(owner), isWindow_(isWindow) {}
    void detachOwner() { owner_ = nullptr; }

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (iidEq(iid, FUnknown_iid) || iidEq(iid, IDependent_iid)) {
            addRef(); *obj = static_cast<IDependent*>(this); return kResultOk;
        }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return addRefImpl(); }
    uint32 PLUGIN_API release() override { return releaseImpl(); }

    void PLUGIN_API update(FUnknown*, int32 message) override;

private:
    TrackedPopup* owner_ = nullptr;
    bool isWindow_ = false;
};

struct TrackedPopup {
    PopupKind kind = PopupKind::QuickControls;
    std::string owner;
    void* effect = nullptr;
    void* win = nullptr;
    void* deferredReleaseCtrl = nullptr;   // PPresetChoiceController* kept alive until popup closes
    PopupDep* winDep = nullptr;
    PopupDep* effDep = nullptr;
    bool closing = false;
    // ModulationsDrawer only: Cubase's view in a UHostPlugView attached to our host window (clip > host > Cubase's child
    // window) on the card's canvas; rect / clip in canvas DIPs, pxW / pxH = the size (pixels) it was last given.
    Canvas* canvas = nullptr;
    IPlugView* plugView = nullptr;
    HWND clipHwnd = nullptr;
    HWND hostHwnd = nullptr;
    CuRect rect{};
    CuRect clip{};
    int32_t pxW = 0, pxH = 0;
    bool shown = false;
    RECT clipPx{}, hostPx{};   // where layoutDrawer last put the clip (canvas pixels) and the host (clip pixels)
    // TrackModPanel only: Cubase's Modulators panel of one track (same window chain), the mod's panel id and track handle,
    // the controller (the view holds it) and its window's Platform::Window (which plug-in frames are this panel's).
    // notify: the owner is told when it closes (cleared on the owner's own close, mod unload, shutdown).
    int panelId = 0;
    void* panelTrack = nullptr;
    void* trackEvent = nullptr;
    void* modCtrl = nullptr;
    void* platformWin = nullptr;
    bool notify = true;
    const char* why = nullptr;             // what closed it, for the log (a literal)
    uint64_t id = 0;                       // never reused: a pointer alone may be a later popup at the same address
};

std::vector<TrackedPopup*> g_popups;
uint64_t g_popupIds = 0;

// The mods whose Modulators panel closed without their call: told once (CU_EVENT_MOD_PANEL_CLOSED) after the closing code
// has returned (it may run inside Cubase's window destructor).
std::set<std::string> g_panelClosedOwners;
bool g_panelsDown = false;   // shutdown() ran: no panel is opened and no owner told any more (a mod's late layout must not make one)

void notifyPanelClosed(const std::string& owner)
{
    if (g_panelsDown) return;
    bool first = g_panelClosedOwners.empty();
    g_panelClosedOwners.insert(owner);
    if (!first) return;
    postToUi([] {
        std::set<std::string> owners;
        owners.swap(g_panelClosedOwners);
        for (const auto& o : owners) model::notifyOwner(o, CU_EVENT_MOD_PANEL_CLOSED);
    });
}

// A callback into Cubase (onSize, removed, setContentScale) can end the popup it was made for (Cubase closing its window
// from inside): look it up again by id before using the pointer once more.
TrackedPopup* livePopup(uint64_t id)
{
    for (TrackedPopup* p : g_popups)
        if (p && p->id == id && !p->closing) return p;
    return nullptr;
}

void PopupDep::update(FUnknown*, int32 message)
{
    addRef();
    TrackedPopup* p = owner_;
    if (p && !p->closing) {
        if (isWindow_) {
            if (message == IDependent::kWillDestroy || message == IDependent::kDestroyed) {
                // Popup closed itself (outside click / Escape / pick): do NOT call UWindow::close again.
                detachAndReleaseTracked(p, /*closeWindow=*/false, /*deferCtrlRelease=*/true);
            }
        } else {
            if (message == IDependent::kWillDestroy || message == IDependent::kDestroyed ||
                message == cb::kMsgWillRemove) {
                // Insert is disappearing: close popup synchronously before the effect dies.
                detachAndReleaseTracked(p, /*closeWindow=*/true, /*deferCtrlRelease=*/true);
            }
        }
    }
    release();
}

void dropPanelMsgHook();

void detachAndReleaseTracked(TrackedPopup* p, bool closeWindow, bool deferCtrlRelease)
{
    if (!p || p->closing) return;
    p->closing = true;
    bool wasTrackPanel = (p->kind == PopupKind::TrackModPanel);
    auto it = std::find(g_popups.begin(), g_popups.end(), p);
    if (it != g_popups.end()) g_popups.erase(it);
    if (wasTrackPanel && std::none_of(g_popups.begin(), g_popups.end(),
                                      [](TrackedPopup* q) { return q && !q->closing && q->kind == PopupKind::TrackModPanel; }))
        dropPanelMsgHook();

    void* win = p->win;
    void* effect = p->effect;
    void* ctrl = p->deferredReleaseCtrl;
    IPlugView* pv = p->plugView;
    if (p->kind == PopupKind::ModulationsDrawer)
        CU_LOGI("topbar: Modulations drawer for %p closed (%s)", effect, closeWindow ? "by us: toggle, insert gone, track / project change, canvas hidden, mod unload" : "Cubase closed its window");
    if (p->kind == PopupKind::TrackModPanel) {
        CU_LOGI("modulators panel %d of %s (track %p) closed: %s", p->panelId, p->owner.c_str(), p->trackEvent,
                closeWindow ? (p->why ? p->why : "by the core") : "Cubase closed its window (project closed)");
        if (closeWindow && pv) cb::modulatorsPanelRestore(p->modCtrl);   // the view (and so the controller) is still alive
        if (p->notify) notifyPanelClosed(p->owner);
    }
    HWND clipHwnd = p->clipHwnd;
    p->plugView = nullptr;
    p->clipHwnd = nullptr;
    p->hostHwnd = nullptr;
    p->win = nullptr;
    p->effect = nullptr;
    p->deferredReleaseCtrl = nullptr;

    // Both objects are alive here (a dependent that has not fired means its object has not ended, and the first
    // message closes both), so Cubase's own removeDependent(obj, dep): what was deferred for an object we were the
    // last dependent of is cancelled too, also on 0x3EF where the effect dies in the same setFx call.
    if (p->winDep) {
        p->winDep->detachOwner();
        cb::dropDependent(p->winDep, win);
        p->winDep = nullptr;
    }
    if (p->effDep) {
        p->effDep->detachOwner();
        cb::dropDependent(p->effDep, effect);
        p->effDep = nullptr;
    }

    delete p;

    if (pv) {
        if (closeWindow) {
            sehPvRemoved(pv);                    // closes Cubase's child window
            sehPvRelease(pv);                    // and lets go of the view
        } else {
            // Cubase destroyed its window first (we are inside its destructor): the view is gone with it, the listener
            // attached() registered (IPlugView+0x30) may still be on the dying window. Release the wrapper once the
            // destructor has returned, with both pointers cleared.
            if (int winOff = O("UHostPlugView.window"); winOff > 0) sehClearPvViewAndWindow(pv, winOff);
            postToUi([pv] { sehPvRelease(pv); });
        }
    } else if (closeWindow && win) {
        if (auto closeFn = sym::fn<UWinCloseFn>("UWindow::close")) {
            sehCloseWindow(closeFn, win);
        }
    }
    if (clipHwnd && IsWindow(clipHwnd)) {
        if (closeWindow) {
            DestroyWindow(clipHwnd);                                  // after Cubase's own window under it is closed
        } else {
            // Cubase is destroying its window right now (we are inside its destructor): destroying our ancestor of that
            // window from here could take it down a second time. Hide ours, destroy it once the destructor has returned.
            ShowWindow(clipHwnd, SW_HIDE);
            postToUi([clipHwnd] {
                wchar_t cls[32] = {};
                if (IsWindow(clipHwnd) && GetClassNameW(clipHwnd, cls, 32) && wcscmp(cls, L"CubaysPanelClip") == 0) DestroyWindow(clipHwnd);
            });
        }
    }
    if (ctrl) {
        if (deferCtrlRelease) {
            // Release controller after the current UWindow destructor unwinds.
            postToUi([ctrl] { sehRelease(ctrl); });
        } else {
            // Shutdown path: UWindow::close has already returned and g_dispatch is about to die.
            sehRelease(ctrl);
        }
    }
}

TrackedPopup* findPopup(PopupKind kind, void* effect = nullptr)
{
    for (TrackedPopup* p : g_popups) {
        if (!p || p->closing) continue;
        if (p->kind == kind && (!effect || p->effect == effect)) return p;
    }
    return nullptr;
}

void closePopupsMatching(auto pred, bool deferCtrlRelease = true)
{
    std::vector<uint64_t> targets;
    for (TrackedPopup* p : g_popups)
        if (p && !p->closing && pred(*p)) targets.push_back(p->id);
    for (uint64_t id : targets)
        if (TrackedPopup* p = livePopup(id))      // closing one popup (removed(), close) can end another: look it up again
            detachAndReleaseTracked(p, /*closeWindow=*/true, deferCtrlRelease);
}

void clampPopupRectToWorkArea(int32_t rect[4], const POINT& winAnchorPx, float scale)
{
    if (scale <= 0.1f) scale = 1.f;
    HMONITOR mon = MonitorFromPoint(winAnchorPx, MONITOR_DEFAULTTONEAREST);
    if (!mon) return;
    MONITORINFO mi{ sizeof mi };
    if (!GetMonitorInfoW(mon, &mi)) return;

    int32_t w = rect[2] - rect[0];
    int32_t h = rect[3] - rect[1];
    int32_t availRight  = (int32_t)std::floor((mi.rcWork.right  - winAnchorPx.x) / scale);
    int32_t availBottom = (int32_t)std::floor((mi.rcWork.bottom - winAnchorPx.y) / scale);
    int32_t availLeft   = (int32_t)std::floor((winAnchorPx.x - mi.rcWork.left) / scale);
    int32_t availTop    = (int32_t)std::floor((winAnchorPx.y - mi.rcWork.top) / scale);

    if (w > availRight) {
        int32_t shift = std::min(w - availRight, std::max(0, availLeft));
        rect[0] -= shift;
        rect[2] -= shift;
    }
    if (h > availBottom) {
        if (availTop >= h) {
            rect[1] -= h;
            rect[3] -= h;
        } else {
            int32_t shift = std::min(h - availBottom, std::max(0, availTop));
            rect[1] -= shift;
            rect[3] -= shift;
        }
    }
}

// Opens a Cubase UView* (created by createQuickControlsView / createPluginConnectionsView)
// inside a native auto-closing UPopupWindow anchored at (canvas, anchor).
// Takes ownership of `view` on success; releases `view` on failure.
int openPanelPopup(PopupKind kind, const std::string& owner, void* effect, void* view,
                   int32_t minW, int32_t minH, Canvas* canvas, const CuPoint* anchor)
{
    auto ctor = sym::fn<UPopupCtorFn>("UPopupWindow::ctor");
    auto setFlag = sym::fn<UWinSetFlagFn>("UWindow::setFlag");
    auto setDeact = sym::fn<UWinSetCloseDeactFn>("UWindow::setCloseOnDeactivate");
    int popSize = O("UPopupWindow.size");
    int addSlot = O("UWindow.vslot.addView");
    int flagsOff = O("UWindow.flags");
    int showSlot = O("UWindow.vslot.show");
    int parentOff = O("UView.parent");
    if (!ctor || !setFlag || !setDeact || popSize <= 0 || addSlot <= 0 || flagsOff <= 0 || showSlot <= 0) {
        sehRelease(view);
        return -1;
    }

    int32_t anchorPt[2] = {};
    POINT winPx{};
    float scale = 1.f;
    if (!resolveAnchor(canvas, anchor, anchorPt, &winPx, &scale)) {
        sehRelease(view);
        return -1;
    }

    int32_t fr[4]{};
    cb::SizeConstraints sc{};
    int32_t vw = minW, vh = minH;
    if (cb::readViewMetrics(view, fr, sc)) {
        int32_t fw = fr[2] - fr[0];
        int32_t fh = fr[3] - fr[1];
        if (fw > vw) vw = fw;
        if (fh > vh) vh = fh;
        if (sc.minW > vw) vw = (int32_t)std::ceil(sc.minW);
        if (sc.minH > vh) vh = (int32_t)std::ceil(sc.minH);
    }

    int32_t localRc[4] = { 0, 0, vw, vh };
    cb::viewSetFrame(view, localRc, true);

    int32_t screenRc[4] = { anchorPt[0], anchorPt[1], anchorPt[0] + vw, anchorPt[1] + vh };
    clampPopupRectToWorkArea(screenRc, winPx, scale);

    void* mem = ::operator new((size_t)popSize);
    memset(mem, 0, (size_t)popSize);
    void* win = sehPopupCtor(ctor, mem, screenRc);
    if (!win) {
        ::operator delete(mem);
        sehRelease(view);
        CU_LOGW("topbar: UPopupWindow::ctor failed for %p", effect);
        return -1;
    }

    if (!sehConfigurePopup(setFlag, setDeact, win, flagsOff)) {
        sehRelease(win);
        sehRelease(view);
        CU_LOGW("topbar: failed to configure %s popup for %p",
                kind == PopupKind::QuickControls ? "Quick Controls" : "Modulations", effect);
        return -1;
    }

    if (!sehAddView(win, addSlot, view)) {
        void* par = nullptr;
        bool adopted = parentOff > 0 && hooks::safeCopy((char*)view + parentOff, &par, sizeof par) && par == win;
        if (!adopted) sehRelease(view);
        sehRelease(win);
        CU_LOGW("topbar: addView failed for %s popup on %p",
                kind == PopupKind::QuickControls ? "Quick Controls" : "Modulations", effect);
        return -1;
    }

    // Track before show() so self-dismiss or teardown during show() is caught cleanly.
    auto* tracked = new TrackedPopup();
    tracked->kind = kind;
    tracked->owner = owner;
    tracked->effect = effect;
    tracked->win = win;
    tracked->winDep = new PopupDep(tracked, true);
    tracked->effDep = new PopupDep(tracked, false);
    bool okWin = cb::addDependent(win, tracked->winDep);
    bool okEff = okWin && cb::addDependent(effect, tracked->effDep);
    if (!okEff) {
        tracked->winDep->detachOwner();
        if (okWin) cb::dropDependent(tracked->winDep, win);
        else tracked->winDep->release();
        tracked->effDep->detachOwner();
        tracked->effDep->release();
        delete tracked;
        sehRelease(win);
        CU_LOGW("topbar: addDependent failed for %s popup on %p",
                kind == PopupKind::QuickControls ? "Quick Controls" : "Modulations", effect);
        return -1;
    }
    tracked->id = ++g_popupIds;
    g_popups.push_back(tracked);

    if (!sehShowWindow(win, showSlot)) {
        if (std::find(g_popups.begin(), g_popups.end(), tracked) != g_popups.end())
            detachAndReleaseTracked(tracked, /*closeWindow=*/true, /*deferCtrlRelease=*/false);
        CU_LOGW("topbar: failed to show %s popup for %p",
                kind == PopupKind::QuickControls ? "Quick Controls" : "Modulations", effect);
        return -1;
    }
    return 1;
}

// ---- Modulations drawer: Cubase's view in a child window of the card's canvas --------------------------------------------
// canvas > clip (the visible part, a child of the canvas) > host (the drawer's full size, moves under the clip) > the
// UChildWindow UHostPlugView::attached makes in it. Same shape as an embedded plug-in's windows (embed.cpp). The wrapper
// does the sizing and scale work a plug-in's view gets from Cubase (setContentScaleFactor before attached, onSize in pixels).
constexpr const wchar_t* kPanelClipClass = L"CubaysPanelClip";
constexpr const wchar_t* kPanelHostClass = L"CubaysPanelHost";

LRESULT CALLBACK panelWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_SETCURSOR: if ((HWND)wp != h) return FALSE; break;   // Cubase's window under it has its own cursor
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void ensurePanelClasses()
{
    static std::once_flag once;
    std::call_once(once, [] {
        WNDCLASSEXW wc{ sizeof wc };
        wc.lpfnWndProc = &panelWndProc;
        wc.hInstance = selfModule();
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = kPanelClipClass;
        RegisterClassExW(&wc);
        wc.lpszClassName = kPanelHostClass;
        RegisterClassExW(&wc);
    });
}

bool finiteRect(const CuRect& r)
{
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.w) && std::isfinite(r.h);
}

// Puts the windows where `rect` (the drawer) shows through `clip` (what of it is visible); an empty clip hides them.
void layoutDrawer(TrackedPopup* p, const CuRect& rect, const CuRect& clip)
{
    if (!p || !p->clipHwnd || !p->hostHwnd || !IsWindow(p->clipHwnd)) return;
    p->rect = rect;
    p->clip = clip;
    float s = Canvas::safeScale(p->canvas);
    bool wantShow = finiteRect(clip) && clip.w > 0.5f && clip.h > 0.5f;
    if (!wantShow) {
        if (p->shown) { p->shown = false; ShowWindow(p->clipHwnd, SW_HIDE); }
        return;
    }
    int cx = (int)std::lround(clip.x * s), cy = (int)std::lround(clip.y * s);
    int cw = (int)std::lround((clip.x + clip.w) * s) - cx, ch = (int)std::lround((clip.y + clip.h) * s) - cy;
    int rx = (int)std::lround(rect.x * s), ry = (int)std::lround(rect.y * s);
    int rw = std::max(1, (int)std::lround((rect.x + rect.w) * s) - rx), rh = std::max(1, (int)std::lround((rect.y + rect.h) * s) - ry);
    const RECT newClip{ cx, cy, cx + cw, cy + ch }, newHost{ rx - cx, ry - cy, rx - cx + rw, ry - cy + rh };
    const RECT oldClip = p->clipPx;
    const bool wasShown = p->shown, clipMoved = !EqualRect(&newClip, &oldClip), hostMoved = !EqualRect(&newHost, &p->hostPx);
    const uint64_t pid = p->id;
    HWND clipH = p->clipHwnd, canvasH = p->canvas ? p->canvas->hwnd() : nullptr;
    const bool needHost = !wasShown || hostMoved;
    const bool needClip = !wasShown || clipMoved;
    const bool needOnSize = p->plugView && (rw != p->pxW || rh != p->pxH);
    if (!needHost && !needClip && !needOnSize) return;
    LARGE_INTEGER fq{}, tl0{}, tl1{}, tl2{}, tl3{}, tl4{}, tl5{};
    QueryPerformanceFrequency(&fq);
    auto msB = [&](LARGE_INTEGER a, LARGE_INTEGER b) { return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)fq.QuadPart; };
    QueryPerformanceCounter(&tl0);
    if (needHost) {
        SetWindowPos(p->hostHwnd, nullptr, rx - cx, ry - cy, rw, rh, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
        p->hostPx = newHost;
    }
    QueryPerformanceCounter(&tl1);
    if (needOnSize) {
        ViewRect vr(0, 0, rw, rh);              // pixels, as a plug-in's onSize gets them
        uint64_t id = p->id;
        void* effect = p->effect;
        bool ok = sehPvOnSize(p->plugView, &vr);
        if (!(p = livePopup(id))) return;       // Cubase closed its window from inside onSize
        if (ok) { p->pxW = rw; p->pxH = rh; }
        else CU_LOGW("topbar: onSize failed for the hosted view of %p (panel %d)", effect, p->panelId);
    }
    QueryPerformanceCounter(&tl2);
    if (needClip) {
        SetWindowPos(p->clipHwnd, nullptr, cx, cy, cw, ch, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS | (wasShown ? 0u : SWP_SHOWWINDOW));
        p->clipPx = newClip;
    }
    QueryPerformanceCounter(&tl3);
    p->shown = true;
    // Moved with SWP_NOCOPYBITS, the windows' new places keep the old pixels until they repaint, and Cubase's view and
    // the canvas would repaint only later: while the rows scroll or the divider is dragged that shows as trails, doubled
    // edges and blank strips. Both are repainted now, as embed.cpp does for a plug-in's windows: Cubase's view, and the
    // canvas where the clip was and where it is (coalesced when inside a Canvas layout batch).
    if (!wasShown || (!clipMoved && !hostMoved)) return;
    if (IsWindow(clipH)) RedrawWindow(clipH, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    QueryPerformanceCounter(&tl4);
    if (!livePopup(pid) || !clipMoved || !canvasH || !IsWindow(canvasH)) return;   // Cubase may have closed it while painting
    RECT dirty{};
    UnionRect(&dirty, &oldClip, &newClip);
    if (p->canvas && Canvas::isAlive(p->canvas) && p->canvas->inLayoutBatch()) p->canvas->noteBatchChildDirty(dirty);
    else RedrawWindow(canvasH, &dirty, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    QueryPerformanceCounter(&tl5);
    if (msB(tl0, tl5) >= 4.0) {
        CU_LOGD("perf topbar layoutDrawer: total=%.1fms swpH=%.1fms onSize=%.1fms swpC=%.1fms rdwC=%.1fms rdwCanvas=%.1fms",
                msB(tl0, tl5), msB(tl0, tl1), msB(tl1, tl2), msB(tl2, tl3), msB(tl3, tl4), msB(tl4, tl5));
    }
}

TrackedPopup* openDrawer(const std::string& owner, void* effect, Canvas* canvas, const CuRect& rect)
{
    auto create = sym::fn<UHostPlugViewCreateFn>("UHostPlugView::create");
    auto createView = sym::fn<CreateViewForEffectFn>("Modulators::createPluginConnectionsView");
    int winOff = O("UHostPlugView.window");
    if (!create || !createView || winOff <= 0) return nullptr;

    ensurePanelClasses();
    float s = Canvas::safeScale(canvas);
    int32_t dw = std::max(1, (int32_t)std::lround(rect.w)), dh = std::max(1, (int32_t)std::lround(rect.h));
    int32_t pw = std::max(1, (int32_t)std::lround(rect.w * s)), ph = std::max(1, (int32_t)std::lround(rect.h * s));
    HWND clipH = CreateWindowExW(0, kPanelClipClass, L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 1, 1,
                                 canvas->hwnd(), nullptr, selfModule(), nullptr);
    HWND hostH = clipH ? CreateWindowExW(0, kPanelHostClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_VISIBLE, 0, 0, pw, ph,
                                         clipH, nullptr, selfModule(), nullptr) : nullptr;
    auto fail = [&](const char* why) -> TrackedPopup* {
        if (clipH && IsWindow(clipH)) DestroyWindow(clipH);
        CU_LOGW("topbar: Modulations drawer for %p: %s", effect, why);
        return nullptr;
    };
    if (!clipH || !hostH) return fail("could not create the host windows");

    void* view = sehCreateViewForEffect(createView, effect);
    if (!view) return fail("the Modulation Connections view could not be created");
    int32_t fr[4] = { 0, 0, dw, dh };
    cb::viewSetFrame(view, fr, true);

    IPlugView* pv = sehCreateHostPlugView(create, view);     // takes over the view's reference
    if (!pv) { sehRelease(view); return fail("UHostPlugView::create failed"); }
    if (!sehPvSetScale(pv, s)) CU_LOGW("topbar: Modulations drawer for %p: the content scale could not be set", effect);
    if (!sehPvAttached(pv, hostH)) { sehPvRelease(pv); return fail("attached failed"); }
    void* win = nullptr;
    hooks::safeCopy((char*)pv + winOff, &win, sizeof win);
    if (!win) { sehPvRemoved(pv); sehPvRelease(pv); return fail("attached made no window"); }

    auto* tracked = new TrackedPopup();
    tracked->kind = PopupKind::ModulationsDrawer;
    tracked->id = ++g_popupIds;
    tracked->owner = owner;
    tracked->effect = effect;
    tracked->win = win;
    tracked->plugView = pv;
    tracked->canvas = canvas;
    tracked->clipHwnd = clipH;
    tracked->hostHwnd = hostH;
    tracked->winDep = new PopupDep(tracked, true);
    tracked->effDep = new PopupDep(tracked, false);
    bool okWin = cb::addDependent(win, tracked->winDep);
    bool okEff = okWin && cb::addDependent(effect, tracked->effDep);
    if (!okEff) {
        tracked->winDep->detachOwner();
        if (okWin) cb::dropDependent(tracked->winDep, win);
        else tracked->winDep->release();
        tracked->effDep->detachOwner();
        tracked->effDep->release();
        tracked->plugView = nullptr;
        tracked->clipHwnd = nullptr;
        delete tracked;
        sehPvRemoved(pv);
        sehPvRelease(pv);
        return fail("addDependent failed");
    }
    g_popups.push_back(tracked);
    return tracked;
}

// ---- Track Modulators panel: Cubase's own Modulators panel of one track ----------------
// Same window chain as the drawer. The view is ModulatorsTabZoneView on a private controller pinned to the track
// (cb::modulatorsPanelCreate); the controller's window weak ref is our UChildWindow, so Cubase closes it with the project
// as it does its own Modulators windows. Keyed by (owner, the mod's panel id).

// The Platform::Window of a UWindow (null until it is realized).
void* platformWindowOf(void* uwindow)
{
    void* holder = nullptr;
    void* pw = nullptr;
    int h = O("UWindow.platformHolder"), w = O("UWindow.platformWindow");
    if (!uwindow || h <= 0 || w <= 0 || !hooks::safeCopy((char*)uwindow + h, &holder, sizeof holder) || !holder) return nullptr;
    return hooks::safeCopy((char*)holder + w, &pw, sizeof pw) ? pw : nullptr;
}

// Plug-in GUIs in a hosted Cubase view. Cubase's Win32 plug-in frame (Win32PlugFrame::create) parents the
// "SteinbergPluginWrapper" window a modulator's GUI attaches to to the root of the view's window (GetAncestor GA_ROOT),
// at the view's position in its own window: right in a top-level window, off the card in our UChildWindow (it lands over
// the rest of the canvas). The hook moves it into the window it was placed for, as it is made (before it is shown and
// before the plug-in attaches), so a GUI Cubase makes again later (scroll, add, reorder) lands right too.
using PlugFrameCreateFn = void* (__fastcall*)(void* desc);
PlugFrameCreateFn g_origPlugFrame = nullptr;
int g_plugFrameHook = -1;        // -1 not installed, 0 failed (panels refused this session), 1 live
// The panel being attached (inside sehPvAttached): the cards' plug-in frames are made then, before it is tracked.
IPlugView* g_attachingPanel = nullptr;
HWND g_attachingHost = nullptr;

bool readPtr(const void* at, void*& out)
{
    out = nullptr;
    return hooks::safeCopy(at, &out, sizeof out);
}

// The UChildWindow HWND of a hosted view whose Platform::Window is `pw`: a tracked panel's, or the one being attached.
HWND hostedWindowFor(void* pw)
{
    if (!pw) return nullptr;
    HWND host = nullptr;
    for (TrackedPopup* p : g_popups)
        if (p && !p->closing && p->hostHwnd && p->platformWin == pw) { host = p->hostHwnd; break; }
    if (!host && g_attachingPanel) {
        void* win = nullptr;
        int winOff = O("UHostPlugView.window");
        if (winOff > 0 && readPtr((char*)g_attachingPanel + winOff, win) && win && platformWindowOf(win) == pw)
            host = g_attachingHost;
    }
    HWND child = host ? GetWindow(host, GW_CHILD) : nullptr;   // the UChildWindow UHostPlugView::attached made
    return child && GetParent(child) == host ? child : nullptr;
}

void* __fastcall hkPlugFrame(void* desc)
{
    void* frame = g_origPlugFrame(desc);
    if (!frame || !onUiThread() || (g_popups.empty() && !g_attachingPanel)) return frame;
    void* pw = nullptr;
    if (!readPtr((char*)desc + 0x10, pw)) return frame;
    HWND target = hostedWindowFor(pw);
    if (!target) return frame;
    void* hv = nullptr;
    HWND wrapper = readPtr((char*)frame + O("PlugFrame.hwnd"), hv) ? (HWND)hv : nullptr;
    wchar_t cls[32] = {};
    if (!wrapper || !IsWindow(wrapper) || !GetClassNameW(wrapper, cls, 32) || wcscmp(cls, L"SteinbergPluginWrapper") != 0) {
        static bool logged = false;
        if (!logged) { logged = true; CU_LOGW("modulators panel: a plug-in frame without its wrapper window at the known offset: left where Cubase put it"); }
        return frame;
    }
    HWND parent = GetParent(wrapper);
    if (parent == target) return frame;
    RECT r{};
    GetWindowRect(wrapper, &r);
    POINT pt{ r.left, r.top };
    ScreenToClient(parent, &pt);                 // where Cubase placed it: the view's position in its own window
    SetParent(wrapper, target);
    SetWindowPos(wrapper, nullptr, pt.x, pt.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    CU_LOGI("modulators panel: plug-in GUI window %p placed in its panel window %p at %ld,%ld", (void*)wrapper, (void*)target, pt.x, pt.y);
    return frame;
}

// Middle-button drag over a hosted TrackModPanel pans the owning canvas (e.g. Insert Rack rows and insert chain)
// just like middle-button drag elsewhere in the row. Installed on the UI thread while at least one TrackModPanel
// is open; wheel, left-button (knobs, buttons, card reorder) and right-button (menus) stay untouched on the panel.
HHOOK g_panelMsgHook = nullptr;
HWND  g_panelMbtnCanvas = nullptr;

LRESULT CALLBACK panelGetMsgHook(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && wp == PM_REMOVE) {
        MSG* m = reinterpret_cast<MSG*>(lp);
        if (m && (m->message == WM_MBUTTONDOWN || m->message == WM_MBUTTONDBLCLK || m->message == WM_MBUTTONUP) &&
            m->hwnd && IsWindow(m->hwnd)) {
            if (m->message == WM_MBUTTONUP) {
                if (g_panelMbtnCanvas) {
                    HWND target = g_panelMbtnCanvas;
                    g_panelMbtnCanvas = nullptr;
                    // Normally the canvas captured the mouse on down so WM_MBUTTONUP already targets it; if capture was
                    // refused (e.g. modal confirm) or lost mid-drag, never let a stray button-up reach Cubase's panel.
                    if (m->hwnd != target) {
                        for (TrackedPopup* p : g_popups) {
                            if (!p || p->closing || p->kind != PopupKind::TrackModPanel || !p->clipHwnd) continue;
                            if (m->hwnd != p->clipHwnd && !IsChild(p->clipHwnd, m->hwnd)) continue;
                            if (IsWindow(target)) {
                                POINT pt{ GET_X_LPARAM(m->lParam), GET_Y_LPARAM(m->lParam) };
                                MapWindowPoints(m->hwnd, target, &pt, 1);
                                m->hwnd = target;
                                m->lParam = MAKELPARAM(pt.x, pt.y);
                            } else {
                                m->message = WM_NULL;
                            }
                            break;
                        }
                    }
                }
            } else if (!g_popups.empty() && GetCapture() == nullptr) {
                // Unconditional for every TrackModPanel regardless of owner or mod pan-readiness (swallows Cubase's own middle-drag tile scroll there).
                for (TrackedPopup* p : g_popups) {
                    if (!p || p->closing || p->kind != PopupKind::TrackModPanel || !p->clipHwnd || !p->canvas) continue;
                    if (m->hwnd != p->clipHwnd && !IsChild(p->clipHwnd, m->hwnd)) continue;
                    if (!Canvas::isAlive(p->canvas)) break;
                    HWND canvasHwnd = p->canvas->hwnd();
                    if (!canvasHwnd || !IsWindow(canvasHwnd)) break;
                    POINT pt{ GET_X_LPARAM(m->lParam), GET_Y_LPARAM(m->lParam) };
                    MapWindowPoints(m->hwnd, canvasHwnd, &pt, 1);
                    m->hwnd = canvasHwnd;
                    m->lParam = MAKELPARAM(pt.x, pt.y);
                    g_panelMbtnCanvas = canvasHwnd;
                    break;
                }
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

void ensurePanelMsgHook()
{
    if (!onUiThread() || g_panelMsgHook) return;
    g_panelMsgHook = SetWindowsHookExW(WH_GETMESSAGE, &panelGetMsgHook, nullptr, GetCurrentThreadId());
    if (g_panelMsgHook) CU_LOGI("modulators panel: middle-button pan hook installed (WH_GETMESSAGE on the UI thread)");
    else CU_LOGW("modulators panel: middle-button pan hook not installed (err %lu)", GetLastError());
}

void dropPanelMsgHook()
{
    g_panelMbtnCanvas = nullptr;
    if (!g_panelMsgHook) return;
    UnhookWindowsHookEx(g_panelMsgHook);
    g_panelMsgHook = nullptr;
    CU_LOGI("modulators panel: middle-button pan hook removed (no panel open)");
}

// Installed with the first panel; without it a panel is not opened (its GUIs would land off their cards).
bool ensurePlugFrameHook()
{
    if (g_plugFrameHook >= 0) return g_plugFrameHook == 1;
    uintptr_t t = sym::get("Win32PlugFrame::create");
    g_plugFrameHook = 0;
    if (!t || O("PlugFrame.hwnd") <= 0 || O("UWindow.platformHolder") <= 0 || O("UWindow.platformWindow") <= 0) {
        CU_LOGE("modulators panel: Win32PlugFrame::create or its offsets not mapped: panels off this session");
        return false;
    }
    if (!hooks::install(t, (void*)&hkPlugFrame, (void**)&g_origPlugFrame, "Win32PlugFrame::create") || !hooks::enableNow(t)) {
        CU_LOGE("modulators panel: the plug-in frame hook could not be installed: panels off this session");
        return false;
    }
    g_plugFrameHook = 1;
    return true;
}

TrackedPopup* openTrackPanel(const std::string& owner, int panelId, void* panelTrack, void* root, void* trackEvent,
                             Canvas* canvas, const CuRect& rect)
{
    auto create = sym::fn<UHostPlugViewCreateFn>("UHostPlugView::create");
    int winOff = O("UHostPlugView.window");
    if (!create || winOff <= 0 || !ensurePlugFrameHook()) return nullptr;

    ensurePanelClasses();
    float s = Canvas::safeScale(canvas);
    int32_t dw = std::max(1, (int32_t)std::lround(rect.w)), dh = std::max(1, (int32_t)std::lround(rect.h));
    int32_t pw = std::max(1, (int32_t)std::lround(rect.w * s)), ph = std::max(1, (int32_t)std::lround(rect.h * s));
    HWND clipH = CreateWindowExW(0, kPanelClipClass, L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 1, 1,
                                 canvas->hwnd(), nullptr, selfModule(), nullptr);
    HWND hostH = clipH ? CreateWindowExW(0, kPanelHostClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_VISIBLE, 0, 0, pw, ph,
                                         clipH, nullptr, selfModule(), nullptr) : nullptr;
    auto fail = [&](const char* why) -> TrackedPopup* {
        if (clipH && IsWindow(clipH)) DestroyWindow(clipH);
        CU_LOGW("modulators panel %d of %s (track %p): %s", panelId, owner.c_str(), trackEvent, why);
        return nullptr;
    };
    if (!clipH || !hostH) return fail("could not create the host windows");

    void* ctrl = nullptr;
    void* view = cb::modulatorsPanelCreate(root, trackEvent, &ctrl);
    if (!view) return fail("the Modulators view could not be made");
    bool keep = false;
    if (cb::modulatorsPanelTrack(ctrl, &keep) != trackEvent || !keep) {   // Cubase did not keep the pin (a track without modulators)
        cb::modulatorsPanelRestore(ctrl);
        sehRelease(view);
        return fail("Cubase did not pin the panel to the track");
    }
    int32_t fr[4] = { 0, 0, dw, dh };
    cb::viewSetFrame(view, fr, true);

    IPlugView* pv = sehCreateHostPlugView(create, view);     // takes over the view's reference
    if (!pv) { cb::modulatorsPanelRestore(ctrl); sehRelease(view); return fail("UHostPlugView::create failed"); }
    if (!sehPvSetScale(pv, s)) CU_LOGW("modulators panel %d: the content scale could not be set", panelId);
    g_attachingPanel = pv;
    g_attachingHost = hostH;
    bool attached = sehPvAttached(pv, hostH);
    g_attachingPanel = nullptr;
    g_attachingHost = nullptr;
    if (!attached) { cb::modulatorsPanelRestore(ctrl); sehPvRelease(pv); return fail("attached failed"); }
    void* win = nullptr;
    hooks::safeCopy((char*)pv + winOff, &win, sizeof win);
    if (!win) { cb::modulatorsPanelRestore(ctrl); sehPvRemoved(pv); sehPvRelease(pv); return fail("attached made no window"); }

    auto* tracked = new TrackedPopup();
    tracked->kind = PopupKind::TrackModPanel;
    tracked->id = ++g_popupIds;
    tracked->owner = owner;
    tracked->panelId = panelId;
    tracked->panelTrack = panelTrack;
    tracked->trackEvent = trackEvent;
    tracked->modCtrl = ctrl;
    tracked->platformWin = platformWindowOf(win);
    tracked->win = win;
    tracked->plugView = pv;
    tracked->canvas = canvas;
    tracked->clipHwnd = clipH;
    tracked->hostHwnd = hostH;
    tracked->winDep = new PopupDep(tracked, true);
    if (!cb::addDependent(win, tracked->winDep)) {
        tracked->winDep->detachOwner();
        tracked->winDep->release();
        tracked->plugView = nullptr;
        tracked->clipHwnd = nullptr;
        delete tracked;
        cb::modulatorsPanelRestore(ctrl);
        sehPvRemoved(pv);
        sehPvRelease(pv);
        return fail("addDependent failed");
    }
    // Cubase closes the window with the project as it does its own Modulators windows (0x1BE1810 -> 0x1BE17A0): a project
    // closed while the mod holds the panel does not leave a controller listening to a dead project.
    if (!cb::modulatorsPanelBindWindow(ctrl, win)) CU_LOGW("modulators panel %d: the project-close weak ref could not be set", panelId);
    if (!tracked->platformWin) CU_LOGW("modulators panel %d: its window has no Platform::Window: plug-in GUIs made later stay where Cubase puts them", panelId);
    g_popups.push_back(tracked);
    ensurePanelMsgHook();
    return tracked;
}

TrackedPopup* findTrackPanel(const std::string& owner, int panelId)
{
    for (TrackedPopup* p : g_popups)
        if (p && !p->closing && p->kind == PopupKind::TrackModPanel && p->panelId == panelId && p->owner == owner) return p;
    return nullptr;
}

// Closes the panels `pred` picks (looked up again after each close). notify: tell their owners.
void closePanelsMatching(auto pred, const char* why, bool notify)
{
    std::vector<uint64_t> targets;
    for (TrackedPopup* p : g_popups)
        if (p && !p->closing && p->kind == PopupKind::TrackModPanel && pred(*p)) targets.push_back(p->id);
    for (uint64_t id : targets)
        if (TrackedPopup* p = livePopup(id)) {
            p->why = why;
            p->notify = notify;
            detachAndReleaseTracked(p, /*closeWindow=*/true);
        }
}

// ~30 Hz while panels are open: a panel Cubase moved off its track (deleted, disabled: the controller falls back to the
// selection; the panel's own pin or track picker) closes, and its owner is told.
int g_panelTicker = 0;

void pollTrackPanels()
{
    if (g_panelTicker && std::none_of(g_popups.begin(), g_popups.end(),
                                      [](TrackedPopup* p) { return p && p->kind == PopupKind::TrackModPanel; })) {
        removeTicker(g_panelTicker);
        g_panelTicker = 0;
        return;
    }
    closePanelsMatching([](const TrackedPopup& p) {
        bool keep = false;
        return cb::modulatorsPanelTrack(p.modCtrl, &keep) != p.trackEvent || !keep;
    }, "Cubase moved it off its track (deleted, disabled, or the panel's own pin / track picker)", true);
}
} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
bool drawerAvailable()
{
    static int cached = -1;
    if (cached >= 0) return cached == 1;
    if (!available()) return false;
    static const char* const kDrawerSyms[] = { "UHostPlugView::create" };
    std::string miss;
    cached = sym::allResolved(kDrawerSyms, std::size(kDrawerSyms), miss) ? 1 : 0;
    return cached == 1;
}

int modDrawerSet(const std::string& owner, void* effect, Canvas* canvas, const CuRect& rect, const CuRect& clip)
{
    if (!onUiThread() || !drawerAvailable() || !effect || !canvas || !Canvas::isAlive(canvas) || !canvas->hwnd()) return -1;
    if (!finiteRect(rect) || rect.w < 1.f || rect.h < 1.f) return -1;
    TrackedPopup* p = findPopup(PopupKind::ModulationsDrawer, effect);
    if (!p) {
        if (!checkCond(effect, "supportsModulation")) return -1;
        p = openDrawer(owner, effect, canvas, rect);
        if (!p) return -1;
        CU_LOGI("topbar: Modulations drawer opened for %p (%.0f x %.0f DIP)", effect, rect.w, rect.h);
    } else if (p->owner != owner) {
        return -1;
    }
    layoutDrawer(p, rect, clip);
    return 1;
}

void modDrawerClose(const std::string& owner, void* effect)
{
    if (!onUiThread()) return;
    if (TrackedPopup* p = findPopup(PopupKind::ModulationsDrawer, effect))
        if (p->owner == owner) {
            detachAndReleaseTracked(p, /*closeWindow=*/true);
        }
}

bool modDrawerOpen(const std::string& owner, void* effect)
{
    TrackedPopup* p = onUiThread() ? findPopup(PopupKind::ModulationsDrawer, effect) : nullptr;
    return p && p->owner == owner;
}

bool trackModPanelAvailable()
{
    // What ensurePlugFrameHook needs, so the API is NULL rather than failing every call.
    return drawerAvailable() && cb::modPanelAvailable() && sym::get("Win32PlugFrame::create") && O("PlugFrame.hwnd") > 0 &&
           O("UWindow.platformHolder") > 0 && O("UWindow.platformWindow") > 0 && O("UHostPlugView.window") > 0 &&
           g_plugFrameHook != 0;
}

int trackModPanelSet(const std::string& owner, int panelId, void* panelTrack, void* root, void* trackEvent, Canvas* canvas,
                     const CuRect& rect, const CuRect& clip)
{
    if (!onUiThread()) return -1;
    TrackedPopup* p = findTrackPanel(owner, panelId);
    auto closeOld = [&](const char* why) {
        if (!p) return;
        p->why = why;
        p->notify = false;
        detachAndReleaseTracked(p, /*closeWindow=*/true);
        p = nullptr;
    };
    if (g_panelsDown || !trackModPanelAvailable() || !trackEvent || !canvas || !Canvas::isAlive(canvas) || !canvas->hwnd() ||
        !finiteRect(rect) || rect.w < 1.f || rect.h < 1.f) {
        closeOld("the mod asked for it where it cannot be");
        return -1;
    }
    if (p && (p->panelTrack != panelTrack || p->trackEvent != trackEvent || p->canvas != canvas))
        closeOld("the mod moved the panel to another track or canvas");
    if (p) {
        // Cubase moved it off the track (the panel's own pin or track picker) and the poll has not seen it yet: the mod
        // asks for this track, so it opens again on it, as after CU_EVENT_MOD_PANEL_CLOSED. A track Cubase cannot pin
        // (deleted, disabled) is refused by openTrackPanel below.
        bool keep = false;
        if (cb::modulatorsPanelTrack(p->modCtrl, &keep) != trackEvent || !keep)
            closeOld("Cubase moved it off its track before the poll saw it; the mod's layout opens it again");
    }
    if (!p) {
        LARGE_INTEGER fq{}, tp0{}, tp1{};
        QueryPerformanceFrequency(&fq); QueryPerformanceCounter(&tp0);
        p = openTrackPanel(owner, panelId, panelTrack, root, trackEvent, canvas, rect);
        if (!p) return -1;
        QueryPerformanceCounter(&tp1);
        CU_LOGI("modulators panel %d of %s opened for track %p (%.0f x %.0f DIP; perf: %.1fms)", panelId, owner.c_str(), trackEvent, rect.w, rect.h,
                (double)(tp1.QuadPart - tp0.QuadPart) * 1000.0 / (double)fq.QuadPart);
        if (!g_panelTicker) g_panelTicker = addTicker(&pollTrackPanels, "modulators panels");
    }
    uint64_t id = p->id;
    layoutDrawer(p, rect, clip);
    return livePopup(id) ? 1 : -1;                // Cubase closed its window from inside onSize
}

void trackModPanelClose(const std::string& owner, int panelId)
{
    if (!onUiThread()) return;
    if (TrackedPopup* p = findTrackPanel(owner, panelId)) {
        p->why = "the mod closed it";
        p->notify = false;
        detachAndReleaseTracked(p, /*closeWindow=*/true);
    }
}

void onCanvasHidden(Canvas* c)
{
    if (!c || !onUiThread()) return;
    auto onCanvas = [c](const TrackedPopup& p) { return p.canvas && (p.canvas == c || Canvas::topHost(p.canvas) == c); };
    closePanelsMatching(onCanvas, "its canvas was hidden", true);
    closePopupsMatching([&](const TrackedPopup& p) { return p.kind == PopupKind::ModulationsDrawer && onCanvas(p); });
}

void onCanvasDpiChanged(Canvas* c)
{
    if (!c || !onUiThread()) return;
    std::vector<uint64_t> mine;
    for (TrackedPopup* p : g_popups)
        if (p && !p->closing && (p->kind == PopupKind::ModulationsDrawer || p->kind == PopupKind::TrackModPanel) && p->canvas == c)
            mine.push_back(p->id);
    for (uint64_t id : mine) {
        TrackedPopup* p = livePopup(id);      // an earlier drawer's callbacks may have ended this one
        if (!p) continue;
        sehPvSetScale(p->plugView, Canvas::safeScale(c));
        if (!(p = livePopup(id))) continue;
        p->pxW = p->pxH = 0;        // Cubase's window is told its size again
        layoutDrawer(p, p->rect, p->clip);
    }
}

bool available()
{
    static int cached = -1;
    if (cached >= 0) return cached == 1;
    if (!sym::trusted()) return false;
    static const char* const kTopbarSyms[] = {
        "UView::localToScreen", "UView::setFrame",
        "gDesktop", "UDesktop::findWindowByController",
        "UMenu::ctor", "UMenu::addItem", "UMenu::cleanupSeparators", "UMenu::popup",
        "FMessage::ctor", "FMessage::dtor", "FMessage::setObject", "FMessage::setInt",
        "FString::ctor", "FString::dtor",
        "UPopupWindow::ctor", "UWindow::setFlag", "UWindow::setCloseOnDeactivate", "UWindow::close",
        "VstCtrlInternalEffect::openPresetBrowser",
        "PPresetChoiceController::ctor", "PPresetChoiceController::openPopup",
        "PPresetChoiceController::walkPrograms",
        "VstCtrlEffect::createQuickControlsView", "Modulators::createPluginConnectionsView",
        "gFocusedQuickControlsFollower",
        "PFocusedQuickControlsFollower::resolveFocusedDevice",
        "PFocusedQuickControlsFollower::setLocked",
        "Binding::StringValue::setString",
    };
    std::string miss;
    bool ok = sym::allResolved(kTopbarSyms, std::size(kTopbarSyms), miss) && fstringVtable() != 0 &&
              cb::dependentsDetachable();   // menus and popups listen to the effect and must be able to drop it
    cached = ok ? 1 : 0;
    return ok;
}

void shutdown()
{
    if (!onUiThread()) return;
    g_panelsDown = true;
    invalidateModalMenusMatching([](const ModalMenuGuard&) { return true; });
    for (TrackedPopup* p : g_popups)
        if (p && p->kind == PopupKind::TrackModPanel) { p->notify = false; p->why = "Cubays shuts down"; }
    closePopupsMatching([](const TrackedPopup&) { return true; }, /*deferCtrlRelease=*/false);
    dropPanelMsgHook();
    if (g_panelTicker) {
        removeTicker(g_panelTicker);
        g_panelTicker = 0;
    }
    g_panelClosedOwners.clear();   // a notice already posted finds no one to tell
}

void cleanupOwner(const std::string& id)
{
    if (!onUiThread()) return;
    closePanelsMatching([&](const TrackedPopup& p) { return p.owner == id; }, "the mod unloads", false);
    closePopupsMatching([&](const TrackedPopup& p) { return p.owner == id; });
}

void onProjectChanged()
{
    if (!onUiThread()) return;
    invalidateModalMenusMatching([](const ModalMenuGuard&) { return true; });
    closePanelsMatching([](const TrackedPopup&) { return true; }, "the active project changed", true);
    closePopupsMatching([](const TrackedPopup&) { return true; });
}

void onTrackChanged()
{
    if (!onUiThread()) return;
    invalidateModalMenusMatching([](const ModalMenuGuard&) { return true; });
    closePopupsMatching([](const TrackedPopup& p) { return p.kind != PopupKind::TrackModPanel; });   // a panel is pinned to its track
}

void pruneLiveInserts(const std::vector<void*>& liveEffects)
{
    if (!onUiThread()) return;
    auto gone = [&](void* eff) {
        return std::find(liveEffects.begin(), liveEffects.end(), eff) == liveEffects.end();
    };
    invalidateModalMenusMatching([&](const ModalMenuGuard& g) { return gone(g.effect); });
    closePopupsMatching([&](const TrackedPopup& p) { return p.kind != PopupKind::TrackModPanel && gone(p.effect); });
}

PollContext beginPoll()
{
    PollContext ctx;
    if (!onUiThread() || !available()) return ctx;
    ctx.follower = focusedFollower();
    if (!ctx.follower) return ctx;
    int lockOff = O("FocusedQC.value.locked");
    int followOff = O("FocusedQC.value.isFollowingPlugin");
    ctx.qcLocked = lockOff > 0 && cb::valueGetInt((char*)ctx.follower + lockOff) != 0;
    ctx.qcFollowPlug = followOff > 0 && cb::valueGetInt((char*)ctx.follower + followOff) != 0;
    if (ctx.qcLocked || ctx.qcFollowPlug)
        ctx.focusedDev = resolvedFocusedDevice(ctx.follower);
    return ctx;
}

bool readState(void* effect, CuInsertTopbarState* out, const PollContext* ctx)
{
    CuInsertTopbarState tmp{};
    if (!out) return false;
    if (!onUiThread() || !available() || !effect) {
        writeTopbarState(out, tmp);
        return false;
    }
    void* ic = effectICtrl(effect);
    if (!ic) {
        writeTopbarState(out, tmp);
        return false;
    }

    bool isInternal = cb::isTypeOfCached(effect, "VstCtrlInternalEffect");

    // 1. Automation R / W / write-active
    tmp.hasAutomation = icCheckCond(ic, "automation") ? 1 : 0;
    if (tmp.hasAutomation) {
        if (void* v = icLookupVal(ic, "readEnable")) tmp.readEnabled = cb::valueGetInt(v) ? 1 : 0;
        if (void* v = icLookupVal(ic, "writeEnable")) tmp.writeEnabled = cb::valueGetInt(v) ? 1 : 0;
        if (void* v = icLookupVal(ic, "automationWriteActive")) tmp.writeActive = cb::valueGetInt(v) ? 1 : 0;
    }

    // 2. A/B settings
    if (isInternal) {
        if (void* ab = icLookupVal(ic, "ABSettingsToggle")) {
            tmp.hasAB = 1;
            tmp.abIsB = cb::valueGetInt(ab) ? 1 : 0;
        }
    }

    // 3. Side-chain
    tmp.hasSidechain = icCheckCond(ic, "hasSidechain") ? 1 : 0;
    if (tmp.hasSidechain) {
        if (void* sc = icLookupVal(ic, "activateSidechain")) tmp.sidechainActive = cb::valueGetInt(sc) ? 1 : 0;
    }

    // 4. MIDI event received indicator & multi-program mode
    if (isInternal) {
        tmp.hasMidiInput = icCheckCond(ic, "hasMIDIInput") ? 1 : 0;
        if (tmp.hasMidiInput) {
            if (void* midi = icLookupVal(ic, "inputMidiSignal")) tmp.midiSignal = cb::valueGetInt(midi) ? 1 : 0;
        }
        tmp.multiProgram = icCheckCond(ic, "multiProgram") ? 1 : 0;
    }

    // Query floating editor presence at most once per slot (needed for Modulations / QC drawers).
    tmp.supportsModulation = icCheckCond(ic, "supportsModulation") ? 1 : 0;
    tmp.hasQuickControls = icCheckCond(ic, "hasPluginQuickControls") ? 1 : 0;
    bool hasEditorWin = (tmp.supportsModulation || tmp.hasQuickControls) && cb::effectHasEditorWindow(effect);

    // 5. Modulation connections
    if (tmp.supportsModulation) {
        int handlerOff = O("Effect.modConnHandler");
        int hasConnOff = O("ModConnHandler.hasConnections");
        void* handler = nullptr;
        if (handlerOff > 0) hooks::safeCopy((char*)effect + handlerOff, &handler, sizeof handler);
        void* indVal = nullptr;
        if (!handler) {
            // Lazily create ModulationConnectionHandler once so connections report without floating window.
            indVal = icLookupVal(ic, "hasModulationConnectionsIndicator");
            if (handlerOff > 0) hooks::safeCopy((char*)effect + handlerOff, &handler, sizeof handler);
        }
        if (handler && cb::guard(handler, "ModulationConnectionHandler") && hasConnOff > 0) {
            uint8_t hc = 0;
            if (hooks::safeCopy((char*)handler + hasConnOff, &hc, sizeof hc))
                tmp.hasModulationConnections = hc ? 1 : 0;
        } else if (indVal) {
            tmp.hasModulationConnections = cb::valueGetInt(indVal) ? 1 : 0;
        }

        bool openHere = findPopup(PopupKind::Modulations, effect) != nullptr;
        bool openFloating = false;
        if (hasEditorWin) {
            if (void* v = icLookupVal(ic, "showModulationConnections"))
                openFloating = cb::valueGetInt(v) != 0;
        }
        tmp.modulationsOpen = (openHere || openFloating) ? 1 : 0;
    }

    // 6. VST Quick Controls & Focus Quick Controls
    if (tmp.hasQuickControls) {
        bool openHere = findPopup(PopupKind::QuickControls, effect) != nullptr;
        bool openFloating = false;
        if (hasEditorWin) {
            if (void* v = icLookupVal(ic, "showPluginQuickControls"))
                openFloating = cb::valueGetInt(v) != 0;
        }
        tmp.quickControlsOpen = (openHere || openFloating) ? 1 : 0;

        PollContext localCtx;
        const PollContext* pc = ctx;
        if (!pc) {
            localCtx = beginPoll();
            pc = &localCtx;
        }
        if (pc->follower) {
            bool isThis = (pc->focusedDev == effect);
            if (!pc->qcLocked) {
                tmp.qcFocusLock = CU_QC_FOCUS_UNLOCKED;
                tmp.qcFocusActive = (pc->qcFollowPlug && isThis) ? 1 : 0;
            } else if (isThis) {
                tmp.qcFocusLock = CU_QC_FOCUS_LOCKED_HERE;
                tmp.qcFocusActive = 1;
            } else {
                tmp.qcFocusLock = CU_QC_FOCUS_LOCKED_OTHER;
                tmp.qcFocusActive = 0;
            }
        }
    }

    writeTopbarState(out, tmp);
    return true;
}

bool readAutomation(void* effect, bool& read, bool& write, bool& writeActive)
{
    if (!onUiThread() || !available() || !effect) return false;
    void* ic = effectICtrl(effect);
    if (!ic || !icCheckCond(ic, "automation")) return false;
    void* r = icLookupVal(ic, "readEnable");
    void* w = icLookupVal(ic, "writeEnable");
    void* a = icLookupVal(ic, "automationWriteActive");
    if (!r || !w || !a) return false;
    read = cb::valueGetInt(r) != 0;
    write = cb::valueGetInt(w) != 0;
    writeActive = cb::valueGetInt(a) != 0;
    return true;
}

std::string presetName(void* effect)
{
    if (!onUiThread() || !available() || !effect || !cb::isTypeOfCached(effect, "VstCtrlInternalEffect")) return {};
    void* ic = effectICtrl(effect);
    if (!ic) return {};
    if (icCheckCond(ic, "multiProgram")) {
        int unitSlot = O("PDeviceNode.vslot.getUnitNode");
        int pcSlot = O("PDeviceNode.vslot.getPresetChoiceValue");
        if (unitSlot > 0 && pcSlot > 0) {
            void* unit = sehGetUnitNode(effect, unitSlot, 0);
            void* target = unit ? unit : effect;
            if (void* pcv = sehGetPresetChoiceValue(target, pcSlot))
                return cb::valueToString(pcv);
        }
        return {};
    }
    void* bayProg = icLookupVal(ic, "bayProg");
    return bayProg ? cb::valueGetString(bayProg) : std::string();
}

std::string qcFocusLockedName(void* effect, const PollContext* ctx)
{
    (void)effect;
    if (!onUiThread() || !available()) return {};
    if (ctx) {
        if (!ctx->follower || !ctx->qcLocked || !ctx->focusedDev) return {};
        return deviceDisplayName(ctx->focusedDev);
    }
    void* f = focusedFollower();
    if (!f) return {};
    int lockOff = O("FocusedQC.value.locked");
    if (lockOff <= 0 || cb::valueGetInt((char*)f + lockOff) == 0) return {};
    void* dev = resolvedFocusedDevice(f);
    return dev ? deviceDisplayName(dev) : std::string();
}

void setReadEnabled(void* effect, bool on)
{
    if (!onUiThread() || !available()) return;
    if (void* v = lookupVal(effect, "readEnable")) cb::valueSetInt(v, on ? 1 : 0);
}

void setWriteEnabled(void* effect, bool on)
{
    if (!onUiThread() || !available()) return;
    if (void* v = lookupVal(effect, "writeEnable")) cb::valueSetInt(v, on ? 1 : 0);
}

void setAB(void* effect, bool isB)
{
    if (!onUiThread() || !available() || !effect || !cb::isTypeOfCached(effect, "VstCtrlInternalEffect")) return;
    if (void* v = lookupVal(effect, "ABSettingsToggle")) cb::valueSetInt(v, isB ? 1 : 0);
}

void copyAB(void* effect)
{
    if (!onUiThread() || !available() || !effect || !cb::isTypeOfCached(effect, "VstCtrlInternalEffect")) return;
    if (void* v = lookupVal(effect, "ABSettingsCopy")) {
        if (cb::valueGetInt(v) != 0) cb::valueSetInt(v, 0);
        cb::valueSetInt(v, 1);
    }
}

void setSidechainActive(void* effect, bool on)
{
    if (!onUiThread() || !available() || !checkCond(effect, "hasSidechain")) return;
    if (void* v = lookupVal(effect, "activateSidechain")) cb::valueSetInt(v, on ? 1 : 0);
}

int openSidechainSetup(void* effect, Canvas*, const CuPoint*)
{
    if (!onUiThread() || !available() || !checkCond(effect, "hasSidechain")) return -1;
    void* v = lookupVal(effect, "editSidechain");
    if (!v) return -1;
    if (cb::valueGetInt(v) != 0) cb::valueSetInt(v, 0);
    return cb::valueSetInt(v, 1) ? 0 : -1;
}

int stepPreset(void* effect, int delta)
{
    if (!onUiThread() || !available() || !effect || !delta || !cb::isTypeOfCached(effect, "VstCtrlInternalEffect")) return -1;
    void* ic = effectICtrl(effect);
    if (!ic) return -1;
    bool multi = icCheckCond(ic, "multiProgram");
    const char* name = multi
        ? (delta < 0 ? "programPreviousPreset" : "programNextPreset")
        : (delta < 0 ? "mediaBayPreviousPreset" : "mediaBayNextPreset");
    void* v = icLookupVal(ic, name);
    if (!v) return -1;
    int steps = std::min(32, std::abs(delta));
    for (int k = 0; k < steps; ++k) {
        if (cb::valueGetInt(v) != 0) cb::valueSetInt(v, 0);
        if (!cb::valueSetInt(v, 1)) return -1;
        cb::valueSetInt(v, 0);
    }
    return 0;
}

int openPresetBrowser(void* effect, Canvas* canvas, const CuPoint* anchor, LiveCheckFn stillLive)
{
    if (!onUiThread() || !available() || !effect || !cb::isTypeOfCached(effect, "VstCtrlInternalEffect")) return -1;
    int32_t pt[2] = {};
    if (!resolveAnchor(canvas, anchor, pt)) return -1;

    if (checkCond(effect, "multiProgram")) {
        // Close any previously open non-modal preset browser popup.
        closePopupsMatching([](const TrackedPopup& p) { return p.kind == PopupKind::PresetBrowser; });

        auto ctor = sym::fn<PresetCtrlCtorFn>("PPresetChoiceController::ctor");
        auto open = sym::fn<PresetCtrlOpenFn>("PPresetChoiceController::openPopup");
        auto walkFn = sym::fn<PresetCtrlWalkFn>("PPresetChoiceController::walkPrograms");
        auto menuCtor = sym::fn<UMenuCtorFn>("UMenu::ctor");
        auto popup = sym::fn<UMenuPopupFn>("UMenu::popup");
        int ctrlSize = O("PPresetChoiceController.size");
        int provOff = O("PPresetChoiceController.provider");
        int popOff = O("PPresetChoiceController.popupWindow");
        int menuSize = O("UMenu.size");
        int unitNodeSlot = O("PDeviceNode.vslot.getUnitNode");
        int progListSlot = O("PDeviceNode.vslot.getProgramList");
        int unitCountSlot = O("PDeviceNode.vslot.getUnitCount");
        int subListCountSlot = O("ProgramList.vslot.getSubListCount");
        int progCountSlot = O("ProgramList.vslot.getProgramCount");
        if (!ctor || !open || !walkFn || !menuCtor || !popup ||
            ctrlSize <= 0 || provOff <= 0 || popOff <= 0 || menuSize <= 0 ||
            unitNodeSlot <= 0 || progListSlot <= 0 || unitCountSlot <= 0 ||
            subListCountSlot <= 0 || progCountSlot <= 0)
            return -1;

        void* mem = ::operator new((size_t)ctrlSize);
        memset(mem, 0, (size_t)ctrlSize);
        void* ctrl = sehCreatePresetCtrl(ctor, mem, effect);
        if (!ctrl) { ::operator delete(mem); return -1; }

        void* unitNode = nullptr;
        void* progList = nullptr;
        bool usePopupWindow = false;
        if (!sehProbePresetList(ctrl, provOff, unitNodeSlot, progListSlot,
                                unitCountSlot, subListCountSlot, progCountSlot,
                                unitNode, progList, usePopupWindow)) {
            sehRelease(ctrl);
            return -1;
        }

        if (usePopupWindow) {
            // Non-modal UPopupWindow branch (> 30 programs, sublists, or > 1 unit):
            // PPresetChoiceController::openPopup opens UPopupWindow without running a modal UMenu.
            ModalMenuGuard guard(effect, nullptr);
            if (!guard.guarded) {
                sehRelease(ctrl);
                return -1;
            }
            bool ok = sehOpenPresetCtrlPopup(open, ctrl, pt);
            void* popWin = nullptr;
            hooks::safeCopy((char*)ctrl + popOff, &popWin, sizeof popWin);
            if (ok && popWin && cb::isTypeOfCached(popWin, "UPopupWindow")) {
                if (!guard.alive) {
                    if (auto closeFn = sym::fn<UWinCloseFn>("UWindow::close"))
                        sehCloseWindow(closeFn, popWin);
                    sehRelease(ctrl);
                    return -1;
                }
                auto* tracked = new TrackedPopup();
                tracked->kind = PopupKind::PresetBrowser;
                tracked->owner = currentOwner();
                tracked->effect = effect;
                tracked->win = popWin;
                tracked->deferredReleaseCtrl = ctrl;
                tracked->winDep = new PopupDep(tracked, true);
                tracked->effDep = new PopupDep(tracked, false);
                bool okWin = cb::addDependent(popWin, tracked->winDep);
                bool okEff = okWin && cb::addDependent(effect, tracked->effDep);
                if (!okEff) {
                    tracked->winDep->detachOwner();
                    if (okWin) cb::dropDependent(tracked->winDep, popWin);
                    else tracked->winDep->release();
                    tracked->effDep->detachOwner();
                    tracked->effDep->release();
                    delete tracked;
                    if (auto closeFn = sym::fn<UWinCloseFn>("UWindow::close"))
                        sehCloseWindow(closeFn, popWin);
                    sehRelease(ctrl);
                    CU_LOGW("topbar: addDependent failed for preset browser popup on %p", effect);
                    return -1;
                }
                tracked->id = ++g_popupIds;
                g_popups.push_back(tracked);
                return 0;
            }
            sehRelease(ctrl);
            return ok ? 0 : -1;
        }

        // <= 30 flat programs: build our own UMenu populated by PPresetChoiceController::walkPrograms
        // so ModalMenuGuard can call IMenuItems::removeAllItems() + EndMenu() if the insert vanishes
        // mid-menu, and apply the pick only while effect is still live.
        void* menuMem = ::operator new((size_t)menuSize);
        memset(menuMem, 0, (size_t)menuSize);
        void* menu = sehMenuCtor(menuCtor, menuMem, 0u);
        if (!menu) {
            ::operator delete(menuMem);
            sehRelease(ctrl);
            return -1;
        }
        int32_t nextTag = 1;
        int32_t checkedTag = kMenuNoSelectedCmd;
        sehWalkPrograms(walkFn, ctrl, menu, progList, &nextTag, -1, unitNode, &checkedTag);

        int32_t chosenTag = 0;
        int32_t chosen = -1;
        {
            ModalMenuGuard guard(effect, menu);
            if (!guard.guarded) {
                sehRelease(menu);
                sehRelease(ctrl);
                return -1;
            }
            chosen = sehMenuPopup(popup, menu, pt, -1, &chosenTag, checkedTag);
            guard.clearMenu();
            sehRelease(menu);
            if (chosen >= 0 && guard.alive && (!stillLive || stillLive(effect))) {
                void* freshUnit = nullptr;
                void* freshList = nullptr;
                bool freshPopup = false;
                if (sehProbePresetList(ctrl, provOff, unitNodeSlot, progListSlot,
                                       unitCountSlot, subListCountSlot, progCountSlot,
                                       freshUnit, freshList, freshPopup) && freshList) {
                    int32_t applyTag = 1;
                    sehWalkPrograms(walkFn, ctrl, nullptr, freshList, &applyTag, chosenTag, freshUnit, nullptr);
                }
            }
            sehRelease(ctrl);
        }
        return 0;
    }

    auto openBrowser = sym::fn<OpenPresetBrowserFn>("VstCtrlInternalEffect::openPresetBrowser");
    if (!openBrowser) return -1;
    ModalMenuGuard guard(effect, nullptr);
    if (!guard.guarded) return -1;
    return sehOpenPresetBrowser(openBrowser, effect, pt) ? 0 : -1;
}

int openPresetMenu(void* effect, Canvas* canvas, const CuPoint* anchor, LiveCheckFn stillLive)
{
    if (!onUiThread() || !available() || !effect || !cb::isTypeOfCached(effect, "VstCtrlInternalEffect")) return -1;
    void* val = lookupVal(effect, "VstFileMenu");
    if (!val) return -1;

    auto menuCtor = sym::fn<UMenuCtorFn>("UMenu::ctor");
    auto addItem = sym::fn<UMenuAddItemFn>("UMenu::addItem");
    auto popup = sym::fn<UMenuPopupFn>("UMenu::popup");
    auto fctor = sym::fn<FStringCtorFn>("FString::ctor");
    auto fdtor = sym::fn<FStringDtorFn>("FString::dtor");
    uintptr_t fstrVt = fstringVtable();
    int fstrSize = O("FString.size");
    int menuSize = O("UMenu.size");
    int menuFlagsOff = O("UMenu.flags");
    int minSlot = O("BindingValue.vslot.getMin");
    int maxSlot = O("BindingValue.vslot.getMax");
    int atIdxSlot = O("BindingValue.vslot.valueAtIndex");
    alignas(16) unsigned char fstrBuf[0x20] = {};
    if (!menuCtor || !addItem || !popup || !fctor || !fdtor || !fstrVt ||
        fstrSize <= 0 || fstrSize > (int)sizeof(fstrBuf) ||
        menuSize <= 0 || menuFlagsOff <= 0 || minSlot <= 0 || maxSlot <= 0 || atIdxSlot <= 0)
        return -1;

    int32_t pt[2] = {};
    if (!resolveAnchor(canvas, anchor, pt)) return -1;

    int32_t minIdx = 0, maxIdx = -1;
    if (!sehGetRange(val, minSlot, maxSlot, minIdx, maxIdx) || maxIdx < minIdx) return -1;

    void* mem = ::operator new((size_t)menuSize);
    memset(mem, 0, (size_t)menuSize);
    void* menu = sehMenuCtor(menuCtor, mem, 0x440u);
    if (!menu) { ::operator delete(mem); return -1; }
    *reinterpret_cast<uint32_t*>((char*)menu + menuFlagsOff) |= 4u;

    for (int32_t i = minIdx; i <= maxIdx && i - minIdx < 128; ++i) {
        std::string label;
        auto readCb = [](void* fs, void* ctx) {
            *static_cast<std::string*>(ctx) = cb::fstringText(fs);
        };
        if (sehValueAtIndex(val, atIdxSlot, i, fctor, fdtor, fstrVt, fstrBuf, readCb, &label)) {
            std::wstring w = widen(label);
            sehMenuAddItem(addItem, menu, w.c_str(), i, nullptr, 0);
        }
    }

    int32_t tag = 0;
    int32_t chosen = -1;
    {
        ModalMenuGuard guard(effect, menu);
        if (!guard.guarded) {
            sehRelease(menu);
            return -1;
        }
        chosen = sehMenuPopup(popup, menu, pt, -1, &tag);
        guard.clearMenu();
        sehRelease(menu);
        if (chosen >= 0 && guard.alive && (!stillLive || stillLive(effect))) {
            if (void* liveVal = lookupVal(effect, "VstFileMenu"))
                cb::valueSetInt(liveVal, tag);
        }
    }
    return 0;
}

int openFunctionsMenu(void* effect, Canvas* canvas, const CuPoint* anchor)
{
    if (!onUiThread() || !available() || !effect || !cb::guard(effect, "VstCtrlEffect")) return -1;

    auto menuCtor = sym::fn<UMenuCtorFn>("UMenu::ctor");
    auto cleanup = sym::fn<UMenuCleanupFn>("UMenu::cleanupSeparators");
    auto popup = sym::fn<UMenuPopupFn>("UMenu::popup");
    auto msgCtor = sym::fn<FMessageCtorFn>("FMessage::ctor");
    auto msgDtor = sym::fn<FMessageDtorFn>("FMessage::dtor");
    auto msgSetObj = sym::fn<FMessageSetObjFn>("FMessage::setObject");
    auto msgSetInt = sym::fn<FMessageSetIntFn>("FMessage::setInt");
    int menuSize = O("UMenu.size");
    int itemsOff = O("UMenu.itemsSubobj");
    int countSlot = O("UMenu.vslot.countItems");
    int notifySlot = O("CmObject.vslot.notify");
    int attrOff = O("FMessage.attrSubobj");
    if (!menuCtor || !cleanup || !popup || !msgCtor || !msgDtor || !msgSetObj || !msgSetInt ||
        menuSize <= 0 || itemsOff <= 0 || countSlot <= 0 || notifySlot <= 0 || attrOff <= 0)
        return -1;

    int32_t pt[2] = {};
    if (!resolveAnchor(canvas, anchor, pt)) return -1;

    void* mem = ::operator new((size_t)menuSize);
    memset(mem, 0, (size_t)menuSize);
    void* menu = sehMenuCtor(menuCtor, mem, 0u);
    if (!menu) { ::operator delete(mem); return -1; }

    bool built = sehBuildContextMenu(effect, menu, notifySlot, attrOff, msgCtor, msgDtor, msgSetObj, msgSetInt);
    if (!built) {
        sehRelease(menu);
        return -1;
    }

    sehMenuCleanup(cleanup, menu);
    if (sehMenuCount(menu, itemsOff, countSlot) <= 0) {
        sehRelease(menu);
        return -1;
    }

    // UMenu::popup automatically invokes item onSelect() callbacks (UCommandMenuItem,
    // SimpleMenuItem Render Scale lambdas, plug-in submenus). ModalMenuGuard pins `effect`
    // and empties `menu` via IMenuItems::removeAllItems() + EndMenu() if `effect` disappears.
    {
        ModalMenuGuard guard(effect, menu);
        if (!guard.guarded) {
            sehRelease(menu);
            return -1;
        }
        sehMenuPopup(popup, menu, pt, -1, nullptr);
        guard.clearMenu();
        sehRelease(menu);
    }
    return 0;
}

int toggleModulations(const std::string& owner, void* effect, Canvas* canvas, const CuPoint* anchor)
{
    if (!onUiThread() || !available() || !effect || !checkCond(effect, "supportsModulation")) return -1;

    // If Cubase's floating plug-in window is open, drive its built-in drawer value directly.
    if (cb::effectHasEditorWindow(effect)) {
        void* v = lookupVal(effect, "showModulationConnections");
        if (!v) return -1;
        int next = cb::valueGetInt(v) ? 0 : 1;
        return cb::valueSetInt(v, next) ? next : -1;
    }

    // Toggle off if already open for this insert.
    if (TrackedPopup* cur = findPopup(PopupKind::Modulations, effect)) {
        detachAndReleaseTracked(cur, /*closeWindow=*/true);
        return 0;
    }

    // Close any other QC or Modulations popup we opened (mutually exclusive like Cubase's drawer).
    closePopupsMatching([](const TrackedPopup& p) {
        return p.kind == PopupKind::QuickControls || p.kind == PopupKind::Modulations;
    });

    auto createView = sym::fn<CreateViewForEffectFn>("Modulators::createPluginConnectionsView");
    if (!createView) return -1;
    void* view = sehCreateViewForEffect(createView, effect);
    if (!view) return -1;

    return openPanelPopup(PopupKind::Modulations, owner, effect, view, 540, 158, canvas, anchor);
}

int toggleQuickControls(const std::string& owner, void* effect, Canvas* canvas, const CuPoint* anchor)
{
    if (!onUiThread() || !available() || !effect || !checkCond(effect, "hasPluginQuickControls")) return -1;

    // If Cubase's floating plug-in window is open, drive its built-in drawer value directly.
    if (cb::effectHasEditorWindow(effect)) {
        void* v = lookupVal(effect, "showPluginQuickControls");
        if (!v) return -1;
        int next = cb::valueGetInt(v) ? 0 : 1;
        return cb::valueSetInt(v, next) ? next : -1;
    }

    // Toggle off if already open for this insert.
    if (TrackedPopup* cur = findPopup(PopupKind::QuickControls, effect)) {
        detachAndReleaseTracked(cur, /*closeWindow=*/true);
        return 0;
    }

    // Close any other QC or Modulations popup we opened (mutually exclusive like Cubase's drawer).
    closePopupsMatching([](const TrackedPopup& p) {
        return p.kind == PopupKind::QuickControls || p.kind == PopupKind::Modulations;
    });

    auto createView = sym::fn<CreateViewForEffectFn>("VstCtrlEffect::createQuickControlsView");
    if (!createView) return -1;
    void* view = sehCreateViewForEffect(createView, effect);
    if (!view) return -1;

    return openPanelPopup(PopupKind::QuickControls, owner, effect, view, 660, 118, canvas, anchor);
}

int setQcFocusLock(void* effect, bool locked)
{
    if (!onUiThread() || !available() || !effect || !cb::guard(effect, "PDeviceNode")) return -1;
    void* f = focusedFollower();
    if (!f) return -1;

    auto setLockedFn = sym::fn<SetFocusedLockedFn>("PFocusedQuickControlsFollower::setLocked");
    if (!setLockedFn) return -1;

    if (!locked) {
        return sehSetFocusedLocked(setLockedFn, f, false, 2) ? 0 : -1;
    }

    // Lock directly to `effect` (works even without Cubase's floating window):
    // set lockSourceMode = 2 (preserve focusedDevicePath), write effect's device path into
    // focusedDevicePath, mark project dirty (+0x230, matching 0x25A34D0 -> 0x29985E0), set
    // locked = 1, and broadcast FObject::changed(1) to MIDI Remote.
    auto setStrFn = sym::fn<StringValueSetFn>("Binding::StringValue::setString");
    int devSubOff = O("PDeviceNode.deviceSubobj");
    int pathSlot = O("IDevice.vslot.getPath");
    int pathValOff = O("FocusedQC.value.focusedDevicePath");
    int modeOff = O("FocusedQC.lockSourceMode");
    int dirtyOff = O("FocusedQC.dirty");
    int changedSlot = O("FObject.vslot.changed");
    if (!setStrFn || devSubOff <= 0 || pathSlot <= 0 || pathValOff <= 0 || modeOff <= 0 || changedSlot <= 0)
        return -1;

    const char* path8 = sehDevicePath((char*)effect + devSubOff, pathSlot);
    if (!path8 || !*path8) return -1;

    std::wstring path16 = widen(path8);
    int32_t prevMode = 0;
    bool havePrevMode = sehReadInt32((char*)f + modeOff, prevMode);
    if (!sehWriteInt32((char*)f + modeOff, 2)) return -1;
    if (!sehSetStringValue(setStrFn, (char*)f + pathValOff, path16.c_str())) {
        if (havePrevMode) sehWriteInt32((char*)f + modeOff, prevMode);
        return -1;
    }
    if (dirtyOff > 0) sehWriteUint8((char*)f + dirtyOff, 1);
    if (!sehSetFocusedLocked(setLockedFn, f, true, 2)) {
        if (havePrevMode) sehWriteInt32((char*)f + modeOff, prevMode);
        return -1;
    }
    sehChanged(f, changedSlot, 1);
    return 0;
}

int openQcFocusLockMenu(void* effect, Canvas* canvas, const CuPoint* anchor, LiveCheckFn stillLive)
{
    if (!onUiThread() || !available() || !effect || !checkCond(effect, "hasPluginQuickControls")) return -1;
    void* f = focusedFollower();
    if (!f) return -1;

    auto menuCtor = sym::fn<UMenuCtorFn>("UMenu::ctor");
    auto addItem = sym::fn<UMenuAddItemFn>("UMenu::addItem");
    auto popup = sym::fn<UMenuPopupFn>("UMenu::popup");
    int menuSize = O("UMenu.size");
    if (!menuCtor || !addItem || !popup || menuSize <= 0) return -1;

    int32_t pt[2] = {};
    if (!resolveAnchor(canvas, anchor, pt)) return -1;

    int lockOff = O("FocusedQC.value.locked");
    bool locked = lockOff > 0 && cb::valueGetInt((char*)f + lockOff) != 0;
    void* focusedDev = locked ? resolvedFocusedDevice(f) : nullptr;
    int state = !locked ? 0 : (focusedDev == effect ? 1 : 2);

    // Exact English keys used by Cubase's VstQuickControlsFocusController (0x251CBC0),
    // localized through Cubase's own live Translator across all Cubase UI languages.
    std::wstring sUnlock = i18n::cubaseTranslate(state == 0 ? L"Unlocked" : L"Unlock");
    std::wstring sLock   = i18n::cubaseTranslate(state == 1 ? L"Locked"   : L"Lock");

    void* mem = ::operator new((size_t)menuSize);
    memset(mem, 0, (size_t)menuSize);
    void* menu = sehMenuCtor(menuCtor, mem, 0u);
    if (!menu) { ::operator delete(mem); return -1; }

    sehMenuAddItem(addItem, menu, sUnlock.c_str(), 0, nullptr, 0);
    sehMenuAddItem(addItem, menu, sLock.c_str(), 1, nullptr, 0);
    if (state == 2) {
        std::string other = focusedDev ? deviceDisplayName(focusedDev) : std::string();
        std::wstring tmpl = i18n::cubaseTranslate(L"Locked to \"%s\"");
        std::wstring wOther = widen(other);
        size_t pos = tmpl.find(L"%s");
        std::wstring sOther = (pos != std::wstring::npos)
            ? (tmpl.substr(0, pos) + wOther + tmpl.substr(pos + 2))
            : (tmpl + L" " + wOther);
        sehMenuAddItem(addItem, menu, sOther.c_str(), 2, nullptr, 0);
    }

    int32_t tag = -1;
    int32_t chosen = -1;
    int rc = 0;
    {
        ModalMenuGuard guard(effect, menu);
        if (!guard.guarded) {
            sehRelease(menu);
            return -1;
        }
        chosen = sehMenuPopup(popup, menu, pt, state, &tag);
        guard.clearMenu();
        sehRelease(menu);
        if (chosen >= 0 && guard.alive && (!stillLive || stillLive(effect))) {
            if (tag == 0) rc = setQcFocusLock(effect, false);
            else if (tag == 1) rc = setQcFocusLock(effect, true);
        }
    }
    return rc;
}

} // namespace cucu::topbar
