// Core service "cubays.exp.meters" v1 (sdk/include/cubays/service_meters.h): the function table and the watches of the mods. What is made of
// a level: service_meters_logic.h. Reading Cubase and the hook: service_meters_host.cpp.
//
// Hooking a function stops all threads for 1 to 2 ms, those of the audio too: longer than a block of 64 samples. So the hook goes in when a mod
// asks for the service for the first time and nothing plays, else with the first watch. Without a watch it only passes on.
#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <cubays/service_meters.h>
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_logic.h"
#include "service_meters_host.h"
#include "service_meters_logic.h"
#include "service_mixer_logic.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::meters {
namespace {

using mixer::logic::dbOfGain;

struct Watched { Found at; Channel seen; double heard = 0; };      // heard: the last update, or when it was looked for

struct Watch {
    int state = CU_METERS_RUNNING;
    double began = 0, ended = 0, limit = 0;
    int runBefore = 0, runs = 0;                             // Step::run counts for all watches
    std::vector<Watched> channels;                           // in the order they were given
    std::unordered_map<const void*, size_t> byDevice;
    bool running() const { return state == CU_METERS_RUNNING; }
};

std::unordered_map<std::string, Watch> g_watches;
Clock g_clock;
int32_t g_round = 0;
double g_looked = 0;
bool g_hooked = false, g_stopped = false;

bool listening()
{
    const bool any = std::any_of(g_watches.begin(), g_watches.end(), [](const auto& w) { return w.second.running(); });
    listen(any);
    return any;
}

void end(Watch& w, int state, double now)
{
    if (!w.running()) return;
    w.state = state;
    w.ended = now;
}

void endOverdue(double now)
{
    for (auto& [mod, w] : g_watches) if (now - w.began >= w.limit) end(w, CU_METERS_TIME_OVER, w.began + w.limit);
    listening();
}

// A channel that Undo brings back, or that Cubase makes anew, can be another object with the same id. One at a time: a look by id takes a while.
void lookForLost(double now)
{
    if (now - g_looked < 0.1) return;
    for (auto& [mod, w] : g_watches) {
        for (size_t i = 0; w.running() && i < w.channels.size(); ++i) {
            Watched& c = w.channels[i];
            if (now - c.heard < 1) continue;
            g_looked = c.heard = now;
            Found at;
            if (find(c.at.id, at) != CU_METERS_OK) return;
            w.byDevice.erase(c.at.dev);
            w.byDevice[at.dev] = i;
            c.at = at;
            return;
        }
    }
}

// All channels of a round have the same place: read once, with the first of them.
bool nextRound(int32_t ms)
{
    bool playing = false;
    double place = 0;
    if (g_clock.at().run && ms == g_round) return true;
    const double now = clock();
    endOverdue(now);
    if (!cursor(playing, place)) return false;
    g_round = ms;
    g_clock.step(now, playing, place);
    lookForLost(now);
    for (auto& [mod, w] : g_watches) if (w.running()) w.runs = g_clock.at().run - w.runBefore;
    return true;
}

void onUpdate(void* dev, int32_t ms)
{
    if (!onUiThread() || !nextRound(ms)) return;
    Levels levels;
    bool have = false;
    for (auto& [mod, w] : g_watches) {
        if (!w.running()) continue;
        const auto at = w.byDevice.find(dev);
        if (at == w.byDevice.end()) continue;
        Watched& c = w.channels[at->second];
        if (!stillIs(c.at)) { w.byDevice.erase(at); continue; }   // deleted, and another channel has its memory now
        if (!have && read(dev, levels, false) != CU_METERS_OK) return;
        have = true;
        c.heard = g_clock.at().now;
        c.seen.update(levels, g_clock.at());
    }
}

int check(const CuHost* self, std::string& mod)
{
    if (!onUiThread() || !liveHostId(self, mod)) return CU_METERS_BAD_ARG;
    return g_stopped || broken() ? CU_METERS_UNAVAILABLE : CU_METERS_OK;
}

int watchOf(const CuHost* self, std::string& mod, Watch*& out)
{
    if (const int r = check(self, mod)) return r;
    endOverdue(clock());
    const auto at = g_watches.find(mod);
    if (at == g_watches.end()) return CU_METERS_NO_WATCH;
    out = &at->second;
    return CU_METERS_OK;
}

int svcRead(CuDeviceId channel, CuMeterLevels* out)
{
    if (!onUiThread() || !channel || !abi::sizeOk(out, sizeof(CuMeterLevels))) return CU_METERS_BAD_ARG;
    if (g_stopped || broken()) return CU_METERS_UNAVAILABLE;
    Found at;
    Levels l;
    if (const int r = find(channel, at)) return r;
    if (const int r = read(at.dev, l, true)) return r;
    CuMeterLevels full{};
    full.flags = l.clipped ? CU_METERS_CLIPPED : 0;
    full.position = l.position;
    full.sides = l.sides;
    full.highest = dbOfGain(l.highest);
    full.loudest = dbOfGain(l.loudest);
    for (int i = 0; i < kSides; ++i) full.level[i] = dbOfGain(l.level[i]);
    abi::copyOut(out, full);
    return CU_METERS_OK;
}

int svcWatch(const CuHost* self, const CuDeviceId* channels, int count, double seconds)
{
    std::string mod;
    if (const int r = check(self, mod)) return r;
    if (count < 0 || (count > 0) != (channels != nullptr) || !(seconds >= 0 && seconds <= CU_METERS_MAX_SECONDS)) return CU_METERS_BAD_ARG;
    std::vector<Found> found;
    int status = channels ? CU_METERS_OK : findAll(found);
    for (int i = 0; i < count; ++i) {
        Found at;
        const int r = find(channels[i], at);
        if (r == CU_METERS_OK) found.push_back(at);
        else if (r == CU_METERS_NO_PROJECT || r == CU_METERS_UNAVAILABLE) return r;
        else if (!status) status = r;
    }
    if (found.empty()) return status ? status : CU_METERS_GONE;
    if (!g_hooked && !(g_hooked = install(onUpdate))) return CU_METERS_UNAVAILABLE;

    const bool others = listening();
    if (!others) g_clock.restart();                          // its last place is from an earlier watch
    Watch w;
    w.began = clock();
    w.limit = seconds > 0 ? seconds : CU_METERS_DEFAULT_SECONDS;
    w.runBefore = std::max(0, g_clock.at().run - 1);         // the run that goes on is its first
    for (const Found& f : found)
        if (w.byDevice.emplace(f.dev, w.channels.size()).second) w.channels.push_back({ f, {}, w.began });
    const int n = static_cast<int>(w.channels.size());
    g_watches[mod] = std::move(w);
    listening();
    return n;
}

int svcResult(const CuHost* self, CuMeterWatch* out)
{
    std::string mod;
    Watch* w = nullptr;
    if (!abi::sizeOk(out, sizeof(CuMeterWatch))) return CU_METERS_BAD_ARG;
    if (const int r = watchOf(self, mod, w)) return r;
    CuMeterWatch full{};
    full.state = w->state;
    full.seconds = (w->running() ? clock() : w->ended) - w->began;
    full.limitSeconds = w->limit;
    full.channels = static_cast<int32_t>(w->channels.size());
    full.over = static_cast<int32_t>(std::count_if(w->channels.begin(), w->channels.end(), [](const Watched& c) { return c.seen.stretches() > 0; }));
    full.runs = w->runs;
    abi::copyOut(out, full);
    return CU_METERS_OK;
}

int svcWatched(const CuHost* self, int overOnly, CuDeviceId* out, int cap)
{
    std::string mod;
    Watch* w = nullptr;
    if (cap < 0) return CU_METERS_BAD_ARG;
    if (const int r = watchOf(self, mod, w)) return r;
    int n = 0;
    for (const Watched& c : w->channels) {
        if (overOnly && !c.seen.stretches()) continue;
        if (out && n < cap) out[n] = c.at.id;
        ++n;
    }
    return n;
}

int svcChannel(const CuHost* self, CuDeviceId channel, CuMeterChannel* out, CuMeterOver* overs, int cap)
{
    std::string mod;
    Watch* w = nullptr;
    if (cap < 0 || (out && !abi::sizeOk(out, sizeof(CuMeterChannel)))) return CU_METERS_BAD_ARG;
    if (const int r = watchOf(self, mod, w)) return r;
    const auto c = std::find_if(w->channels.begin(), w->channels.end(), [channel](const Watched& x) { return x.at.id == channel; });
    if (c == w->channels.end()) return CU_METERS_GONE;
    const std::vector<Stretch> kept = c->seen.kept();
    const int give = overs ? std::min(cap, static_cast<int>(kept.size())) : 0;
    std::vector<double> ppq;
    for (int i = 0; i < give; ++i) ppq.insert(ppq.end(), { kept[i].from, kept[i].to });
    if (give && !toPpq(mod, ppq)) return broken() ? CU_METERS_UNAVAILABLE : CU_METERS_NO_PROJECT;
    for (int i = 0; i < give; ++i) {
        const Stretch& s = kept[i];
        overs[i] = { ppq[2 * i], ppq[2 * i + 1], s.from, s.to, dbOfGain(s.highest), s.overs, s.run - w->runBefore, s.playing ? 0u : CU_METERS_NOT_PLAYING, 0 };
    }
    if (out) {
        CuMeterChannel full{};
        full.flags = c->seen.stretches() > static_cast<int>(kept.size()) ? CU_METERS_CUT : 0;
        full.sides = c->seen.sides();
        full.stretches = c->seen.stretches();
        for (int i = 0; i < kSides; ++i) full.highest[i] = dbOfGain(c->seen.highest(i));
        abi::copyOut(out, full);
    }
    return static_cast<int>(kept.size());
}

int svcStop(const CuHost* self)
{
    std::string mod;
    Watch* w = nullptr;
    if (const int r = watchOf(self, mod, w)) return r;
    end(*w, CU_METERS_STOPPED, clock());
    listening();
    return CU_METERS_OK;
}

CuMetersApi g_table = { CU_METERS_API_VERSION, (uint32_t)sizeof(CuMetersApi), 0, 0, svcRead, svcWatch, svcResult, svcWatched, svcChannel, svcStop };

const void* init(std::string& why)
{
    bool playing = false;
    double place = 0;
    if (!resolve(why)) return nullptr;
    if (!g_hooked && cursor(playing, place) && !playing && !(g_hooked = install(onUpdate))) why = "the hook could not be installed";
    return broken() ? nullptr : &g_table;
}

void modGone(const std::string& mod, bool)
{
    g_watches.erase(mod);
    listening();
}

void stop()
{
    g_stopped = true;
    g_watches.clear();
    listen(false);
}

} // namespace

// The channels go with the project that was active.
void onProjectChanged()
{
    const double now = g_watches.empty() ? 0 : clock();
    for (auto& [mod, w] : g_watches) {
        end(w, CU_METERS_OTHER_PROJECT, now);
        w.state = CU_METERS_OTHER_PROJECT;
        w.channels.clear();
        w.byDevice.clear();
    }
    listen(false);
}

} // namespace cucu::service::meters

namespace cucu::service {

extern const Desc kMetersService = {
    CU_SVC_METERS_NAME, CU_METERS_API_VERSION, true, meters::init, meters::modGone, meters::stop, nullptr, nullptr,
};

} // namespace cucu::service
