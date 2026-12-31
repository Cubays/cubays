// Core service "cubays.exp.plugins" v1 (sdk/include/cubays/service_plugins.h).
// Plug-in discovery, state snapshot/restore, editor-open status, and load/restart events.
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <cubays/service_plugins.h>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "model.h"
#include "modulated_setting.h"
#include "runtime.h"
#include "service_channel_parts.h"
#include "service_checks.h"
#include "service_logic.h"
#include "service_plugins_internal.h"
#include "service_plugins_logic.h"
#include "service_plugins_print_logic.h"
#include "service_synth_setfx.h"
#include "symbols.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service {

namespace {

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace cucu::service::plugins::logic;

constexpr size_t   kMaxParentHops         = 16;
constexpr size_t   kMaxRackOutputsToScan  = 256;
constexpr uint64_t kActionFlagEditorOpen  = 2;

using InstanceRepoFn   = void*    (__fastcall*)();
using LegoComponentsFn = void*    (__fastcall*)();
using GetOutputChanFn  = void*    (__fastcall*)(void* synthSlot, int32_t outputIndex);
using FindAttributeFn  = void*    (__fastcall*)(const void* attrs, const char* key);
using AttributeIntFn   = int64_t  (__fastcall*)(const void* attr);
using LoadPresetFn     = uint64_t (__fastcall*)(void* effect, void* stream, void* name, void* a4, void* a5);

// Shared Cubase anchors resolved by resolveSharedPrereqs()
struct SharedAnchors {
    bool             checked = false;
    bool             ok = false;
    std::string      why;

    InstanceRepoFn   instanceRepo = nullptr;
    const void*      fobjectIid = nullptr;
    void* const*     vstMixerPtr = nullptr;
    GetOutputChanFn  getOutputChannel = nullptr;
    LegoComponentsFn legoComponents = nullptr;
    uintptr_t        synthSetFxAddr = 0;

    int32_t vslotRelease = -1;
    int32_t vslotGetParent = -1;
    int32_t vslotChildCount = -1;
    int32_t vslotChildAt = -1;
    int32_t vslotSlotDevice = -1;
    int32_t vslotRepoGetInstance = -1;
    int32_t vslotContextGetStudio = -1;
    int32_t vslotStudioFindDevice = -1;
    int32_t vslotInstanceId = -1;

    int32_t offSynthFolder = -1;
    int32_t offAudioUnit = -1;
    int32_t offOutBegin = -1;
    int32_t offOutEnd = -1;
    int32_t offEffectSlotKind = -1;
    int32_t offChannelInserts = -1;
    int32_t slotKindInsert = -1;
};

// Service-specific Cubase anchors resolved by initPlugins()
struct PluginsAnchors {
    FindAttributeFn findAttribute = nullptr;
    AttributeIntFn  attributeInt = nullptr;
    LoadPresetFn    origLoadPreset = nullptr;

    int32_t vslotEffectResync = -1;
    int32_t vslotEffectNotify = -1;
    int32_t msgPresetLoaded = -1;
    int32_t vslotEffectFindValue = -1;
    int32_t vslotIsAutomatable = -1;
    int32_t vslotValueGetNorm = -1;

    int32_t offDeviceAttrs = -1;
    int32_t offNodeName = -1;
    int32_t offEffectPresetName = -1;
    int32_t offStringValueText = -1;
    int32_t offValueIface = -1;
    int32_t paramTagBase = -1;
};

SharedAnchors  g_sh;
PluginsAnchors g_pl;
SubTable&      g_subs = *new SubTable;   // heap-allocated: lives until OS exit

std::string utf16ToUtf8(const std::wstring& w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

bool sehReadEditorOpen(void* dev, bool* open)
{
    __try {
        void* attr = g_pl.findAttribute(static_cast<const char*>(dev) + g_pl.offDeviceAttrs, "ActionFlags");
        *open = attr && (g_pl.attributeInt(attr) & kActionFlagEditorOpen) != 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool readEditorOpen(void* dev)
{
    if (!dev || !g_pl.findAttribute || !g_pl.attributeInt) return false;
    bool open = false;
    return sehReadEditorOpen(dev, &open) && open;
}

std::string deviceClassId(void* dev)
{
    std::wstring w;
    if (!dev || !cb::safeReadFString(static_cast<const char*>(dev) + g_pl.offNodeName, w)) return {};
    return classIdFromNodeName(w);
}

void* presetNameValue(void* dev)
{
    if (!dev) return nullptr;
    void* sv = nullptr;
    if (!hooks::safeCopy(static_cast<const char*>(dev) + g_pl.offEffectPresetName, &sv, sizeof sv) || !sv)
        return nullptr;
    // Verify the FString header inside Binding::StringValue is readable.
    char probe[0x18];
    if (!hooks::safeCopy(static_cast<const char*>(sv) + g_pl.offStringValueText, probe, sizeof probe))
        return nullptr;
    return sv;
}

bool plugInterfaces(void* dev, IComponent*& comp, IEditController*& ec)
{
    comp = nullptr;
    ec = nullptr;
    void* cRaw = nullptr;
    void* eRaw = nullptr;
    if (!cb::safeEffectInterfaces(dev, &cRaw, &eRaw) || !cRaw || !eRaw) return false;
    void* vc = nullptr;
    void* ve = nullptr;
    if (!hooks::safeCopy(cRaw, &vc, sizeof vc) || !vc) return false;
    if (!hooks::safeCopy(eRaw, &ve, sizeof ve) || !ve) return false;
    void* vtProbeC[14];
    void* vtProbeE[8];
    if (!hooks::safeCopy(vc, vtProbeC, sizeof vtProbeC)) return false;
    if (!hooks::safeCopy(ve, vtProbeE, sizeof vtProbeE)) return false;
    comp = static_cast<IComponent*>(cRaw);
    ec = static_cast<IEditController*>(eRaw);
    return true;
}

// IBStream over a byte vector (read / write / seek), matching vsthistory.cpp verbatim.
class MemStream final : public IBStream {
public:
    std::vector<uint8_t> data;
    int64 pos = 0;
    int32 refCnt = 1;

    tresult PLUGIN_API queryInterface(const TUID _iid, void** obj) override
    {
        if (!obj) return kInvalidArgument;
        if (FUnknownPrivate::iidEqual(_iid, INLINE_UID_OF(FUnknown)) ||
            FUnknownPrivate::iidEqual(_iid, INLINE_UID_OF(IBStream))) {
            addRef();
            *obj = static_cast<IBStream*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return static_cast<uint32>(InterlockedIncrement(reinterpret_cast<LONG*>(&refCnt))); }
    uint32 PLUGIN_API release() override { return static_cast<uint32>(InterlockedDecrement(reinterpret_cast<LONG*>(&refCnt))); }

    tresult PLUGIN_API read(void* buffer, int32 numBytes, int32* numBytesRead) override
    {
        if (numBytesRead) *numBytesRead = 0;
        if (!buffer || numBytes < 0) return kInvalidArgument;
        if (pos < 0 || static_cast<size_t>(pos) >= data.size()) return kResultOk;
        size_t n = std::min(data.size() - static_cast<size_t>(pos), static_cast<size_t>(numBytes));
        if (n > 0) std::memcpy(buffer, data.data() + pos, n);
        pos += static_cast<int64>(n);
        if (numBytesRead) *numBytesRead = static_cast<int32>(n);
        return kResultOk;
    }
    tresult PLUGIN_API write(void* buffer, int32 numBytes, int32* numBytesWritten) override
    {
        if (numBytesWritten) *numBytesWritten = 0;
        if (!buffer || numBytes < 0 || pos < 0) return kInvalidArgument;
        size_t endPos = static_cast<size_t>(pos) + static_cast<size_t>(numBytes);
        if (endPos > data.size()) data.resize(endPos);
        if (numBytes > 0) std::memcpy(data.data() + pos, buffer, static_cast<size_t>(numBytes));
        pos = static_cast<int64>(endPos);
        if (numBytesWritten) *numBytesWritten = numBytes;
        return kResultOk;
    }
    tresult PLUGIN_API seek(int64 offset, int32 mode, int64* result) override
    {
        int64 next = pos;
        if (mode == kIBSeekSet) next = offset;
        else if (mode == kIBSeekCur) next = pos + offset;
        else if (mode == kIBSeekEnd) next = static_cast<int64>(data.size()) + offset;
        else return kInvalidArgument;
        if (next < 0) next = 0;
        pos = next;
        if (result) *result = pos;
        return kResultOk;
    }
    tresult PLUGIN_API tell(int64* outPos) override
    {
        if (!outPos) return kInvalidArgument;
        *outPos = pos;
        return kResultOk;
    }
};

// Plain-C SEH wrappers (no C++ objects with destructors inside __try under /EHsc).
bool sehCompGetState(IComponent* c, IBStream* s, int32_t* r)      { __try { *r = c->getState(s); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
bool sehCtrlGetState(IEditController* c, IBStream* s, int32_t* r) { __try { *r = c->getState(s); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
bool sehCompSetState(IComponent* c, IBStream* s, int32_t* r)      { __try { *r = c->setState(s); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
bool sehCtrlSetCompState(IEditController* c, IBStream* s, int32_t* r) { __try { *r = c->setComponentState(s); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
bool sehCtrlSetState(IEditController* c, IBStream* s, int32_t* r) { __try { *r = c->setState(s); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; } }
bool sehResync(void* dev)
{
    __try {
        cb::vcall<uint64_t>(dev, g_pl.vslotEffectResync, static_cast<uint8_t>(1), static_cast<uint8_t>(1), static_cast<uint8_t>(0));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool sehNotifyPreset(void* dev)
{
    __try {
        cb::vcall<void>(dev, g_pl.vslotEffectNotify, g_pl.msgPresetLoaded);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool sehRun(void (*fn)(void*), void* ctx)
{
    __try { fn(ctx); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

struct ParamReadCtx {
    IEditController* ec;
    uint32_t         tagBase;
    std::vector<std::pair<uint32_t, float>>* out;
};
void readParamsImpl(void* p)
{
    auto* c = static_cast<ParamReadCtx*>(p);
    int32 n = c->ec->getParameterCount();
    if (n > 20000) n = 20000;
    c->out->reserve(n > 0 ? static_cast<size_t>(n) : 0);
    for (int32 i = 0; i < n; ++i) {
        ParameterInfo pi{};
        if (c->ec->getParameterInfo(i, pi) != kResultOk) continue;
        c->out->emplace_back(pi.id + c->tagBase, static_cast<float>(c->ec->getParamNormalized(pi.id)));
    }
}

struct PickParamCtx {
    void*            dev;
    IEditController* ec;
    uint32_t         tagBase;
    bool             fromEnd;
    bool             found;
    uint32_t         tag;
    float            normalized;
    wchar_t          title[129];
};
void pickParamImpl(void* p)
{
    auto* c = static_cast<PickParamCtx*>(p);
    int32 n = c->ec->getParameterCount();
    if (n > 20000) n = 20000;
    int32 start = c->fromEnd ? (n - 1) : 0;
    int32 end   = c->fromEnd ? -1 : n;
    int32 step  = c->fromEnd ? -1 : 1;
    for (int32 i = start; i != end; i += step) {
        ParameterInfo pi{};
        if (c->ec->getParameterInfo(i, pi) != kResultOk) continue;
        if (!(pi.flags & ParameterInfo::kCanAutomate) ||
            (pi.flags & (ParameterInfo::kIsReadOnly | ParameterInfo::kIsProgramChange | ParameterInfo::kIsBypass)))
            continue;
        uint32_t tag = pi.id + c->tagBase;
        void* val = cb::vcall<void*>(c->dev, g_pl.vslotEffectFindValue, static_cast<int32_t>(tag));
        if (!val || !cb::vcall<uint8_t>(val, g_pl.vslotIsAutomatable)) continue;
        c->tag = tag;
        size_t k = 0;
        for (; k < 128 && pi.title[k]; ++k) c->title[k] = static_cast<wchar_t>(pi.title[k]);
        c->title[k] = 0;
        c->normalized = cb::vcall<float>(static_cast<char*>(val) + g_pl.offValueIface, g_pl.vslotValueGetNorm);
        c->found = true;
        return;
    }
}

// ---- Pre-orig restartComponent fan-out (invoked from model.cpp, events on the UI thread only) ----
void onModelRestartPre(void* effect, int32_t flags)
{
    plugins_internal::params::onRestart(effect, flags);
    if (!onUiThread() || g_subs.shuttingDown() || g_subs.empty() || !effect) return;
    uint64_t id = 0;
    if (!cb::deviceInstanceId(effect, &id) || !id) return;
    int inSetFx = synth_setfx::anyInSetFx() ? 1 : 0;
    auto copy = g_subs.snapshot();
    for (const auto& s : copy) {
        if (!s.cbs.onRestartComponent || !g_subs.isLive(s.token)) continue;
        callMod(s.owner, "plugins.onRestartComponent", [&] {
            s.cbs.onRestartComponent(s.user, id, flags, inSetFx);
        });
    }
}

// ---- VstCtrlInternalEffect::loadPreset hook ----
__declspec(noinline) uint64_t __fastcall hkLoadPreset(void* effect, void* stream, void* name, void* a4, void* a5)
{
    uint64_t id = 0;
    if (onUiThread() && !g_subs.shuttingDown() && !g_subs.empty() && effect) {
        if (cb::deviceInstanceId(effect, &id) && id != 0) {
            int inSetFx = synth_setfx::anyInSetFx() ? 1 : 0;
            auto copy = g_subs.snapshot();
            for (const auto& s : copy) {
                if (!s.cbs.onLoadPresetBegin || !g_subs.isLive(s.token)) continue;
                callMod(s.owner, "plugins.onLoadPresetBegin", [&] {
                    s.cbs.onLoadPresetBegin(s.user, id, inSetFx);
                });
            }
        }
    }
    // C++ RAII: runs on normal return and C++ exception, skipped on hardware SEH abort (/EHsc).
    struct LoadEndGuard {
        uint64_t id;
        ~LoadEndGuard()
        {
            if (!id || !onUiThread() || g_subs.shuttingDown() || g_subs.empty()) return;
            auto copy = g_subs.snapshot();
            for (const auto& s : copy) {
                if (!s.cbs.onLoadPresetEnd || !g_subs.isLive(s.token)) continue;
                callMod(s.owner, "plugins.onLoadPresetEnd", [&] {
                    s.cbs.onLoadPresetEnd(s.user, id);
                });
            }
        }
    } guard{ id };
    return g_pl.origLoadPreset(effect, stream, name, a4, a5);
}

// ---- Public CuPluginsApi functions ----
int svcExists(CuDeviceId id)
{
    if (!onUiThread() || !id) return 0;
    return plugins_internal::resolveDeviceById(id) != nullptr ? 1 : 0;
}

int svcDescribe(CuDeviceId id, CuPluginDeviceInfo* out)
{
    if (!onUiThread() || !id || !abi::sizeOk(out, kDeviceInfoV1)) return 0;
    void* dev = plugins_internal::resolveDeviceById(id);
    if (!dev || !cb::isTypeOfCached(dev, "VstCtrlEffect")) return 0;
    int rackActive = 0;
    int kind = plugins_internal::classifyDevice(dev, &rackActive);
    CuPluginDeviceInfo info{};
    info.kind = kind;
    info.rackOutputActive = rackActive;
    info.editorOpen = readEditorOpen(dev) ? 1 : 0;
    std::string cls = deviceClassId(dev);
    size_t n = std::min(cls.size(), sizeof(info.classId) - 1);
    std::memcpy(info.classId, cls.data(), n);
    info.classId[n] = '\0';
    abi::copyOut(out, info);
    return 1;
}

size_t svcList(uint32_t filterFlags, CuPluginListEntry* out, size_t cap)
{
    if (!onUiThread() || filterFlags == 0) return 0;
    std::vector<CuPluginListEntry> matched;

    const bool wantTrack  = (filterFlags & CU_PLIST_TRACK_INSTRUMENTS) != 0;
    const bool wantRack   = (filterFlags & (CU_PLIST_RACK_INSTRUMENTS | CU_PLIST_UNBOUND_RACK)) != 0;
    const bool wantInsert = (filterFlags & CU_PLIST_OPEN_INSERTS) != 0;

    if (wantTrack || wantInsert) {
        void* channels = plugins_internal::activeMixerChannelsNode();
        if (channels) {
            int32_t n = cb::vcall<int32_t>(channels, g_sh.vslotChildCount);
            if (n > 4096) n = 4096;
            for (int32_t i = 0; i < n; ++i) {
                void* ch = cb::vcall<void*>(channels, g_sh.vslotChildAt, i);
                if (!ch) continue;
                if (wantTrack && cb::isTypeOfCached(ch, "VstInstrumentChannel")) {
                    int32_t m = cb::vcall<int32_t>(ch, g_sh.vslotChildCount);
                    if (m > 64) m = 64;
                    for (int32_t j = 0; j < m; ++j) {
                        void* slot = cb::vcall<void*>(ch, g_sh.vslotChildAt, j);
                        if (!slot || !cb::isTypeOfCached(slot, "ASynthSlot")) continue;
                        void* dev = cb::vcall<void*>(slot, g_sh.vslotSlotDevice);
                        if (!dev) continue;
                        int rackActive = 0;
                        int kind = plugins_internal::classifyDevice(dev, &rackActive, channels);
                        if (!listFilterMatches(filterFlags, static_cast<CuPluginDeviceKind>(kind), rackActive != 0, false)) continue;
                        uint64_t id = 0;
                        if (cb::deviceInstanceId(dev, &id) && id)
                            matched.push_back({ id, kind, rackActive });
                    }
                }
                if (wantInsert && cb::isTypeOfCached(ch, "VSTChannel")) {
                    void* folder = nullptr;
                    if (!hooks::safeCopy(static_cast<const char*>(ch) + g_sh.offChannelInserts, &folder, sizeof folder) ||
                        !folder || !cb::isTypeOfCached(folder, "ASlotFolder"))
                        continue;
                    int32_t m = cb::vcall<int32_t>(folder, g_sh.vslotChildCount);
                    if (m > 32) m = 32;
                    for (int32_t j = 0; j < m; ++j) {
                        void* slot = cb::vcall<void*>(folder, g_sh.vslotChildAt, j);
                        if (!slot || !cb::isTypeOfCached(slot, "APluginSlot")) continue;
                        void* dev = cb::vcall<void*>(slot, g_sh.vslotSlotDevice);
                        if (!dev) continue;
                        int rackActive = 0;
                        int kind = plugins_internal::classifyDevice(dev, &rackActive, channels);
                        if (kind != CU_PDEV_INSERT || !readEditorOpen(dev)) continue;
                        if (!listFilterMatches(filterFlags, CU_PDEV_INSERT, false, true)) continue;
                        uint64_t id = 0;
                        if (cb::deviceInstanceId(dev, &id) && id)
                            matched.push_back({ id, CU_PDEV_INSERT, 0 });
                    }
                }
            }
        }
    }

    if (wantRack) {
        if (void* rack = plugins_internal::rackSynthFolder()) {
            int32_t n = cb::vcall<int32_t>(rack, g_sh.vslotChildCount);
            if (n > 256) n = 256;
            for (int32_t i = 0; i < n; ++i) {
                void* slot = cb::vcall<void*>(rack, g_sh.vslotChildAt, i);
                if (!slot || !cb::isTypeOfCached(slot, "ASynthSlot")) continue;
                void* dev = cb::vcall<void*>(slot, g_sh.vslotSlotDevice);
                if (!dev) continue;
                int rackActive = 0;
                int kind = plugins_internal::classifyDevice(dev, &rackActive);
                if (!listFilterMatches(filterFlags, static_cast<CuPluginDeviceKind>(kind), rackActive != 0, false)) continue;
                uint64_t id = 0;
                if (cb::deviceInstanceId(dev, &id) && id)
                    matched.push_back({ id, kind, rackActive });
            }
        }
    }

    return fillListEntries(matched, out, cap);
}

int svcEditorOpen(CuDeviceId id)
{
    if (!onUiThread() || !id) return 0;
    void* dev = plugins_internal::resolveDeviceById(id);
    return (dev && readEditorOpen(dev)) ? 1 : 0;
}

CuDeviceId svcDeviceIdOfInsert(CuInsert ins)
{
    if (!onUiThread() || !ins) return 0;
    void* eff = nullptr;
    if (!model::resolveInsert(ins, nullptr, &eff) || !eff) return 0;
    uint64_t id = 0;
    return cb::deviceInstanceId(eff, &id) ? id : 0;
}

uint32_t svcParamTagBase()
{
    return static_cast<uint32_t>(g_pl.paramTagBase);
}

int svcInSynthSetFx()
{
    return synth_setfx::anyInSetFx() ? 1 : 0;
}

// Both halves of the plug-in's state as it saves them, and the milliseconds that took.
int readStates(IComponent* comp, IEditController* ec, MemStream& cs, MemStream& es, double& readMs)
{
    int32_t r1 = -1, r2 = -1;
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    bool ok1 = sehCompGetState(comp, &cs, &r1);
    if (!ok1) return CU_PSTATE_FAULT;
    if (r1 != kResultOk) return CU_PSTATE_FAILED;
    if (!sehCtrlGetState(ec, &es, &r2) || r2 != kResultOk) es.data.clear();
    QueryPerformanceCounter(&t1);
    readMs = (f.QuadPart > 0) ? (1000.0 * double(t1.QuadPart - t0.QuadPart) / double(f.QuadPart)) : 0.0;
    return CU_PSTATE_OK;
}

// The preset Cubase loaded last into the device. False: the text cannot be read.
bool cubasePresetName(void* dev, std::string& utf8)
{
    std::wstring w;
    void* sv = presetNameValue(dev);
    if (!sv || !cb::safeReadFString(static_cast<const char*>(sv) + g_pl.offStringValueText, w)) return false;
    utf8 = utf16ToUtf8(w);
    return true;
}

int svcReadState(CuDeviceId id, size_t maxBytes, CuPluginStateSinkFn onState, void* user, CuPluginStateMeta* metaOut)
{
    if (!onUiThread() || !id || !onState) return CU_PSTATE_FAILED;
    void* dev = plugins_internal::resolveDeviceById(id);
    IComponent* comp = nullptr;
    IEditController* ec = nullptr;
    if (!dev || !plugInterfaces(dev, comp, ec)) return CU_PSTATE_NO_DEVICE;

    MemStream cs, es;
    double readMs = 0;
    if (int r = readStates(comp, ec, cs, es, readMs)) return r;
    size_t total = cs.data.size() + es.data.size();
    if (abi::sizeOk(metaOut, kStateMetaV1)) {
        CuPluginStateMeta meta{};
        meta.compSize = cs.data.size();
        meta.ctrlSize = es.data.size();
        meta.readMs = readMs;
        abi::copyOut(metaOut, meta);
    }
    if (checkReadStateSize(total, maxBytes) == CU_PSTATE_TOO_BIG) return CU_PSTATE_TOO_BIG;

    std::string cls = deviceClassId(dev);
    std::string presetUtf8;
    const uint32_t hasPreset = cubasePresetName(dev, presetUtf8) ? 1 : 0;

    CuPluginStateView view{};
    view.structSize = sizeof(CuPluginStateView);
    view.hasPresetName = hasPreset;
    view.compData = cs.data.empty() ? nullptr : cs.data.data();
    view.compSize = cs.data.size();
    view.ctrlData = es.data.empty() ? nullptr : es.data.data();
    view.ctrlSize = es.data.size();
    view.presetNameUtf8 = hasPreset ? presetUtf8.c_str() : nullptr;
    view.instanceToken = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(comp));
    size_t cn = std::min(cls.size(), sizeof(view.classId) - 1);
    std::memcpy(view.classId, cls.data(), cn);
    view.classId[cn] = '\0';
    view.readMs = readMs;

    int sinkRc = onState(user, &view);
    return sinkRc == 0 ? CU_PSTATE_OK : CU_PSTATE_REJECTED;
}

LastPrints g_lastPrints;   // UI thread

int svcStatePrint(CuDeviceId id, size_t maxBytes, CuPluginPrint* out)
{
    if (!onUiThread() || !id || !abi::sizeOk(out, kPrintV1)) return CU_PSTATE_FAILED;
    void* dev = plugins_internal::resolveDeviceById(id);
    IComponent* comp = nullptr;
    IEditController* ec = nullptr;
    if (!dev || !plugInterfaces(dev, comp, ec)) return CU_PSTATE_NO_DEVICE;

    MemStream cs, es;
    CuPluginPrint print{};
    if (int r = readStates(comp, ec, cs, es, print.readMs)) return r;
    print.compSize = cs.data.size();
    print.ctrlSize = es.data.size();
    const int status = checkReadStateSize(cs.data.size() + es.data.size(), maxBytes);
    std::string name;
    if (status == CU_PSTATE_OK) {
        print.print = statePrintOf(cs.data.data(), cs.data.size(), es.data.data(), es.data.size());
        const bool unstable = g_lastPrints.unstable(id, print.print, [&]() -> uint64_t {
            MemStream c, e;
            double ms = 0;
            return readStates(comp, ec, c, e, ms) == CU_PSTATE_OK ? statePrintOf(c.data.data(), c.data.size(), e.data.data(), e.data.size()) : 0;
        });
        if (unstable) print.flags |= CU_PPRINT_UNSTABLE;
        const auto text = [](const MemStream& s) { return std::string_view(reinterpret_cast<const char*>(s.data.data()), s.data.size()); };
        if (presetInState(text(cs), text(es), name)) print.presetSource = CU_PPRESET_PLUGIN;
    }
    if (!print.presetSource && cubasePresetName(dev, name) && !name.empty()) print.presetSource = CU_PPRESET_CUBASE;
    if (print.presetSource) abi::copyUtf8Z(print.presetNameUtf8, sizeof print.presetNameUtf8, name);
    abi::copyOut(out, print);
    return status;
}

int svcWriteState(CuDeviceId id, const CuPluginStateView* stateIn,
                  CuPluginParamFn onRestoredParam, void* paramUser, double* msOut)
{
    if (msOut) *msOut = 0.0;
    CuPluginStateView state{};
    if (!onUiThread() || !id || !abi::copyIn(stateIn, kStateViewV1, state)) return CU_PSTATE_FAILED;
    if (state.compSize > 0 && !state.compData) return CU_PSTATE_FAILED;
    if (state.ctrlSize > 0 && !state.ctrlData) return CU_PSTATE_FAILED;

    void* dev = plugins_internal::resolveDeviceById(id);
    IComponent* comp = nullptr;
    IEditController* ec = nullptr;
    if (!dev || !plugInterfaces(dev, comp, ec)) return CU_PSTATE_NO_DEVICE;

    uint64_t actualToken = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(comp));
    if (!writeStateMatchesTarget(state.instanceToken, state.classId, actualToken, deviceClassId(dev)))
        return CU_PSTATE_MISMATCH;

    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);

    MemStream s1;
    if (state.compSize > 0) {
        const auto* p = static_cast<const uint8_t*>(state.compData);
        s1.data.assign(p, p + state.compSize);
    }
    int32_t r = -1;
    if (!sehCompSetState(comp, &s1, &r)) return CU_PSTATE_FAULT;
    if (r != kResultOk) return CU_PSTATE_FAILED;

    MemStream s2;
    if (state.compSize > 0) {
        const auto* p = static_cast<const uint8_t*>(state.compData);
        s2.data.assign(p, p + state.compSize);
    }
    sehCtrlSetCompState(ec, &s2, &r);

    if (state.ctrlSize > 0) {
        MemStream s3;
        const auto* p = static_cast<const uint8_t*>(state.ctrlData);
        s3.data.assign(p, p + state.ctrlSize);
        sehCtrlSetState(ec, &s3, &r);
    }

    sehResync(dev);

    if (state.hasPresetName) {
        if (void* sv = presetNameValue(dev)) {
            std::wstring curW;
            if (cb::safeReadFString(static_cast<const char*>(sv) + g_pl.offStringValueText, curW)) {
                std::string curUtf8 = utf16ToUtf8(curW);
                std::string wantUtf8 = state.presetNameUtf8 ? state.presetNameUtf8 : "";
                if (curUtf8 != wantUtf8) {
                    cb::valueSetString(sv, wantUtf8);
                    sehNotifyPreset(dev);
                }
            }
        }
    }

    // Buffer restored parameter values inside SEH; discard on fault while still returning CU_PSTATE_OK.
    std::vector<std::pair<uint32_t, float>> restored;
    if (onRestoredParam) {
        ParamReadCtx ctx{ ec, static_cast<uint32_t>(g_pl.paramTagBase), &restored };
        if (!sehRun(readParamsImpl, &ctx)) restored.clear();
    }

    QueryPerformanceCounter(&t1);
    if (msOut) *msOut = (f.QuadPart > 0) ? (1000.0 * double(t1.QuadPart - t0.QuadPart) / double(f.QuadPart)) : 0.0;

    if (onRestoredParam) {
        for (const auto& kv : restored)
            onRestoredParam(paramUser, kv.first, kv.second);
    }
    return CU_PSTATE_OK;
}

int svcPickAutomatableParam(CuDeviceId id, int fromEnd, CuPluginParamInfo* out)
{
    if (!onUiThread() || !id || !abi::sizeOk(out, kParamInfoV1)) return 0;
    void* dev = plugins_internal::resolveDeviceById(id);
    IComponent* comp = nullptr;
    IEditController* ec = nullptr;
    if (!dev || !plugInterfaces(dev, comp, ec)) return 0;
    PickParamCtx ctx{ dev, ec, static_cast<uint32_t>(g_pl.paramTagBase), fromEnd != 0, false, 0, 0.f, {} };
    if (!sehRun(pickParamImpl, &ctx) || !ctx.found) return 0;
    CuPluginParamInfo info{};
    info.tag = ctx.tag;
    info.normalized = ctx.normalized;
    abi::copyUtf8Z(info.titleUtf8, sizeof info.titleUtf8, utf16ToUtf8(ctx.title));
    abi::copyOut(out, info);
    return 1;
}

int svcSubscribeEvents(const CuHost* self, const CuPluginEventCallbacks* cbs, void* user)
{
    CuPluginEventCallbacks copy{};
    if (!onUiThread() || !abi::copyIn(cbs, kEventCallbacksV1, copy)) return 0;
    std::string owner;
    if (!liveHostId(self, owner)) return 0;
    return g_subs.subscribe(owner, copy, user);
}

void svcUnsubscribeEvents(const CuHost* self, int token)
{
    if (!onUiThread() || token <= 0) return;
    std::string owner;
    if (!liveHostId(self, owner)) return;
    g_subs.unsubscribe(owner, token);
}

const CuPluginsApi kTable = {
    CU_PLUGINS_API_VERSION, (uint32_t)sizeof(CuPluginsApi), 0, 0,
    svcExists,
    svcDescribe,
    svcList,
    svcEditorOpen,
    svcDeviceIdOfInsert,
    svcParamTagBase,
    svcInSynthSetFx,
    svcReadState,
    svcWriteState,
    svcPickAutomatableParam,
    svcSubscribeEvents,
    svcUnsubscribeEvents,
    plugins_internal::params::instrumentOfTrack,
    plugins_internal::params::trackOfDevice,
    plugins_internal::params::deviceName,
    plugins_internal::params::paramCount,
    plugins_internal::params::paramInfo,
    plugins_internal::params::paramGeneration,
    plugins_internal::params::paramGet,
    plugins_internal::params::paramToText,
    plugins_internal::params::paramFromText,
    plugins_internal::params::paramModulated,
    plugins_internal::params::automationState,
    plugins_internal::params::paramBeginEdit,
    plugins_internal::params::paramPerformEdit,
    plugins_internal::params::paramEndEdit,
    plugins_internal::params::paramHostValue,
    svcStatePrint,
    plugins_internal::params::paramByName,
    plugins_internal::params::paramToPlain,
    plugins_internal::params::paramFromPlain,
};

const void* initPlugins(std::string& whyOut)
{
    if (!sym::trusted()) { whyOut = "symbol map not trusted"; return nullptr; }
    if (!model::restartHooked()) { whyOut = "model restartComponent hook not installed"; return nullptr; }
    if (!plugins_internal::resolveSharedPrereqs(whyOut)) return nullptr;

    // Required symbols specific to cubays.exp.plugins
    const char* reqSyms[] = {
        "FAttributes::find",
        "FAttribute::getInt",
        "Binding::StringValue::setString",
        "VstCtrlInternalEffect::loadPreset",
    };
    std::string missing;
    if (!sym::allResolved(reqSyms, std::size(reqSyms), missing)) {
        whyOut = "missing symbols: " + missing;
        return nullptr;
    }

    g_pl.findAttribute = sym::fn<FindAttributeFn>("FAttributes::find");
    g_pl.attributeInt  = sym::fn<AttributeIntFn>("FAttribute::getInt");
    uintptr_t loadPresetAddr = sym::get("VstCtrlInternalEffect::loadPreset");

    if (!requireOff("Effect.vslot.resync", g_pl.vslotEffectResync, whyOut) ||
        !requireOff("FObject.vslot.changed", g_pl.vslotEffectNotify, whyOut) ||
        !requireOff("Effect.msg.presetLoaded", g_pl.msgPresetLoaded, whyOut) ||
        !requireOff("PDeviceNode.vslot.getValueByTag", g_pl.vslotEffectFindValue, whyOut) ||
        !requireOff("BindingValue.vslot.isAutomatable", g_pl.vslotIsAutomatable, whyOut) ||
        !requireOff("IValue.vslot.getNormalized", g_pl.vslotValueGetNorm, whyOut) ||
        !requireOff("PDeviceNode.attrs", g_pl.offDeviceAttrs, whyOut) ||
        !requireOff("MDataNode.name", g_pl.offNodeName, whyOut) ||
        !requireOff("Effect.presetName", g_pl.offEffectPresetName, whyOut) ||
        !requireOff("StringValue.text", g_pl.offStringValueText, whyOut) ||
        !requireOff("BindingValue.ivalue", g_pl.offValueIface, whyOut) ||
        !requireOff("VstParam.tagBase", g_pl.paramTagBase, whyOut))
        return nullptr;

    // Check Effect interface offsets used by cb::safeEffectInterfaces & cb::safeReadFString
    int32_t dummy = -1;
    if (!requireOff("Effect.compHost", dummy, whyOut) ||
        !requireOff("Effect.editControllerHost", dummy, whyOut) ||
        !requireOff("VstEditController.controller", dummy, whyOut) ||
        !requireOff("FString.buffer", dummy, whyOut) ||
        !requireOff("FString.flags", dummy, whyOut))
        return nullptr;

    // RTTI vtable slot checks specific to cubays.exp.plugins
    const std::vector<std::pair<std::string, uint32_t>> specs = {
        { ".?AVVstCtrlInternalEffect@Steinberg@@", 0 },
        { ".?AVValue@Binding@Steinberg@@", 0 },
        { ".?AVValue@Binding@Steinberg@@", static_cast<uint32_t>(g_pl.offValueIface) },
    };
    auto vts = hooks::vtablesOf(specs);
    if (!checkVtable(vts[0], g_pl.vslotEffectResync, "VstCtrlInternalEffect", whyOut) ||
        !checkVtable(vts[0], g_pl.vslotEffectFindValue, "VstCtrlInternalEffect", whyOut) ||
        !checkVtable(vts[0], g_pl.vslotEffectNotify, "VstCtrlInternalEffect", whyOut) ||
        !checkVtable(vts[1], g_pl.vslotIsAutomatable, "Binding::Value", whyOut) ||
        !checkVtable(vts[2], g_pl.vslotValueGetNorm, "Binding::Value+0x10", whyOut))
        return nullptr;

    // Single atomic installCoreBatch: loadPreset + ASynthSlot::setFx (if not yet hooked, R2-L3).
    std::vector<hooks::HookSpec> batch;
    batch.push_back({ loadPresetAddr, reinterpret_cast<void*>(&hkLoadPreset),
                      reinterpret_cast<void**>(&g_pl.origLoadPreset), "VstCtrlInternalEffect::loadPreset" });
    const bool installSetFx = !synth_setfx::hooked();
    if (installSetFx) batch.push_back(synth_setfx::makeHookSpec(g_sh.synthSetFxAddr));

    if (!hooks::installCoreBatch(batch.data(), batch.size(), CU_SVC_PLUGINS_NAME, /*keepOnExit=*/false)) {
        whyOut = "installCoreBatch failed";
        return nullptr;
    }
    if (installSetFx) synth_setfx::markHooked();

    model::setRestartPreListener(&onModelRestartPre);
    return &kTable;
}

void onPluginsModBeginUnload(const std::string& modId) { g_subs.beginUnload(modId); }
void onPluginsModDisconnect(const std::string& modId, bool)
{
    g_subs.disconnect(modId);
    plugins_internal::params::endEditsOf(modId);   // after CubaysModExit: what the mod did not end itself
}
void onPluginsBeforeStopMods()
{
    model::setRestartPreListener(nullptr);
    g_subs.beforeStopMods();
}
void onPluginsShutdown()
{
    model::setRestartPreListener(nullptr);
    g_subs.beforeStopMods();
    plugins_internal::params::endAllEdits();
    plugins_internal::eq_wake::stop();
    modulated_setting::stop();
}

} // namespace

namespace plugins_internal {

bool rewriteProcessorState(void* dev)
{
    IComponent* comp = nullptr;
    IEditController* ec = nullptr;
    MemStream s;
    int32_t r = -1;
    if (!plugInterfaces(dev, comp, ec) || !sehCompGetState(comp, &s, &r) || r != kResultOk || s.data.empty()) return false;
    s.pos = 0;
    return sehCompSetState(comp, &s, &r) && r == kResultOk;
}

bool resolveSharedPrereqs(std::string& whyOut)
{
    if (g_sh.checked) {
        if (!g_sh.ok) whyOut = g_sh.why;
        return g_sh.ok;
    }
    g_sh.checked = true;
    g_sh.ok = false;

    const char* reqSyms[] = {
        "ChangeFollower::instanceRepository",
        "FObject::iid",
        "gVstMixer",
        "ASynthSlot::getOutputChannel",
        "ASynthSlot::setFx",
        "Lego::components",
    };
    std::string missing;
    if (!sym::allResolved(reqSyms, std::size(reqSyms), missing)) {
        g_sh.why = "missing shared symbols: " + missing;
        whyOut = g_sh.why;
        return false;
    }

    g_sh.instanceRepo     = sym::fn<InstanceRepoFn>("ChangeFollower::instanceRepository");
    g_sh.fobjectIid       = reinterpret_cast<const void*>(sym::get("FObject::iid"));
    g_sh.vstMixerPtr      = reinterpret_cast<void* const*>(sym::get("gVstMixer"));
    g_sh.getOutputChannel = sym::fn<GetOutputChanFn>("ASynthSlot::getOutputChannel");
    g_sh.legoComponents   = sym::fn<LegoComponentsFn>("Lego::components");
    g_sh.synthSetFxAddr   = sym::get("ASynthSlot::setFx");

    if (!requireOff("FObject.vslot.release", g_sh.vslotRelease, g_sh.why) ||
        !requireOff("FNode.vslot.getParent", g_sh.vslotGetParent, g_sh.why) ||
        !requireOff("FNode.vslot.countChildren", g_sh.vslotChildCount, g_sh.why) ||
        !requireOff("FNode.vslot.getChild", g_sh.vslotChildAt, g_sh.why) ||
        !requireOff("APluginSlot.vslot.getDevice", g_sh.vslotSlotDevice, g_sh.why) ||
        !requireOff("InstanceRepo.vslot.getInstance", g_sh.vslotRepoGetInstance, g_sh.why) ||
        !requireOff("LegoContext.vslot.getStudio", g_sh.vslotContextGetStudio, g_sh.why) ||
        !requireOff("PStudio.vslot.findDevice", g_sh.vslotStudioFindDevice, g_sh.why) ||
        !requireOff("Instance.vslot.id", g_sh.vslotInstanceId, g_sh.why) ||
        !requireOff("VSTMixerDevice.synthFolder", g_sh.offSynthFolder, g_sh.why) ||
        !requireOff("ASynthSlot.audioUnit", g_sh.offAudioUnit, g_sh.why) ||
        !requireOff("AudioUnit.outputsBegin", g_sh.offOutBegin, g_sh.why) ||
        !requireOff("AudioUnit.outputsEnd", g_sh.offOutEnd, g_sh.why) ||
        !requireOff("Effect.slotKind", g_sh.offEffectSlotKind, g_sh.why) ||
        !requireOff("VSTChannel.inserts", g_sh.offChannelInserts, g_sh.why) ||
        !requireOff("Effect.slotKind.insert", g_sh.slotKindInsert, g_sh.why)) {
        whyOut = g_sh.why;
        return false;
    }

    int32_t effInstOff = -1;
    if (!requireOff("Effect.instance", effInstOff, g_sh.why)) { whyOut = g_sh.why; return false; }

    const std::vector<std::pair<std::string, uint32_t>> specs = {
        { ".?AVVstCtrlEffect@Steinberg@@", 0 },
        { ".?AVASynthSlot@Steinberg@@", 0 },
        { ".?AVAPluginSlot@Steinberg@@", 0 },
        { ".?AVASlotFolder@Steinberg@@", 0 },
        { ".?AVPDeviceNode@Steinberg@@", 0 },
        { ".?AVPDeviceNode@Steinberg@@", static_cast<uint32_t>(effInstOff) },
        { ".?AVVstInstrumentChannel@Steinberg@@", 0 },
        { ".?AVVSTChannel@Steinberg@@", 0 },
        { ".?AVVSTSynthChannel@Steinberg@@", 0 },
        { ".?AVVSTSynthChannel@Steinberg@@", static_cast<uint32_t>(effInstOff) },
        { ".?AUInstanceRepository@ChangeFollower@Steinberg@@", 0x10 },
        { ".?AVContext@Components@Lego@Steinberg@@", 0 },
        { ".?AVPStudio@Steinberg@@", 0 },
    };
    auto vts = hooks::vtablesOf(specs);
    if (!checkVtable(vts[0], g_sh.vslotGetParent, "VstCtrlEffect", g_sh.why) ||
        !checkVtable(vts[1], g_sh.vslotSlotDevice, "ASynthSlot", g_sh.why) ||
        !checkVtable(vts[2], g_sh.vslotSlotDevice, "APluginSlot", g_sh.why) ||
        !checkVtable(vts[3], g_sh.vslotChildAt, "ASlotFolder", g_sh.why) ||
        !checkVtable(vts[4], g_sh.vslotGetParent, "PDeviceNode", g_sh.why) ||
        !checkVtable(vts[5], g_sh.vslotInstanceId, "PDeviceNode+0x50", g_sh.why) ||
        !checkVtable(vts[6], g_sh.vslotChildAt, "VstInstrumentChannel", g_sh.why) ||
        !checkVtable(vts[7], g_sh.vslotChildAt, "VSTChannel", g_sh.why) ||
        !checkVtable(vts[8], g_sh.vslotGetParent, "VSTSynthChannel", g_sh.why) ||
        !checkVtable(vts[9], g_sh.vslotInstanceId, "VSTSynthChannel+0x50", g_sh.why) ||
        !checkVtable(vts[10], g_sh.vslotRepoGetInstance, "InstanceRepository+0x10", g_sh.why) ||
        !checkVtable(vts[11], g_sh.vslotContextGetStudio, "Lego::Components::Context", g_sh.why) ||
        !checkVtable(vts[12], g_sh.vslotStudioFindDevice, "PStudio", g_sh.why)) {
        whyOut = g_sh.why;
        return false;
    }

    g_sh.ok = true;
    std::string none;
    channel_parts::resolve(none);   // without it the devices of the channel strip have no kind; the rest works
    return true;
}

void* activeMixerChannelsNode()
{
    if (!g_sh.ok || !g_sh.legoComponents) return nullptr;
    void* ctx = g_sh.legoComponents();
    if (!ctx) return nullptr;
    void* studio = cb::vcall<void*>(ctx, g_sh.vslotContextGetStudio);
    if (!studio) return nullptr;
    return cb::vcall<void*>(studio, g_sh.vslotStudioFindDevice, "VST Mixer\\Channels");
}

void* rackSynthFolder()
{
    if (!g_sh.ok || !g_sh.vstMixerPtr) return nullptr;
    void* mixer = *g_sh.vstMixerPtr;
    if (!mixer) return nullptr;
    void* folder = nullptr;
    if (!hooks::safeCopy(static_cast<const char*>(mixer) + g_sh.offSynthFolder, &folder, sizeof folder))
        return nullptr;
    return folder;
}

void* findActiveRackOutputChannel(void* synthSlot, void* only)
{
    if (!g_sh.ok || !synthSlot || !g_sh.getOutputChannel) return nullptr;
    void* audioUnit = nullptr;
    if (!hooks::safeCopy(static_cast<const char*>(synthSlot) + g_sh.offAudioUnit, &audioUnit, sizeof audioUnit) || !audioUnit)
        return nullptr;
    uintptr_t begin = 0, end = 0;
    if (!hooks::safeCopy(static_cast<const char*>(audioUnit) + g_sh.offOutBegin, &begin, sizeof begin) ||
        !hooks::safeCopy(static_cast<const char*>(audioUnit) + g_sh.offOutEnd, &end, sizeof end) ||
        end <= begin)
        return nullptr;
    size_t count = (end - begin) / sizeof(void*);
    if (count > kMaxRackOutputsToScan) count = kMaxRackOutputsToScan;
    for (size_t i = 0; i < count; ++i) {
        void* ch = g_sh.getOutputChannel(synthSlot, static_cast<int32_t>(i));
        if (ch && (!only || ch == only) && cb::isTypeOfCached(ch, "PMixerChannel"))
            return ch;
    }
    return nullptr;
}

// The plug-in of a Sampler Track that came back with Undo or Redo while the Sampler Control showed it says its old id, but Cubase's
// list has lost it; most likely the view lets go of the plug-in that went only later, and that one takes the entry they share with it.
// So a track that is there is asked for its own plug-in. One that is really gone is in no channel.
static void* instrumentWithId(uint64_t instanceId)
{
    void* channels = activeMixerChannelsNode();
    if (!channels) return nullptr;
    const int32_t n = std::min(cb::vcall<int32_t>(channels, g_sh.vslotChildCount), 4096);
    return withOwnId(n, instanceId, [&](int32_t i) -> void* {
        void* ch = cb::vcall<void*>(channels, g_sh.vslotChildAt, i);
        return ch && cb::isTypeOfCached(ch, "VstInstrumentChannel") ? instrumentOfChannel(ch) : nullptr;
    }, [](void* dev, uint64_t* id) { return cb::deviceInstanceId(dev, id); });
}

void* resolveDeviceById(uint64_t instanceId)
{
    if (!g_sh.ok || !instanceId || !g_sh.instanceRepo || !g_sh.fobjectIid) return nullptr;
    void* repo = g_sh.instanceRepo();
    if (!repo) return nullptr;
    void* inst = cb::vcall<void*>(repo, g_sh.vslotRepoGetInstance, instanceId);
    if (!inst) return instrumentWithId(instanceId);
    void* obj = nullptr;
    cb::vcall<int32_t>(inst, 0, g_sh.fobjectIid, &obj);   // COM FUnknown::queryInterface (slot 0)
    if (!obj) return nullptr;
    if (cb::vcall<uint32_t>(obj, g_sh.vslotRelease) == 0)
        return nullptr;
    return obj;
}

bool isUnderNode(void* node, void* ancestor)
{
    if (!g_sh.ok || !node || !ancestor) return false;
    void* cur = node;
    for (size_t hop = 0; hop < kMaxParentHops && cur; ++hop) {
        if (cur == ancestor) return true;
        cur = cb::vcall<void*>(cur, g_sh.vslotGetParent);
    }
    return false;
}

int classifyDevice(void* dev, int* rackOutActive, void* channelsNode)
{
    if (rackOutActive) *rackOutActive = 0;
    if (!g_sh.ok || !dev || !cb::isTypeOfCached(dev, "VstCtrlEffect")) return CU_PDEV_NONE;

    void* parent = cb::vcall<void*>(dev, g_sh.vslotGetParent);
    if (!parent) return CU_PDEV_NONE;

    // 1. Instrument (track or F11 rack): parent is ASynthSlot.
    if (cb::isTypeOfCached(parent, "ASynthSlot")) {
        void* gp = cb::vcall<void*>(parent, g_sh.vslotGetParent);
        if (!gp) return CU_PDEV_NONE;
        if (cb::isTypeOfCached(gp, "VstInstrumentChannel")) {
            if (!channelsNode) channelsNode = activeMixerChannelsNode();
            return (channelsNode && isUnderNode(gp, channelsNode)) ? CU_PDEV_TRACK_INSTRUMENT : CU_PDEV_NONE;
        }
        void* rackFolder = rackSynthFolder();
        if (rackFolder && gp == rackFolder) {
            if (rackOutActive) *rackOutActive = findActiveRackOutputChannel(parent) != nullptr ? 1 : 0;
            return CU_PDEV_RACK_INSTRUMENT;
        }
        return CU_PDEV_NONE;
    }

    // 2. A module of the channel strip, the EQ, the Pre section or a modulator of a channel.
    void* owner = nullptr;
    if (const int kind = channel_parts::kindOf(dev, &owner); kind != CU_PDEV_NONE) {
        if (!channelsNode) channelsNode = activeMixerChannelsNode();
        return (channelsNode && isUnderNode(owner, channelsNode)) ? kind : CU_PDEV_NONE;
    }

    // 3. Insert effect: VstCtrlInternalEffect, slotKind == 2, parent APluginSlot (not ASynthSlot)
    //    -> ASlotFolder == VSTChannel+inserts -> under active "VST Mixer\Channels".
    if (!cb::isTypeOfCached(dev, "VstCtrlInternalEffect")) return CU_PDEV_NONE;
    int32_t slotKind = 0;
    if (!hooks::safeCopy(static_cast<const char*>(dev) + g_sh.offEffectSlotKind, &slotKind, sizeof slotKind) ||
        slotKind != g_sh.slotKindInsert)
        return CU_PDEV_NONE;
    if (!cb::isTypeOfCached(parent, "APluginSlot")) return CU_PDEV_NONE;
    void* folder = cb::vcall<void*>(parent, g_sh.vslotGetParent);
    if (!folder || !cb::isTypeOfCached(folder, "ASlotFolder")) return CU_PDEV_NONE;
    void* ch = cb::vcall<void*>(folder, g_sh.vslotGetParent);
    if (!ch || !cb::isTypeOfCached(ch, "VSTChannel")) return CU_PDEV_NONE;
    void* chInserts = nullptr;
    if (!hooks::safeCopy(static_cast<const char*>(ch) + g_sh.offChannelInserts, &chInserts, sizeof chInserts) ||
        chInserts != folder)
        return CU_PDEV_NONE;
    if (!channelsNode) channelsNode = activeMixerChannelsNode();
    return (channelsNode && isUnderNode(ch, channelsNode)) ? CU_PDEV_INSERT : CU_PDEV_NONE;
}

void* instrumentOfChannel(void* channel)
{
    if (!g_sh.ok || !channel) return nullptr;
    const bool own = cb::isTypeOfCached(channel, "VstInstrumentChannel");
    if (!own && !cb::isTypeOfCached(channel, "VSTSynthChannel")) return nullptr;
    void* parent = own ? channel : rackSynthFolder();
    if (!parent) return nullptr;
    int32_t n = std::min(cb::vcall<int32_t>(parent, g_sh.vslotChildCount), own ? 64 : 256);
    for (int32_t i = 0; i < n; ++i) {
        void* slot = cb::vcall<void*>(parent, g_sh.vslotChildAt, i);
        if (!slot || !cb::isTypeOfCached(slot, "ASynthSlot")) continue;
        void* dev = cb::vcall<void*>(slot, g_sh.vslotSlotDevice);
        if (dev && (own || findActiveRackOutputChannel(slot, channel))) return dev;
    }
    return nullptr;
}

void* channelOfDevice(void* dev)
{
    int kind = classifyDevice(dev);
    if (kind == CU_PDEV_NONE) return nullptr;
    if (void* owner = nullptr; channel_parts::kindOf(dev, &owner) != CU_PDEV_NONE) return owner;
    void* slot = cb::vcall<void*>(dev, g_sh.vslotGetParent);
    if (kind == CU_PDEV_RACK_INSTRUMENT) return findActiveRackOutputChannel(slot);
    void* up = cb::vcall<void*>(slot, g_sh.vslotGetParent);
    return kind == CU_PDEV_INSERT ? cb::vcall<void*>(up, g_sh.vslotGetParent) : up;   // insert: slot, folder, channel
}

bool pluginInterfaces(void* dev, void** comp, void** ec)
{
    IComponent* c = nullptr;
    IEditController* e = nullptr;
    if (!plugInterfaces(dev, c, e)) return false;
    *comp = c;
    *ec = e;
    return true;
}

uint32_t paramTagBase() { return static_cast<uint32_t>(g_pl.paramTagBase); }

bool hostValue(void* dev, int32_t tag, float* out)
{
    void* val = cb::vcall<void*>(dev, g_pl.vslotEffectFindValue, tag);
    const int32_t tagOff = sym::off("BindingValue.tag");
    if (!val || tagOff <= 0 || cb::at<int32_t>(val, tagOff) != tag) return false;
    *out = cb::vcall<float>(static_cast<char*>(val) + g_pl.offValueIface, g_pl.vslotValueGetNorm);
    return true;
}

bool isDevInSynthSetFx(void* dev)
{
    if (!g_sh.ok || !synth_setfx::anyInSetFx() || !dev || !cb::isTypeOfCached(dev, "VstCtrlEffect"))
        return false;
    void* parent = cb::vcall<void*>(dev, g_sh.vslotGetParent);
    return synth_setfx::isSlotInSetFx(parent);
}

} // namespace plugins_internal

extern const Desc kPluginsService = {
    CU_SVC_PLUGINS_NAME,
    CU_PLUGINS_API_VERSION,
    true,
    initPlugins,
    onPluginsModDisconnect,
    onPluginsBeforeStopMods,
    onPluginsShutdown,
    onPluginsModBeginUnload,
};

} // namespace cucu::service
