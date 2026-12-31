// The Cubase side of cubays.exp.meters. Every VSTChannel has its meter values with it. VSTMixerDevice has them written on a timer for each
// channel, shown or not, by one function: the highest sample since the last time, delayed by the latency, so that a level is of
// the sound at the project cursor. The hook runs after it.
#include <windows.h>
#include <iterator>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "service_arrange_internal.h"
#include "service_checks.h"
#include "service_meters_host.h"
#include "service_mixer_internal.h"
#include "service_song_host.h"
#include "symbols.h"

namespace cucu::service::meters {

namespace {

struct Offsets {
    int32_t update, count, at, get, getInt, instance, id;
    int32_t sides, loudest, highest, clip, fall, engine, position, type;
} O;

bool g_broken = false, g_listening = false;
void (*g_onUpdate)(void*, int32_t) = nullptr;
void (*g_update)(void*, uint8_t, int32_t) = nullptr;

// `f` with a guard; no object with a destructor in its frame.
template <class T> bool guarded(T f)
{
    if (g_broken) return false;
    if (runGuarded([](void* p) { (*static_cast<T*>(p))(); }, &f)) return true;
    g_broken = true;
    g_listening = false;
    CU_LOGE("cubays.exp.meters: a call into Cubase faulted; no meters for the rest of this session");
    return false;
}

char* in(void* obj, int32_t off) { return static_cast<char*>(obj) + off; }
float valueAt(void* value) { return cb::vcall<float>(value, O.get); }
uint64_t idOf(void* dev) { return cb::vcall<uint64_t>(in(dev, O.instance), O.id); }
bool hasLevel(void* dev) { return cb::isTypeOfCached(dev, "VSTChannel") && !cb::isTypeOfCached(dev, "VSTVCAChannel"); }

void hkUpdate(void* dev, uint8_t hold, int32_t ms)
{
    g_update(dev, hold, ms);
    if (g_listening) g_onUpdate(dev, ms);
}

constexpr const char* kUpdate = "VSTChannel::updateMeters";
#define UPDATED_BY(cls) { &Offsets::update, "VSTChannel.vslot.updateMeters", ".?AV" cls "@Steinberg@@", 0, kUpdate }
constexpr SlotNeed<Offsets> kSlots[] = {
    UPDATED_BY("VSTChannel"), UPDATED_BY("VSTAudioChannel"), UPDATED_BY("VSTGroupChannel"), UPDATED_BY("VSTFxChannel"), UPDATED_BY("VSTInputChannel"),
    UPDATED_BY("VSTOutputChannel"), UPDATED_BY("VSTSynthChannel"), UPDATED_BY("VstInstrumentChannel"), UPDATED_BY("VstSamplerChannel"),
    { &Offsets::count, "CmArray.vslot.count", ".?AVCmArray@Steinberg@@", 0, "CmArray::count" },
    { &Offsets::at, "CmArray.vslot.at", ".?AVCmArray@Steinberg@@", 0, "CmArray::at" },
    { &Offsets::get, "FloatValue.vslot.get", ".?AVVstMeterFloatValue@Steinberg@@", 0, "FloatValue::get" },
};
constexpr struct { const char* name; int32_t Offsets::*to; } kFields[] = {
    { "BindingValue.vslot.getInt", &Offsets::getInt }, { "Effect.instance", &Offsets::instance }, { "Instance.vslot.id", &Offsets::id },
    { "VSTChannel.meterSides", &Offsets::sides }, { "VSTChannel.meterLevel", &Offsets::loudest }, { "VSTChannel.meterMax", &Offsets::highest },
    { "VSTChannel.meterClip", &Offsets::clip }, { "VSTChannel.meterFall", &Offsets::fall }, { "VSTChannel.engine", &Offsets::engine },
    { "EngineChannel.meterPosition", &Offsets::position }, { "VSTChannel.type", &Offsets::type },
};
constexpr int32_t kOutputType = 7;                               // Cubase lights the lamp of an output at 0 dB, that of the others above it
constexpr float kJustBelow = 0.99999994f;

} // namespace

bool resolve(std::string& why)
{
    for (const auto& f : kFields) if (!requireOff(f.name, O.*f.to, why)) return false;
    return resolveSlots(O, kSlots, why) && mixer_internal::resolve(why) && song::resolveHost(why);
}

bool broken() { return g_broken; }

int read(void* dev, Levels& out, bool all)
{
    struct Ctx { char* c; Levels* l; bool all, any; } ctx{ static_cast<char*>(dev), &out, all, false };
    const bool ok = guarded([&ctx] {
        char* c = ctx.c;
        Levels& l = *ctx.l;
        void* engine = cb::at(c, O.engine);
        l.sides = cb::vcall<int32_t>(c + O.sides, O.count);
        ctx.any = engine && l.sides > 0;
        if (!ctx.any) return;
        for (int i = 0; i < l.sides && i < kSides; ++i) {
            void* v = cb::vcall<void*>(c + O.sides, O.at, i);
            l.level[i] = v ? valueAt(v) : 0;
        }
        l.fall = cb::at<float>(c, O.fall);
        l.limit = cb::at<int32_t>(c, O.type) == kOutputType ? kJustBelow : 1;
        if (!ctx.all) return;
        l.loudest = valueAt(c + O.loudest);
        l.highest = valueAt(c + O.highest);
        l.clipped = cb::vcall<int32_t>(c + O.clip, O.getInt) != 0;
        l.position = cb::at<int32_t>(engine, O.position);
    });
    return !ok ? CU_METERS_UNAVAILABLE : ctx.any ? CU_METERS_OK : CU_METERS_NO_LEVEL;
}

bool stillIs(const Found& channel)
{
    bool same = false;
    guarded([&channel, &same] { same = idOf(channel.dev) == channel.id; });
    return same;
}

int find(uint64_t id, Found& out)
{
    if (!cb::activeRoot()) return CU_METERS_NO_PROJECT;
    mixer_internal::Channel ch;
    if (!guarded([&ch, id] { ch = mixer_internal::channelOfDevice(mixer_internal::channelDeviceById(id)); })) return CU_METERS_UNAVAILABLE;
    if (!ch.dev) return CU_METERS_GONE;
    if (ch.midi || !hasLevel(ch.dev)) return CU_METERS_NO_LEVEL;
    out = { ch.dev, id };
    return CU_METERS_OK;
}

int findAll(std::vector<Found>& out)
{
    if (!cb::activeRoot()) return CU_METERS_NO_PROJECT;
    std::vector<void*> all;
    const bool ok = guarded([&all, &out] {
        mixer_internal::audioChannels(all);
        for (void* dev : all) if (hasLevel(dev)) out.push_back({ dev, idOf(dev) });
    });
    return ok ? CU_METERS_OK : CU_METERS_UNAVAILABLE;
}

bool install(void (*onUpdate)(void* dev, int32_t ms))
{
    g_onUpdate = onUpdate;
    const hooks::HookSpec spec{ sym::get(kUpdate), reinterpret_cast<void*>(&hkUpdate), reinterpret_cast<void**>(&g_update), kUpdate };
    if (hooks::installCoreBatch(&spec, 1, CU_SVC_METERS_NAME, /*keepOnExit=*/false)) return true;
    g_broken = true;
    CU_LOGE("cubays.exp.meters: the hook could not be installed; no meters in this session");
    return false;
}

void listen(bool on) { g_listening = on && !g_broken; }

double clock()
{
    static const double tick = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1.0 / static_cast<double>(f.QuadPart); }();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) * tick;
}

bool cursor(bool& playing, double& seconds)
{
    bool there = false;
    return guarded([&] {
        const song::Transport transport;
        there = bool(transport);
        if (!there) return;
        playing = transport.playing();
        seconds = transport.position();
    }) && there;
}

bool toPpq(const std::string& mod, std::vector<double>& seconds)
{
    bool there = false;
    return guarded([&] {
        arrange::Project project;
        if (!arrange::findProject(mod, project).ok()) return;
        there = true;
        arrange::CubaseTimeMap map(project.iface);
        for (double& s : seconds) s = arrange::snapTicks(map.toTicks(s)) / arrange::kTicks;
    }) && there;
}

} // namespace cucu::service::meters
