// Core service "cubays.exp.mixer" v1 (sdk/include/cubays/service_mixer.h): volume, pan, mute and solo of a mixer channel.
// The rules (ranges, text, refusals, order) are in service_mixer_logic.h, everything that touches Cubase in
// service_mixer_values.cpp.
#include <cmath>
#include <string>
#include <vector>
#include "cubase.h"
#include "log.h"
#include "model.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_checks.h"
#include "service_logic.h"
#include "service_mixer_internal.h"
#include "service_plugins_internal.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service {

namespace {

using namespace cucu::service::mixer::logic;
namespace mi = cucu::service::mixer_internal;
using mi::Channel;

Origins& g_origins = *new Origins;   // UI thread; heap-allocated: lives until OS exit

// Reading from Cubase; false when it faulted.
template <class F> bool guarded(const char* what, CuDeviceId id, F f)
{
    if (runGuarded([](void* c) { (*static_cast<F*>(c))(); }, &f)) return true;
    CU_LOGW("mixer: %s faulted (channel %llu)", what, (unsigned long long)id);
    return false;
}

CuDeviceId idOf(void* dev)
{
    uint64_t id = 0;
    if (!dev || !cb::deviceInstanceId(dev, &id) || !id) return 0;
    g_origins.note(id, cb::activeRoot());
    return id;
}

// CU_MIX_OK with a live channel of the active project, or why not.
int channelById(CuDeviceId id, Channel& ch)
{
    if (!onUiThread() || !id) return CU_MIX_BAD_ARG;
    void* root = cb::activeRoot();
    if (!guarded("channel", id, [&] { ch = root ? mi::channelOfDevice(mi::channelDeviceById(id)) : Channel{}; }))
        return CU_MIX_UNKNOWN;
    if (!ch.dev) return g_origins.missing(id, root);
    g_origins.note(id, root);
    return CU_MIX_OK;
}

// The same, and the channel has the value `which`.
int channelWith(CuDeviceId id, uint32_t which, Channel& ch)
{
    if (!oneValue(which)) return CU_MIX_BAD_ARG;
    if (int r = channelById(id, ch)) return r;
    int r = CU_MIX_OK;
    if (!guarded("value", id, [&] { if (!mi::valueOf(ch, which)) r = missing(which, mi::otherPanner(ch)); })) return CU_MIX_UNKNOWN;
    return r;
}

uint32_t valuesOf(const Channel& ch)
{
    uint32_t has = 0;
    for (uint32_t w : kOrder)
        if (mi::valueOf(ch, w)) has |= w;
    return has;
}

// ---- channels ----
CuDeviceId svcChannelOfTrack(CuTrack track)
{
    if (!onUiThread() || !track) return 0;
    void* dev = nullptr;
    if (!guarded("channel of a track", 0, [&] { dev = mi::channelOfDevice(mi::channelDeviceOfTrack(track)).dev; })) return 0;
    return idOf(dev);
}

CuTrack svcTrackOfChannel(CuDeviceId id)
{
    Channel ch;
    return channelById(id, ch) == CU_MIX_OK ? ch.track : nullptr;
}

int svcOutputs(CuDeviceId* out, int cap)
{
    if (!onUiThread()) return 0;
    std::vector<void*> devs;
    if (!guarded("outputs", 0, [&] { mi::outputChannels(devs); })) return 0;
    int n = 0;
    for (void* dev : devs) {
        const CuDeviceId id = idOf(dev);
        if (!id) continue;
        if (out && n < cap) out[n] = id;
        ++n;
    }
    return n;
}

int svcChannelName(CuDeviceId id, char* buf, int cap)
{
    if (buf && cap > 0) buf[0] = '\0';
    Channel ch;
    if (int r = channelById(id, ch)) return r;
    std::string name;
    if (!guarded("name", id, [&] { name = mi::nameOf(ch); })) return CU_MIX_UNKNOWN;
    return abi::textOut(name, buf, cap);
}

int svcInfo(CuDeviceId id, CuMixChannelInfo* out)
{
    if (!abi::sizeOk(out, kChannelInfoV1)) return CU_MIX_BAD_ARG;
    Channel ch;
    if (int r = channelById(id, ch)) return r;
    CuMixChannelInfo info{};
    const bool ok = guarded("info", id, [&] {
        info.kind = ch.midi ? CU_MIX_KIND_MIDI : CU_MIX_KIND_AUDIO;
        info.values = valuesOf(ch);
        info.historyValues = ch.midi ? 0 : info.values & (CU_MIX_VOLUME | CU_MIX_PAN);
        const mi::Links l = mi::linksOf(ch);
        info.flags = (cb::isTypeOfCached(ch.dev, "VSTOutputChannel") ? CU_MIX_IS_OUTPUT : 0u) | (l.vca ? CU_MIX_IS_VCA : 0u) |
                     (l.inGroup ? CU_MIX_IN_GROUP : 0u) | (l.qLink ? CU_MIX_QLINK_ON : 0u);
        for (uint32_t w : kOrder) {
            if (!(info.values & w)) continue;
            std::vector<void*> with;
            mi::linkedChannels(ch, w, with);
            if (!with.empty()) info.linkedValues |= w;
        }
        info.leadsValues = mi::leadsOf(ch, info.values);
    });
    if (!ok) return CU_MIX_UNKNOWN;
    abi::copyOut(out, info);
    return CU_MIX_OK;
}

int svcLinked(CuDeviceId id, uint32_t which, CuDeviceId* out, int cap)
{
    Channel ch;
    if (int r = channelWith(id, which, ch)) return r;
    std::vector<void*> with;
    if (!guarded("links", id, [&] { mi::linkedChannels(ch, which, with); })) return CU_MIX_UNKNOWN;
    int n = 0;
    for (void* dev : with) {
        const CuDeviceId other = idOf(dev);
        if (!other) continue;
        if (out && n < cap) out[n] = other;
        ++n;
    }
    return n;
}

// ---- reading ----
int svcGet(CuDeviceId id, uint32_t which, CuMixValue* out)
{
    if (!abi::sizeOk(out, kValueV1)) return CU_MIX_BAD_ARG;
    Channel ch;
    if (int r = channelWith(id, which, ch)) return r;
    CuMixValue v{};
    std::string text;
    const bool ok = guarded("read", id, [&] {
        const Scale s = scaleOf(which, ch.midi);
        const Range range = rangeOf(s, mi::topDb(ch));
        v.unit = unitOf(s);
        v.value = mi::read(ch, which);
        v.min = range.min;
        v.max = range.max;
        v.normalized = mi::readNormalized(ch, which);
        if (s == Scale::Db && v.value == CU_MIX_SILENCE_DB) v.flags |= CU_MIX_SILENT;
        if (isOff(s, v.value)) v.flags |= CU_MIX_SWITCHED_OFF;
        if (which == CU_MIX_MUTE && mi::soloState(ch).mutedBySolo) v.flags |= CU_MIX_MUTED_BY_SOLO;
        text = mi::readText(ch, which);
    });
    if (!ok) return CU_MIX_UNKNOWN;
    abi::copyUtf8Z(v.textUtf8, sizeof v.textUtf8, text);
    abi::copyOut(out, v);
    return CU_MIX_OK;
}

int svcAutomation(CuDeviceId id, uint32_t which, CuMixAutomation* out)
{
    if (!abi::sizeOk(out, kAutomationV1)) return CU_MIX_BAD_ARG;
    Channel ch;
    if (int r = channelWith(id, which, ch)) return r;
    CuMixAutomation au{};
    const bool ok = guarded("automation", id, [&] {
        au.readEnabled = mi::automationSwitch(ch, "readEnable");
        au.writeEnabled = mi::automationSwitch(ch, "writeEnable");
        bool exists = false;
        if (which != CU_MIX_SOLO && !mi::lane(ch, which, exists, au.points)) {
            au.hasLane = au.points = -1;
        } else {
            au.hasLane = exists;
        }
        au.holds = holds(au.readEnabled != 0, au.points);
    });
    if (!ok) return CU_MIX_UNKNOWN;
    abi::copyOut(out, au);
    return CU_MIX_OK;
}

int svcSoloState(CuDeviceId id, CuMixSoloState* out)
{
    if (!abi::sizeOk(out, kSoloStateV1)) return CU_MIX_BAD_ARG;
    Channel ch;
    if (int r = channelById(id, ch)) return r;
    CuMixSoloState s{};
    if (!guarded("solo state", id, [&] { s = mi::soloState(ch); })) return CU_MIX_UNKNOWN;
    abi::copyOut(out, s);
    return CU_MIX_OK;
}

// ---- conversions ----
int svcToText(CuDeviceId id, uint32_t which, double value, char* buf, int cap)
{
    if (buf && cap > 0) buf[0] = '\0';
    Channel ch;
    if (int r = channelWith(id, which, ch)) return r;
    double top = 0;
    if (!guarded("range", id, [&] { top = mi::topDb(ch); })) return CU_MIX_UNKNOWN;
    const Scale s = scaleOf(which, ch.midi);
    return settable(s, value, top) ? abi::textOut(format(s, value), buf, cap) : CU_MIX_OUT_OF_RANGE;
}

int svcFromText(CuDeviceId id, uint32_t which, const char* textUtf8, double* out)
{
    if (!textUtf8 || !out) return CU_MIX_BAD_ARG;
    Channel ch;
    if (int r = channelWith(id, which, ch)) return r;
    double top = 0, v = 0;
    if (!guarded("range", id, [&] { top = mi::topDb(ch); })) return CU_MIX_UNKNOWN;
    const Scale s = scaleOf(which, ch.midi);
    if (!parse(s, textUtf8, v)) return CU_MIX_BAD_TEXT;
    if (!settable(s, v, top)) return CU_MIX_OUT_OF_RANGE;
    *out = v;
    return CU_MIX_OK;
}

int svcToNormalized(CuDeviceId id, uint32_t which, double value, double* out)
{
    if (!out) return CU_MIX_BAD_ARG;
    Channel ch;
    if (int r = channelWith(id, which, ch)) return r;
    const Scale s = scaleOf(which, ch.midi);
    double top = 0, n = 0;
    const bool ok = guarded("conversion", id, [&] {
        top = mi::topDb(ch);
        if (s == Scale::Db && settable(s, value, top)) n = mi::normOfDb(ch, value);
    });
    if (!ok) return CU_MIX_UNKNOWN;
    if (!settable(s, value, top)) return CU_MIX_OUT_OF_RANGE;
    *out = s == Scale::Db ? n : s == Scale::Pan ? normOfPan(value) : normOfWhole(s, value);
    return CU_MIX_OK;
}

int svcFromNormalized(CuDeviceId id, uint32_t which, double normalized, double* out)
{
    if (!out) return CU_MIX_BAD_ARG;
    Channel ch;
    if (int r = channelWith(id, which, ch)) return r;
    if (!(normalized >= 0 && normalized <= 1)) return CU_MIX_OUT_OF_RANGE;
    const Scale s = scaleOf(which, ch.midi);
    double db = 0;
    if (s == Scale::Db && !guarded("conversion", id, [&] { db = mi::dbOfNorm(ch, normalized); })) return CU_MIX_UNKNOWN;
    *out = s == Scale::Db ? dbOfGain(gainOfDb(db)) : s == Scale::Pan ? panOfNorm(normalized) : wholeOfNorm(s, normalized);
    return CU_MIX_OK;
}

// ---- set ----
struct Writes {
    const Channel&   ch;
    const CuMixEdit& want;
    uint32_t         written = 0;
};

void writeAll(void* ctx)
{
    Writes& w = *static_cast<Writes*>(ctx);
    const Plan p = plan(w.want);
    for (int i = 0; i < p.count; ++i) {
        const uint32_t which = p.step[i];
        const double value = asked(w.want, which);
        const Scale s = scaleOf(which, w.ch.midi);
        if (which == CU_MIX_MUTE ? !muteStep(w.want.mute, mi::soloState(w.ch)) : same(s, value, mi::read(w.ch, which))) continue;
        w.written |= which;
        mi::write(w.ch, which, value);
    }
}

// What the asked values read now; false when Cubase could not be read.
bool readBack(CuDeviceId id, const Channel& ch, const CuMixEdit& want, uint32_t has, CuMixResult& r)
{
    return guarded("read", id, [&] {
        const uint32_t which = want.which & has;
        if (which & CU_MIX_VOLUME) r.volume = mi::read(ch, CU_MIX_VOLUME);
        if (which & CU_MIX_PAN) r.pan = mi::read(ch, CU_MIX_PAN);
        if (which & CU_MIX_MUTE) r.mute = mi::soloState(ch).ownMute;
        if (which & CU_MIX_SOLO) r.solo = static_cast<int32_t>(mi::read(ch, CU_MIX_SOLO));
    });
}

int svcSet(const CuHost* self, CuDeviceId id, const CuMixEdit* edit, CuMixResult* out)
{
    CuMixEdit want{};
    std::string owner;
    if (!onUiThread() || !abi::copyIn(edit, kEditV1, want) || (out && !abi::sizeOk(out, kResultV1)) || !liveHostId(self, owner))
        return CU_MIX_BAD_ARG;
    CuMixResult res{};
    Channel ch;
    int status = channelById(id, ch);
    Facts f;
    if (status == CU_MIX_OK) {
        const bool ok = guarded("read", id, [&] {
            f.midi = ch.midi;
            f.has = valuesOf(ch);
            f.maxDb = mi::topDb(ch);
            for (uint32_t w : kOrder) {
                if (!(f.has & want.which & w)) continue;
                if (mi::editing(ch, w)) f.busy |= w;
            }
            f.leads = mi::leadsOf(ch, f.has & want.which);
            f.otherPanner = mi::otherPanner(ch);
            f.linkHeld = mi::linkHeld();
            f.solo = mi::soloState(ch);
        });
        status = ok ? check(want, f, res.refused) : CU_MIX_UNKNOWN;
    }
    if (status == CU_MIX_OK && dialogOpen() != 0) status = CU_MIX_BUSY;
    if (status == CU_MIX_OK) {
        Writes w{ ch, want };
        if (want.flags & CU_MIX_ONLY_THIS) mi::withoutLinks(writeAll, &w);
        else writeAll(&w);
        res.written = w.written;
        if (!readBack(id, ch, want, f.has, res)) {
            res.differs = want.which;   // written all the same: not a status below 0
        } else {
            const CuMixEdit now{ 0, 0, res.volume, res.pan, res.mute, res.solo, 0, 0 };
            for (uint32_t which : kOrder)
                if ((want.which & which) && !same(scaleOf(which, ch.midi), asked(want, which), asked(now, which)))
                    res.differs |= which;
        }
        if (res.differs) status = CU_MIX_NOT_HELD;
        CU_LOGD("mixer: %s set channel %llu: asked 0x%x, written 0x%x, differs 0x%x", owner.c_str(), (unsigned long long)id,
                want.which, res.written, res.differs);
    } else if (ch.dev) {
        readBack(id, ch, want, f.has, res);
    }
    if (out) abi::copyOut(out, res);
    return status;
}

const CuMixerApi kTable = {
    CU_MIXER_API_VERSION, (uint32_t)sizeof(CuMixerApi), 0, 0,
    svcChannelOfTrack,
    svcTrackOfChannel,
    svcOutputs,
    svcChannelName,
    svcInfo,
    svcGet,
    svcSet,
    svcToText,
    svcFromText,
    svcToNormalized,
    svcFromNormalized,
    svcAutomation,
    svcSoloState,
    svcLinked,
};

const void* initMixer(std::string& whyOut)
{
    if (!sym::trusted()) { whyOut = "symbol map not trusted"; return nullptr; }
    return mi::resolve(whyOut) ? &kTable : nullptr;
}

} // namespace

extern const Desc kMixerService = {
    CU_SVC_MIXER_NAME,
    CU_MIXER_API_VERSION,
    true,
    initMixer,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
};

} // namespace cucu::service
