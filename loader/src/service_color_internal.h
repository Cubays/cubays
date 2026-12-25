#pragma once
// Shared internal state and Cubase helpers for core services "cubays.exp.color" and "cubays.exp.color_popup".
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <cubays/service_color.h>
#include <cubays/service_color_popup.h>
#include "hooks.h"
#include "symbols.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
}

namespace cucu::colorInternal {

// --- SEH helpers (no C++ objects with destructors inside __try) ---
inline bool sehCopy(const void* src, void* dst, size_t n)
{
    if (!n) return true;
    if (!src || !dst) return false;
    return hooks::safeCopy(src, dst, n);
}

template <class T>
inline bool sehRead(const void* base, ptrdiff_t off, T& out)
{
    return base && sehCopy(static_cast<const char*>(base) + off, &out, sizeof(T));
}

template <class T>
inline bool sehWrite(void* base, ptrdiff_t off, const T& val)
{
    return base && sehCopy(&val, static_cast<char*>(base) + off, sizeof(T));
}

inline void* safeVtable(const void* obj)
{
    void* vt = nullptr;
    if (obj) sehCopy(obj, &vt, sizeof(vt));
    return vt;
}

inline void* vslotFn(const void* obj, int slot)
{
    if (!obj || slot < 0) return nullptr;
    void* vt = safeVtable(obj);
    void* fn = nullptr;
    if (vt) sehCopy(static_cast<const char*>(vt) + static_cast<ptrdiff_t>(slot) * 8, &fn, sizeof(fn));
    return fn;
}

template <class R, class... A>
inline bool sehCallR(R& out, void* fn, A... args)
{
    if (!fn) return false;
    __try {
        out = reinterpret_cast<R(__fastcall*)(A...)>(fn)(args...);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <class... A>
inline bool sehCallV(void* fn, A... args)
{
    if (!fn) return false;
    __try {
        reinterpret_cast<void(__fastcall*)(A...)>(fn)(args...);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

inline int32_t fobjectRefCount(const void* obj)
{
    int32_t rc = -1;
    sehRead(obj, sym::off("FObject.refCount", 0x08), rc);
    return rc;
}

inline bool sehAddRef(void* obj, uint32_t* outAfter = nullptr)
{
    if (!obj) return false;
    uint32_t r = 0;
    if (!sehCallR(r, vslotFn(obj, sym::off("FObject.vslot.addRef", 1)), obj)) return false;
    if (outAfter) *outAfter = r;
    return true;
}

inline bool sehRelease(void* obj, uint32_t* outRemaining = nullptr)
{
    if (!obj) return false;
    uint32_t r = 0;
    if (!sehCallR(r, vslotFn(obj, sym::off("FObject.vslot.release", 2)), obj)) return false;
    if (outRemaining) *outRemaining = r;
    return true;
}

// --- UTF-8 / UTF-16 helpers ---
std::u16string utf8ToUtf16(const char* utf8);
std::string    utf16ToUtf8(const char16_t* s, size_t len);
std::string    fstringToUtf8(const void* fs);
void           fstringToUtf16Buf(const void* fs, char16_t* out, size_t cap);

// --- Resolved Cubase symbols & RTTI vtables (verified once on service start) ---
struct CoreSyms {
    bool ready = false;
    bool failed = false;
    std::string why;

    // Function pointers & globals
    void** gProject = nullptr;
    void*  projectSet = nullptr;
    void*  accessorInstance = nullptr;
    void*  palAddColor = nullptr;
    void*  palIndexOf = nullptr;
    void*  palGetColor = nullptr;
    void*  palGetName = nullptr;
    void*  palRemoveAt = nullptr;
    void*  palSetColor = nullptr;
    void*  palSetName = nullptr;
    void*  ucolorCtorArgb = nullptr;
    void*  ucolorDtor = nullptr;
    void*  applyIndex = nullptr;
    void*  collectSelected = nullptr;
    void*  evGetColorIndex = nullptr;
    void*  evGetTrack = nullptr;
    void*  evGetResolvedColor = nullptr;
    void*  ctnValueByTag = nullptr;
    void*  viewGetBounds = nullptr;
    void*  traversalCtor = nullptr;
    void*  preparerCtor = nullptr;
    void*  preparerDtor = nullptr;
    void*  preparerCommit = nullptr;
    void*  colorCmdCreate = nullptr;
    void*  cmdPushToHistory = nullptr;
    void*  evSetDirectColor = nullptr;
    void*  evGetDirectColor = nullptr;
    void*  cmdExecute = nullptr;
    void*  markListDirty = nullptr;
    void*  updateColorSpec = nullptr;
    void*  getTrackCtrl = nullptr;
    void*  paramsSetColor = nullptr;
    void*  createModel = nullptr;
    void*  vcCtor = nullptr;
    void*  opNew = nullptr;
    void*  rgbToHsv = nullptr;
    void*  uiWizard = nullptr;

    // RTTI vtables
    void* vtApplyCtrl = nullptr;
    void* vtTrackCtrl = nullptr;
    void* vtEventCtrl = nullptr;
    void* vtSelectCtrl = nullptr;
    void* vtMRoot = nullptr;
    void* vtTrackListColl = nullptr;
    void* vtUPanel = nullptr;
    void* vtUPopupWindow = nullptr;
    void* vtBindingValue = nullptr;
    void* vtIntValue = nullptr;
    void* vtIntDefValue = nullptr;
    void* vtStringValue = nullptr;
    void* vtCmdColorCell = nullptr;
    void* vtValColorCell = nullptr;
    void* vtMColorCommand = nullptr;
    void* vtMMacroCommand = nullptr;
    void* vtHsvModel = nullptr;
    void* vtViewController = nullptr;

    // Cached verified offsets & vslots
    int offMProjectActiveRoot = 0;
    int offMProjectList = 0;
    int offMRootTrackList = 0;
    int offMRootProjectIface = 0;
    int offMRootImpl = 0;
    int offMRootImplUndoMgr = 0;
    int offTrackColorCtrl = 0;
    int offUColorSetColors = 0;
    int offUColorSetIface = 0;
    int offUColorGtk = 0;
    int offIntValueVal = 0;
    int offIntValueMax = 0;
    int offEventCtrlTarget = 0;
    int offEventCtrlRoot = 0;
    int offEventCtrlColorIndex = 0;
    int offEventCtrlUseDefault = 0;
    int offEventCtrlDefaultColor = 0;
    int offApplyCtrlRoot = 0;
    int offApplyCtrlValCtn = 0;
    int offApplyCtrlSelAcc = 0;
    int offSelAccFocusedView = 0;
    int offSelectCtrlColorIndex = 0;
    int offSelectCtrlUseDefault = 0;
    int offPopupIfaceSubobj = 0;
    int offCmdFlags = 0;
    int offCmdTarget = 0;
    int offCmdParent = 0;
    int offCmdDirectArgb = 0;
    int offMacroListHead = 0;
    int offListNodeNext = 0;
    int offListNodeElem = 0;
    int offUViewFlags = 0;
    int offUViewNode = 0;
    int offUINodeFlags = 0;
    int offUINodeOwner = 0;
    int offUINodeChildren = 0;
    int offUINodeBounds = 0;
    int offUINodeFrame = 0;
    int offUControlValue = 0;
    int offIndexCellSlot = 0;
    int offVcSize = 0;
    int offVcIController = 0;
    int offVcModel = 0;
    int offVcWindow = 0;
    int offModelFObject = 0;
    int offModelChangedSubobj = 0;
    int offModelValCtn = 0;
    int offPtcColorCtrl = 0;
    int offPopupIControllerSubobj = 0;     // popup controller -> its IController sub-object (the site pointer of a skin view)
    int offTrackCtrlIControllerSubobj = 0; // MTrackEventColorController -> its IController sub-object (held by tracks)
    int offBvIValueSubobj = 0;             // Binding::Value -> its IValue sub-object

    int slotTArrayCount = 0;
    int slotIValueSetInt = 0;
    int slotIValueSetActive = 0;
    int slotIValueIsActive = 0;
    int slotBvSetIntSilent = 0;
    int slotBvGetInt = 0;
    int slotBvSetMax = 0;
    int slotIColorSetGetColor = 0;
    int slotMRootTraverse = 0;
    int slotIProjectIsModified = 0;
    int slotIUndoTopAction = 0;
    int slotPopupGetColorSet = 0;
    int slotEventNotifyColor = 0;
    int slotEventGetHistName = 0;
    int slotMEventGetSublist = 0;
    int slotMEventGetParent = 0;
    int slotMEventIsLocked = 0;
    int slotMListNodeNotify = 0;
    int slotMTimeViewGetSel = 0;
    int slotMSelIsEmpty = 0;
    int slotMSelNewIter = 0;
    int slotMIterDtor = 0;
    int slotMIterDone = 0;
    int slotMIterNext = 0;
    int slotMCmdDoIt = 0;
    int slotMCmdUndo = 0;
    int slotMProjListContains = 0;
    int slotUViewGetWindow = 0;
    int slotUIWizardCreateView = 0;
    int slotFObjectIsTypeOf = 0;
    int slotFObjectChanged = 0;
};

bool            ensureCoreSyms(bool needPopupAndDependents, std::string& whyOut);
const CoreSyms& syms();

// One History step (an open undo group takes it in) with this colour of the palette, -1: the default colour. The symbols
// have to be there (ensureCoreSyms). False: it did not run.
bool            setTrackColorSlot(void* root, void* trackEvent, int32_t slot, const char16_t* title);

// --- Shared project / palette / Binding::Value / command helpers ---
void*   activeProjectRoot();
void*   activeProjectPalette(void* root);
bool    projectRootOpen(void* root);
int     projectIsModifiedFlag(void* root);
void*   projectTopUndoAction(void* root);

int32_t palCount(void* pal);
bool    palGetArgbChecked(void* pal, int32_t index, uint32_t& outArgb);
uint32_t palGetArgb(void* pal, int32_t index);
bool    palGetNameUtf8(void* pal, int32_t index, std::string& outName);
bool    palCopyName16(void* pal, int32_t index, char16_t* out, size_t cap);
int32_t palIndexOfArgb(void* pal, uint32_t argb);
int32_t palIndexOfName(void* pal, const char* targetUtf8);
bool    palAddColorAt(void* pal, const char16_t* name, uint32_t argb, int32_t index);
bool    palSetSlotColorAndName(void* pal, int32_t index, uint32_t argb, const char16_t* name);
bool    palRemoveSlotAt(void* pal, int32_t index);

int     palAppendCore(void* pal, const char* nameUtf8, uint32_t argb, int32_t* outIndex);
int     palFindCore(void* pal, uint32_t argb, const char* nameUtf8, uint32_t matchFlags, int32_t* outIndex);
int     palReplaceUndoableCore(const CuHost* self, void* pal, int32_t index, uint32_t argb,
                               const char* nameUtf8, const char* undoTitleUtf8);
int     palDeleteUndoableCore(const CuHost* self, void* pal, int32_t delIdx, const char* undoTitleUtf8,
                              void* entry4ResetValue);

int32_t ivGetInt(void* iv);
int32_t ivGetMax(void* iv);
bool    ivSetMax(void* iv, int32_t newMax);
bool    ivSetIntNotify(void* iv, int32_t value);
bool    ivSetIntSilent(void* iv, int32_t value);
bool    ivIsActive(void* val);
bool    ivSetActive(void* val, bool active);
bool    farbOfObject(void* obj, int32_t& outIdx);
bool    colrOfObject(void* obj, uint32_t& outArgb);
bool    defaultColorOfTrack(void* trackEvent, uint32_t& outArgb);
bool    trackControllerResolvedColor(void* trackEvent, uint32_t& outArgb);
bool    isTrackEventObj(void* obj);

// --- Shared preview session management ---
enum class PreviewKind { Standalone, Popup };

struct PreviewTargetSpec {
    void* target = nullptr;
    void* parentList = nullptr;
};

struct PreviewLeaf {
    void* cmd = nullptr;
    void* target = nullptr;
    void* parent = nullptr;
};

struct PreviewSession {
    uint64_t                    token = 0;
    PreviewKind                 kind = PreviewKind::Standalone;
    std::string                 owner;
    void*                       root = nullptr;
    void*                       popupHandle = nullptr;   // CuColorPopup_ pointer when kind == Popup
    void*                       popupCtrl = nullptr;
    int32_t                     popupKind = 0;
    std::vector<void*>          rootCmds;
    std::vector<PreviewLeaf>    leaves;
    std::vector<void*>          selectionKey;
    bool                        hasSavedColorIndex = false;
    int32_t                     savedColorIndex = -1;
};

CuColorPreview beginPreviewSession(const std::string& owner, PreviewKind kind, void* root,
                                   void* popupHandle, void* popupCtrl, int32_t popupKind,
                                   const std::vector<PreviewTargetSpec>& specs,
                                   std::vector<void*> selectionKey,
                                   uint32_t argb, int* outTargetCount);
int            setPreviewSession(CuColorPreview token, PreviewKind expectedKind, uint32_t argb, int runListNotifies);
int            flushPreviewSession(CuColorPreview token, PreviewKind expectedKind);
int            endPreviewSession(CuColorPreview token, PreviewKind expectedKind,
                                 void* expectedPopupHandle, CuColorPopupPreviewEndInfo* outInfo);
const PreviewSession* findPreviewSession(CuColorPreview token, PreviewKind expectedKind, void* expectedPopupHandle,
                                         bool* outWrongKind = nullptr);
void           restorePreviewsOfOwner(const std::string& owner);
void           restoreAllPreviews();
void           previewEndOfPopup(void* popupHandle);   // restores a popup's preview that is still showing (detach)

// --- Cross-service deterministic teardown hooks ---
// Implemented in service_color_popup.cpp and service_color.cpp; invoked via colorInternal::teardownOwner / teardownAll.
void popupDisarmCallbacksOfOwner(const std::string& owner);
void popupDetachWatchersOfOwner(const std::string& owner);
void popupReleaseOfOwner(const std::string& owner, bool shuttingDown);
void pickerReleaseOfOwner(const std::string& owner, bool shuttingDown);

void popupDisarmAllCallbacks();
void popupDetachAllWatchers();
void popupReleaseAll(bool shuttingDown);
void pickerReleaseAll(bool shuttingDown);

void teardownOwner(const std::string& owner, bool faulted);
void teardownAll(bool shuttingDown);

} // namespace cucu::colorInternal
