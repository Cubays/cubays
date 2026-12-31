// Core service "cubays.exp.mixer_history" v1 (sdk/include/cubays/service_mixer_history.h).
// Hooks and helpers around Cubase's MixConsole History tracker (shouldTrack, GDeviceChange bind /
// Undo / Redo / free / title formatting, commitIdle quiet-tick inspection, and Step-2 carrier wrappers).
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include <cubays/service_mixer_history.h>
#include <cubays/service_plugins.h>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "runtime.h"
#include "service_checks.h"
#include "service_logic.h"
#include "service_mixer_history_logic.h"
#include "service_plugins_internal.h"
#include "service_synth_setfx.h"
#include "symbols.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

struct CuMixerGateCtx {
    void*    val = nullptr;
    uint32_t magic = 0;
};

struct CuMixerCommitCtx {
    void*    tracker = nullptr;
    char*    pd = nullptr;
    uint32_t magic = 0;
};

namespace cucu::service {

namespace {

using namespace cucu::service::mixer_history::logic;

constexpr uint32_t kGateCtxMagic          = 0x4D484754u;   // 'MHGT'
constexpr uint32_t kCommitCtxMagic        = 0x4D48434Du;   // 'MHCM'
constexpr size_t   kMaxPendingNodesToScan = 4096;

// Hooked function types
using ShouldTrackFn        = uint8_t   (__fastcall*)(void* dev, void* val);
using InitFromInstanceIdFn = void      (__fastcall*)(void* change, uint64_t instanceId);
using CommitIdleFn         = void      (__fastcall*)(void* tracker);
using ChangeStepFn         = uint64_t  (__fastcall*)(void* change);
using ChangeDtorFn         = void*     (__fastcall*)(void* change, uint32_t flags);
using FormatNameFn         = void      (__fastcall*)(void* change);

// Helper symbol types
using LegoComponentsFn     = void*     (__fastcall*)();
using GetProjectDataFn     = void*     (__fastcall*)(void* tracker);
using ResolveValueKeyFn    = void*     (__fastcall*)(const CuMixerValueKey* key);
using ErasePendingKeyFn    = uint8_t   (__fastcall*)(void* mapPtr, const CuMixerValueKey* key);
using EraseStagedRangeFn   = size_t    (__fastcall*)(void* setPtr, const void* range[2]);
using CommitKeyFn          = void      (__fastcall*)(void* tracker, const CuMixerValueKey* key);
using VstHistoryHostFn     = void*     (__fastcall*)();

// Carrier symbol types (relocated verbatim in Step 2; redesigned in Step 4)
using AllocFn              = void*     (__fastcall*)(size_t);
using ActionCtorFn         = void*     (__fastcall*)(void*);
using MemberInitFn         = void*     (__fastcall*)(void*);
using ActionAppendFn       = void      (__fastcall*)(void* action, void* targetIface, uint8_t);
using ActionSetTitleFn     = void      (__fastcall*)(void* action, const char16_t* text);
using ActionCommitFn       = void      (__fastcall*)(void* action);
using ActionPushUndoFn     = void      (__fastcall*)(void* action);

struct MhAnchors {
    bool ready = false;

    // Trampolines (called directly — never copied — per hooks::installCoreBatch contract)
    ShouldTrackFn        origShouldTrack = nullptr;
    InitFromInstanceIdFn origInitFromInstId = nullptr;
    CommitIdleFn         origCommitIdle = nullptr;
    ChangeStepFn         origDoUndo = nullptr;
    ChangeStepFn         origDoRedo = nullptr;
    ChangeDtorFn         origChangeDtor = nullptr;
    FormatNameFn         origFormatName = nullptr;

    // Helper symbols
    LegoComponentsFn     legoComponents = nullptr;
    GetProjectDataFn     getProjectData = nullptr;
    ResolveValueKeyFn    resolveValueKey = nullptr;
    ErasePendingKeyFn    erasePendingKey = nullptr;
    EraseStagedRangeFn   eraseStagedRange = nullptr;
    CommitKeyFn          commitKey = nullptr;
    VstHistoryHostFn     vstHistoryHost = nullptr;

    // Carrier symbols & vtables
    AllocFn              carAlloc = nullptr;
    ActionCtorFn         carActionCtor = nullptr;
    MemberInitFn         carChangeBaseCtor = nullptr;
    MemberInitFn         carFstringCtor = nullptr;
    MemberInitFn         carMember68 = nullptr;
    MemberInitFn         carMember88 = nullptr;
    MemberInitFn         carMemberA8 = nullptr;
    MemberInitFn         carMemberC8 = nullptr;
    MemberInitFn         carMember108 = nullptr;
    ActionAppendFn       carAppend = nullptr;
    ActionSetTitleFn     carSetTitle = nullptr;
    ActionCommitFn       carCommitStep = nullptr;
    ActionPushUndoFn     carPushToUndo = nullptr;
    const void*          vtChange0 = nullptr;
    const void*          vtChange10 = nullptr;
    const void*          vtFString = nullptr;

    // Verified vtable slots
    int32_t vslotRelease = -1;
    int32_t vslotGetParent = -1;
    int32_t vslotIsAutomatable = -1;
    int32_t vslotIsEditing = -1;
    int32_t vslotValueGetNorm = -1;
    int32_t vslotContextGetTransp = -1;
    int32_t vslotTranspGetTimeSec = -1;
    int32_t vslotHistAddState = -1;
    int32_t vslotHistGetState = -1;
    int32_t vslotStateAsValue = -1;
    int32_t vslotValStateGetInstId = -1;
    int32_t vslotHistMakeValue = -1;
    int32_t vslotTArrayCount = -1;
    int32_t vslotChangeRedo = -1;

    // Verified field offsets
    int32_t offValueTag = -1;
    int32_t offValueIface = -1;
    int32_t paramTagBase = -1;
    int32_t offHistHostIface = -1;
    int32_t offHistHostStateMgr = -1;
    int32_t offStateMgrVecBegin = -1;
    int32_t offStateMgrVecEnd = -1;
    int32_t offTrackerQuietSec = -1;
    int32_t offProjPendingHead = -1;
    int32_t offProjPendingSize = -1;
    int32_t offProjLastChangeSec = -1;
    int32_t offProjPendingStruct = -1;
    int32_t offProjLastCommitSec = -1;
    int32_t offProjBeforeHead = -1;
    int32_t offProjAfterHead = -1;
    int32_t offProjStagedHead = -1;
    int32_t offProjStagedSize = -1;
    int32_t offRbNodeIsNil = -1;
    int32_t offRbNodeKey = -1;
    int32_t offChangeType = -1;
    int32_t offChangeInstanceId = -1;
    int32_t offChangeTag = -1;
    int32_t offChangeText = -1;
    int32_t offChangeAction = -1;
    int32_t offChangeChannel = -1;
    int32_t offChangeUndoStateIdx = -1;
    int32_t offChangeRedoStateIdx = -1;
    int32_t offActionChanges = -1;
    int32_t offActionTitle = -1;

    // Carrier construction (what commitKey builds; symbols.cpp "History carrier" block)
    int32_t sizeCarAction = -1;
    int32_t sizeCarChange = -1;
    int32_t offChangeActionTarget = -1;
    int32_t offChangeBeforeValue = -1;
    int32_t offChangeAfterValue = -1;
    int32_t offChangeListener = -1;
    int32_t offChangeWeakDevice = -1;
    int32_t offChangeWeakSlot = -1;
    int32_t offChangeWeakSlotFolder = -1;
    int32_t offChangeWeakChannel = -1;
    int32_t offChangeWeakTarget = -1;
    int32_t offChangeWeakMidi = -1;
    int32_t offChangeWeakMidi2 = -1;
};

MhAnchors         g_mh;
LoaderMutex       g_mhMx;                               // guards g_ids (never held across callMod)
ChangeIdTable&    g_ids  = *new ChangeIdTable;          // heap-allocated: lives until OS exit (R2-L2)
SubTable&         g_subs = *new SubTable;               // UI thread only, heap-allocated
std::atomic<bool> g_shuttingDown{ false };              // checked at top of hkChangeDtor (R2-L2)
void*             g_lastTracker = nullptr;              // UI thread: last TrackedCallListener* seen in commitIdle
KeepApart         g_keepApart;                          // UI thread
bool              g_inCommit = false;                   // UI thread: 1 during hkCommitIdle pre + orig, 0 in post

std::wstring utf8ToUtf16(const char* s)
{
    if (!s || !*s) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring out(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out.data(), n - 1);
    return out;
}

std::string utf16ToUtf8(const std::u16string& u)
{
    if (u.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(u.data()),
                                static_cast<int>(u.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, reinterpret_cast<const wchar_t*>(u.data()),
                        static_cast<int>(u.size()), out.data(), n, nullptr, nullptr);
    return out;
}

bool readHostClockSec(double& outSec)
{
    outSec = 0.0;
    if (!g_mh.ready || !g_mh.legoComponents) return false;
    void* ctx = g_mh.legoComponents();
    if (!ctx) return false;
    void* transp = cb::vcall<void*>(ctx, g_mh.vslotContextGetTransp);
    if (!transp) return false;
    outSec = cb::vcall<double>(transp, g_mh.vslotTranspGetTimeSec);
    return true;
}

// Reads plain fields of a GDeviceChange via hooks::safeCopy (safe under g_mhMx).
bool readChangeInfoSafe(void* change, CuMixerChangeInfo& out)
{
    if (!change) return false;
    const auto* base = static_cast<const char*>(change);
    int32_t type = 0, undoIdx = -1, redoIdx = -1;
    uint64_t devId = 0;
    uint32_t tag = 0;
    void* chan = nullptr;
    if (!hooks::safeCopy(base + g_mh.offChangeType, &type, sizeof type) ||
        !hooks::safeCopy(base + g_mh.offChangeInstanceId, &devId, sizeof devId) ||
        !hooks::safeCopy(base + g_mh.offChangeTag, &tag, sizeof tag) ||
        !hooks::safeCopy(base + g_mh.offChangeChannel, &chan, sizeof chan) ||
        !hooks::safeCopy(base + g_mh.offChangeUndoStateIdx, &undoIdx, sizeof undoIdx) ||
        !hooks::safeCopy(base + g_mh.offChangeRedoStateIdx, &redoIdx, sizeof redoIdx))
        return false;

    out.structSize = sizeof(CuMixerChangeInfo);
    out.type = type;
    out.deviceId = devId;
    out.tag = tag;
    out.isPlugInParam = (tag >= static_cast<uint32_t>(g_mh.paramTagBase)) ? 1 : 0;
    out.hasChannel = chan != nullptr ? 1 : 0;
    out.undoStateIdx = undoIdx;
    out.redoStateIdx = redoIdx;
    out.reserved = 0;
    return true;
}

// Reads the original device instanceId recorded in Vst::History::ValueState for a GDeviceChange.
uint64_t lookupValueStateInstanceId(int32_t stateIdx)
{
    if (stateIdx < 0 || !g_mh.vstHistoryHost) return 0;
    void* host = g_mh.vstHistoryHost();
    if (!host) return 0;
    void* stateMgr = nullptr;
    if (!hooks::safeCopy(static_cast<const char*>(host) + g_mh.offHistHostStateMgr, &stateMgr, sizeof stateMgr) || !stateMgr)
        return 0;

    uintptr_t begin = 0, end = 0;
    if (!hooks::safeCopy(static_cast<const char*>(stateMgr) + g_mh.offStateMgrVecBegin, &begin, sizeof begin) ||
        !hooks::safeCopy(static_cast<const char*>(stateMgr) + g_mh.offStateMgrVecEnd, &end, sizeof end) ||
        end <= begin)
        return 0;
    size_t count = (end - begin) / sizeof(void*);
    if (static_cast<size_t>(stateIdx) >= count) return 0;

    void* stateHolder = nullptr;
    cb::vcall<void*>(stateMgr, g_mh.vslotHistGetState, &stateHolder, static_cast<int64_t>(stateIdx));
    if (!stateHolder) return 0;

    uint64_t instId = 0;
    void* valState = cb::vcall<void*>(stateHolder, g_mh.vslotStateAsValue);
    if (valState) {
        const uint64_t* pId = cb::vcall<const uint64_t*>(valState, g_mh.vslotValStateGetInstId);
        if (pId) instId = *pId;
    }
    cb::vcall<uint32_t>(stateHolder, g_mh.vslotRelease);
    return instId;
}

// Case B rack bind helper: called both from hkInitFromInstanceId (when CU_MH_FLAG_FIXUP_CHANNEL_BIND is active)
// and unconditionally from pushValueCarrier (N5). Always calls g_mh.origInitFromInstId directly (never top of chain).
void runCaseBRackBind(char* base, uint64_t instanceId)
{
    void* dev = plugins_internal::resolveDeviceById(instanceId);
    if (!dev || !cb::isTypeOfCached(dev, "VstCtrlEffect")) return;
    void* parent = cb::vcall<void*>(dev, g_mh.vslotGetParent);
    if (!parent || !cb::isTypeOfCached(parent, "ASynthSlot")) return;
    void* gp = cb::vcall<void*>(parent, g_mh.vslotGetParent);
    void* rackFolder = plugins_internal::rackSynthFolder();
    if (!gp || !rackFolder || gp != rackFolder) return;
    void* chan = plugins_internal::findActiveRackOutputChannel(parent);
    if (!chan) return;
    uint64_t chanId = 0;
    if (!cb::deviceInstanceId(chan, &chanId) || chanId == 0) return;

    g_mh.origInitFromInstId(base, chanId);
    *reinterpret_cast<uint64_t*>(base + g_mh.offChangeInstanceId) = instanceId;
}

// In-order successor in an MSVC std::_Tree node (matches 0x2CF96E0 lines 46-66).
const void* const* rbNextNode(const void* const* cur)
{
    const auto* right = reinterpret_cast<const void* const*>(cur[2]);
    if (reinterpret_cast<const char*>(right)[g_mh.offRbNodeIsNil] == 0) {
        cur = right;
        while (reinterpret_cast<const char*>(cur[0])[g_mh.offRbNodeIsNil] == 0)
            cur = reinterpret_cast<const void* const*>(cur[0]);
        return cur;
    }
    const auto* par = reinterpret_cast<const void* const*>(cur[1]);
    while (reinterpret_cast<const char*>(par)[g_mh.offRbNodeIsNil] == 0 &&
           cur == reinterpret_cast<const void* const*>(par[2])) {
        cur = par;
        par = reinterpret_cast<const void* const*>(par[1]);
    }
    return par;
}

void collectTreeKeys(const void* treeHeadPtr, uint64_t treeSize, std::vector<CuMixerValueKey>& out)
{
    if (!treeHeadPtr || treeSize == 0) return;
    const auto* head = reinterpret_cast<const void* const*>(treeHeadPtr);
    const auto* cur  = reinterpret_cast<const void* const*>(head[0]); // leftmost
    size_t limit = (treeSize < kMaxPendingNodesToScan) ? static_cast<size_t>(treeSize) : kMaxPendingNodesToScan;
    out.reserve(std::min<size_t>(limit, 64));
    for (size_t visited = 0; cur && cur != head && visited < limit; ++visited) {
        const char* node = reinterpret_cast<const char*>(cur);
        if (node[g_mh.offRbNodeIsNil] != 0) break;
        CuMixerValueKey k{};
        k.deviceId = *reinterpret_cast<const uint64_t*>(node + g_mh.offRbNodeKey);
        k.tag      = *reinterpret_cast<const uint32_t*>(node + g_mh.offRbNodeKey + 8);
        k.pad      = 0;
        out.push_back(k);
        cur = rbNextNode(cur);
    }
}

bool readTrackerStateFrom(void* tracker, CuMixerTrackerState& st, char** pdOut = nullptr)
{
    if (pdOut) *pdOut = nullptr;
    if (!tracker || !g_mh.getProjectData) return false;
    auto* pd = static_cast<char*>(g_mh.getProjectData(tracker));
    if (!pd) return false;
    if (pdOut) *pdOut = pd;

    void* pendingStruct = nullptr;
    uint64_t pendingSz = 0, stagedSz = 0;
    double lastChange = 0.0, lastCommit = 0.0, quietSec = 0.0;
    if (!hooks::safeCopy(pd + g_mh.offProjPendingStruct, &pendingStruct, sizeof pendingStruct) ||
        !hooks::safeCopy(pd + g_mh.offProjPendingSize, &pendingSz, sizeof pendingSz) ||
        !hooks::safeCopy(pd + g_mh.offProjStagedSize, &stagedSz, sizeof stagedSz) ||
        !hooks::safeCopy(pd + g_mh.offProjLastChangeSec, &lastChange, sizeof lastChange) ||
        !hooks::safeCopy(pd + g_mh.offProjLastCommitSec, &lastCommit, sizeof lastCommit) ||
        !hooks::safeCopy(static_cast<const char*>(tracker) + g_mh.offTrackerQuietSec, &quietSec, sizeof quietSec))
        return false;

    double clockSec = 0.0;
    bool hasClock = readHostClockSec(clockSec);

    st.structSize = sizeof(CuMixerTrackerState);
    st.hasPendingStructural = pendingStruct != nullptr ? 1 : 0;
    st.pendingCount = pendingSz;
    st.stagedCount = stagedSz;
    st.lastChangeSec = lastChange;
    st.lastCommitSec = lastCommit;
    st.quietPeriodSec = quietSec;
    st.hasHostClock = hasClock ? 1 : 0;
    st.hostClockSec = clockSec;
    st.projectToken = reinterpret_cast<uintptr_t>(pd);
    return true;
}

void fireChangeFreed(CuMixerChangeId id)
{
    if (!id || g_shuttingDown.load(std::memory_order_acquire) || !onUiThread() || g_subs.empty()) return;
    auto copy = g_subs.snapshot();
    for (const auto& s : copy) {
        if (!s.cbs.onChangeFreed || !g_subs.isLive(s.token)) continue;
        callMod(s.owner, "mixer_history.onChangeFreed", [&] {
            s.cbs.onChangeFreed(s.user, id);
        });
    }
}

// ---- Plain-C SEH helpers ----
bool sehReadValueNorm(void* val, float* outNorm)
{
    __try {
        *outNorm = cb::vcall<float>(static_cast<char*>(val) + g_mh.offValueIface, g_mh.vslotValueGetNorm);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehSetActionTitle(void* action, const char16_t* title)
{
    __try { g_mh.carSetTitle(action, title); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehReleaseAction(void* action)
{
    __try { cb::vcall<uint32_t>(action, g_mh.vslotRelease); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// ---- Carrier construction (relocated verbatim from vsthistory.cpp; redesigned in Step 4) ----
struct CarBuild {
    uint64_t id = 0;
    uint32_t tag = 0;
    float    value = 0.f;
    void*    action = nullptr;
    char*    change = nullptr;
    int      count = 0;
    int      diag = CU_CAR_OK;
};

bool sehConstructCarrier(CarBuild* in)
{
    __try {
        void* host = g_mh.vstHistoryHost();
        void* svc = host ? *reinterpret_cast<void* const*>(static_cast<const char*>(host) + g_mh.offHistHostStateMgr) : nullptr;
        if (!svc) { in->diag = CU_CAR_NO_SERVICE; return false; }
        double tNow = 0.0;
        readHostClockSec(tNow);
        int64_t timeI = static_cast<int64_t>(tNow);
        uint64_t id = in->id;
        int32_t tag = static_cast<int32_t>(in->tag);

        void* action = g_mh.carAlloc(static_cast<size_t>(g_mh.sizeCarAction));
        if (!action) { in->diag = CU_CAR_ALLOC_FAILED; return false; }
        g_mh.carActionCtor(action);
        in->action = action;

        char* ch = static_cast<char*>(g_mh.carAlloc(static_cast<size_t>(g_mh.sizeCarChange)));
        if (!ch) { in->diag = CU_CAR_ALLOC_FAILED; return false; }
        g_mh.carChangeBaseCtor(ch);
        *reinterpret_cast<const void**>(ch + 0x00) = g_mh.vtChange0;
        *reinterpret_cast<const void**>(ch + g_mh.offChangeActionTarget) = g_mh.vtChange10;
        *reinterpret_cast<int32_t*>(ch + g_mh.offChangeType) = 1;
        *reinterpret_cast<float*>(ch + g_mh.offChangeBeforeValue) = in->value;
        *reinterpret_cast<float*>(ch + g_mh.offChangeAfterValue) = in->value;
        *reinterpret_cast<uint64_t*>(ch + g_mh.offChangeInstanceId) = id;
        *reinterpret_cast<uint64_t*>(ch + g_mh.offChangeTag) = static_cast<uint32_t>(tag);
        g_mh.carFstringCtor(ch + g_mh.offChangeText);
        *reinterpret_cast<const void**>(ch + g_mh.offChangeText) = g_mh.vtFString;
        *reinterpret_cast<uint64_t*>(ch + g_mh.offChangeListener) = 0;
        *reinterpret_cast<void**>(ch + g_mh.offChangeAction) = action;
        g_mh.carMember68(ch + g_mh.offChangeWeakDevice);
        g_mh.carMember88(ch + g_mh.offChangeWeakSlot);
        g_mh.carMemberA8(ch + g_mh.offChangeWeakSlotFolder);
        g_mh.carMemberC8(ch + g_mh.offChangeWeakChannel);
        g_mh.carMember68(ch + g_mh.offChangeWeakTarget);
        g_mh.carMember108(ch + g_mh.offChangeWeakMidi);
        g_mh.carMember108(ch + g_mh.offChangeWeakMidi2);
        *reinterpret_cast<int64_t*>(ch + g_mh.offChangeUndoStateIdx) = -1;
        in->change = ch;

        // Direct trampoline + unconditional Case B rack bind (no mid-build onChangeBound, N4/N5).
        g_mh.origInitFromInstId(ch, id);
        if (*reinterpret_cast<void* const*>(ch + g_mh.offChangeChannel) == nullptr)
            runCaseBRackBind(ch, id);
        if (*reinterpret_cast<void* const*>(ch + g_mh.offChangeChannel) == nullptr) {
            in->diag = CU_CAR_NO_CHANNEL;
            return false;
        }

        // Direct trampoline for formatName (no mid-build onFormatName, N4).
        g_mh.origFormatName(ch);

        for (int k = 0; k < 2; ++k) {
            void* out = nullptr;
            cb::vcall<void*>(static_cast<char*>(host) + g_mh.offHistHostIface, g_mh.vslotHistMakeValue,
                             &out, &timeI, &id, &tag, static_cast<double>(in->value));
            void* held = out;
            out = nullptr;
            int32_t ix = cb::vcall<int32_t>(svc, g_mh.vslotHistAddState, &held);
            if (held) cb::vcall<uint32_t>(held, g_mh.vslotRelease);
            *reinterpret_cast<int32_t*>(ch + (k == 0 ? g_mh.offChangeUndoStateIdx : g_mh.offChangeRedoStateIdx)) = ix;
        }
        g_mh.carAppend(action, ch + g_mh.offChangeActionTarget, 0);
        in->count = cb::vcall<int32_t>(static_cast<char*>(action) + g_mh.offActionChanges, g_mh.vslotTArrayCount);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        in->diag = CU_CAR_FAULT_CONSTRUCT;
        return false;
    }
}

bool sehFinishCarrier(CarBuild* in, const char16_t* title)
{
    __try {
        if (title) g_mh.carSetTitle(in->action, title);
        const int bad = carrierFinishDiag(*reinterpret_cast<void* const*>(in->change + g_mh.offChangeChannel) != nullptr, in->count);
        if (bad != CU_CAR_OK) {
            in->diag = bad;
            return false;
        }
        g_mh.carCommitStep(in->action);
        g_mh.carPushToUndo(in->action);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        in->diag = CU_CAR_FAULT_COMMIT;
        return false;
    }
}

// ---- Core detours ----
__declspec(noinline) uint8_t __fastcall hkShouldTrack(void* dev, void* val)
{
    uint8_t orig = g_mh.origShouldTrack(dev, val);
    if (g_shuttingDown.load(std::memory_order_acquire) || !onUiThread() || g_subs.empty())
        return orig;

    auto copy = g_subs.snapshot();
    bool anyInterested = false;
    for (const auto& s : copy) {
        if (!s.cbs.onGate) continue;
        if (val == nullptr && (s.cbs.flags & CU_MH_FLAG_GATE_VALUES_ONLY) != 0) continue;
        anyInterested = true;
        break;
    }
    if (!anyInterested) return orig;

    CuMixerGateArgs args{};
    args.structSize = sizeof(CuMixerGateArgs);
    args.hasValue = val != nullptr ? 1 : 0;
    args.origResult = orig ? 1 : 0;

    if (val) {
        uint32_t tag = 0;
        if (hooks::safeCopy(static_cast<const char*>(val) + g_mh.offValueTag, &tag, sizeof tag)) {
            args.tag = tag;
            args.isPlugInParam = (tag >= static_cast<uint32_t>(g_mh.paramTagBase)) ? 1 : 0;
        }
        args.isAutomatable = cb::vcall<uint8_t>(val, g_mh.vslotIsAutomatable) != 0 ? 1 : 0;
        args.inSynthSetFx = plugins_internal::isDevInSynthSetFx(dev) ? 1 : 0;
    }
    if (dev && cb::isTypeOfCached(dev, "VstCtrlEffect")) {
        cb::deviceInstanceId(dev, &args.deviceId);
        args.deviceKind = plugins_internal::classifyDevice(dev, &args.rackOutputActive);
    }

    CuMixerGateCtx ctx{ val, kGateCtxMagic };
    std::vector<int> decisions;
    decisions.reserve(copy.size());
    for (const auto& s : copy) {
        if (!s.cbs.onGate || !g_subs.isLive(s.token)) continue;
        if (val == nullptr && (s.cbs.flags & CU_MH_FLAG_GATE_VALUES_ONLY) != 0) continue;
        int d = CU_MH_PASS;
        callMod(s.owner, "mixer_history.onGate", [&] {
            d = s.cbs.onGate(s.user, &args, &ctx);
        });
        decisions.push_back(d);
    }
    ctx.magic = 0;
    ctx.val = nullptr;
    return combineGateDecisions(orig, decisions);
}

__declspec(noinline) void __fastcall hkInitFromInstanceId(void* change, uint64_t instanceId)
{
    g_mh.origInitFromInstId(change, instanceId);
    if (g_shuttingDown.load(std::memory_order_acquire) || !onUiThread() || !change || instanceId == 0 || g_subs.empty())
        return;

    // Opt-in Case A + Case B channel-bind fixup (OR across active subscribers, N5).
    if (g_subs.fixupChannelBindActive()) {
        auto* base = static_cast<char*>(change);
        int32_t type = 0;
        if (hooks::safeCopy(base + g_mh.offChangeType, &type, sizeof type) && type == 1) {
            void* chanPtr = nullptr;
            hooks::safeCopy(base + g_mh.offChangeChannel, &chanPtr, sizeof chanPtr);
            if (chanPtr != nullptr) {
                // Case A: restore original device id from ValueState on channel rebind.
                int32_t undoIdx = -1;
                if (hooks::safeCopy(base + g_mh.offChangeUndoStateIdx, &undoIdx, sizeof undoIdx) && undoIdx >= 0) {
                    uint64_t origDevId = lookupValueStateInstanceId(undoIdx);
                    if (origDevId != 0 && origDevId != instanceId)
                        *reinterpret_cast<uint64_t*>(base + g_mh.offChangeInstanceId) = origDevId;
                }
            } else {
                // Case B: bind F11 rack instrument change to active output PMixerChannel.
                runCaseBRackBind(base, instanceId);
            }
        }
    }

    // Find-or-insert monotonic handle (reuses id on Case A rebind, N4).
    CuMixerChangeId id = 0;
    CuMixerChangeInfo info{};
    bool infoOk = false;
    {
        std::lock_guard<LoaderMutex> lk(g_mhMx);
        id = g_ids.findOrInsert(change);
        infoOk = readChangeInfoSafe(change, info);
    }
    if (!id || !infoOk) return;

    int inCommit = g_inCommit ? 1 : 0;
    auto copy = g_subs.snapshot();
    for (const auto& s : copy) {
        if (!s.cbs.onChangeBound || !g_subs.isLive(s.token)) continue;
        callMod(s.owner, "mixer_history.onChangeBound", [&] {
            s.cbs.onChangeBound(s.user, id, &info, inCommit);
        });
    }
}

CuMixerKeyStatus statusOf(const CuMixerValueKey& key)
{
    CuMixerKeyStatus status{};
    if (void* val = g_mh.resolveValueKey(&key)) {
        status.alive = 1;
        status.isEditing = cb::vcall<uint8_t>(val, g_mh.vslotIsEditing) != 0 ? 1 : 0;
    }
    return status;
}

// Just before Cubase looks at its list: nothing to do while it still waits for quiet.
void dropKeysInTheWay(void* tracker)
{
    CuMixerTrackerState st{};
    char* pd = nullptr;
    if (!readTrackerStateFrom(tracker, st, &pd) || st.pendingCount < 2) return;
    if (!st.hasHostClock || st.hostClockSec - st.lastChangeSec <= st.quietPeriodSec) return;
    std::vector<CuMixerValueKey> pending;
    collectTreeKeys(*reinterpret_cast<void**>(pd + g_mh.offProjPendingHead), st.pendingCount, pending);
    for (const CuMixerValueKey& k : keysInTheWay(pending, statusOf)) {
        g_mh.erasePendingKey(pd + g_mh.offProjPendingHead, &k);
        CU_LOGI("mixer_history: value %x of device %llx was waiting for its row, but the device is gone: dropped", k.tag, static_cast<unsigned long long>(k.deviceId));
    }
}

// Ends the 10 seconds in which Cubase joins the next move of the same values to the newest row.
void forgetLastCommit(char* pd) { *reinterpret_cast<double*>(pd + g_mh.offProjLastCommitSec) = -1.0e12; }

__declspec(noinline) void __fastcall hkCommitIdle(void* tracker)
{
    bool ui = onUiThread();
    if (ui && tracker) g_lastTracker = tracker;
    g_inCommit = ui;

    if (ui && tracker && !g_shuttingDown.load(std::memory_order_acquire) && !g_subs.empty()) {
        CuMixerTrackerState st{};
        char* pd = nullptr;
        bool haveState = readTrackerStateFrom(tracker, st, &pd);
        CuMixerCommitCtx ctx{ tracker, pd, kCommitCtxMagic };
        auto copy = g_subs.snapshot();
        for (const auto& s : copy) {
            if (!s.cbs.onCommitIdlePre || !g_subs.isLive(s.token)) continue;
            callMod(s.owner, "mixer_history.onCommitIdlePre", [&] {
                s.cbs.onCommitIdlePre(s.user, haveState ? &st : nullptr, &ctx);
            });
        }
        ctx.magic = 0;
        ctx.tracker = nullptr;
        ctx.pd = nullptr;
    }

    if (ui && tracker) dropKeysInTheWay(tracker);

    CuMixerTrackerState before{};
    const bool keepApart = ui && g_keepApart.armed();
    if (keepApart) readTrackerStateFrom(tracker, before);

    g_mh.origCommitIdle(tracker);
    g_inCommit = false;

    if (keepApart) {
        CuMixerTrackerState after{};
        char* pd = nullptr;
        if (readTrackerStateFrom(tracker, after, &pd) &&
            g_keepApart.afterIdle(after.projectToken, before.pendingCount || before.stagedCount, after.pendingCount || after.stagedCount))
            forgetLastCommit(pd);
    }

    if (ui && tracker && !g_shuttingDown.load(std::memory_order_acquire) && !g_subs.empty()) {
        CuMixerTrackerState st{};
        bool haveState = readTrackerStateFrom(tracker, st);
        auto copy = g_subs.snapshot();
        for (const auto& s : copy) {
            if (!s.cbs.onCommitIdlePost || !g_subs.isLive(s.token)) continue;
            callMod(s.owner, "mixer_history.onCommitIdlePost", [&] {
                s.cbs.onCommitIdlePost(s.user, haveState ? &st : nullptr);
            });
        }
    }
}

uint64_t handleStep(void* change, int dir, ChangeStepFn origFn)
{
    if (!g_shuttingDown.load(std::memory_order_acquire) && onUiThread() && change && !g_subs.empty()) {
        CuMixerChangeId id = 0;
        CuMixerChangeInfo info{};
        bool infoOk = false;
        {
            std::lock_guard<LoaderMutex> lk(g_mhMx);
            id = g_ids.findOrInsert(change);
            infoOk = readChangeInfoSafe(change, info);
        }
        if (id && infoOk) {
            auto copy = g_subs.snapshot();
            for (const auto& s : copy) {
                if (!s.cbs.onUndoRedo || !g_subs.isLive(s.token)) continue;
                callMod(s.owner, "mixer_history.onUndoRedo", [&] {
                    s.cbs.onUndoRedo(s.user, id, &info, dir);
                });
            }
        }
    }
    return origFn(change);
}

__declspec(noinline) uint64_t __fastcall hkDoUndo(void* change) { return handleStep(change, 1, g_mh.origDoUndo); }
__declspec(noinline) uint64_t __fastcall hkDoRedo(void* change) { return handleStep(change, 2, g_mh.origDoRedo); }

// GDeviceChange deleting destructor: unlink under g_mhMx before orig; sync callMod on UI thread,
// postToUi deferral off-UI (undo.cpp:492-523 pattern, R2-L2).
__declspec(noinline) void* __fastcall hkChangeDtor(void* change, uint32_t flags)
{
    if (g_shuttingDown.load(std::memory_order_acquire) || !change)
        return g_mh.origChangeDtor(change, flags);

    CuMixerChangeId id = 0;
    bool had = false;
    {
        std::lock_guard<LoaderMutex> lk(g_mhMx);
        had = g_ids.eraseByPtr(change, id);
    }
    if (!had)
        return g_mh.origChangeDtor(change, flags);

    if (!onUiThread()) {
        void* r = g_mh.origChangeDtor(change, flags);
        CU_LOGW("mixer_history: GDeviceChange %llu released off the UI thread (thread %lu); deferring onChangeFreed",
                static_cast<unsigned long long>(id), GetCurrentThreadId());
        postToUi([id] { fireChangeFreed(id); });
        return r;
    }

    fireChangeFreed(id);
    return g_mh.origChangeDtor(change, flags);
}

// GDeviceChange::formatName: lookup-only on g_ids (R2-L5: never mints an id).
__declspec(noinline) void __fastcall hkFormatName(void* change)
{
    g_mh.origFormatName(change);
    if (g_shuttingDown.load(std::memory_order_acquire) || !onUiThread() || !change || g_subs.empty())
        return;

    CuMixerChangeId id = 0;
    {
        std::lock_guard<LoaderMutex> lk(g_mhMx);
        id = g_ids.lookup(change);
    }
    if (!id) return;

    int inCommit = g_inCommit ? 1 : 0;
    auto copy = g_subs.snapshot();
    for (const auto& s : copy) {
        if (!s.cbs.onFormatName || !g_subs.isLive(s.token)) continue;
        callMod(s.owner, "mixer_history.onFormatName", [&] {
            s.cbs.onFormatName(s.user, id, inCommit);
        });
    }
}

// ---- Public CuMixerHistoryApi functions ----
int svcSubscribe(const CuHost* self, const CuMixerHistoryCallbacks* cbs, void* user)
{
    CuMixerHistoryCallbacks copy{};
    if (!onUiThread() || !abi::copyIn(cbs, kHistoryCallbacksV1, copy)) return 0;
    std::string owner;
    if (!liveHostId(self, owner)) return 0;
    return g_subs.subscribe(owner, copy, user);
}

void svcUnsubscribe(const CuHost* self, int token)
{
    if (!onUiThread() || token <= 0) return;
    std::string owner;
    if (!liveHostId(self, owner)) return;
    g_subs.unsubscribe(owner, token);
}

int svcHostClockSec(double* outSec)
{
    if (!onUiThread() || !outSec) return 0;
    return readHostClockSec(*outSec) ? 1 : 0;
}

int svcTrackerState(CuMixerTrackerState* out)
{
    if (!onUiThread() || !abi::sizeOk(out, kTrackerStateV1) || !g_lastTracker) return 0;
    CuMixerTrackerState st{};
    if (!readTrackerStateFrom(g_lastTracker, st)) return 0;
    abi::copyOut(out, st);
    return 1;
}

int svcReadGateValueNormalized(CuMixerGateCtx* ctx, float* outNorm)
{
    if (!onUiThread() || !ctx || ctx->magic != kGateCtxMagic || !ctx->val || !outNorm) return 0;
    return sehReadValueNorm(ctx->val, outNorm) ? 1 : 0;
}

int svcChangeInfo(CuMixerChangeId change, CuMixerChangeInfo* out)
{
    if (!onUiThread() || !change || !abi::sizeOk(out, kChangeInfoV1)) return 0;
    std::lock_guard<LoaderMutex> lk(g_mhMx);
    void* ptr = g_ids.resolve(change);
    if (!ptr) return 0;
    CuMixerChangeInfo info{};
    if (!readChangeInfoSafe(ptr, info)) return 0;
    abi::copyOut(out, info);
    return 1;
}

int svcResetMergeWindow()
{
    if (!onUiThread() || !g_lastTracker || !g_mh.getProjectData) return 0;
    auto* pd = static_cast<char*>(g_mh.getProjectData(g_lastTracker));
    if (!pd) return 0;
    forgetLastCommit(pd);
    return 1;
}

int svcKeepApart()
{
    if (!onUiThread() || !g_lastTracker) return 0;
    CuMixerTrackerState st{};
    char* pd = nullptr;
    if (!readTrackerStateFrom(g_lastTracker, st, &pd)) return 0;
    if (!st.pendingCount && !st.stagedCount) forgetLastCommit(pd);
    g_keepApart.arm(st.projectToken);
    return 1;
}

size_t svcListPendingKeys(CuMixerCommitCtx* ctx, CuMixerValueKey* out, size_t cap)
{
    if (!onUiThread() || !ctx || ctx->magic != kCommitCtxMagic || !ctx->pd) return 0;
    void* head = nullptr;
    uint64_t sz = 0;
    if (!hooks::safeCopy(ctx->pd + g_mh.offProjPendingHead, &head, sizeof head) ||
        !hooks::safeCopy(ctx->pd + g_mh.offProjPendingSize, &sz, sizeof sz) ||
        !head || sz == 0)
        return 0;
    std::vector<CuMixerValueKey> keys;
    collectTreeKeys(head, sz, keys);
    return fillKeyList(keys, out, cap);
}

size_t svcListStagedKeys(CuMixerCommitCtx* ctx, CuMixerValueKey* out, size_t cap)
{
    if (!onUiThread() || !ctx || ctx->magic != kCommitCtxMagic || !ctx->pd) return 0;
    void* head = nullptr;
    uint64_t sz = 0;
    if (!hooks::safeCopy(ctx->pd + g_mh.offProjStagedHead, &head, sizeof head) ||
        !hooks::safeCopy(ctx->pd + g_mh.offProjStagedSize, &sz, sizeof sz) ||
        !head || sz == 0)
        return 0;
    std::vector<CuMixerValueKey> keys;
    collectTreeKeys(head, sz, keys);
    return fillKeyList(keys, out, cap);
}

int svcProbeKey(const CuMixerValueKey* key, CuMixerKeyStatus* out)
{
    if (!onUiThread() || !key || !abi::sizeOk(out, kKeyStatusV1) || !g_mh.resolveValueKey) return 0;
    CuMixerValueKey k{ key->deviceId, key->tag, 0 };
    abi::copyOut(out, statusOf(k));
    return 1;
}

int svcErasePendingKey(CuMixerCommitCtx* ctx, const CuMixerValueKey* key)
{
    if (!onUiThread() || !ctx || ctx->magic != kCommitCtxMagic || !ctx->pd || !key || !g_mh.erasePendingKey) return 0;
    CuMixerValueKey k{ key->deviceId, key->tag, 0 };
    return g_mh.erasePendingKey(ctx->pd + g_mh.offProjPendingHead, &k) != 0 ? 1 : 0;
}

int svcEraseStagedKey(CuMixerCommitCtx* ctx, const CuMixerValueKey* key)
{
    if (!onUiThread() || !ctx || ctx->magic != kCommitCtxMagic || !ctx->pd || !key) return 0;
    CuMixerValueKey k{ key->deviceId, key->tag, 0 };
    bool erased = false;
    if (g_mh.eraseStagedRange) {
        void* setPtr = ctx->pd + g_mh.offProjStagedHead;
        const auto* head = *reinterpret_cast<const void* const* const*>(setPtr);
        uint64_t sz = *reinterpret_cast<const uint64_t*>(ctx->pd + g_mh.offProjStagedSize);
        if (head && sz > 0) {
            const auto* cur = reinterpret_cast<const void* const*>(head[0]);
            size_t limit = (sz < kMaxPendingNodesToScan) ? static_cast<size_t>(sz) : kMaxPendingNodesToScan;
            for (size_t visited = 0; cur && cur != head && visited < limit; ++visited) {
                const char* node = reinterpret_cast<const char*>(cur);
                if (node[g_mh.offRbNodeIsNil] != 0) break;
                const auto* next = rbNextNode(cur);
                uint64_t nid = *reinterpret_cast<const uint64_t*>(node + g_mh.offRbNodeKey);
                uint32_t ntag = *reinterpret_cast<const uint32_t*>(node + g_mh.offRbNodeKey + 8);
                if (nid == k.deviceId && ntag == k.tag) {
                    const void* range[2] = { cur, next };
                    g_mh.eraseStagedRange(setPtr, range);
                    erased = true;
                    break;
                }
                cur = next;
            }
        }
    }
    if (g_mh.erasePendingKey) {
        if (g_mh.erasePendingKey(ctx->pd + g_mh.offProjBeforeHead, &k)) erased = true;
        if (g_mh.erasePendingKey(ctx->pd + g_mh.offProjAfterHead, &k)) erased = true;
    }
    return erased ? 1 : 0;
}

int svcFlushStaged(CuMixerCommitCtx* ctx, const CuMixerValueKey* firstLiveKey)
{
    if (!onUiThread() || !ctx || ctx->magic != kCommitCtxMagic || !ctx->tracker || !firstLiveKey || !g_mh.commitKey)
        return 0;
    CuMixerValueKey k{ firstLiveKey->deviceId, firstLiveKey->tag, 0 };
    g_mh.commitKey(ctx->tracker, &k);
    return 1;
}

CuMixerChangeId svcPushValueCarrier(CuDeviceId devId, uint32_t paramTag, float paramValue,
                                    const char* anchorTitleUtf8, const char* suffixUtf8,
                                    char* titleOutUtf8, size_t titleOutCap, int* diagOut)
{
    if (diagOut) *diagOut = CU_CAR_OK;
    if (titleOutUtf8 && titleOutCap > 0) titleOutUtf8[0] = '\0';
    if (!onUiThread() || g_shuttingDown.load(std::memory_order_acquire) || !g_mh.ready || !devId || !suffixUtf8)
        return 0;

    CarBuild cb;
    cb.id = devId;
    cb.tag = paramTag;
    cb.value = paramValue;
    if (!sehConstructCarrier(&cb)) {
        if (diagOut) *diagOut = cb.diag;
        // On fault (98) objects may be half built: do not release. On diag != 98 release our action ref if allocated.
        if (cb.diag != CU_CAR_FAULT_CONSTRUCT && cb.action) sehReleaseAction(cb.action);
        return 0;
    }

    std::wstring curTitle;
    cb::safeReadFString(static_cast<const char*>(cb.action) + g_mh.offActionTitle, curTitle);
    std::wstring anchorW = utf8ToUtf16(anchorTitleUtf8 ? anchorTitleUtf8 : "");
    std::wstring suffixW = utf8ToUtf16(suffixUtf8);
    std::u16string title = computeCarrierTitle(curTitle, anchorW, suffixW);

    bool ok = sehFinishCarrier(&cb, title.c_str());
    if (cb.diag == CU_CAR_FAULT_COMMIT) {
        if (diagOut) *diagOut = cb.diag;
        return 0;
    }
    if (!ok) {
        sehReleaseAction(cb.action);
        if (diagOut) *diagOut = cb.diag;
        return 0;
    }

    // R2-L1: insert (id <-> change) right after sehFinishCarrier succeeds and BEFORE sehReleaseAction(cb.action),
    // then confirm id is still live after release (in case Cubase dropped the action on release).
    CuMixerChangeId id = 0;
    {
        std::lock_guard<LoaderMutex> lk(g_mhMx);
        id = g_ids.findOrInsert(cb.change);
    }
    sehReleaseAction(cb.action);
    bool stillLive = false;
    {
        std::lock_guard<LoaderMutex> lk(g_mhMx);
        stillLive = (id != 0 && g_ids.resolve(id) == cb.change);
    }
    if (!stillLive) {
        if (diagOut) *diagOut = CU_CAR_EMPTY_ACTION;
        return 0;
    }

    if (titleOutUtf8 && titleOutCap > 0) abi::copyUtf8Z(titleOutUtf8, titleOutCap, utf16ToUtf8(title));
    if (diagOut) *diagOut = CU_CAR_OK;
    return id;
}

int svcRetitleChange(CuMixerChangeId change, const char* suffixUtf8)
{
    if (!onUiThread() || g_shuttingDown.load(std::memory_order_acquire) || !change || !suffixUtf8) return 0;
    void* ptr = nullptr;
    void* action = nullptr;
    {
        std::lock_guard<LoaderMutex> lk(g_mhMx);
        ptr = g_ids.resolve(change);
        if (!ptr) return 0;
        if (!hooks::safeCopy(static_cast<const char*>(ptr) + g_mh.offChangeAction, &action, sizeof action) || !action)
            return 0;
    }
    char probe[0x18];
    if (!hooks::safeCopy(static_cast<const char*>(action) + g_mh.offActionTitle, probe, sizeof probe)) return 0;
    if (!cb::isTypeOfCached(action, "GDeviceAction")) return 0;

    std::wstring curTitle;
    cb::safeReadFString(static_cast<const char*>(action) + g_mh.offActionTitle, curTitle);
    std::u16string title = computeCarrierTitle(curTitle, std::wstring(), utf8ToUtf16(suffixUtf8));
    return sehSetActionTitle(action, title.c_str()) ? 1 : 0;
}

const CuMixerHistoryApi kTable = {
    CU_MIXER_HISTORY_API_VERSION, (uint32_t)sizeof(CuMixerHistoryApi), 0, 0,
    svcSubscribe,
    svcUnsubscribe,
    svcHostClockSec,
    svcTrackerState,
    svcReadGateValueNormalized,
    svcChangeInfo,
    svcResetMergeWindow,
    svcListPendingKeys,
    svcListStagedKeys,
    svcProbeKey,
    svcErasePendingKey,
    svcEraseStagedKey,
    svcFlushStaged,
    svcPushValueCarrier,
    svcRetitleChange,
    svcKeepApart,
};

const void* initMixerHistory(std::string& whyOut)
{
    if (!sym::trusted()) { whyOut = "symbol map not trusted"; return nullptr; }
    if (!plugins_internal::resolveSharedPrereqs(whyOut)) return nullptr;

    const char* reqSyms[] = {
        "MixerHistory::shouldTrack",
        "MixerHistory::GDeviceChange::initFromInstanceId",
        "MixerHistory::TrackedCallListener::commitIdle",
        "MixerHistory::TrackedCallListener::getProjectData",
        "MixerHistory::TrackedCallListener::resolveValueKey",
        "MixerHistory::TrackedCallListener::erasePendingKey",
        "MixerHistory::TrackedCallListener::eraseStagedRange",
        "MixerHistory::TrackedCallListener::commitKey",
        "MixerHistory::GDeviceChange::doUndo",
        "MixerHistory::GDeviceChange::doRedo",
        "MixerHistory::GDeviceChange::deletingDtor",
        "MixerHistory::GDeviceChange::formatName",
        "VstHistoryHost::instance",
        "Lego::components",
        "ASynthSlot::setFx",
        // Carrier symbols (Step 2 verbatim; redesigned in Step 4)
        "Cubase::allocate",
        "MixerHistory::GDeviceAction::ctor",
        "MixerHistory::GDeviceChange::baseCtor",
        "FString::ctor",
        "MixerHistory::GDeviceChange::initMember68",
        "MixerHistory::GDeviceChange::initMember88",
        "MixerHistory::GDeviceChange::initMemberA8",
        "MixerHistory::GDeviceChange::initMemberC8",
        "MixerHistory::GDeviceChange::initMember108",
        "GAction::append",
        "GAction::setTitle",
        "GAction::commitStep",
        "MixerHistory::GDeviceAction::pushToUndoManager",
    };
    std::string missing;
    if (!sym::allResolved(reqSyms, std::size(reqSyms), missing)) {
        whyOut = "missing symbols: " + missing;
        return nullptr;
    }

    g_mh.legoComponents   = sym::fn<LegoComponentsFn>("Lego::components");
    g_mh.getProjectData   = sym::fn<GetProjectDataFn>("MixerHistory::TrackedCallListener::getProjectData");
    g_mh.resolveValueKey  = sym::fn<ResolveValueKeyFn>("MixerHistory::TrackedCallListener::resolveValueKey");
    g_mh.erasePendingKey  = sym::fn<ErasePendingKeyFn>("MixerHistory::TrackedCallListener::erasePendingKey");
    g_mh.eraseStagedRange = sym::fn<EraseStagedRangeFn>("MixerHistory::TrackedCallListener::eraseStagedRange");
    g_mh.commitKey        = sym::fn<CommitKeyFn>("MixerHistory::TrackedCallListener::commitKey");
    g_mh.vstHistoryHost   = sym::fn<VstHistoryHostFn>("VstHistoryHost::instance");

    g_mh.carAlloc          = sym::fn<AllocFn>("Cubase::allocate");
    g_mh.carActionCtor     = sym::fn<ActionCtorFn>("MixerHistory::GDeviceAction::ctor");
    g_mh.carChangeBaseCtor = sym::fn<MemberInitFn>("MixerHistory::GDeviceChange::baseCtor");
    g_mh.carFstringCtor    = sym::fn<MemberInitFn>("FString::ctor");
    g_mh.carMember68       = sym::fn<MemberInitFn>("MixerHistory::GDeviceChange::initMember68");
    g_mh.carMember88       = sym::fn<MemberInitFn>("MixerHistory::GDeviceChange::initMember88");
    g_mh.carMemberA8       = sym::fn<MemberInitFn>("MixerHistory::GDeviceChange::initMemberA8");
    g_mh.carMemberC8       = sym::fn<MemberInitFn>("MixerHistory::GDeviceChange::initMemberC8");
    g_mh.carMember108      = sym::fn<MemberInitFn>("MixerHistory::GDeviceChange::initMember108");
    g_mh.carAppend         = sym::fn<ActionAppendFn>("GAction::append");
    g_mh.carSetTitle       = sym::fn<ActionSetTitleFn>("GAction::setTitle");
    g_mh.carCommitStep     = sym::fn<ActionCommitFn>("GAction::commitStep");
    g_mh.carPushToUndo     = sym::fn<ActionPushUndoFn>("MixerHistory::GDeviceAction::pushToUndoManager");

    if (!requireOff("FObject.vslot.release", g_mh.vslotRelease, whyOut) ||
        !requireOff("FNode.vslot.getParent", g_mh.vslotGetParent, whyOut) ||
        !requireOff("BindingValue.vslot.isAutomatable", g_mh.vslotIsAutomatable, whyOut) ||
        !requireOff("BindingValue.vslot.isEditing", g_mh.vslotIsEditing, whyOut) ||
        !requireOff("IValue.vslot.getNormalized", g_mh.vslotValueGetNorm, whyOut) ||
        !requireOff("LegoContext.vslot.getTransport", g_mh.vslotContextGetTransp, whyOut) ||
        !requireOff("TGTransport.vslot.getTimeSec", g_mh.vslotTranspGetTimeSec, whyOut) ||
        !requireOff("VstHistoryService.vslot.addState", g_mh.vslotHistAddState, whyOut) ||
        !requireOff("VstHistoryService.vslot.getState", g_mh.vslotHistGetState, whyOut) ||
        !requireOff("VstHistoryState.vslot.asValueState", g_mh.vslotStateAsValue, whyOut) ||
        !requireOff("VstHistoryValueState.vslot.getInstanceId", g_mh.vslotValStateGetInstId, whyOut) ||
        !requireOff("VstHistoryHost.vslot.makeValueState", g_mh.vslotHistMakeValue, whyOut) ||
        !requireOff("TArray.vslot.count", g_mh.vslotTArrayCount, whyOut) ||
        !requireOff("GDeviceChange.vslot.redo", g_mh.vslotChangeRedo, whyOut) ||
        !requireOff("BindingValue.tag", g_mh.offValueTag, whyOut) ||
        !requireOff("BindingValue.ivalue", g_mh.offValueIface, whyOut) ||
        !requireOff("VstParam.tagBase", g_mh.paramTagBase, whyOut) ||
        !requireOff("VstHistoryHost.iface", g_mh.offHistHostIface, whyOut) ||
        !requireOff("VstHistoryHost.stateMgr", g_mh.offHistHostStateMgr, whyOut) ||
        !requireOff("VstHistoryService.vecBegin", g_mh.offStateMgrVecBegin, whyOut) ||
        !requireOff("VstHistoryService.vecEnd", g_mh.offStateMgrVecEnd, whyOut) ||
        !requireOff("Tracker.quietSec", g_mh.offTrackerQuietSec, whyOut) ||
        !requireOff("ProjectData.pendingHead", g_mh.offProjPendingHead, whyOut, /*allowZero=*/true) ||
        !requireOff("ProjectData.pendingSize", g_mh.offProjPendingSize, whyOut) ||
        !requireOff("ProjectData.lastChangeSec", g_mh.offProjLastChangeSec, whyOut) ||
        !requireOff("ProjectData.pendingStruct", g_mh.offProjPendingStruct, whyOut) ||
        !requireOff("ProjectData.lastCommitSec", g_mh.offProjLastCommitSec, whyOut) ||
        !requireOff("ProjectData.beforeHead", g_mh.offProjBeforeHead, whyOut) ||
        !requireOff("ProjectData.afterHead", g_mh.offProjAfterHead, whyOut) ||
        !requireOff("ProjectData.stagedHead", g_mh.offProjStagedHead, whyOut) ||
        !requireOff("ProjectData.stagedSize", g_mh.offProjStagedSize, whyOut) ||
        !requireOff("RbNode.isNil", g_mh.offRbNodeIsNil, whyOut) ||
        !requireOff("RbNode.key", g_mh.offRbNodeKey, whyOut) ||
        !requireOff("GDeviceChange.type", g_mh.offChangeType, whyOut) ||
        !requireOff("GDeviceChange.instanceId", g_mh.offChangeInstanceId, whyOut) ||
        !requireOff("GDeviceChange.tag", g_mh.offChangeTag, whyOut) ||
        !requireOff("GDeviceChange.text", g_mh.offChangeText, whyOut) ||
        !requireOff("GDeviceChange.action", g_mh.offChangeAction, whyOut) ||
        !requireOff("GDeviceChange.channel", g_mh.offChangeChannel, whyOut) ||
        !requireOff("GDeviceChange.undoStateIdx", g_mh.offChangeUndoStateIdx, whyOut) ||
        !requireOff("GDeviceChange.redoStateIdx", g_mh.offChangeRedoStateIdx, whyOut) ||
        !requireOff("GAction.targets", g_mh.offActionChanges, whyOut) ||
        !requireOff("GAction.title", g_mh.offActionTitle, whyOut) ||
        !requireOff("GDeviceAction.size", g_mh.sizeCarAction, whyOut) ||
        !requireOff("GDeviceChange.size", g_mh.sizeCarChange, whyOut) ||
        !requireOff("GDeviceChange.actionTarget", g_mh.offChangeActionTarget, whyOut) ||
        !requireOff("GDeviceChange.beforeValue", g_mh.offChangeBeforeValue, whyOut) ||
        !requireOff("GDeviceChange.afterValue", g_mh.offChangeAfterValue, whyOut) ||
        !requireOff("GDeviceChange.listener", g_mh.offChangeListener, whyOut) ||
        !requireOff("GDeviceChange.weakDevice", g_mh.offChangeWeakDevice, whyOut) ||
        !requireOff("GDeviceChange.weakSlot", g_mh.offChangeWeakSlot, whyOut) ||
        !requireOff("GDeviceChange.weakSlotFolder", g_mh.offChangeWeakSlotFolder, whyOut) ||
        !requireOff("GDeviceChange.weakChannel", g_mh.offChangeWeakChannel, whyOut) ||
        !requireOff("GDeviceChange.weakTarget", g_mh.offChangeWeakTarget, whyOut) ||
        !requireOff("GDeviceChange.weakMidiChannel", g_mh.offChangeWeakMidi, whyOut) ||
        !requireOff("GDeviceChange.weakMidiChannel2", g_mh.offChangeWeakMidi2, whyOut))
        return nullptr;

    const std::vector<std::pair<std::string, uint32_t>> specs = {
        { ".?AVValue@Binding@Steinberg@@", 0 },
        { ".?AVValue@Binding@Steinberg@@", static_cast<uint32_t>(g_mh.offValueIface) },
        { ".?AVContext@Components@Lego@Steinberg@@", 0 },
        { ".?AVTGTransport@Transport@Steinberg@@", 0 },
        { ".?AVVstHistoryServiceDefault@History@Vst@Steinberg@@", 0x10 },
        { ".?AUValueState@History@Vst@Steinberg@@", 0x10 },
        { ".?AUVstHistoryHost@History@Vst@Steinberg@@", static_cast<uint32_t>(g_mh.offHistHostIface) },
        { ".?AVGDeviceChange@MixerHistory@Steinberg@@", 0 },
        { ".?AVGDeviceChange@MixerHistory@Steinberg@@", static_cast<uint32_t>(g_mh.offChangeActionTarget) },
        { ".?AVFString@Steinberg@@", 0 },
    };
    auto vts = hooks::vtablesOf(specs);
    if (!checkVtable(vts[0], g_mh.vslotIsEditing, "Binding::Value", whyOut) ||
        !checkVtable(vts[0], g_mh.vslotIsAutomatable, "Binding::Value", whyOut) ||
        !checkVtable(vts[1], g_mh.vslotValueGetNorm, "Binding::Value+0x10", whyOut) ||
        !checkVtable(vts[2], g_mh.vslotContextGetTransp, "Lego::Components::Context", whyOut) ||
        !checkVtable(vts[3], g_mh.vslotTranspGetTimeSec, "TGTransport", whyOut) ||
        !checkVtable(vts[4], g_mh.vslotHistGetState, "VstHistoryServiceDefault+0x10", whyOut) ||
        !checkVtable(vts[4], g_mh.vslotHistAddState, "VstHistoryServiceDefault+0x10", whyOut) ||
        !checkVtable(vts[5], g_mh.vslotStateAsValue, "ValueState+0x10", whyOut) ||
        !checkVtable(vts[5], g_mh.vslotValStateGetInstId, "ValueState+0x10", whyOut) ||
        !checkVtable(vts[6], g_mh.vslotHistMakeValue, "VstHistoryHost+0x10", whyOut) ||
        !checkVtable(vts[7], g_mh.vslotChangeRedo, "GDeviceChange", whyOut) ||
        !vts[8] ||
        !checkVtable(vts[9], 0, "FString", whyOut))
        return nullptr;

    g_mh.vtChange0  = reinterpret_cast<const void*>(vts[7]);
    g_mh.vtChange10 = reinterpret_cast<const void*>(vts[8]);
    g_mh.vtFString  = reinterpret_cast<const void*>(vts[9]);

    // Single atomic installCoreBatch: 7 hooks + ASynthSlot::setFx if not yet hooked (R2-L3).
    std::vector<hooks::HookSpec> batch = {
        { sym::get("MixerHistory::shouldTrack"),
          reinterpret_cast<void*>(&hkShouldTrack),
          reinterpret_cast<void**>(&g_mh.origShouldTrack),
          "MixerHistory::shouldTrack" },
        { sym::get("MixerHistory::GDeviceChange::initFromInstanceId"),
          reinterpret_cast<void*>(&hkInitFromInstanceId),
          reinterpret_cast<void**>(&g_mh.origInitFromInstId),
          "MixerHistory::GDeviceChange::initFromInstanceId" },
        { sym::get("MixerHistory::TrackedCallListener::commitIdle"),
          reinterpret_cast<void*>(&hkCommitIdle),
          reinterpret_cast<void**>(&g_mh.origCommitIdle),
          "MixerHistory::TrackedCallListener::commitIdle" },
        { sym::get("MixerHistory::GDeviceChange::doUndo"),
          reinterpret_cast<void*>(&hkDoUndo),
          reinterpret_cast<void**>(&g_mh.origDoUndo),
          "MixerHistory::GDeviceChange::doUndo" },
        { sym::get("MixerHistory::GDeviceChange::doRedo"),
          reinterpret_cast<void*>(&hkDoRedo),
          reinterpret_cast<void**>(&g_mh.origDoRedo),
          "MixerHistory::GDeviceChange::doRedo" },
        { sym::get("MixerHistory::GDeviceChange::deletingDtor"),
          reinterpret_cast<void*>(&hkChangeDtor),
          reinterpret_cast<void**>(&g_mh.origChangeDtor),
          "MixerHistory::GDeviceChange::deletingDtor" },
        { sym::get("MixerHistory::GDeviceChange::formatName"),
          reinterpret_cast<void*>(&hkFormatName),
          reinterpret_cast<void**>(&g_mh.origFormatName),
          "MixerHistory::GDeviceChange::formatName" },
    };
    const bool installSetFx = !synth_setfx::hooked();
    if (installSetFx) batch.push_back(synth_setfx::makeHookSpec(sym::get("ASynthSlot::setFx")));

    if (!hooks::installCoreBatch(batch.data(), batch.size(), CU_SVC_MIXER_HISTORY_NAME, /*keepOnExit=*/false)) {
        whyOut = "installCoreBatch failed";
        return nullptr;
    }
    if (installSetFx) synth_setfx::markHooked();

    g_mh.ready = true;
    return &kTable;
}

void onMixerModBeginUnload(const std::string& modId) { g_subs.beginUnload(modId); }
void onMixerModDisconnect(const std::string& modId, bool) { g_subs.disconnect(modId); }

void onMixerBeforeStopMods()
{
    g_shuttingDown.store(true, std::memory_order_release);
    g_subs.beforeStopMods();
}

void onMixerShutdown()
{
    g_shuttingDown.store(true, std::memory_order_release);
    g_subs.beforeStopMods();
    std::lock_guard<LoaderMutex> lk(g_mhMx);
    g_ids.clear();   // keep g_mhMx and g_ids storage alive until OS exit (R2-L2)
}

} // namespace

extern const Desc kMixerHistoryService = {
    CU_SVC_MIXER_HISTORY_NAME,
    CU_MIXER_HISTORY_API_VERSION,
    true,
    initMixerHistory,
    onMixerModDisconnect,
    onMixerBeforeStopMods,
    onMixerShutdown,
    onMixerModBeginUnload,
};

} // namespace cucu::service
