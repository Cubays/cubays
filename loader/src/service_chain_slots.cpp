// Core service "cubays.exp.chain": the installed plug-ins, what is in a slot, loading and removing. A plug-in's state is
// written by cubays.exp.plugins.
#include <windows.h>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>
#include "cubase.h"
#include "log.h"
#include "mixer_jobs.h"
#include "service_abi_logic.h"
#include "service_chain_api.h"

namespace cucu::service::chain_api {

using namespace chain::logic;
namespace ci = chain_internal;
using ci::Plugin;

void fill(const Plugin& p, CuChainPlugin& out)
{
    out = {};
    out.kind = p.kind;
    out.flags = (p.off ? CU_CHAIN_PLUGIN_IS_OFF : 0u) | (atLimit(p.limit, p.inUse) ? CU_CHAIN_PLUGIN_AT_LIMIT : 0u);
    out.inUse = p.inUse;
    abi::copyUtf8Z(out.identity, sizeof out.identity, identityOf(p.id));
    abi::copyUtf8Z(out.nameUtf8, sizeof out.nameUtf8, narrow(p.name));
    abi::copyUtf8Z(out.makerUtf8, sizeof out.makerUtf8, narrow(p.maker));
    abi::copyUtf8Z(out.categoryUtf8, sizeof out.categoryUtf8, p.category);
}

namespace {

std::wstring folded(const std::wstring& s)
{
    if (s.empty()) return s;
    std::wstring out(s.size() * 2, L'\0');
    const int n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s.data(), static_cast<int>(s.size()), out.data(),
                                static_cast<int>(out.size()), nullptr, nullptr, 0);
    if (n <= 0) return s;
    out.resize(static_cast<size_t>(n));
    return out;
}

} // namespace

int find(const char* textUtf8, uint32_t kinds, CuChainPlugin* out, int cap)
{
    if (!onUiThread() || !kinds || (kinds & ~kAllKinds)) return CU_CHAIN_BAD_ARG;
    std::vector<Plugin> all;
    if (!guarded("plug-in list", 0, [&] { ci::installed(kinds, all); })) return CU_CHAIN_UNKNOWN;
    std::vector<Named> names;
    for (size_t i = 0; i < all.size(); ++i) names.push_back({ folded(all[i].name), folded(all[i].maker), identityOf(all[i].id), i });
    const std::vector<size_t> hits = search(names, folded(widen(textUtf8 ? textUtf8 : "")));
    for (size_t i = 0; out && i < hits.size() && static_cast<int>(i) < cap; ++i) fill(all[hits[i]], out[i]);
    return static_cast<int>(hits.size());
}

int plugin(const char* identity, CuChainPlugin* out)
{
    ClassId id{};
    if (!onUiThread() || !out || !identity || !parseIdentity(identity, strnlen(identity, 33) + 1, id)) return CU_CHAIN_BAD_ARG;
    Plugin p;
    bool found = false;
    if (!guarded("plug-in", 0, [&] {
            found = ci::installedPlugin(id, kAllKinds, p) || ci::installedModule(id, 0, p);
        }))
        return CU_CHAIN_UNKNOWN;
    if (!found) return CU_CHAIN_NO_PLUGIN;
    fill(p, *out);
    return CU_CHAIN_OK;
}

// ---- slots ----
int slotCount(CuDeviceId id, int32_t* hasInstrument)
{
    if (hasInstrument) *hasInstrument = 0;
    Channel ch;
    if (int r = channelById(id, ch)) return r;
    int32_t n = 0, instrument = 0;
    if (!guarded("slots", id, [&] { n = ci::insertCount(ch); instrument = !ch.midi && ci::instrumentSlot(ch); })) return CU_CHAIN_UNKNOWN;
    if (hasInstrument) *hasInstrument = instrument;
    return n;
}

int modulatorSlots(CuDeviceId id)
{
    Channel ch;
    if (int r = channelById(id, ch)) return r;
    int32_t n = 0;
    return guarded("modulators", id, [&] { n = ci::modulatorCount(ch); }) ? n : CU_CHAIN_UNKNOWN;
}

int slot(CuDeviceId id, int32_t number, CuChainSlot* out)
{
    if (!abi::sizeOk(out, kSlotV1)) return CU_CHAIN_BAD_ARG;
    Channel ch;
    if (int r = channelById(id, ch)) return r;
    CuChainSlot s{};
    s.slot = number;
    void* at = nullptr;
    const bool ok = guarded("slot", id, [&] {
        if (number == CU_CHAIN_PRE_SECTION) {
            at = ci::deviceOf(ch, number);
            if (!at) return;
            s.device = idOf(at);
            s.flags = CU_CHAIN_SLOT_ON | (ci::bypassed(ch, number) == 1 ? CU_CHAIN_SLOT_BYPASSED : 0u);
            abi::copyUtf8Z(s.nameUtf8, sizeof s.nameUtf8, cb::effectName(at, nullptr));
            return;
        }
        at = ci::slotOf(ch, number);
        if (!at) return;
        s.flags = ci::deactivated(ch, at) ? CU_CHAIN_SLOT_DEACTIVATED : 0u;
        void* dev = cb::slotDevice(at);
        if (!dev) return;
        s.device = idOf(dev);
        s.flags |= (cb::slotActive(at) ? CU_CHAIN_SLOT_ON : 0u) | (cb::slotBypassed(at) ? CU_CHAIN_SLOT_BYPASSED : 0u) |
                   (cb::effectEditorShown(dev) ? CU_CHAIN_SLOT_EDITOR_OPEN : 0u) |
                   ci::lossesOf(ch, at);
        abi::copyUtf8Z(s.identity, sizeof s.identity, ci::identityIn(at));
        abi::copyUtf8Z(s.nameUtf8, sizeof s.nameUtf8, cb::effectName(dev, at));
    });
    if (!ok) return CU_CHAIN_UNKNOWN;
    if (!at) return CU_CHAIN_NO_SLOT;
    abi::copyOut(out, s);
    return CU_CHAIN_OK;
}

// ---- load, remove ----
namespace {

struct Job {
    const CuHost*            self;
    const std::string&       owner;
    CuDeviceId               channel;
    int32_t                  number;     // of the slot
    const ClassId*           id;         // null: remove
    const CuPluginStateView* state;
    const CuPluginsApi*      plugins;
    uint32_t                 flags;      // CU_CHAIN_LOAD_OFF, _BYPASSED
    CuDeviceId               before;     // what the slot holds
    CuDeviceId               dev;        // out
    int32_t                  written;    // out: CuPluginStateStatus
};

void writeState(Job& j)
{
    CuPluginStateView view = *j.state;
    view.instanceToken = 0;   // the plug-in it was read from is gone
    j.written = j.plugins->writeState(j.dev, &view, nullptr, nullptr, nullptr);
}

// The slot looked up anew, never kept over a load or a state: a plug-in can run a message loop, and the project can close
// in it. Null: it is gone.
void* slotNow(CuDeviceId id, int32_t number)
{
    Channel ch;
    void* at = nullptr;
    if (channelById(id, ch) || !guarded("slot", id, [&] { at = ci::slotOf(ch, number); })) return nullptr;
    return at;
}

void runJob(void* ctx)
{
    Job& j = *static_cast<Job*>(ctx);
    void* at = slotNow(j.channel, j.number);
    if (!at) return;
    keepOut(j.before);
    const bool modulator = isModulatorPlace(j.number);
    if (modulator && !j.id) cb::modulatorRemove(at, /*checkOnly=*/false);
    else ci::setFx(at, j.id, !j.state && !modulator);   // as Cubase does for each
    at = slotNow(j.channel, j.number);
    j.dev = at ? idOf(cb::slotDevice(at)) : 0;
    if (!j.id || !j.dev || j.dev == j.before) return;
    keepOut(j.dev);   // Cubase would take the restored values and the switches for edits
    if (j.state) {
        writeState(j);
        at = slotNow(j.channel, j.number);
        if (!at || idOf(cb::slotDevice(at)) != j.dev) return;
    }
    const bool on = !(j.flags & CU_CHAIN_LOAD_OFF), bypass = (j.flags & CU_CHAIN_LOAD_BYPASSED) != 0;
    if (cb::slotBypassed(at) != bypass) cb::slotSetBypassed(at, bypass);
    if (cb::slotActive(at) != on) cb::slotSetActive(at, on);
    Channel ch;
    if (j.number == CU_CHAIN_INSTRUMENT_SLOT && !channelById(j.channel, ch)) ci::joinStack(ch);
}

void runJobWithoutValues(void* ctx) { withoutValues(static_cast<Job*>(ctx)->self, runJob, ctx); }

// What the slot holds, into `res`; its identity.
bool lookAt(CuDeviceId id, void* at, CuChainLoaded& res, std::string& identity)
{
    return guarded("slot", id, [&] {
        void* dev = cb::slotDevice(at);
        res.device = idOf(dev);
        res.editorOpened = dev && cb::effectEditorShown(dev);
        identity = ci::identityIn(at);
    });
}

// The part load and remove share, from the channel to what the slot holds.
int target(CuDeviceId id, int32_t number, Channel& ch, void*& at, CuChainLoaded& res, std::string& holds)
{
    if (int r = channelById(id, ch)) return r;
    if (number == CU_CHAIN_STRIP_EQ) return CU_CHAIN_NO_SLOT;   // setFx would make an EQ around any plug-in there
    if (!guarded("slot", id, [&] { at = ci::slotOf(ch, number); })) return CU_CHAIN_UNKNOWN;
    if (!at) return CU_CHAIN_NO_SLOT;
    return lookAt(id, at, res, holds) ? CU_CHAIN_OK : CU_CHAIN_UNKNOWN;
}

int canChange(const CuHost* self, const std::string& owner, CuDeviceId id, int32_t number, const Channel& ch, void* at)
{
    if (int r = ready()) return r;
    bool ice = false, off = false;
    if (!guarded("freeze", id, [&] { ice = ci::frozen(ch); off = ci::deactivated(ch, at); })) return CU_CHAIN_UNKNOWN;
    if (int r = slotRefusal(ice, off)) return r;
    if (number != CU_CHAIN_INSTRUMENT_SLOT) return entryFree(self, owner);
    return mixer_jobs::runWaiting() ? CU_CHAIN_OK : CU_CHAIN_BUSY;      // the other outputs of the old instrument go, channels too
}

// False: the slot is gone or could not be read.
bool run(Job& j, CuChainLoaded& res, std::string& holds)
{
    const bool insert = j.number != CU_CHAIN_INSTRUMENT_SLOT;   // an instrument leaves no entry
    if (insert) beginEntry(j.self, j.owner);
    const auto t0 = std::chrono::steady_clock::now();
    change(runJobWithoutValues, &j, /*loading=*/true);
    res.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    res.state = j.written;
    const int32_t entry = insert ? endEntry(j.self, j.owner, /*plugin=*/true) : CU_CHAIN_HISTORY_NONE;
    void* at = slotNow(j.channel, j.number);
    if (!at || !lookAt(j.channel, at, res, holds)) {
        res.device = 0;
        return false;
    }
    if (res.device != j.before) res.history = entry;
    return true;
}

} // namespace

int load(const CuHost* self, CuDeviceId id, int32_t number, const CuChainLoad* wantIn, CuChainLoaded* out)
{
    CuChainLoad want{};
    ClassId cls{};
    std::string owner;
    if (!onUiThread() || !abi::copyIn(wantIn, kLoadV1, want) || (out && !abi::sizeOk(out, kLoadedV1)) || !liveHostId(self, owner) ||
        (want.flags & ~kLoadFlags) || !parseIdentity(want.identity, sizeof want.identity, cls))
        return CU_CHAIN_BAD_ARG;
    const std::string identity = identityOf(cls);
    if (want.state && (want.state->structSize < sizeof(CuPluginStateView) || identity != want.state->classId)) return CU_CHAIN_BAD_ARG;

    CuChainLoaded res{};
    Channel ch;
    void* at = nullptr;
    std::string holds;
    const bool inStrip = isStripPlace(number);
    int status = target(id, number, ch, at, res, holds);
    if (status == CU_CHAIN_OK) {
        LoadFacts f;
        Plugin p, other;
        const bool ok = guarded("plug-in", id, [&] {
            f.inThisKind = inStrip ? ci::installedModule(cls, number, p) : ci::installedPlugin(cls, kindIn(number), p);
            f.inOtherKind = !f.inThisKind && (ci::installedPlugin(cls, kAllKinds, other) || ci::installedModule(cls, 0, other));
        });
        f.off = p.off;
        f.inUse = p.inUse;
        f.limit = p.limit;
        f.sameAsOld = holds == identity;
        f.holds = res.device;
        status = ok ? checkLoad(f, want.replaces) : CU_CHAIN_UNKNOWN;
    }
    if (status == CU_CHAIN_OK) status = canChange(self, owner, id, number, ch, at);
    Job j{ self, owner, id, number, &cls, want.state, want.state ? cuGetPluginsApi(self) : nullptr, want.flags, res.device, 0, CU_PSTATE_OK };
    if (status == CU_CHAIN_OK && want.state && !j.plugins) status = CU_CHAIN_UNKNOWN;
    if (status == CU_CHAIN_OK && !(want.flags & CU_CHAIN_CHECK_ONLY)) {
        status = run(j, res, holds)
            ? loadStatus(j.before, res.device, holds == identity, j.written == CU_PSTATE_OK) : CU_CHAIN_CANNOT_TELL;
        CU_LOGI("chain: %s loaded %s into slot %d of channel %llu: %d, %.0f ms", owner.c_str(), identity.c_str(), number,
                (unsigned long long)id, status, res.ms);
    }
    if (out) abi::copyOut(out, res);
    return status;
}

int remove(const CuHost* self, CuDeviceId id, int32_t number, CuDeviceId device, uint32_t flags, CuChainLoaded* out)
{
    std::string owner;
    if (!onUiThread() || (out && !abi::sizeOk(out, kLoadedV1)) || !liveHostId(self, owner) ||
        (flags & ~static_cast<uint32_t>(CU_CHAIN_CHECK_ONLY)))
        return CU_CHAIN_BAD_ARG;
    CuChainLoaded res{};
    Channel ch;
    void* at = nullptr;
    std::string holds;
    int status = target(id, number, ch, at, res, holds);
    if (status == CU_CHAIN_OK && res.device != device) status = CU_CHAIN_SLOT_CHANGED;
    if (status == CU_CHAIN_OK) status = canChange(self, owner, id, number, ch, at);
    if (status == CU_CHAIN_OK && device && !(flags & CU_CHAIN_CHECK_ONLY)) {
        Job j{ self, owner, id, number, nullptr, nullptr, nullptr, 0, device, 0, CU_PSTATE_OK };
        status = !run(j, res, holds) ? CU_CHAIN_CANNOT_TELL : removeStatus(device, res.device);
        CU_LOGI("chain: %s emptied slot %d of channel %llu: %d, %.0f ms", owner.c_str(), number, (unsigned long long)id, status, res.ms);
    }
    if (out) abi::copyOut(out, res);
    return status;
}

} // namespace cucu::service::chain_api
