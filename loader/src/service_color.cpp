// Core service "cubays.exp.color" v1 (sdk/include/cubays/service_color.h) and shared colorInternal helpers.
// UI thread only; all-or-nothing Desc::init gated on trusted symbol map, vtable bounds, track walk, undo, and Settings refresh.
#include <windows.h>
#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <cubays/service_color.h>
#include "color_logic.h"
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "model.h"
#include "runtime.h"
#include "service_color_internal.h"
#include "service_logic.h"
#include "settings.h"
#include "symbols.h"
#include "undo.h"

struct CuColorPicker_ {
    std::string owner;
    void*       vc = nullptr;
    void*       model = nullptr;
    void*       view = nullptr;
    bool        alive = true;
};

namespace cucu::colorInternal {

namespace {

CoreSyms g_s;

// Core-owned no-op window placeholder for Pickers::ViewController+0x40 (lives in CubaysCore.dll until OS exit).
void* __fastcall placeholderNoop(void*, void*, void*, void*) { return nullptr; }
void* g_placeholderVtable[192]{};
struct PlaceholderWindow {
    void** vtable = nullptr;
    char   pad[0x200]{};
};
PlaceholderWindow g_placeholder{};
bool g_placeholderInit = false;

void initPlaceholderOnce()
{
    if (g_placeholderInit) return;
    for (void*& slot : g_placeholderVtable) slot = reinterpret_cast<void*>(&placeholderNoop);
    g_placeholder.vtable = g_placeholderVtable;
    g_placeholderInit = true;
}

struct alignas(8) UColorBuf { uint8_t bytes[0x18]; };

// Pickers::Params layout (MSVC x64 release std::string SSO layout); initColor checks it against the map's
// Pickers.Params.size / .source / .templateOverride.
struct alignas(8) PickerParams {
    uint64_t    color = 0;
    int32_t     x = static_cast<int32_t>(0x80000001u);
    int32_t     y = static_cast<int32_t>(0x80000001u);
    uint8_t     templateKind = 1; // ColorSelector
    uint8_t     scope = 7;        // hue | sat | val
    uint8_t     modelKind = 2;    // HSV
    uint8_t     pad[5]{};
    void*       source = nullptr;
    std::string templateOverride;
};

// Stack storage for the MCommandPreparer and MEventColoringTransformerTraversal the palette delete builds; initColor
// refuses a map whose MCommandPreparer.size / MEventColoringTransformerTraversal.size do not fit.
// cubase-number-ok: a capacity, not a Cubase size (the sizes are the map's, checked against it)
constexpr size_t kCallObjectCapacity = 256;

// Live pickers & preview sessions (UI thread only).
std::set<CuColorPicker_*>          g_pickers;
std::map<void*, CuColorPicker_*>   g_pickerByVc;
uint64_t                           g_nextPreviewToken = 1;
std::map<uint64_t, PreviewSession> g_previews;

// --- Undo payloads & callbacks (self-scoped via undo::push, core-resident callbacks) ---
struct PaletteReplacePayload {
    int32_t  slotIndex;
    uint32_t oldArgb;
    uint32_t newArgb;
    char16_t oldName[128];
    char16_t newName[128];
};

struct PaletteDeletePayload {
    int32_t  slotIndex;
    uint32_t argb;
    char16_t name[128];
};

int onUndoPaletteReplace(void* raw, size_t size)
{
    if (!raw || size != sizeof(PaletteReplacePayload)) return 0;
    const auto* p = static_cast<const PaletteReplacePayload*>(raw);
    void* pal = activeProjectPalette(activeProjectRoot());
    if (!pal) return 0;
    if (!colorlogic::canReplaceSlotAt(p->slotIndex, palCount(pal))) {
        CU_LOGW("color: undo replace skipped - slot %d out of range", p->slotIndex);
        return 0;
    }
    uint32_t curArgb = 0;
    char16_t curName[128]{};
    if (!palGetArgbChecked(pal, p->slotIndex, curArgb) || !palCopyName16(pal, p->slotIndex, curName, 128) ||
        !colorlogic::slotMatchesExpected(curArgb, curName, p->newArgb, p->newName)) {
        CU_LOGW("color: undo replace skipped - slot %d changed externally", p->slotIndex);
        return 0;
    }
    palSetSlotColorAndName(pal, p->slotIndex, p->oldArgb, p->oldName);
    settings::refreshColorSetPage();
    return 0;
}

int onRedoPaletteReplace(void* raw, size_t size)
{
    if (!raw || size != sizeof(PaletteReplacePayload)) return 0;
    const auto* p = static_cast<const PaletteReplacePayload*>(raw);
    void* pal = activeProjectPalette(activeProjectRoot());
    if (!pal) return 0;
    if (!colorlogic::canReplaceSlotAt(p->slotIndex, palCount(pal))) {
        CU_LOGW("color: redo replace skipped - slot %d out of range", p->slotIndex);
        return 0;
    }
    uint32_t curArgb = 0;
    char16_t curName[128]{};
    if (!palGetArgbChecked(pal, p->slotIndex, curArgb) || !palCopyName16(pal, p->slotIndex, curName, 128) ||
        !colorlogic::slotMatchesExpected(curArgb, curName, p->oldArgb, p->oldName)) {
        CU_LOGW("color: redo replace skipped - slot %d changed externally", p->slotIndex);
        return 0;
    }
    palSetSlotColorAndName(pal, p->slotIndex, p->newArgb, p->newName);
    settings::refreshColorSetPage();
    return 0;
}

int onUndoPaletteDelete(void* raw, size_t size)
{
    if (!raw || size != sizeof(PaletteDeletePayload)) return 0;
    const auto* p = static_cast<const PaletteDeletePayload*>(raw);
    void* pal = activeProjectPalette(activeProjectRoot());
    if (!pal) return 0;
    const int32_t insertAt = colorlogic::insertIndexForUndoDelete(p->slotIndex, palCount(pal));
    palAddColorAt(pal, p->name, p->argb, insertAt);
    settings::refreshColorSetPage();
    return 0;
}

int onRedoPaletteDelete(void* raw, size_t size)
{
    if (!raw || size != sizeof(PaletteDeletePayload)) return 0;
    const auto* p = static_cast<const PaletteDeletePayload*>(raw);
    void* pal = activeProjectPalette(activeProjectRoot());
    if (!pal) return 0;
    if (!colorlogic::canRemoveSlotAt(p->slotIndex, palCount(pal))) {
        CU_LOGW("color: redo delete skipped - slot %d out of range", p->slotIndex);
        return 0;
    }
    uint32_t curArgb = 0;
    char16_t curName[128]{};
    if (!palGetArgbChecked(pal, p->slotIndex, curArgb) || !palCopyName16(pal, p->slotIndex, curName, 128) ||
        !colorlogic::slotMatchesExpected(curArgb, curName, p->argb, p->name)) {
        CU_LOGW("color: redo delete skipped - slot %d changed externally", p->slotIndex);
        return 0;
    }
    palRemoveSlotAt(pal, p->slotIndex);
    settings::refreshColorSetPage();
    return 0;
}

// Stack-allocated IColorIndexTransformer compatible with Cubase's MEventColoringTransformerTraversal.
struct DeleteIndexTransformer {
    void* const* vtable;
    int32_t      deletedSlot;
};

void* __fastcall deleteTransformerDtor(DeleteIndexTransformer* self, unsigned) { return self; }
uint8_t __fastcall deleteTransformerIsValid(DeleteIndexTransformer*) { return 1; }
int32_t __fastcall deleteTransformerMap(DeleteIndexTransformer* self, int32_t oldIdx)
{
    return colorlogic::remapIndexAfterDelete(oldIdx, self->deletedSlot);
}

void* const kDeleteTransformerVtable[3] = {
    reinterpret_cast<void*>(&deleteTransformerDtor),
    reinterpret_cast<void*>(&deleteTransformerIsValid),
    reinterpret_cast<void*>(&deleteTransformerMap),
};

bool sehRemapProjectColorsForDelete(void* root, int32_t delIdx, const char16_t* cmdName)
{
    if (!root || !g_s.preparerCtor || !g_s.preparerDtor || !g_s.preparerCommit || !g_s.traversalCtor)
        return false;

    using PreparerCtorFn   = void* (__fastcall*)(void*, void*, void*, uint8_t);
    using PreparerDtorFn   = void (__fastcall*)(void*);
    using PreparerCommitFn = uint8_t (__fastcall*)(void*, const char16_t*);
    using TraversalCtorFn  = void* (__fastcall*)(void*, void*, void*);
    using TraverseFn       = void (__fastcall*)(void*, void*, int64_t, int64_t);

    DeleteIndexTransformer transformer{ kDeleteTransformerVtable, delIdx };
    alignas(16) uint8_t preparer[kCallObjectCapacity]{};
    alignas(16) uint8_t traversal[kCallObjectCapacity]{};
    bool preparerAlive = false;

    __try {
        reinterpret_cast<PreparerCtorFn>(g_s.preparerCtor)(preparer, root, nullptr, 0);
        preparerAlive = true;
        reinterpret_cast<TraversalCtorFn>(g_s.traversalCtor)(traversal, &transformer, preparer);
        void* fn = vslotFn(root, g_s.slotMRootTraverse);
        if (!fn) {
            reinterpret_cast<PreparerDtorFn>(g_s.preparerDtor)(preparer);
            return false;
        }
        reinterpret_cast<TraverseFn>(fn)(root, traversal, 0, 1);
        reinterpret_cast<PreparerCommitFn>(g_s.preparerCommit)(preparer, cmdName);
        reinterpret_cast<PreparerDtorFn>(g_s.preparerDtor)(preparer);
        preparerAlive = false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (preparerAlive) {
            __try { reinterpret_cast<PreparerDtorFn>(g_s.preparerDtor)(preparer); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        return false;
    }
}

// --- Preview leaf traversal & notifications ---
void walkPreviewCommandLeaves(void* cmd, std::vector<PreviewLeaf>& out, int depth)
{
    if (!cmd || depth > 8 || out.size() >= 4096) return;
    void* vt = safeVtable(cmd);
    if (!vt) return;
    if (vt == g_s.vtMColorCommand) {
        PreviewLeaf leaf{};
        leaf.cmd = cmd;
        sehRead(cmd, g_s.offCmdTarget, leaf.target);
        sehRead(cmd, g_s.offCmdParent, leaf.parent);
        if (leaf.target) out.push_back(leaf);
        return;
    }
    if (vt == g_s.vtMMacroCommand) {
        void* node = nullptr;
        if (!sehRead(cmd, g_s.offMacroListHead, node)) return;
        for (int i = 0; node && i < 20000; ++i) {
            void* el = nullptr;
            if (sehRead(node, g_s.offListNodeElem, el) && el) {
                walkPreviewCommandLeaves(el, out, depth + 1);
            }
            void* next = nullptr;
            if (!sehRead(node, g_s.offListNodeNext, next)) break;
            node = next;
        }
    }
}

void notifyOneTrackColorCtrl(void* tc)
{
    if (!tc || safeVtable(tc) != g_s.vtTrackCtrl) return;
    if (g_s.updateColorSpec) sehCallV(g_s.updateColorSpec, tc);
    sehCallV(vslotFn(tc, g_s.slotEventNotifyColor), tc);
}

void notifyPreviewTrackControllers(const std::vector<PreviewLeaf>& leaves, void* extraCtrl)
{
    if (!g_s.updateColorSpec) return;
    void* lastTarget = nullptr;
    bool notifiedExtra = (extraCtrl == nullptr);
    for (const PreviewLeaf& l : leaves) {
        if (!l.target || l.target == lastTarget) continue;
        lastTarget = l.target;
        void* tc1 = nullptr;
        void* ic1 = nullptr;
        if (sehRead(l.target, g_s.offTrackColorCtrl, ic1) && ic1) {
            void* cand = static_cast<char*>(ic1) - g_s.offTrackCtrlIControllerSubobj;
            if (safeVtable(cand) == g_s.vtTrackCtrl) tc1 = cand;
        }
        if (tc1) {
            notifyOneTrackColorCtrl(tc1);
            if (tc1 == extraCtrl) notifiedExtra = true;
        }
        if (g_s.getTrackCtrl && isTrackEventObj(l.target)) {
            void* ptc = nullptr;
            if (sehCallR(ptc, g_s.getTrackCtrl, l.target) && ptc) {
                void* ic2 = nullptr;
                if (sehRead(ptc, g_s.offPtcColorCtrl, ic2) && ic2) {
                    void* tc2 = static_cast<char*>(ic2) - g_s.offTrackCtrlIControllerSubobj;
                    if (tc2 != tc1 && safeVtable(tc2) == g_s.vtTrackCtrl) {
                        notifyOneTrackColorCtrl(tc2);
                        if (tc2 == extraCtrl) notifiedExtra = true;
                    }
                }
                sehRelease(ptc);
            }
        }
    }
    if (!notifiedExtra && extraCtrl && safeVtable(extraCtrl) == g_s.vtTrackCtrl) {
        notifyOneTrackColorCtrl(extraCtrl);
    }
}

void runPreviewRealParentDiffNotifies(const std::vector<PreviewLeaf>& leaves)
{
    for (const PreviewLeaf& l : leaves) {
        if (!l.target) continue;
        void* realParent = nullptr;
        sehCallR(realParent, vslotFn(l.target, g_s.slotMEventGetParent), l.target);
        if (realParent && realParent != l.parent) {
            sehCallV(vslotFn(realParent, g_s.slotMListNodeNotify), realParent, l.target, 0u);
        }
    }
}

void runPreviewListNotifies(const std::vector<PreviewLeaf>& leaves)
{
    for (const PreviewLeaf& l : leaves) {
        if (!l.target) continue;
        void* realParent = nullptr;
        sehCallR(realParent, vslotFn(l.target, g_s.slotMEventGetParent), l.target);
        if (realParent) sehCallV(vslotFn(realParent, g_s.slotMListNodeNotify), realParent, l.target, 0u);
        if (l.parent && l.parent != realParent) {
            sehCallV(vslotFn(l.parent, g_s.slotMListNodeNotify), l.parent, l.target, 0u);
        }
        void* sub = nullptr;
        sehCallR(sub, vslotFn(l.target, g_s.slotMEventGetSublist), l.target);
        if (sub && g_s.markListDirty) {
            sehCallV(g_s.markListDirty, sub, 2u);
        }
    }
}

void logPreviewTargetsSummary(const char* phase, uint64_t token, const std::vector<PreviewLeaf>& leaves, void* root)
{
    const int mod = projectIsModifiedFlag(root);
    void* topAct = projectTopUndoAction(root);
    CU_LOGD("color: preview #%llu %s: targets=%zu isModified=%d topAction=%p",
            static_cast<unsigned long long>(token), phase, leaves.size(), mod, topAct);
    const size_t limit = std::min<size_t>(leaves.size(), 10);
    for (size_t i = 0; i < limit; ++i) {
        int32_t farb = -1;
        uint32_t colr = 0;
        const bool hasF = farbOfObject(leaves[i].target, farb);
        const bool hasC = colrOfObject(leaves[i].target, colr);
        CU_LOGD("color:   [%zu] target=%p Farb=%s/%d Colr=%s/0x%08X",
                i, leaves[i].target, hasF ? "set" : "none", farb, hasC ? "set" : "none", colr);
    }
}

// --- Picker SEH helpers ---
bool sehBuildModelAndVc(PickerParams* prm, uint64_t gtkColor, void** outModel, void** outVc)
{
    *outModel = nullptr;
    *outVc = nullptr;
    using SetColorFn    = void* (__fastcall*)(void*, uint64_t);
    using CreateModelFn = void** (__fastcall*)(void**, void*);
    using VcCtorFn      = void* (__fastcall*)(void*, void**);
    using OpNewFn       = void* (__fastcall*)(size_t);
    __try {
        reinterpret_cast<SetColorFn>(g_s.paramsSetColor)(prm, gtkColor);
        void* model = nullptr;
        reinterpret_cast<CreateModelFn>(g_s.createModel)(&model, prm);
        if (prm->source) {
            void* rel = vslotFn(prm->source, 2);
            if (rel) reinterpret_cast<void(__fastcall*)(void*)>(rel)(prm->source);
            prm->source = nullptr;
        }
        if (!model || safeVtable(model) != g_s.vtHsvModel) {
            if (model) sehRelease(static_cast<char*>(model) + g_s.offModelFObject);
            return false;
        }
        void* mem = reinterpret_cast<OpNewFn>(g_s.opNew)(static_cast<size_t>(g_s.offVcSize));
        if (!mem) {
            sehRelease(static_cast<char*>(model) + g_s.offModelFObject);
            return false;
        }
        void* vc = reinterpret_cast<VcCtorFn>(g_s.vcCtor)(mem, &model);
        if (!vc || safeVtable(vc) != g_s.vtViewController) {
            sehRelease(static_cast<char*>(model) + g_s.offModelFObject);
            if (vc) sehRelease(vc);
            return false;
        }
        *reinterpret_cast<void**>(static_cast<char*>(vc) + g_s.offVcWindow) = &g_placeholder;
        *outModel = model;
        *outVc = vc;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool pickerGetTagInt(void* ctn, int tag, int32_t& outVal)
{
    void* val = nullptr;
    if (!sehCallR(val, g_s.ctnValueByTag, ctn, tag) || !val) return false;
    return sehCallR(outVal, vslotFn(val, g_s.slotBvGetInt), val);
}

bool pickerSetTagInt(void* ctn, int tag, int32_t v)
{
    void* val = nullptr;
    if (!sehCallR(val, g_s.ctnValueByTag, ctn, tag) || !val) return false;
    return ivSetIntNotify(val, v);
}

bool pickerSetTagActive(void* ctn, int tag, bool active)
{
    void* val = nullptr;
    if (!sehCallR(val, g_s.ctnValueByTag, ctn, tag) || !val) return false;
    return ivSetActive(val, active);
}

void releasePickerInternal(CuColorPicker_* p, bool shuttingDown)
{
    if (!p || !p->alive) return;
    p->alive = false;
    void* vc = p->vc;
    void* model = p->model;
    p->vc = nullptr;
    p->model = nullptr;
    p->view = nullptr;
    if (vc) g_pickerByVc.erase(vc);
    g_pickers.erase(p);
    delete p;

    if (model) {
        uint32_t rem = 0;
        if (sehRelease(static_cast<char*>(model) + g_s.offModelFObject, &rem)) {
            CU_LOGD("color: picker released model %p (refs remaining=%u)", model, rem);
        }
    }
    if (vc && safeVtable(vc) == g_s.vtViewController) {
        sehWrite<void*>(vc, g_s.offVcWindow, nullptr);
    }
    if (vc && !shuttingDown) {
        // Core-owned postToUi: runs outside view-tree teardown (verified by Batch 0 probe: before=1 -> after=0).
        postToUi([vc]() {
            uint32_t rem = 0;
            sehRelease(vc, &rem);
            CU_LOGD("color: picker deferred release vc %p (refs remaining=%u)", vc, rem);
        }, nullptr);
    }
}

bool readPickerState(void* model, CuColorPickerState& out)
{
    if (!model) return false;
    void* ctn = static_cast<char*>(model) + g_s.offModelValCtn;
    int32_t t8 = 0, h = 0, s = 0, v = 0;
    if (!pickerGetTagInt(ctn, 8, t8) || !pickerGetTagInt(ctn, 4, h) ||
        !pickerGetTagInt(ctn, 5, s) || !pickerGetTagInt(ctn, 6, v)) {
        return false;
    }
    out.argb = static_cast<uint32_t>(t8);
    out.h = h;
    out.s = s;
    out.v = v;
    return true;
}

} // namespace

// --- UTF-8 / UTF-16 helpers ---
std::u16string utf8ToUtf16(const char* utf8)
{
    if (!utf8 || !*utf8) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (needed <= 1) return {};
    std::u16string out(static_cast<size_t>(needed - 1), u'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, reinterpret_cast<wchar_t*>(out.data()), needed - 1);
    return out;
}

std::string utf16ToUtf8(const char16_t* s, size_t len)
{
    if (!s || len == 0) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(s),
                                     static_cast<int>(len), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(s),
                        static_cast<int>(len), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string fstringToUtf8(const void* fs)
{
    if (!fs) return {};
    return cb::fstringText(const_cast<void*>(fs));
}

void fstringToUtf16Buf(const void* fs, char16_t* out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = u'\0';
    if (!fs) return;
    void* buf = nullptr;
    uint32_t flags = 0;
    const int bufOff = sym::off("FString.buffer", 0x08);
    const int flgOff = sym::off("FString.flags", 0x10);
    if (!sehRead(fs, bufOff, buf) || !sehRead(fs, flgOff, flags) || !buf) return;
    uint32_t len = flags & 0x3FFFFFFFu;
    if (len == 0) return;
    if (len > 4096) len = 4096;
    if (flags & 0x40000000u) {
        std::u16string tmp(len, u'\0');
        if (!sehCopy(buf, tmp.data(), len * sizeof(char16_t))) return;
        colorlogic::copyUtf16Truncated(tmp, out, cap);
    } else {
        std::string narrow(len, '\0');
        if (!sehCopy(buf, narrow.data(), len)) return;
        std::u16string wide(len, u'\0');
        for (uint32_t i = 0; i < len; ++i) wide[i] = static_cast<unsigned char>(narrow[i]);
        colorlogic::copyUtf16Truncated(wide, out, cap);
    }
}

// --- All-or-nothing symbol & layout verification ---
bool ensureCoreSyms(bool needPopupAndDependents, std::string& whyOut)
{
    if (g_s.ready) {
        if (needPopupAndDependents && !cb::dependentsDetachable()) {
            whyOut = "dependents are not detachable on this build";
            return false;
        }
        return true;
    }
    if (g_s.failed) {
        whyOut = g_s.why;
        return false;
    }

    auto fail = [&](const std::string& msg) {
        g_s.failed = true;
        g_s.why = msg;
        whyOut = msg;
        return false;
    };

    if (!sym::trusted()) return fail("symbol map is not trusted");
    if (!cb::trackWalkAvailable()) return fail("track walk unavailable on this build");
    if (!undo::available()) return fail("Edit History subsystem unavailable");
    if (!settings::colorSetPageRefreshAvailable()) return fail("Settings colour-set page refresh unavailable");
    if (needPopupAndDependents && !cb::dependentsDetachable()) return fail("dependents are not detachable on this build");

    auto getSym = [&](const char* name) -> void* {
        return reinterpret_cast<void*>(sym::get(name));
    };

    g_s.gProject           = reinterpret_cast<void**>(sym::get("gProject"));
    g_s.projectSet         = getSym("ColorSet::projectSet");
    g_s.accessorInstance   = getSym("ColorSetAccessor::instance");
    g_s.palAddColor        = getSym("UColorSet::addColor");
    g_s.palIndexOf         = getSym("UColorSet::indexOf");
    g_s.palGetColor        = getSym("UColorSet::getColor");
    g_s.palGetName         = getSym("UColorSet::getName");
    g_s.palRemoveAt        = getSym("UColorSet::removeAt");
    g_s.palSetColor        = getSym("UColorSet::setColor");
    g_s.palSetName         = getSym("UColorSet::setName");
    g_s.ucolorCtorArgb     = getSym("UColor::ctorArgb");
    g_s.ucolorDtor         = getSym("UColorObj::dtor");
    g_s.applyIndex         = getSym("ApplyColorPopup::applyIndex");
    g_s.collectSelected    = getSym("Tracks::collectSelected");
    g_s.evGetColorIndex    = getSym("MEvent::getColorIndex");
    g_s.evGetTrack         = getSym("MEvent::getTrack");
    g_s.evGetResolvedColor = getSym("MEventColorControllerBase::getResolvedColor");
    g_s.ctnValueByTag      = getSym("UValueContainer::getValueByTag");
    g_s.viewGetBounds      = getSym("UView::getBounds");
    g_s.traversalCtor      = getSym("MEventColoringTransformerTraversal::ctor");
    g_s.preparerCtor       = getSym("MCommandPreparer::ctor");
    g_s.preparerDtor       = getSym("MCommandPreparer::dtor");
    g_s.preparerCommit     = getSym("MCommandPreparer::commit");
    g_s.colorCmdCreate     = getSym("MColorCommand::create");
    g_s.cmdPushToHistory   = getSym("MCommand::pushToHistory");
    g_s.evSetDirectColor   = getSym("MEvent::setDirectColor");
    g_s.evGetDirectColor   = getSym("MEvent::getDirectColor");
    g_s.cmdExecute         = getSym("MCommand::execute");
    g_s.markListDirty      = getSym("MListNode::markDirty");
    g_s.updateColorSpec    = getSym("MEventColorControllerBase::updateColorSpec");
    g_s.getTrackCtrl       = getSym("MTrackEvent::getTrackController");
    g_s.paramsSetColor     = getSym("Pickers::Params::setColor");
    g_s.createModel        = getSym("Pickers::createModel");
    g_s.vcCtor             = getSym("Pickers::ViewController::ctor");
    g_s.opNew              = getSym("Cubase::operatorNew");
    g_s.rgbToHsv           = getSym("GTK::Color::rgbToHsv");
    g_s.uiWizard           = getSym("UIWizard::instance");

    const char* reqSyms[] = {
        "gProject", "ColorSet::projectSet", "ColorSetAccessor::instance",
        "UColorSet::addColor", "UColorSet::indexOf", "UColorSet::getColor", "UColorSet::getName",
        "UColorSet::removeAt", "UColorSet::setColor", "UColorSet::setName",
        "UColor::ctorArgb", "UColorObj::dtor", "ApplyColorPopup::applyIndex",
        "Tracks::collectSelected", "MEvent::getColorIndex", "MEvent::getTrack",
        "MEventColorControllerBase::getResolvedColor", "UValueContainer::getValueByTag",
        "UView::getBounds", "MEventColoringTransformerTraversal::ctor",
        "MCommandPreparer::ctor", "MCommandPreparer::dtor", "MCommandPreparer::commit",
        "MColorCommand::create", "MCommand::pushToHistory", "MEvent::setDirectColor",
        "MEvent::getDirectColor", "MCommand::execute", "MListNode::markDirty",
        "MEventColorControllerBase::updateColorSpec", "MTrackEvent::getTrackController",
        "Pickers::Params::setColor", "Pickers::createModel", "Pickers::ViewController::ctor",
        "Cubase::operatorNew", "GTK::Color::rgbToHsv", "UIWizard::instance",
    };
    for (const char* n : reqSyms) {
        if (!sym::get(n)) return fail(std::string("missing symbol ") + n);
    }

    auto needOff = [&](const char* k, int& dst, bool allowZero = false) -> bool {
        int v = sym::off(k, -1);
        if (v < 0 || (!allowZero && v == 0)) {
            fail(std::string("missing offset ") + k);
            return false;
        }
        dst = v;
        return true;
    };

    if (!needOff("MProject.activeRoot", g_s.offMProjectActiveRoot) ||
        !needOff("MProject.projectList", g_s.offMProjectList) ||
        !needOff("MRoot.trackList", g_s.offMRootTrackList) ||
        !needOff("MRoot.projectIface", g_s.offMRootProjectIface) ||
        !needOff("MRoot.impl", g_s.offMRootImpl) ||
        !needOff("MRootImpl.undoManager", g_s.offMRootImplUndoMgr) ||
        !needOff("MTrackEvent.colorController", g_s.offTrackColorCtrl) ||
        !needOff("UColorSet.colors", g_s.offUColorSetColors) ||
        !needOff("UColorSet.icolorSet", g_s.offUColorSetIface) ||
        !needOff("UColor.gtk", g_s.offUColorGtk) ||
        !needOff("IntValue.value", g_s.offIntValueVal) ||
        !needOff("IntValue.max", g_s.offIntValueMax) ||
        !needOff("EventColorCtrl.target", g_s.offEventCtrlTarget) ||
        !needOff("EventColorCtrl.root", g_s.offEventCtrlRoot) ||
        !needOff("EventColorCtrl.colorIndex", g_s.offEventCtrlColorIndex) ||
        !needOff("EventColorCtrl.useDefault", g_s.offEventCtrlUseDefault) ||
        !needOff("EventColorCtrl.defaultColor", g_s.offEventCtrlDefaultColor) ||
        !needOff("ApplyColorCtrl.root", g_s.offApplyCtrlRoot) ||
        !needOff("ApplyColorCtrl.valueContainer", g_s.offApplyCtrlValCtn) ||
        !needOff("ColorPopup.selectionAccessor", g_s.offApplyCtrlSelAcc) ||
        !needOff("SelectionAccessor.focusedView", g_s.offSelAccFocusedView) ||
        !needOff("SelectColorCtrl.colorIndex", g_s.offSelectCtrlColorIndex) ||
        !needOff("SelectColorCtrl.useDefault", g_s.offSelectCtrlUseDefault) ||
        !needOff("ColorPopup.ifaceSubobj", g_s.offPopupIfaceSubobj) ||
        !needOff("MColorCommand.flags", g_s.offCmdFlags) ||
        !needOff("MColorCommand.target", g_s.offCmdTarget) ||
        !needOff("MColorCommand.parent", g_s.offCmdParent) ||
        !needOff("MColorCommand.directArgb", g_s.offCmdDirectArgb) ||
        !needOff("MMacroCommand.listHead", g_s.offMacroListHead) ||
        !needOff("CmDLinkedList.nodeNext", g_s.offListNodeNext, true) ||
        !needOff("CmDLinkedList.nodeElem", g_s.offListNodeElem) ||
        !needOff("UView.flags", g_s.offUViewFlags) ||
        !needOff("UView.node", g_s.offUViewNode) ||
        !needOff("UINode.flags", g_s.offUINodeFlags) ||
        !needOff("UINode.owner", g_s.offUINodeOwner) ||
        !needOff("UINode.children", g_s.offUINodeChildren) ||
        !needOff("UINode.bounds", g_s.offUINodeBounds) ||
        !needOff("UINode.frame", g_s.offUINodeFrame) ||
        !needOff("UControl.value", g_s.offUControlValue) ||
        !needOff("IndexColorCell.slot", g_s.offIndexCellSlot) ||
        !needOff("Pickers.ViewController.size", g_s.offVcSize) ||
        !needOff("Pickers.ViewController.icontroller", g_s.offVcIController) ||
        !needOff("Pickers.ViewController.model", g_s.offVcModel) ||
        !needOff("Pickers.ViewController.window", g_s.offVcWindow) ||
        !needOff("Pickers.Model.fobject", g_s.offModelFObject) ||
        !needOff("Pickers.Model.changedSubobj", g_s.offModelChangedSubobj) ||
        !needOff("Pickers.Model.valueContainer", g_s.offModelValCtn) ||
        !needOff("PTrackController.colorController", g_s.offPtcColorCtrl) ||
        !needOff("ColorPopup.icontrollerSubobj", g_s.offPopupIControllerSubobj) ||
        !needOff("EventColorCtrl.icontrollerSubobj", g_s.offTrackCtrlIControllerSubobj) ||
        !needOff("BindingValue.ivalueSubobj", g_s.offBvIValueSubobj) ||
        !needOff("TArray.vslot.count", g_s.slotTArrayCount) ||
        !needOff("IValue.vslot.setInt", g_s.slotIValueSetInt) ||
        !needOff("IValue.vslot.setActive", g_s.slotIValueSetActive) ||
        !needOff("IValue.vslot.isActive", g_s.slotIValueIsActive) ||
        !needOff("BindingValue.vslot.setIntSilent", g_s.slotBvSetIntSilent) ||
        !needOff("BindingValue.vslot.getInt", g_s.slotBvGetInt) ||
        !needOff("BindingValue.vslot.setMax", g_s.slotBvSetMax) ||
        !needOff("IColorSet.vslot.getColor", g_s.slotIColorSetGetColor) ||
        !needOff("MRoot.vslot.traverse", g_s.slotMRootTraverse) ||
        !needOff("IProject.vslot.isModified", g_s.slotIProjectIsModified) ||
        !needOff("IUndoManager.vslot.getTopAction", g_s.slotIUndoTopAction) ||
        !needOff("ColorPopup.vslot.getColorSet", g_s.slotPopupGetColorSet) ||
        !needOff("MEventColorCtrl.vslot.notifyColorChanged", g_s.slotEventNotifyColor) ||
        !needOff("EventColorCtrl.vslot.getHistoryName", g_s.slotEventGetHistName) ||
        !needOff("MEvent.vslot.getSublist", g_s.slotMEventGetSublist) ||
        !needOff("MEvent.vslot.getParent", g_s.slotMEventGetParent) ||
        !needOff("MEvent.vslot.isLocked", g_s.slotMEventIsLocked) ||
        !needOff("MListNode.vslot.notifyChanged", g_s.slotMListNodeNotify) ||
        !needOff("MTimeView.vslot.getSelection", g_s.slotMTimeViewGetSel) ||
        !needOff("MSelection.vslot.isEmpty", g_s.slotMSelIsEmpty) ||
        !needOff("MSelection.vslot.newIterator", g_s.slotMSelNewIter) ||
        !needOff("MSelectionIterator.vslot.dtor", g_s.slotMIterDtor, true) ||
        !needOff("MSelectionIterator.vslot.done", g_s.slotMIterDone) ||
        !needOff("MSelectionIterator.vslot.next", g_s.slotMIterNext) ||
        !needOff("MCommand.vslot.doIt", g_s.slotMCmdDoIt) ||
        !needOff("MCommand.vslot.undo", g_s.slotMCmdUndo) ||
        !needOff("MProjectList.vslot.contains", g_s.slotMProjListContains) ||
        !needOff("UView.vslot.getWindow", g_s.slotUViewGetWindow) ||
        !needOff("UIWizard.vslot.createView", g_s.slotUIWizardCreateView) ||
        !needOff("FObject.vslot.isTypeOf", g_s.slotFObjectIsTypeOf) ||
        !needOff("FObject.vslot.changed", g_s.slotFObjectChanged)) {
        return false;
    }
    // Cubase objects the core lays out or holds itself: they must match the map.
    int prmSize = 0, prmSource = 0, prmTemplate = 0, preparerSize = 0, traversalSize = 0;
    if (!needOff("Pickers.Params.size", prmSize) || !needOff("Pickers.Params.source", prmSource) ||
        !needOff("Pickers.Params.templateOverride", prmTemplate) || !needOff("MCommandPreparer.size", preparerSize) ||
        !needOff("MEventColoringTransformerTraversal.size", traversalSize)) {
        return false;
    }
    if (prmSize != static_cast<int>(sizeof(PickerParams)) ||
        prmSource != static_cast<int>(offsetof(PickerParams, source)) ||
        prmTemplate != static_cast<int>(offsetof(PickerParams, templateOverride)))
        return fail("Pickers::Params layout differs from the symbol map");
    if (preparerSize > static_cast<int>(kCallObjectCapacity) || traversalSize > static_cast<int>(kCallObjectCapacity))
        return fail("palette delete objects are larger than the core's storage for them");

    const std::vector<std::pair<std::string, uint32_t>> specs = {
        { ".?AVApplyColorFromColorSetPopupController@Coloring@Steinberg@@", 0 },      // 0
        { ".?AVMTrackEventColorController@Steinberg@@", 0 },                          // 1
        { ".?AVMEventColorController@Steinberg@@", 0 },                               // 2
        { ".?AVSelectColorFromColorSetPopupController@Coloring@Steinberg@@", 0 },     // 3
        { ".?AVMRoot@Steinberg@@", 0 },                                               // 4
        { ".?AVMRoot@Steinberg@@", 0x98 },                                            // 5
        { ".?AVPTrackListCollection@Steinberg@@", 0 },                                // 6
        { ".?AVUPanel@Steinberg@@", 0 },                                              // 7
        { ".?AVUPopupWindow@Steinberg@@", 0 },                                        // 8
        { ".?AVValue@Binding@Steinberg@@", 0 },                                       // 9
        { ".?AVValue@Binding@Steinberg@@", static_cast<uint32_t>(g_s.offBvIValueSubobj) },   // 10
        { ".?AVIntValue@Binding@Steinberg@@", 0 },                                    // 11
        { ".?AVIntDefValue@Binding@Steinberg@@", 0 },                                 // 12
        { ".?AVStringValue@Binding@Steinberg@@", 0 },                                 // 13
        { ".?AVCommandIndexColorCell@RenderHelper@Steinberg@@", 0 },                  // 14
        { ".?AVValueIndexColorCell@RenderHelper@Steinberg@@", 0 },                    // 15
        { ".?AVMColorCommand@Steinberg@@", 0 },                                       // 16
        { ".?AVMMacroCommand@Steinberg@@", 0 },                                       // 17
        { ".?AVHSVModel@Pickers@Colors@AppUI@Steinberg@@", 0 },                       // 18
        { ".?AVViewController@Pickers@Colors@AppUI@Steinberg@@", 0 },                 // 19
        { ".?AV?$TArray@VUColor@Steinberg@@@Steinberg@@", 0 },                        // 20
        { ".?AVUColorSet@Steinberg@@", 0x10 },                                        // 21
        { ".?AVGUndoManager@Steinberg@@", 0x10 },                                     // 22
        { ".?AVMTrackEvent@Steinberg@@", 0 },                                         // 23
        { ".?AVMListNode@Steinberg@@", 0 },                                           // 24
        { ".?AVMTimeView@Steinberg@@", 0 },                                           // 25
        { ".?AVMEventSelection@Steinberg@@", 0 },                                     // 26
        { ".?AVCmDLinkedListIterator@Steinberg@@", 0 },                               // 27
        { ".?AVCmDLinkedList@Steinberg@@", 0 },                                       // 28
        { ".?AVApplyColorFromColorSetPopupController@Coloring@Steinberg@@", 0x28 },   // 29
        { ".?AVUIWizard@Steinberg@@", 0 },                                            // 30
    };
    auto vts = hooks::vtablesOf(specs);
    for (size_t i = 0; i < specs.size(); ++i) {
        if (!vts[i]) return fail("missing RTTI vtable " + specs[i].first);
    }

    auto chkSlot = [&](size_t idx, int slot, const char* what) -> bool {
        if (hooks::vtableSlots(vts[idx]) <= static_cast<size_t>(slot)) {
            fail(std::string("vtable slot out of bounds: ") + what);
            return false;
        }
        return true;
    };
    if (!chkSlot(1, g_s.slotEventNotifyColor, "MEventColorCtrl.notifyColorChanged") ||
        !chkSlot(4, g_s.slotMRootTraverse, "MRoot.traverse") ||
        !chkSlot(5, g_s.slotIProjectIsModified, "IProject.isModified") ||
        !chkSlot(10, g_s.slotIValueIsActive, "IValue.isActive") ||
        !chkSlot(11, g_s.slotBvSetMax, "BindingValue.setMax") ||
        !chkSlot(16, g_s.slotMCmdUndo, "MCommand.undo") ||
        !chkSlot(20, g_s.slotTArrayCount, "TArray.count") ||
        !chkSlot(21, g_s.slotIColorSetGetColor, "IColorSet.getColor") ||
        !chkSlot(22, g_s.slotIUndoTopAction, "IUndoManager.getTopAction") ||
        !chkSlot(23, g_s.slotMEventIsLocked, "MEvent.isLocked") ||
        !chkSlot(24, g_s.slotMListNodeNotify, "MListNode.notifyChanged") ||
        !chkSlot(25, g_s.slotMTimeViewGetSel, "MTimeView.getSelection") ||
        !chkSlot(26, g_s.slotMSelNewIter, "MSelection.newIterator") ||
        !chkSlot(27, g_s.slotMIterNext, "MSelectionIterator.next") ||
        !chkSlot(28, g_s.slotMProjListContains, "MProjectList.contains") ||
        !chkSlot(29, g_s.slotPopupGetColorSet, "ColorPopup.getColorSet") ||
        !chkSlot(30, g_s.slotUIWizardCreateView, "UIWizard.createView")) {
        return false;
    }

    g_s.vtApplyCtrl      = reinterpret_cast<void*>(vts[0]);
    g_s.vtTrackCtrl      = reinterpret_cast<void*>(vts[1]);
    g_s.vtEventCtrl      = reinterpret_cast<void*>(vts[2]);
    g_s.vtSelectCtrl     = reinterpret_cast<void*>(vts[3]);
    g_s.vtMRoot          = reinterpret_cast<void*>(vts[4]);
    g_s.vtTrackListColl  = reinterpret_cast<void*>(vts[6]);
    g_s.vtUPanel         = reinterpret_cast<void*>(vts[7]);
    g_s.vtUPopupWindow   = reinterpret_cast<void*>(vts[8]);
    g_s.vtBindingValue   = reinterpret_cast<void*>(vts[9]);
    g_s.vtIntValue       = reinterpret_cast<void*>(vts[11]);
    g_s.vtIntDefValue    = reinterpret_cast<void*>(vts[12]);
    g_s.vtStringValue    = reinterpret_cast<void*>(vts[13]);
    g_s.vtCmdColorCell   = reinterpret_cast<void*>(vts[14]);
    g_s.vtValColorCell   = reinterpret_cast<void*>(vts[15]);
    g_s.vtMColorCommand  = reinterpret_cast<void*>(vts[16]);
    g_s.vtMMacroCommand  = reinterpret_cast<void*>(vts[17]);
    g_s.vtHsvModel       = reinterpret_cast<void*>(vts[18]);
    g_s.vtViewController = reinterpret_cast<void*>(vts[19]);

    initPlaceholderOnce();
    g_s.ready = true;
    return true;
}

const CoreSyms& syms() { return g_s; }

bool setTrackColorSlot(void* root, void* trackEvent, int32_t slot, const char16_t* title)
{
    void* parent = nullptr;
    sehCallR(parent, vslotFn(trackEvent, g_s.slotMEventGetParent), trackEvent);
    void* cmd = nullptr;
    void** r = nullptr;
    if (!sehCallR(r, g_s.colorCmdCreate, &cmd, trackEvent, slot, parent) || !cmd) return false;
    // Executes the command and pushes one History step; the History action holds its own reference, so the
    // creation reference is dropped here whatever the outcome (as Cubase's own MEventColorControllerBase does).
    uint8_t pushed = 0;
    const bool ran = sehCallR(pushed, g_s.cmdPushToHistory, cmd, title, root);
    sehRelease(cmd);
    return ran && pushed;
}

// --- Shared project / palette / value helpers ---
void* activeProjectRoot()
{
    void* root = cb::activeRoot();
    return (root && safeVtable(root) == g_s.vtMRoot) ? root : nullptr;
}

void* activeProjectPalette(void* root)
{
    if (!root) return nullptr;
    void* acc = nullptr;
    sehCallR(acc, g_s.accessorInstance);
    void* pal = nullptr;
    if (!sehCallR(pal, g_s.projectSet, root)) return nullptr;
    return pal;
}

bool projectRootOpen(void* root)
{
    if (!root || !g_s.gProject) return false;
    void* proj = nullptr;
    if (!sehCopy(g_s.gProject, &proj, sizeof(proj)) || !proj) return false;
    void* list = static_cast<char*>(proj) + g_s.offMProjectList;
    uint8_t found = 0;
    return sehCallR(found, vslotFn(list, g_s.slotMProjListContains), list, root) && found != 0;
}

int projectIsModifiedFlag(void* root)
{
    if (!root || safeVtable(root) != g_s.vtMRoot) return -1;
    void* iproj = static_cast<char*>(root) + g_s.offMRootProjectIface;
    uint8_t mod = 0;
    if (!sehCallR(mod, vslotFn(iproj, g_s.slotIProjectIsModified), iproj)) return -1;
    return mod ? 1 : 0;
}

void* projectTopUndoAction(void* root)
{
    if (!root || safeVtable(root) != g_s.vtMRoot) return nullptr;
    void* impl = nullptr;
    if (!sehRead(root, g_s.offMRootImpl, impl) || !impl) return nullptr;
    void* ium = nullptr;
    if (!sehRead(impl, g_s.offMRootImplUndoMgr, ium) || !ium) return nullptr;
    void* top = nullptr;
    sehCallR(top, vslotFn(ium, g_s.slotIUndoTopAction), ium);
    return top;
}

int32_t palCount(void* pal)
{
    if (!pal) return -1;
    void* arr = static_cast<char*>(pal) + g_s.offUColorSetColors;
    int32_t n = -1;
    sehCallR(n, vslotFn(arr, g_s.slotTArrayCount), arr);
    return n;
}

bool palGetArgbChecked(void* pal, int32_t index, uint32_t& outArgb)
{
    if (!pal) return false;
    uint64_t tmp = 0;
    uint64_t* r = nullptr;
    if (!sehCallR(r, g_s.palGetColor, pal, &tmp, index)) return false;
    const uint64_t g = r ? *r : tmp;
    outArgb = colorlogic::gtkColorToArgb(g) | 0xFF000000u;
    return true;
}

uint32_t palGetArgb(void* pal, int32_t index)
{
    uint32_t argb = 0xFF808080u;
    palGetArgbChecked(pal, index, argb);
    return argb;
}

bool palGetNameUtf8(void* pal, int32_t index, std::string& outName)
{
    outName.clear();
    if (!pal) return false;
    void* fs = nullptr;
    if (!sehCallR(fs, g_s.palGetName, pal, index) || !fs) return false;
    outName = fstringToUtf8(fs);
    return true;
}

bool palCopyName16(void* pal, int32_t index, char16_t* out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = u'\0';
    if (!pal) return false;
    void* fs = nullptr;
    if (!sehCallR(fs, g_s.palGetName, pal, index) || !fs) return false;
    fstringToUtf16Buf(fs, out, cap);
    return true;
}

int32_t palIndexOfArgb(void* pal, uint32_t argb)
{
    if (!pal) return -2;
    UColorBuf buf{};
    void* c = nullptr;
    if (!sehCallR(c, g_s.ucolorCtorArgb, buf.bytes, argb | 0xFF000000u)) return -2;
    int32_t idx = -2;
    sehCallR(idx, g_s.palIndexOf, pal, reinterpret_cast<const uint64_t*>(buf.bytes + g_s.offUColorGtk));
    sehCallV(g_s.ucolorDtor, buf.bytes);
    return idx;
}

int32_t palIndexOfName(void* pal, const char* targetUtf8)
{
    if (!pal || !targetUtf8 || !*targetUtf8) return -1;
    const std::string_view target(targetUtf8);
    const int32_t count = palCount(pal);
    for (int32_t i = 0; i < count; ++i) {
        std::string name;
        if (palGetNameUtf8(pal, i, name) && colorlogic::paletteNamesEqualAscii(name, target)) {
            return i;
        }
    }
    return -1;
}

bool palAddColorAt(void* pal, const char16_t* name, uint32_t argb, int32_t index)
{
    if (!pal || !name) return false;
    UColorBuf buf{};
    void* c = nullptr;
    if (!sehCallR(c, g_s.ucolorCtorArgb, buf.bytes, argb | 0xFF000000u)) return false;
    const bool ok = sehCallV(g_s.palAddColor, pal, name, buf.bytes, index);
    sehCallV(g_s.ucolorDtor, buf.bytes);
    return ok;
}

bool palSetSlotColorAndName(void* pal, int32_t index, uint32_t argb, const char16_t* name)
{
    if (!pal || !name) return false;
    uint64_t gtk = colorlogic::argbToGtkColor(argb | 0xFF000000u);
    const bool ok1 = sehCallV(g_s.palSetColor, pal, index, &gtk);
    const bool ok2 = sehCallV(g_s.palSetName, pal, index, name);
    return ok1 && ok2;
}

bool palRemoveSlotAt(void* pal, int32_t index)
{
    if (!pal) return false;
    return sehCallV(g_s.palRemoveAt, pal, index);
}

int palFindCore(void* pal, uint32_t argb, const char* nameUtf8, uint32_t matchFlags, int32_t* outIndex)
{
    if (!outIndex || matchFlags == 0 || (matchFlags & ~(CU_COLOR_FIND_ARGB | CU_COLOR_FIND_NAME)) != 0)
        return CU_COLOR_BAD_ARG;
    if ((matchFlags & CU_COLOR_FIND_NAME) && !nameUtf8)
        return CU_COLOR_BAD_ARG;
    *outIndex = -1;
    if (!pal) return CU_COLOR_NO_PROJECT;
    if (matchFlags & CU_COLOR_FIND_ARGB) {
        const int32_t idx = palIndexOfArgb(pal, argb | 0xFF000000u);
        if (idx >= 0) {
            *outIndex = idx;
            return CU_COLOR_OK;
        }
    }
    if ((matchFlags & CU_COLOR_FIND_NAME) && nameUtf8[0] != '\0') {
        const int32_t idx = palIndexOfName(pal, nameUtf8);
        if (idx >= 0) {
            *outIndex = idx;
            return CU_COLOR_OK;
        }
    }
    return CU_COLOR_OK;
}

int palAppendCore(void* pal, const char* nameUtf8, uint32_t argb, int32_t* outIndex)
{
    if (!nameUtf8) return CU_COLOR_BAD_ARG;
    if (!pal) return CU_COLOR_NO_PROJECT;
    if (!settings::canReachColorSetPage()) return CU_COLOR_SETTINGS_LOCKED;

    const int32_t beforeCount = palCount(pal);
    if (beforeCount < 0) return CU_COLOR_FAILED;
    const std::u16string name16 = utf8ToUtf16(nameUtf8);
    if (!palAddColorAt(pal, name16.c_str(), argb | 0xFF000000u, -1)) return CU_COLOR_FAILED;
    settings::refreshColorSetPage();
    const int32_t afterCount = palCount(pal);
    if (afterCount <= beforeCount) return CU_COLOR_FAILED;
    if (outIndex) *outIndex = afterCount - 1;
    return CU_COLOR_OK;
}

int palReplaceUndoableCore(const CuHost* self, void* pal, int32_t index, uint32_t argb,
                           const char* nameUtf8, const char* undoTitleUtf8)
{
    std::string owner;
    if (!self || !liveHostId(self, owner) || !nameUtf8) return CU_COLOR_BAD_ARG;
    void* root = activeProjectRoot();
    void* activePal = activeProjectPalette(root);
    if (!root || !activePal) return CU_COLOR_NO_PROJECT;
    if (!pal) pal = activePal;
    if (!colorlogic::popupPaletteMatchesActive(pal, activePal)) return CU_COLOR_BAD_ARG;

    const int32_t count = palCount(activePal);
    if (!colorlogic::canReplaceSlotAt(index, count)) return CU_COLOR_OUT_OF_RANGE;

    const uint32_t opaqueNew = argb | 0xFF000000u;
    PaletteReplacePayload payload{};
    payload.slotIndex = index;
    if (!palGetArgbChecked(activePal, index, payload.oldArgb)) return CU_COLOR_FAILED;
    payload.newArgb = opaqueNew;
    palCopyName16(activePal, index, payload.oldName, 128);

    const std::u16string newName16 = utf8ToUtf16(nameUtf8);
    colorlogic::copyUtf16Truncated(newName16, payload.newName, 128);

    if (!palSetSlotColorAndName(activePal, index, opaqueNew, payload.newName)) return CU_COLOR_FAILED;
    settings::refreshColorSetPage();

    const char* title = (undoTitleUtf8 && *undoTitleUtf8) ? undoTitleUtf8 : "Replace Palette Color";
    const int rc = undo::push(self, title, &payload, sizeof(payload),
                              &onUndoPaletteReplace, &onRedoPaletteReplace, nullptr);
    if (rc != CU_UNDO_OK) {
        CU_LOGW("color: undo::push failed (%d) on replace slot %d - reverting", rc, index);
        palSetSlotColorAndName(activePal, index, payload.oldArgb, payload.oldName);
        settings::refreshColorSetPage();
        return CU_COLOR_FAILED;
    }
    return CU_COLOR_OK;
}

int palDeleteUndoableCore(const CuHost* self, void* pal, int32_t delIdx, const char* undoTitleUtf8,
                          void* entry4ResetValue)
{
    std::string owner;
    if (!self || !liveHostId(self, owner)) return CU_COLOR_BAD_ARG;
    if (!settings::canReachColorSetPage()) return CU_COLOR_SETTINGS_LOCKED;
    if (undo::hasOpenGroup()) return CU_COLOR_FAILED;

    void* root = activeProjectRoot();
    void* activePal = activeProjectPalette(root);
    if (!root || !activePal) return CU_COLOR_NO_PROJECT;
    if (pal && !colorlogic::popupPaletteMatchesActive(pal, activePal)) return CU_COLOR_BAD_ARG;

    const int32_t count = palCount(activePal);
    if (!colorlogic::canRemoveSlotAt(delIdx, count)) return CU_COLOR_OUT_OF_RANGE;

    PaletteDeletePayload payload{};
    payload.slotIndex = delIdx;
    if (!palGetArgbChecked(activePal, delIdx, payload.argb)) return CU_COLOR_FAILED;
    palCopyName16(activePal, delIdx, payload.name, 128);

    if (undo::groupBegin(self) != CU_UNDO_OK) return CU_COLOR_FAILED;

    const char* title = (undoTitleUtf8 && *undoTitleUtf8) ? undoTitleUtf8 : "Delete Palette Color";
    const std::u16string cmdName16 = utf8ToUtf16(title);
    if (!sehRemapProjectColorsForDelete(root, delIdx, cmdName16.c_str())) {
        CU_LOGE("color: remap traversal failed on delete slot %d - aborting group", delIdx);
        undo::groupAbort(self, 1);
        return CU_COLOR_FAILED;
    }

    if (!palRemoveSlotAt(activePal, delIdx)) {
        CU_LOGE("color: UColorSet::removeAt failed on slot %d - aborting group", delIdx);
        undo::groupAbort(self, 1);
        return CU_COLOR_FAILED;
    }
    settings::refreshColorSetPage();

    const int pushRc = undo::push(self, nullptr, &payload, sizeof(payload),
                                  &onUndoPaletteDelete, &onRedoPaletteDelete, nullptr);
    if (pushRc != CU_UNDO_OK) {
        CU_LOGE("color: undo::push failed (%d) inside delete group - rolling back", pushRc);
        onUndoPaletteDelete(&payload, sizeof(payload));
        undo::groupAbort(self, 1);
        return CU_COLOR_FAILED;
    }

    if (entry4ResetValue) {
        ivSetIntNotify(entry4ResetValue, -1);
    }

    if (undo::groupEnd(self, title) != CU_UNDO_OK) return CU_COLOR_FAILED;
    return CU_COLOR_OK;
}

// --- Binding::Value / object helpers ---
int32_t ivGetInt(void* iv)
{
    if (!iv) return INT32_MIN;
    int32_t v = INT32_MIN;
    if (sehCallR(v, vslotFn(iv, g_s.slotBvGetInt), iv)) return v;
    sehRead(iv, g_s.offIntValueVal, v);
    return v;
}

int32_t ivGetMax(void* iv)
{
    int32_t mx = INT32_MIN;
    sehRead(iv, g_s.offIntValueMax, mx);
    return mx;
}

bool ivSetMax(void* iv, int32_t newMax)
{
    if (!iv) return false;
    return sehCallV(vslotFn(iv, g_s.slotBvSetMax), iv, newMax);
}

bool ivSetIntNotify(void* iv, int32_t value)
{
    if (!iv) return false;
    void* iface = static_cast<char*>(iv) + g_s.offBvIValueSubobj;
    return sehCallV(vslotFn(iface, g_s.slotIValueSetInt), iface, value);
}

bool ivSetIntSilent(void* iv, int32_t value)
{
    if (!iv) return false;
    return sehCallV(vslotFn(iv, g_s.slotBvSetIntSilent), iv, value);
}

bool ivIsActive(void* val)
{
    if (!val) return false;
    void* iface = static_cast<char*>(val) + g_s.offBvIValueSubobj;
    uint8_t active = 0;
    return sehCallR(active, vslotFn(iface, g_s.slotIValueIsActive), iface) && active != 0;
}

bool ivSetActive(void* val, bool active)
{
    if (!val) return false;
    void* iface = static_cast<char*>(val) + g_s.offBvIValueSubobj;
    return sehCallV(vslotFn(iface, g_s.slotIValueSetActive), iface, static_cast<uint8_t>(active ? 1 : 0));
}

bool farbOfObject(void* obj, int32_t& outIdx)
{
    outIdx = -1;
    if (!obj) return false;
    uint8_t has = 0;
    int32_t idx = -1;
    if (!sehCallR(has, g_s.evGetColorIndex, obj, &idx) || !has) return false;
    outIdx = idx;
    return true;
}

bool colrOfObject(void* obj, uint32_t& outArgb)
{
    outArgb = 0;
    if (!obj) return false;
    uint8_t has = 0;
    uint32_t argb = 0;
    if (!sehCallR(has, g_s.evGetDirectColor, obj, &argb) || !has) return false;
    outArgb = argb | 0xFF000000u;
    return true;
}

bool defaultColorOfTrack(void* trackEvent, uint32_t& outArgb)
{
    if (!trackEvent) return false;
    void* ic = nullptr;
    if (sehRead(trackEvent, g_s.offTrackColorCtrl, ic) && ic) {
        void* tc = static_cast<char*>(ic) - g_s.offTrackCtrlIControllerSubobj;
        if (safeVtable(tc) == g_s.vtTrackCtrl) {
            uint64_t defGtk = 0;
            if (sehRead(tc, g_s.offEventCtrlDefaultColor, defGtk)) {
                outArgb = colorlogic::gtkColorToArgb(defGtk) | 0xFF000000u;
                return true;
            }
        }
    }
    return false;
}

bool trackControllerResolvedColor(void* trackEvent, uint32_t& outArgb)
{
    if (!trackEvent) return false;
    void* ic = nullptr;
    if (sehRead(trackEvent, g_s.offTrackColorCtrl, ic) && ic) {
        void* tc = static_cast<char*>(ic) - g_s.offTrackCtrlIControllerSubobj;
        if (safeVtable(tc) == g_s.vtTrackCtrl) {
            uint64_t gtk = 0;
            uint64_t* r = nullptr;
            if (sehCallR(r, g_s.evGetResolvedColor, tc, &gtk)) {
                outArgb = colorlogic::gtkColorToArgb(r ? *r : gtk) | 0xFF000000u;
                return true;
            }
        }
    }
    return false;
}

bool isTrackEventObj(void* obj)
{
    if (!obj) return false;
    uint8_t yes = 0;
    return sehCallR(yes, vslotFn(obj, g_s.slotFObjectIsTypeOf), obj, "MTrackEvent", static_cast<uint8_t>(1)) && yes != 0;
}

// --- Shared preview sessions ---
CuColorPreview beginPreviewSession(const std::string& owner, PreviewKind kind, void* root,
                                   void* popupHandle, void* popupCtrl, int32_t popupKind,
                                   const std::vector<PreviewTargetSpec>& specs,
                                   std::vector<void*> selectionKey,
                                   uint32_t argb, int* outTargetCount)
{
    if (outTargetCount) *outTargetCount = 0;
    if (!root || specs.empty() || !projectRootOpen(root)) return 0;

    const uint32_t opaque = argb | 0xFF000000u;
    std::vector<void*> rootCmds;
    std::vector<PreviewLeaf> allLeaves;
    std::vector<PreviewLeaf> uniqueLeaves;
    std::vector<void*> seenTargets;
    rootCmds.reserve(specs.size());

    auto targetSeen = [&](void* t) {
        return std::find(seenTargets.begin(), seenTargets.end(), t) != seenTargets.end();
    };

    for (const PreviewTargetSpec& spec : specs) {
        if (!spec.target || targetSeen(spec.target)) continue;
        void* cmd = nullptr;
        void** r = nullptr;
        if (!sehCallR(r, g_s.colorCmdCreate, &cmd, spec.target, 0, spec.parentList) || !cmd) continue;
        std::vector<PreviewLeaf> cmdLeaves;
        walkPreviewCommandLeaves(cmd, cmdLeaves, 0);
        if (cmdLeaves.empty()) {
            sehRelease(cmd);
            continue;
        }
        for (const PreviewLeaf& l : cmdLeaves) {
            uint16_t flags = 0;
            if (sehRead(l.cmd, g_s.offCmdFlags, flags)) {
                flags &= static_cast<uint16_t>(~6u); // clear bit 2 (default) & bit 4 ('Farb') -> apply the direct 'Colr' ARGB
                sehWrite(l.cmd, g_s.offCmdFlags, flags);
            }
            sehWrite(l.cmd, g_s.offCmdDirectArgb, opaque);
            allLeaves.push_back(l);
            if (!targetSeen(l.target)) {
                seenTargets.push_back(l.target);
                uniqueLeaves.push_back(l);
            }
        }
        rootCmds.push_back(cmd);
    }

    if (rootCmds.empty() || uniqueLeaves.empty()) {
        for (void* cmd : rootCmds) sehRelease(cmd);
        return 0;
    }

    const uint64_t tok = g_nextPreviewToken++;
    logPreviewTargetsSummary("before", tok, uniqueLeaves, root);

    bool hasSavedIdx = false;
    int32_t savedIdx = -1;
    if (kind == PreviewKind::Popup && popupCtrl &&
        (popupKind == CU_COLOR_POPUP_TRACK || popupKind == CU_COLOR_POPUP_EVENT)) {
        // Always saved and restored, as in step 1 (which saved whatever ivGetInt answered, an unreadable value included).
        void* iv = nullptr;
        if (sehRead(popupCtrl, g_s.offEventCtrlColorIndex, iv) && iv) {
            hasSavedIdx = true;
            savedIdx = ivGetInt(iv);
        }
    }

    // Execute the commands without the UndoManager (zero History entry, zero dirty flag); count what ran so a partial
    // failure restores cleanly.
    void* const extraCtrl = (kind == PreviewKind::Popup && popupKind == CU_COLOR_POPUP_TRACK) ? popupCtrl : nullptr;
    size_t executed = 0;
    bool allOk = true;
    for (void* cmd : rootCmds) {
        uint8_t ok = 0;
        if (!sehCallR(ok, g_s.cmdExecute, cmd) || !ok) {
            allOk = false;
            break;
        }
        ++executed;
    }
    if (!allOk) {
        for (size_t i = executed; i-- > 0;) {
            sehCallV(vslotFn(rootCmds[i], g_s.slotMCmdUndo), rootCmds[i]);
        }
        runPreviewRealParentDiffNotifies(uniqueLeaves);
        notifyPreviewTrackControllers(uniqueLeaves, extraCtrl);
        for (void* cmd : rootCmds) sehRelease(cmd);
        return 0;
    }
    runPreviewRealParentDiffNotifies(uniqueLeaves);
    notifyPreviewTrackControllers(uniqueLeaves, extraCtrl);

    PreviewSession sess{};
    sess.token = tok;
    sess.kind = kind;
    sess.owner = owner;
    sess.root = root;
    sess.popupHandle = popupHandle;
    sess.popupCtrl = popupCtrl;
    sess.popupKind = popupKind;
    sess.rootCmds = std::move(rootCmds);
    sess.leaves = std::move(uniqueLeaves);
    sess.selectionKey = std::move(selectionKey);
    sess.hasSavedColorIndex = hasSavedIdx;
    sess.savedColorIndex = savedIdx;

    const int nTargets = static_cast<int>(sess.leaves.size());
    g_previews.emplace(tok, std::move(sess));
    if (outTargetCount) *outTargetCount = nTargets;
    return tok;
}

int setPreviewSession(CuColorPreview token, PreviewKind expectedKind, uint32_t argb, int runListNotifies)
{
    if (!token) return CU_COLOR_BAD_ARG;
    auto it = g_previews.find(token);
    if (it == g_previews.end()) return CU_COLOR_STALE;
    PreviewSession& s = it->second;
    if (s.kind != expectedKind) return CU_COLOR_BAD_ARG;

    const uint32_t opaque = argb | 0xFF000000u;
    for (const PreviewLeaf& l : s.leaves) {
        if (l.target) sehCallV(g_s.evSetDirectColor, l.target, opaque);
    }
    if (runListNotifies) runPreviewListNotifies(s.leaves);
    notifyPreviewTrackControllers(s.leaves, (s.kind == PreviewKind::Popup && s.popupKind == CU_COLOR_POPUP_TRACK) ? s.popupCtrl : nullptr);
    return CU_COLOR_OK;
}

int flushPreviewSession(CuColorPreview token, PreviewKind expectedKind)
{
    if (!token) return CU_COLOR_BAD_ARG;
    auto it = g_previews.find(token);
    if (it == g_previews.end()) return CU_COLOR_STALE;
    PreviewSession& s = it->second;
    if (s.kind != expectedKind) return CU_COLOR_BAD_ARG;

    runPreviewListNotifies(s.leaves);
    notifyPreviewTrackControllers(s.leaves, (s.kind == PreviewKind::Popup && s.popupKind == CU_COLOR_POPUP_TRACK) ? s.popupCtrl : nullptr);
    return CU_COLOR_OK;
}

int endPreviewSession(CuColorPreview token, PreviewKind expectedKind,
                      void* expectedPopupHandle, CuColorPopupPreviewEndInfo* outInfo)
{
    if (outInfo) {
        if (outInfo->structSize < sizeof(CuColorPopupPreviewEndInfo)) return CU_COLOR_BAD_ARG;
        outInfo->restored = 0;
        outInfo->hasSavedSlot = 0;
        outInfo->savedSlot = -1;
    }
    if (!token) return CU_COLOR_BAD_ARG;
    auto it = g_previews.find(token);
    if (it == g_previews.end()) return CU_COLOR_STALE;
    if (it->second.kind != expectedKind) return CU_COLOR_BAD_ARG;
    if (expectedKind == PreviewKind::Popup && expectedPopupHandle && it->second.popupHandle != expectedPopupHandle) {
        return CU_COLOR_BAD_ARG;
    }

    PreviewSession s = std::move(it->second);
    g_previews.erase(it);

    const bool rootAlive = (s.root != nullptr && projectRootOpen(s.root) && safeVtable(s.root) == g_s.vtMRoot);
    bool restoredSavedIdx = false;

    if (rootAlive) {
        for (size_t i = s.rootCmds.size(); i-- > 0;) {
            void* cmd = s.rootCmds[i];
            if (cmd) sehCallV(vslotFn(cmd, g_s.slotMCmdUndo), cmd);
        }
        if (s.hasSavedColorIndex && s.kind == PreviewKind::Popup && s.popupCtrl &&
            (s.popupKind == CU_COLOR_POPUP_TRACK || s.popupKind == CU_COLOR_POPUP_EVENT)) {
            void* iv = nullptr;
            if (sehRead(s.popupCtrl, g_s.offEventCtrlColorIndex, iv) && iv) {
                ivSetIntSilent(iv, s.savedColorIndex);
                restoredSavedIdx = true;
            }
        }
        runPreviewRealParentDiffNotifies(s.leaves);
        notifyPreviewTrackControllers(s.leaves, (s.kind == PreviewKind::Popup && s.popupKind == CU_COLOR_POPUP_TRACK) ? s.popupCtrl : nullptr);
        logPreviewTargetsSummary("restored", s.token, s.leaves, s.root);
        for (void* cmd : s.rootCmds) sehRelease(cmd);
    } else {
        CU_LOGD("color: preview #%llu restore skipped - project closed", static_cast<unsigned long long>(s.token));
    }

    if (outInfo) {
        outInfo->restored = rootAlive ? 1 : 0;
        outInfo->hasSavedSlot = restoredSavedIdx ? 1 : 0;
        outInfo->savedSlot = restoredSavedIdx ? s.savedColorIndex : -1;
    }
    return CU_COLOR_OK;
}

const PreviewSession* findPreviewSession(CuColorPreview token, PreviewKind expectedKind, void* expectedPopupHandle,
                                         bool* outWrongKind)
{
    if (outWrongKind) *outWrongKind = false;
    auto it = g_previews.find(token);
    if (it == g_previews.end()) return nullptr;
    if (it->second.kind != expectedKind) {
        if (outWrongKind) *outWrongKind = true;
        return nullptr;
    }
    if (expectedKind == PreviewKind::Popup && expectedPopupHandle && it->second.popupHandle != expectedPopupHandle) {
        if (outWrongKind) *outWrongKind = true;
        return nullptr;
    }
    return &it->second;
}

void restorePreviewsOfOwner(const std::string& owner)
{
    std::vector<uint64_t> tokens;
    for (const auto& kv : g_previews) {
        if (kv.second.owner == owner) tokens.push_back(kv.first);
    }
    for (uint64_t tok : tokens) {
        auto it = g_previews.find(tok);
        if (it == g_previews.end()) continue;
        endPreviewSession(tok, it->second.kind, it->second.popupHandle, nullptr);
    }
}

void previewEndOfPopup(void* popupHandle)
{
    std::vector<uint64_t> tokens;
    for (const auto& kv : g_previews) {
        if (kv.second.kind == PreviewKind::Popup && kv.second.popupHandle == popupHandle) tokens.push_back(kv.first);
    }
    for (uint64_t tok : tokens) endPreviewSession(tok, PreviewKind::Popup, popupHandle, nullptr);
}

void restoreAllPreviews()
{
    std::vector<uint64_t> tokens;
    for (const auto& kv : g_previews) tokens.push_back(kv.first);
    for (uint64_t tok : tokens) {
        auto it = g_previews.find(tok);
        if (it == g_previews.end()) continue;
        endPreviewSession(tok, it->second.kind, it->second.popupHandle, nullptr);
    }
}

void pickerReleaseOfOwner(const std::string& owner, bool shuttingDown)
{
    std::vector<CuColorPicker_*> owned;
    for (CuColorPicker_* p : g_pickers) {
        if (p->owner == owner) owned.push_back(p);
    }
    for (CuColorPicker_* p : owned) releasePickerInternal(p, shuttingDown);
}

void pickerReleaseAll(bool shuttingDown)
{
    std::vector<CuColorPicker_*> all(g_pickers.begin(), g_pickers.end());
    for (CuColorPicker_* p : all) releasePickerInternal(p, shuttingDown);
}

void teardownOwner(const std::string& owner, bool faulted)
{
    colorlogic::TeardownEnv env;
    env.disarmPopupCallbacks = [](const std::string& o, bool) { popupDisarmCallbacksOfOwner(o); };
    env.restorePreviews = [](const std::string& o, bool) { restorePreviewsOfOwner(o); };
    env.detachWatchers = [](const std::string& o, bool) { popupDetachWatchersOfOwner(o); };
    env.releasePopupsAndPickers = [](const std::string& o, bool) {
        popupReleaseOfOwner(o, false);
        pickerReleaseOfOwner(o, false);
    };
    colorlogic::runTeardownOwner(env, owner, faulted);
}

void teardownAll(bool shuttingDown)
{
    colorlogic::TeardownEnv env;
    env.disarmPopupCallbacks = [](const std::string&, bool) { popupDisarmAllCallbacks(); };
    env.restorePreviews = [](const std::string&, bool) { restoreAllPreviews(); };
    env.detachWatchers = [](const std::string&, bool) { popupDetachAllWatchers(); };
    env.releasePopupsAndPickers = [shuttingDown](const std::string&, bool) {
        popupReleaseAll(shuttingDown);
        pickerReleaseAll(shuttingDown);
    };
    colorlogic::runTeardownOwner(env, std::string(), false);
}

} // namespace cucu::colorInternal

// ========================================================================= cubays.exp.color v1 service table
namespace cucu::service {

using namespace cucu::colorInternal;

namespace {

int svcPaletteInfo(CuColorPaletteInfo* out)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!out || out->structSize < sizeof(CuColorPaletteInfo)) return CU_COLOR_BAD_ARG;
    out->projectOpen = 0;
    out->count = 0;
    out->presetCount = 128;
    out->settingsReachable = settings::canReachColorSetPage() ? 1 : 0;

    void* root = activeProjectRoot();
    void* pal = activeProjectPalette(root);
    if (!root || !pal) return CU_COLOR_NO_PROJECT;
    const int32_t n = palCount(pal);
    if (n < 0) return CU_COLOR_FAILED;
    out->projectOpen = 1;
    out->count = n;
    return CU_COLOR_OK;
}

int svcPaletteGet(int32_t index, CuColorSlot* out)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!out || out->structSize < sizeof(CuColorSlot)) return CU_COLOR_BAD_ARG;
    out->argb = 0;
    out->name[0] = '\0';
    void* pal = activeProjectPalette(activeProjectRoot());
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

int svcPaletteFind(uint32_t argb, const char* nameUtf8, uint32_t matchFlags, int32_t* outIndex)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    void* pal = activeProjectPalette(activeProjectRoot());
    return palFindCore(pal, argb, nameUtf8, matchFlags, outIndex);
}

int svcPaletteAppend(const CuHost* self, const char* nameUtf8, uint32_t argb, int32_t* outIndex)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    std::string owner;
    if (!self || !liveHostId(self, owner)) return CU_COLOR_BAD_ARG;
    void* pal = activeProjectPalette(activeProjectRoot());
    return palAppendCore(pal, nameUtf8, argb, outIndex);
}

int svcPaletteReplace(const CuHost* self, int32_t index, uint32_t argb, const char* nameUtf8,
                      const char* undoTitleUtf8)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    return palReplaceUndoableCore(self, nullptr, index, argb, nameUtf8, undoTitleUtf8);
}

int svcPaletteDelete(const CuHost* self, int32_t index, const char* undoTitleUtf8)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    return palDeleteUndoableCore(self, nullptr, index, undoTitleUtf8, nullptr);
}

int svcTrackColorGet(CuTrack track, CuColorTrackInfo* out)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!track || !out || out->structSize < sizeof(CuColorTrackInfo)) return CU_COLOR_BAD_ARG;
    out->mode = CU_COLOR_MODE_DEFAULT;
    out->slot = -1;
    out->directArgb = 0;
    out->resolvedArgb = 0;
    out->defaultArgb = 0;

    void* root = activeProjectRoot();
    if (!root) return CU_COLOR_NO_PROJECT;
    void* tev = model::resolveTrackEvent(track);
    if (!tev) return CU_COLOR_STALE;

    uint32_t defArgb = 0;
    if (defaultColorOfTrack(tev, defArgb)) out->defaultArgb = defArgb;

    uint32_t directArgb = 0;
    if (colrOfObject(tev, directArgb)) {
        out->mode = CU_COLOR_MODE_DIRECT;
        out->directArgb = directArgb;
        out->resolvedArgb = directArgb;
        return CU_COLOR_OK;
    }

    int32_t idx = -1;
    if (farbOfObject(tev, idx) && idx >= 0) {
        out->mode = CU_COLOR_MODE_SLOT;
        out->slot = idx;
        void* pal = activeProjectPalette(root);
        uint32_t slotArgb = 0;
        if (pal && idx < palCount(pal) && palGetArgbChecked(pal, idx, slotArgb)) {
            out->resolvedArgb = slotArgb;
        } else {
            uint32_t res = 0;
            if (trackControllerResolvedColor(tev, res)) out->resolvedArgb = res;
        }
        return CU_COLOR_OK;
    }

    uint32_t res = 0;
    if (trackControllerResolvedColor(tev, res)) out->resolvedArgb = res;
    else out->resolvedArgb = out->defaultArgb;
    return CU_COLOR_OK;
}

int svcTracksColorSet(const CuHost* self, const CuTrack* tracks, int count,
                      const CuColorSpec* spec, const char* undoTitleUtf8)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    std::string owner;
    if (!self || !liveHostId(self, owner) || !tracks || count <= 0 || !spec) return CU_COLOR_BAD_ARG;
    if (spec->mode == CU_COLOR_MODE_DIRECT) return CU_COLOR_UNAVAILABLE;
    if (spec->mode != CU_COLOR_MODE_DEFAULT && spec->mode != CU_COLOR_MODE_SLOT) return CU_COLOR_BAD_ARG;

    void* root = activeProjectRoot();
    void* pal = activeProjectPalette(root);
    if (!root || !pal) return CU_COLOR_NO_PROJECT;

    int32_t targetSlot = -1;
    if (spec->mode == CU_COLOR_MODE_SLOT) {
        const int32_t palN = palCount(pal);
        if (spec->slot < 0 || spec->slot >= palN) return CU_COLOR_OUT_OF_RANGE;
        targetSlot = spec->slot;
    }

    std::vector<void*> evs;
    evs.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        void* tev = model::resolveTrackEvent(tracks[i]);
        if (!tev) return CU_COLOR_STALE;
        if (std::find(evs.begin(), evs.end(), tev) == evs.end()) evs.push_back(tev);
    }

    const char* title = (undoTitleUtf8 && *undoTitleUtf8) ? undoTitleUtf8 : "Change Track Color";
    const std::u16string title16 = utf8ToUtf16(title);

    const bool grouped = (evs.size() > 1);
    if (grouped && undo::groupBegin(self) != CU_UNDO_OK) return CU_COLOR_FAILED;

    bool anyApplied = false;
    for (void* tev : evs) anyApplied |= setTrackColorSlot(root, tev, targetSlot, title16.c_str());

    if (grouped) {
        if (anyApplied) undo::groupEnd(self, title);
        else undo::groupAbort(self, 1);
    }
    return anyApplied ? CU_COLOR_OK : CU_COLOR_FAILED;
}

CuColorPreview svcTrackPreviewBegin(const CuHost* self, const CuTrack* tracks, int count, uint32_t argb)
{
    if (!onUiThread()) return 0;
    std::string owner;
    if (!self || !liveHostId(self, owner) || !tracks || count <= 0) return 0;
    void* root = activeProjectRoot();
    if (!root) return 0;

    const CoreSyms& s = syms();
    std::vector<PreviewTargetSpec> specs;
    specs.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        void* tev = model::resolveTrackEvent(tracks[i]);
        if (!tev) return 0; // stale track -> refuse begin cleanly
        void* parent = nullptr;
        sehCallR(parent, vslotFn(tev, s.slotMEventGetParent), tev);
        specs.push_back(PreviewTargetSpec{ tev, parent });
    }
    return beginPreviewSession(owner, PreviewKind::Standalone, root, nullptr, nullptr, 0, specs, {}, argb, nullptr);
}

int svcPreviewSet(CuColorPreview token, uint32_t argb, int runListNotifies)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    return setPreviewSession(token, PreviewKind::Standalone, argb, runListNotifies);
}

int svcPreviewFlush(CuColorPreview token)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    return flushPreviewSession(token, PreviewKind::Standalone);
}

int svcPreviewEnd(CuColorPreview token)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    return endPreviewSession(token, PreviewKind::Standalone, nullptr, nullptr);
}

CuColorPicker svcPickerCreate(const CuHost* self, uint32_t startArgb)
{
    if (!onUiThread()) return nullptr;
    std::string owner;
    if (!self || !liveHostId(self, owner)) return nullptr;

    PickerParams prm{};
    const uint64_t gtk = colorlogic::argbToGtkColor(startArgb | 0xFF000000u);
    void* model = nullptr;
    void* vc = nullptr;
    if (!sehBuildModelAndVc(&prm, gtk, &model, &vc)) return nullptr;

    auto* p = new CuColorPicker_();
    p->owner = std::move(owner);
    p->vc = vc;
    p->model = model;
    p->alive = true;
    g_pickers.insert(p);
    g_pickerByVc[vc] = p;
    return p;
}

CuView svcPickerCreateView(CuColorPicker picker, const char* templateName)
{
    if (!onUiThread() || !picker || !templateName || !*templateName) return nullptr;
    if (!g_pickers.count(picker) || !picker->alive || !picker->vc) return nullptr;
    const CoreSyms& s = syms();
    void* wiz = nullptr;
    if (!sehCallR(wiz, s.uiWizard) || !wiz) return nullptr;
    void* ictrl = static_cast<char*>(picker->vc) + s.offVcIController;
    void* view = nullptr;
    if (!sehCallR(view, vslotFn(wiz, s.slotUIWizardCreateView), wiz, templateName, ictrl, static_cast<void*>(nullptr)) || !view) {
        // N5: keep picker valid (inert) until pickerRelease is called.
        return nullptr;
    }
    // N1 (verified by Batch 0 probe): retain core's creation ref on vc until pickerRelease -> postToUi.
    picker->view = view;
    return static_cast<CuView>(view);
}

CuColorPicker svcPickerFromSite(const CuHost* self, void* siteController)
{
    if (!onUiThread() || !self || !siteController) return nullptr;
    std::string owner;
    if (!liveHostId(self, owner)) return nullptr;
    const CoreSyms& s = syms();
    void* vc = static_cast<char*>(siteController) - s.offVcIController;
    if (safeVtable(vc) != s.vtViewController) return nullptr;
    auto it = g_pickerByVc.find(vc);
    if (it == g_pickerByVc.end() || !it->second->alive || it->second->owner != owner) return nullptr;
    return it->second;
}

int svcPickerRead(CuColorPicker picker, CuColorPickerState* out)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!picker || !out) return CU_COLOR_BAD_ARG;
    if (!g_pickers.count(picker) || !picker->alive || !picker->model) return CU_COLOR_STALE;
    return readPickerState(picker->model, *out) ? CU_COLOR_OK : CU_COLOR_FAILED;
}

int svcPickerWrite(CuColorPicker picker, uint32_t argb, int resetWas, CuColorPickerState* outActual)
{
    if (!onUiThread()) return CU_COLOR_THREAD;
    if (!picker) return CU_COLOR_BAD_ARG;
    if (!g_pickers.count(picker) || !picker->alive || !picker->vc || !picker->model) return CU_COLOR_STALE;
    const CoreSyms& s = syms();
    if (safeVtable(picker->vc) != s.vtViewController) return CU_COLOR_STALE;

    void* ctn = static_cast<char*>(picker->model) + s.offModelValCtn;
    const uint32_t opaque = argb | 0xFF000000u;
    const uint64_t gtk = colorlogic::argbToGtkColor(opaque);
    int h = 0, sv = 0, v = 0;
    if (!sehCallV(s.rgbToHsv, &gtk, &h, &sv, &v)) return CU_COLOR_FAILED;

    void* savedWin = nullptr;
    sehRead(picker->vc, s.offVcWindow, savedWin);
    sehWrite<void*>(picker->vc, s.offVcWindow, nullptr);

    const colorlogic::PickerModelPlan plan = colorlogic::planPickerModelWrite(opaque, h, sv, v, resetWas != 0);
    for (int i = 0; i < plan.count; ++i) {
        pickerSetTagInt(ctn, plan.writes[i].tag, plan.writes[i].value);
    }
    pickerSetTagActive(ctn, 4, plan.hueActive);
    pickerSetTagActive(ctn, 5, plan.satActive);

    sehWrite(picker->vc, s.offVcWindow, savedWin);
    void* changedObj = static_cast<char*>(picker->model) + s.offModelChangedSubobj;
    sehCallV(vslotFn(changedObj, s.slotFObjectChanged), changedObj, 1);

    if (outActual) {
        if (!readPickerState(picker->model, *outActual)) {
            outActual->argb = opaque;
            outActual->h = h;
            outActual->s = sv;
            outActual->v = v;
        }
    }
    return CU_COLOR_OK;
}

void svcPickerRelease(CuColorPicker picker)
{
    if (!onUiThread() || !picker) return;
    if (!g_pickers.count(picker)) return;
    releasePickerInternal(picker, false);
}

const CuColorApi kTable = {
    CU_COLOR_API_VERSION, (uint32_t)sizeof(CuColorApi), 0, 0,
    svcPaletteInfo,
    svcPaletteGet,
    svcPaletteFind,
    svcPaletteAppend,
    svcPaletteReplace,
    svcPaletteDelete,
    svcTrackColorGet,
    svcTracksColorSet,
    svcTrackPreviewBegin,
    svcPreviewSet,
    svcPreviewFlush,
    svcPreviewEnd,
    svcPickerCreate,
    svcPickerCreateView,
    svcPickerFromSite,
    svcPickerRead,
    svcPickerWrite,
    svcPickerRelease,
};

const void* initColor(std::string& why)
{
    if (!ensureCoreSyms(/*needPopupAndDependents=*/false, why)) return nullptr;
    return &kTable;
}

void onColorModDisconnect(const std::string& modId, bool faulted)
{
    teardownOwner(modId, faulted);
}

void onColorBeforeStopMods()
{
    teardownAll(/*shuttingDown=*/true);
}

void onColorShutdown()
{
    teardownAll(/*shuttingDown=*/true);
}

} // namespace

extern const Desc kColorService = {
    CU_SVC_COLOR_NAME, CU_COLOR_API_VERSION, true,
    initColor, onColorModDisconnect, onColorBeforeStopMods, onColorShutdown,
};

} // namespace cucu::service
