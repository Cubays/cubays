// Core service "cubays.exp.modulation" v1 (sdk/include/cubays/service_modulation.h): the connections of a track's modulators. The
// calls into Cubase are those of the host table's modulation functions (cubase.h, modConnect ..); which channel an id means, whether a
// write can start and what it leaves in the MixConsole History are cubays.exp.chain's (service_chain_api.h). The rules are in
// service_modulation_logic.h.
#include <algorithm>
#include <string>
#include <vector>
#include "cubase.h"
#include "log.h"
#include "modulated_setting.h"
#include "service.h"
#include "service_abi_logic.h"
#include "service_chain_api.h"
#include "service_channel_parts.h"
#include "service_checks.h"
#include "service_logic.h"
#include "service_modulation_logic.h"
#include "service_plugins_internal.h"
#include "service_targets.h"
#include "symbols.h"

namespace cucu::service {

namespace {

namespace ca = chain_api;
namespace ci = chain_internal;
namespace pi = plugins_internal;
using namespace modulation::logic;
using chain::logic::kResultV1;
using ci::Channel;
using targets::Place;
using targets::placeOf;
using targets::targetOf;

struct { int32_t math = 0, toDb = 0; } a;   // the fader law of a volume

// ---- which modulator ----
struct Source {
    CuDeviceId                id = 0;
    CuDeviceId                channelId = 0;
    Channel                   channel;
    void*                     slot = nullptr;
    std::vector<cb::ModParam> outputs;
};

int sourceOf(CuDeviceId id, Source& s)
{
    if (!onUiThread() || !id) return CU_CHAIN_BAD_ARG;
    if (!cb::activeRoot()) return CU_CHAIN_OTHER_PROJECT;
    bool is = false, read = false;
    s.id = id;
    if (!ca::guarded("modulator", id, [&] {
            void* dev = pi::resolveDeviceById(id);
            void* owner = nullptr;
            is = dev && channel_parts::kindOf(dev, &owner) == CU_PDEV_MODULATOR;
            if (!is) return;
            s.channelId = ca::idOf(owner);
            for (void* slot : cb::modulatorSlots(owner))
                if (cb::slotDevice(slot) == dev) s.slot = slot;
            read = cb::modulatorSources(dev, s.outputs);
        }))
        return CU_CHAIN_UNKNOWN;
    if (!is) return CU_CHAIN_GONE;
    if (!read || !s.slot) return CU_CHAIN_UNKNOWN;
    return ca::channelById(s.channelId, s.channel);
}

// The connection there is now, false: none; `read` false: it could not be read.
bool find(const cb::ModParam& from, const cb::ModParam& to, Settings& out, bool& read)
{
    std::vector<cb::ModConnRec> all;
    read = cb::modConnectionsOf(&from, 0, all);
    for (const auto& c : all)
        if (same(c.target, to)) {
            out = { c.depth, c.polarity, c.active };
            return true;
        }
    return false;
}

// ---- reading ----
int outputCount(CuDeviceId modulator)
{
    Source s;
    const int r = sourceOf(modulator, s);
    return r ? r : static_cast<int>(s.outputs.size());
}

int list(CuDeviceId modulator, CuModulation* out, int cap)
{
    Source s;
    if (int r = sourceOf(modulator, s)) return r;
    std::vector<CuModulation> all;
    bool read = true;
    const bool ok = ca::guarded("connections", modulator, [&] {
        for (size_t i = 0; read && i < s.outputs.size(); ++i) {
            std::vector<cb::ModConnRec> made;
            read = cb::modConnectionsOf(&s.outputs[i], 0, made);
            for (const auto& c : made)
                all.push_back({ modulator, static_cast<int32_t>(i), c.polarity, targetOf(s.channel, s.channelId, c.target), c.depth, c.active, 0 });
        }
    });
    if (!ok || !read) return CU_CHAIN_UNKNOWN;
    for (size_t i = 0; out && i < all.size() && static_cast<int>(i) < cap; ++i) out[i] = all[i];
    return static_cast<int>(all.size());
}

int rootValue(const CuModulationTarget* target, double* out)
{
    if (!onUiThread() || !target || !out) return CU_CHAIN_BAD_ARG;
    Place p;
    if (int r = placeOf(*target, p)) return r;
    double norm = 0;
    const int r = modulated_setting::read(p.device, p.at, &norm);
    if (r < 0) return CU_CHAIN_UNKNOWN;
    if (r == 0) return 0;
    switch (target->kind) {
    case CU_MODULATION_PARAMETER:
    case CU_MODULATION_OTHER: *out = norm; return 1;
    case CU_MODULATION_PAN: *out = mixer::logic::panOfNorm(norm); return 1;
    default: break;
    }
    double db = 0;
    if (!ca::guarded("fader law", target->device, [&] { db = cb::vcall<float>(static_cast<char*>(p.value) + a.math, a.toDb, static_cast<float>(norm)); }))
        return CU_CHAIN_UNKNOWN;
    *out = decibels(db);
    return 1;
}

// ---- writing ----
enum class Act { Connect, Set, Cut };

struct Write {
    Act          act;
    cb::ModParam from, to;
    Settings     want, before;
    void*        device;      // the target's
    int          status;      // out
};

void writeConnection(void* ctx)
{
    Write& w = *static_cast<Write*>(ctx);
    const cb::ModConnRec all{ w.from, w.to, w.want.depth, w.want.polarity, w.want.on };
    w.status = CU_CHAIN_OK;
    switch (w.act) {
    case Act::Cut: if (!cb::modRemoveConnection(w.from, w.to)) w.status = CU_CHAIN_UNKNOWN; return;
    case Act::Set:
        if (!(sameCurve(w.want, w.before) ? cb::modActivateConnection(w.from, w.to, w.want.on) : cb::modUpdateConnection(all))) w.status = CU_CHAIN_UNKNOWN;
        return;
    case Act::Connect: {
        double setting = 0;                                 // Cubase takes it anew, from where another modulator has the value now
        float value = 0;
        bool known = modulated_setting::read(w.device, w.to, &setting) == 1;
        if (!known && pi::hostValue(w.device, w.to.tag, &value)) {
            setting = value;
            known = true;
        }
        w.status = statusOf(cb::modConnect(w.from, w.to, /*checkOnly=*/false));
        if (w.status == CU_CHAIN_OK && !cb::modUpdateConnection(all)) {
            cb::modRemoveConnection(w.from, w.to);
            w.status = CU_CHAIN_UNKNOWN;
        }
        if (known) modulated_setting::keep(w.device, w.to, setting);
        return;
    }
    }
}

// Whether the track lets anything be changed now.
int canWrite(const CuHost* self, const std::string& owner, const Source& s)
{
    bool ice = false, off = false;
    if (!ca::guarded("freeze", s.channelId, [&] { ice = ci::frozen(s.channel); off = ci::deactivated(s.channel, s.slot); })) return CU_CHAIN_UNKNOWN;
    if (int r = chain::logic::slotRefusal(ice, off)) return r;
    if (int r = ca::freeNow()) return r;
    return ca::entryFree(self, owner);
}

int write(Act act, const CuHost* self, const CuModulation* want, uint32_t flags, CuChainResult* out)
{
    std::string owner;
    if (!onUiThread() || !want || (out && !abi::sizeOk(out, kResultV1)) || !liveHostId(self, owner) || (flags & ~static_cast<uint32_t>(CU_CHAIN_CHECK_ONLY)))
        return CU_CHAIN_BAD_ARG;
    CuChainResult res{};
    const auto answer = [&](int status) {
        if (out) abi::copyOut(out, res);
        return status;
    };
    if (act != Act::Cut)
        if (int r = checkSettings(*want)) return answer(r);
    Source s;
    if (int r = sourceOf(want->modulator, s)) return answer(r);
    if (want->output < 0 || want->output >= static_cast<int32_t>(s.outputs.size())) return answer(CU_CHAIN_NO_SLOT);
    Place to;
    if (int r = placeOf(want->target, to)) return answer(r);

    Write w{ act, s.outputs[static_cast<size_t>(want->output)], to.at, settingsOf(*want), {}, to.device, CU_CHAIN_OK };
    bool read = false;
    const bool there = find(w.from, w.to, w.before, read);
    if (!read) return answer(CU_CHAIN_UNKNOWN);
    if (act == Act::Connect) {
        if (int r = statusOf(cb::modConnect(w.from, w.to, /*checkOnly=*/true))) return answer(r);
    } else if (!there) return answer(CU_MODULATION_NONE);
    if (int r = canWrite(self, owner, s)) return answer(r);
    if ((flags & CU_CHAIN_CHECK_ONLY) || (act == Act::Set && same(w.want, w.before))) return answer(CU_CHAIN_OK);

    ca::beginEntry(self, owner);
    ca::change(writeConnection, &w, /*loading=*/false);
    res.history = ca::endEntry(self, owner, /*plugin=*/true);
    Settings now;
    const bool found = find(w.from, w.to, now, read);
    if (!read) return answer(CU_CHAIN_CANNOT_TELL);
    const bool changed = found != there || (found && !same(now, w.before));
    const bool held = act == Act::Cut ? !found : found && same(now, w.want);
    res.written = changed;
    res.differs = !held;
    CU_LOGI("modulation: %s %s modulator %llu output %d -> device %lld tag %d: %s", owner.c_str(),
            act == Act::Connect ? "connected" : act == Act::Set ? "set" : "cut", (unsigned long long)s.id, want->output, (long long)w.to.device,
            w.to.tag, held ? "done" : changed ? "not held" : "not taken");
    if (held) return answer(CU_CHAIN_OK);
    if (changed) return answer(CU_CHAIN_NOT_HELD);
    res.history = CU_CHAIN_HISTORY_NONE;
    return answer(w.status ? w.status : CU_CHAIN_UNCHANGED);
}

int connect(const CuHost* self, const CuModulation* want, uint32_t flags, CuChainResult* out) { return write(Act::Connect, self, want, flags, out); }
int set(const CuHost* self, const CuModulation* want, uint32_t flags, CuChainResult* out) { return write(Act::Set, self, want, flags, out); }
int cut(const CuHost* self, const CuModulation* which, uint32_t flags, CuChainResult* out) { return write(Act::Cut, self, which, flags, out); }

const CuModulationApi kTable = {
    CU_MODULATION_API_VERSION, (uint32_t)sizeof(CuModulationApi), 0, 0,
    outputCount,
    list,
    connect,
    set,
    cut,
    rootValue,
};

const void* initModulation(std::string& whyOut)
{
    if (!sym::trusted()) { whyOut = "symbol map not trusted"; return nullptr; }
    if (!cb::modConnectionsAvailable()) { whyOut = "no modulators on this build"; return nullptr; }
    if (dialogOpen() < 0 || popupOpen() < 0) { whyOut = "no test for an open dialog or list on this build"; return nullptr; }
    const bool ok = targets::resolve(whyOut) &&
                    requireOff("VSTVolumeValue.math", a.math, whyOut) && requireOff("VSTVolumeMath.vslot.positionToDb", a.toDb, whyOut);
    return ok ? &kTable : nullptr;
}

} // namespace

extern const Desc kModulationService = {
    CU_SVC_MODULATION_NAME,
    CU_MODULATION_API_VERSION,
    true,
    initModulation,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
};

} // namespace cucu::service
