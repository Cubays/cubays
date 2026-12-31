// Offline selftest of the core service cubays.exp.meters: what it makes of the levels of a meter (service_meters_logic.h), against a meter
// that falls and delays as Cubase's does, and the service itself (service_meters.cpp) on a Cubase that is not there. Exit code 0 = all passed.
#include <cmath>
#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include "runtime.h"
#include "service_logic.h"
#include "service_meters_host.h"
#include "service_meters_logic.h"

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {
bool g_ui = true;
std::string g_caller = "one";
} // namespace

namespace cucu {
bool liveHostId(const CuHost*, std::string& id) { id = g_caller; return !g_caller.empty(); }
bool onUiThread() { return g_ui; }
namespace service {
extern const Desc kMetersService;

// --- Cubase -------------------------------------------------------------------------------------------------------------
namespace meters {
namespace {
struct Fake { uint64_t id = 0; Levels levels; int status = CU_METERS_OK; };
std::map<int, Fake> g_channels;                                // the key is its address
void* devOf(int i) { return reinterpret_cast<void*>(static_cast<uintptr_t>(i)); }
int noOf(const void* dev) { return static_cast<int>(reinterpret_cast<uintptr_t>(dev)); }
void (*g_onUpdate)(void*, int32_t) = nullptr;
bool g_project = true, g_broken = false, g_refuses = false, g_listening = false, g_playing = false;
int g_installs = 0, g_reads = 0, g_cursors = 0;
double g_now = 100, g_place = 0;
} // namespace
bool resolve(std::string&) { return true; }
bool broken() { return g_broken; }
int find(uint64_t id, Found& out)
{
    if (!g_project) return CU_METERS_NO_PROJECT;
    for (auto& [i, c] : g_channels)
        if (c.id == id) { out = { devOf(i), id }; return c.status; }
    return CU_METERS_GONE;
}
int findAll(std::vector<Found>& out)
{
    if (!g_project) return CU_METERS_NO_PROJECT;
    for (auto& [i, c] : g_channels) if (c.status == CU_METERS_OK) out.push_back({ devOf(i), c.id });
    return CU_METERS_OK;
}
int read(void* dev, Levels& out, bool)
{
    ++g_reads;
    const Fake& c = g_channels.at(noOf(dev));
    out = c.levels;
    return c.status;
}
bool stillIs(const Found& c) { const auto at = g_channels.find(noOf(c.dev)); return at != g_channels.end() && at->second.id == c.id; }
bool install(void (*f)(void*, int32_t)) { ++g_installs; if (g_refuses) { g_broken = true; return false; } g_onUpdate = f; return true; }
void listen(bool on) { g_listening = on && !g_broken; }
double clock() { return g_now; }
bool cursor(bool& playing, double& seconds) { ++g_cursors; playing = g_playing; seconds = g_place; return true; }
bool toPpq(const std::string&, std::vector<double>& s) { if (!g_project) return false; for (double& x : s) x *= 2; return true; }   // 120 bpm
} // namespace meters
} // namespace service
} // namespace cucu

using namespace cucu::service;
using namespace cucu::service::meters;

namespace {

constexpr float kFall = 2.302585f;                             // 20 dB a second
float gain(double db) { return static_cast<float>(std::pow(10.0, db / 20)); }
bool about(double a, double b, double by) { return std::fabs(a - b) <= by; }

// Cubase's meter: the highest of a sound since the last update or what it has fallen to, shown after the latency.
struct Meter {
    std::function<double(double)> sound;                       // dB at a place in the project
    double latency = 0.020, last = 0;
    std::deque<std::pair<double, float>> waiting;              // due, level
    float shown = 0, before = 0;
    float update(double now, double from, double to)           // `from`..`to`: what the engine has played since the last update
    {
        double raw = -255;
        for (double t = from; t < to; t += 0.0005) raw = std::max(raw, sound(t));
        const float f = std::max(0.f, 1 - kFall * static_cast<float>(now - last));
        last = now;
        before = std::max(raw < -200 ? 0.f : gain(raw), before * f);
        waiting.push_back({ now + latency, before });
        while (!waiting.empty() && waiting.front().first <= now) { shown = waiting.front().second; waiting.pop_front(); }
        return shown;
    }
};

// One channel while the project plays. The engine is ahead of the cursor by the latency.
struct Player {
    Meter meter;
    Channel channel;
    Clock clock;
    double now = 50, place = 0, engine = 0, left = 0, right = 0;      // left, right: the cycle, when right is not 0
    bool wrapped = false;
    int n = 0;
    double next() { static const double steps[] = { 0.016, 0.0155, 0.031, 0.016, 0.0105, 0.016 }; return steps[n++ % 6]; }   // a timer of the UI thread; never sooner than a block of audio
    void tick(bool playing)
    {
        const double d = next();
        now += d;
        const double from = engine;
        if (playing) engine += d;
        Levels l;
        l.sides = 2;
        l.fall = kFall;
        l.level[0] = meter.update(now, from, engine);
        if (right > 0 && engine >= right) { engine -= right - left; wrapped = true; }
        place = std::max(0.0, engine - meter.latency);
        if (wrapped && place < left) place += right - left;
        else wrapped = false;
        clock.step(now, playing, place);
        channel.update(l, clock.at());
    }
    void play(double until) { while (place < until) tick(true); }
    void playFor(double seconds) { for (const double end = now + seconds; now < end;) tick(true); }
    void jump(double to) { place = engine = to; meter.shown = 0; meter.waiting.clear(); }
};

Levels mono(float level)
{
    Levels l;
    l.sides = 1;
    l.fall = kFall;
    l.level[0] = level;
    return l;
}

double burst(double t, double from, double to, double db) { return t >= from && t < to ? db : -20; }

void testPlaces()
{
    Player p;
    p.meter.sound = [](double t) { return burst(t, 4, 6, 3); };
    p.play(10);
    CHECK(p.channel.stretches() == 1 && p.channel.kept().size() == 1);
    const Stretch s = p.channel.kept()[0];
    CHECK(about(s.from, 4, 0.05) && about(s.to, 6, 0.07) && s.from < s.to);
    CHECK(about(s.highest, gain(3), 1e-4) && s.overs == 1 && s.playing && s.run == 1);
    CHECK(about(p.channel.highest(0), gain(3), 1e-4) && p.channel.highest(1) == 0 && p.channel.sides() == 2);

    // one sample; two hits 0.8 s apart are one stretch, 1.5 s apart two
    Player q;
    q.meter.sound = [](double t) { return std::max(burst(t, 2, 2.0005, 2), std::max(burst(t, 5, 5.05, 1), std::max(burst(t, 5.8, 5.85, 4), burst(t, 7.4, 7.5, 0.5)))); };
    q.play(10);
    CHECK(q.channel.stretches() == 3);
    const auto& k = q.channel.kept();
    CHECK(about(k[0].from, 2, 0.07) && about(k[0].to, 2, 0.07) && k[0].to - k[0].from < 0.06 && k[0].to >= 1.999);
    CHECK(about(k[1].from, 5, 0.05) && about(k[1].to, 5.85, 0.07) && k[1].overs == 2 && about(k[1].highest, gain(4), 1e-4));
    CHECK(about(k[2].from, 7.4, 0.05) && about(k[2].to, 7.5, 0.07) && k[2].overs == 1);

    // a sound that fades faster than the meter: the end is early by at most its fall down to 0 dB
    Player f;
    f.meter.sound = [](double t) { return t < 3 ? -60 : 6 - 40 * (t - 3); };      // over until 3.15
    f.play(6);
    CHECK(f.channel.stretches() == 1 && f.channel.kept()[0].to <= 3.19 && f.channel.kept()[0].to >= 3.0 && about(f.channel.kept()[0].from, 3, 0.05));

    // the UI thread stands still for two seconds while the level falls
    Channel u;
    Clock v;
    double t = 1;
    for (int i = 0; i < 40; ++i) {
        t += i == 25 ? 2 : 0.016;
        v.step(t, true, t);
        u.update(mono(i < 20 ? 1.6f + 0.01f * (i % 2) : 1.6f * std::pow(0.97f, float(i - 19))), v.at());
    }
    CHECK(u.stretches() == 1 && about(u.kept()[0].to, 1.32, 0.02));

    // the UI thread stands still within one long over, playing and not
    for (const bool plays : { true, false })
        for (const double stall : { 0.3, 1.5, 4.0 }) {
            Channel one;
            Clock c2;
            double now = 20, place = 5;
            for (int i = 0; i < 60; ++i) {
                const double by = i == 30 ? stall : 0.016;
                now += by;
                if (plays) place += by;
                c2.step(now, plays, place);
                one.update(mono(i < 5 ? 0 : 1.5f + 0.01f * (i % 2)), c2.at());
            }
            CHECK(one.stretches() == 1 && one.kept()[0].overs == 1 && one.kept()[0].to == place);
        }

    // nothing over: exactly 0 dB is none, but for an output, where Cubase lights the lamp
    Player z;
    z.meter.sound = [](double) { return 0.0; };
    z.play(2);
    CHECK(z.channel.stretches() == 0 && about(z.channel.highest(0), 1, 1e-6));
    Channel out;
    Levels l;
    l.sides = 1; l.fall = kFall; l.limit = 0.99999994f; l.level[0] = 1;
    Clock c;
    for (int i = 0; i < 20; ++i) { c.step(i * 0.016, true, i * 0.016); out.update(l, c.at()); }
    CHECK(out.stretches() == 1);
}

void testRuns()
{
    // a cycle with an over up to its end: nothing of it at the start of the next round
    Player p;
    p.meter.sound = [](double t) { return burst(t, 1.9, 9, 3 + 0.2 * std::sin(300 * t)); };    // the last before the jump is not the loudest
    p.left = 1; p.right = 2.1;
    p.playFor(1.1 * 3 + 1);
    CHECK(p.channel.stretches() == 3);
    Player still;                                               // peaks all the same for a second, then only the fall, seen unevenly
    still.meter.sound = [](double t) { return burst(t, 0.5, 1.5, 3); };
    still.right = 1.5;
    still.playFor(4.6);
    CHECK(still.channel.stretches() == 3);
    for (const Stretch& s : still.channel.kept()) CHECK(about(s.from, 0.5, 0.07) && about(s.to, 1.5, 0.07));
    int run = 0;
    for (const Stretch& s : p.channel.kept()) CHECK(s.run == ++run && about(s.from, 1.9, 0.07) && about(s.to, 2.1, 0.07) && s.overs == 1);

    // one at both ends of the cycle: a short one at the start is counted with that at the end, a longer one has its place; and one all the way
    Player b;
    b.meter.sound = [](double t) { return std::max(burst(t, 0.0, 0.02, 4), burst(t, 1.9, 9, 3)); };
    b.right = 2;
    b.playFor(5);
    CHECK(b.channel.stretches() == 3 && about(b.channel.kept()[1].from, 1.9, 0.07) && about(b.channel.kept()[1].highest, gain(4), 1e-4) && about(b.channel.highest(0), gain(4), 1e-4));
    Player d;
    d.meter.sound = [](double t) { return std::max(burst(t, 0.0, 0.2, 4), burst(t, 1.9, 9, 3)); };
    d.right = 2;
    d.playFor(5);
    CHECK(d.channel.stretches() == 5 && d.channel.kept()[2].from < 0.03 && about(d.channel.kept()[2].to, 0.2, 0.07) && d.channel.kept()[2].run == 2);
    Player w;
    w.meter.sound = [](double t) { return 3 + 0.001 * std::sin(40 * t); };
    w.right = 2;
    w.playFor(5);
    CHECK(w.channel.stretches() == 3);
    for (const Stretch& s : w.channel.kept()) CHECK(s.from < 0.035 && s.overs == 1);

    // forward, within the over: two stretches, and no place between them
    p.right = 0;
    p.jump(3);
    p.play(3.5);
    p.jump(5);
    p.play(5.5);
    const Stretch x = p.channel.kept().back(), y = p.channel.kept()[p.channel.kept().size() - 2];
    CHECK(x.from >= 4.99 && x.from < 5.07 && y.to < 3.55 && x.run == y.run + 1);

    // stop: the last level stands still for a moment and falls
    const int had = p.channel.stretches();
    const auto standing = [&](float level) { p.now += 0.016; p.clock.step(p.now, false, p.place); p.channel.update(mono(level), p.clock.at()); };
    for (int i = 0; i < 60; ++i) standing(i < 7 ? gain(3) : gain(3 - 0.3 * (i - 6)));
    CHECK(p.channel.stretches() == had);
    // and something that is played by hand then
    for (int i = 0; i < 60; ++i) standing(i < 20 || i > 40 ? 0 : 1.5f + 0.01f * (i % 2));
    const Stretch hand = p.channel.kept().back();
    CHECK(p.channel.stretches() == had + 1 && !hand.playing && hand.from == p.place && hand.to == p.place);

    // the UI thread was busy while the song jumped, and is slow for a moment
    Channel slow;
    Clock j;
    double when = 0, where = 45;
    const auto passes = [&](double seconds, double to, float level) { when += seconds; where = to; j.step(when, true, where); slow.update(mono(level), j.at()); };
    for (int i = 0; i < 40; ++i) passes(0.016, where + 0.016, 1.4f + 0.01f * (i % 2));
    passes(6, 42.4, 1.41f);
    passes(0.045, 42.445, 1.4f);
    passes(0.045, 42.49, 1.41f);
    for (int i = 0; i < 40; ++i) passes(0.016, where + 0.016, 0.1f);
    CHECK(slow.stretches() == 1);

    // playback starts in the middle of an over: the meter shows it before the cursor moves
    Channel h;
    Clock k;
    for (int i = 0; i < 100; ++i) {
        k.step(9 + i * 0.016, i > 52, i > 52 ? 7 + (i - 52) * 0.016 : 7);
        h.update(mono(i < 50 ? 0 : 1.5f + 0.01f * (i % 2)), k.at());
    }
    CHECK(h.stretches() == 1 && h.kept()[0].playing && h.kept()[0].from == 7 && h.kept()[0].run == 2 && about(h.kept()[0].to, 7.752, 1e-6));

    Clock c;
    c.step(1, false, 7);
    CHECK(c.at().run == 1 && c.at().from == 7);
    c.step(1.016, false, 7);
    CHECK(c.at().run == 1);
    c.step(1.032, false, 8);                                    // a click in the ruler
    CHECK(c.at().run == 2 && c.at().from == 8);
    c.step(1.048, false, 8.012);                                // it starts, and says so in the next round only
    CHECK(c.at().run == 3 && c.at().playing);
    c.step(1.064, true, 8.028);
    CHECK(c.at().run == 3 && c.at().from == 8.012);
    c.step(1.08, true, 8.028);                                  // the cursor may stand still at first
    CHECK(c.at().run == 3);
    c.step(1.6, true, 8.55);                                    // the UI thread was busy
    CHECK(c.at().run == 3 && c.at().from == 8.028 && c.at().to == 8.55);
    c.step(1.616, true, 8.548);                                 // the cursor may tremble
    CHECK(c.at().run == 3 && c.at().from == 8.548);
    c.step(1.632, true, 8.5);
    CHECK(c.at().run == 4 && c.at().from == 8.5);
    c.restart();
    c.step(1.648, true, 8.516);
    CHECK(c.at().run == 1 && c.at().from == 8.516);
}

void testCut()
{
    Channel c;
    Clock clock;
    Levels l;
    l.sides = 1; l.fall = kFall;
    double t = 0;
    const auto hit = [&](float level) {
        for (int i = 0; i < 100; ++i) { t += 0.016; l.level[0] = i == 50 ? level : 0; clock.step(t, true, t); c.update(l, clock.at()); }
    };
    hit(0.5f);
    for (int i = 0; i < CU_METERS_MAX_OVERS; ++i) hit(1.5f + 0.01f * i);
    CHECK(c.kept().size() == CU_METERS_MAX_OVERS && c.stretches() == CU_METERS_MAX_OVERS);
    hit(1.4f);
    CHECK(c.kept().size() == CU_METERS_MAX_OVERS && c.stretches() == CU_METERS_MAX_OVERS + 1 && about(c.kept().back().highest, 2.13, 1e-6) && about(c.kept().front().highest, 1.5, 1e-6));   // lower than all of them
    hit(3);
    CHECK(c.stretches() == CU_METERS_MAX_OVERS + 2 && about(c.kept().front().highest, 1.51, 1e-6) && c.kept().back().highest == 3);
    hit(1.2f);
    hit(1.55f);
    CHECK(c.kept().size() == CU_METERS_MAX_OVERS && about(c.kept().front().highest, 1.52, 1e-6) && about(c.kept().back().highest, 1.55, 1e-6));
    for (size_t i = 1; i < c.kept().size(); ++i) CHECK(c.kept()[i - 1].from < c.kept()[i].from);
}

// --- the service ---------------------------------------------------------------------------------------------------------

int32_t g_ms = 0;
// One round of Cubase's timer.
void turn(double seconds = 0.016)
{
    g_now += seconds;
    if (g_playing) g_place += seconds;
    ++g_ms;
    if (g_listening) for (auto& [i, c] : g_channels) g_onUpdate(devOf(i), g_ms);
}
void level(int i, float left, float right) { g_channels[i].levels.level = { left, right }; }

void testService()
{
    std::string why;
    g_playing = true;                                          // the hook stops all threads for a moment: not now
    CHECK(kMetersService.init(why) && g_installs == 0);
    g_playing = false;
    g_refuses = true;
    CHECK(!kMetersService.init(why) && !why.empty());
    g_refuses = g_broken = false;
    g_installs = 0;
    const auto* api = static_cast<const CuMetersApi*>(kMetersService.init(why));
    const CuHost* self = reinterpret_cast<const CuHost*>(8);
    CHECK(api && api->abiVersion == 1 && api->structSize == sizeof *api);
    for (int i : { 1, 2, 3 }) { g_channels[i].id = 10 + i; g_channels[i].levels.sides = 2; g_channels[i].levels.fall = kFall; g_channels[i].levels.position = 3; }
    g_channels[4].id = 14;
    g_channels[4].status = CU_METERS_NO_LEVEL;

    // read
    CuMeterLevels now = { sizeof now };
    level(1, 0.5f, 0);
    g_channels[1].levels.loudest = 0.5f; g_channels[1].levels.highest = 2; g_channels[1].levels.clipped = true;
    CHECK(api->read(11, &now) == CU_METERS_OK && now.structSize == sizeof now && now.sides == 2 && now.position == CU_METERS_POST_PANNER && now.flags == CU_METERS_CLIPPED);
    CHECK(about(now.level[0], -6.0206, 1e-4) && now.level[1] == CU_METERS_SILENCE_DB && about(now.highest, 6.0206, 1e-4) && about(now.loudest, -6.0206, 1e-4));
    CHECK(api->read(14, &now) == CU_METERS_NO_LEVEL && api->read(99, &now) == CU_METERS_GONE && api->read(0, &now) == CU_METERS_BAD_ARG && api->read(11, nullptr) == CU_METERS_BAD_ARG);
    now.structSize = 8;
    CHECK(api->read(11, &now) == CU_METERS_BAD_ARG && g_installs == 1);

    // no watch, bad arguments
    CuMeterWatch w = { sizeof w };
    CuMeterChannel c = { sizeof c };
    CuMeterOver o[4];
    const CuDeviceId bad[] = { 99, 14 }, some[] = { 12, 99, 12, 11 };
    CHECK(api->result(self, &w) == CU_METERS_NO_WATCH && api->stop(self) == CU_METERS_NO_WATCH && api->channel(self, 11, &c, o, 4) == CU_METERS_NO_WATCH);
    CHECK(api->watch(self, bad, 2, 0) == CU_METERS_GONE && api->watch(self, bad + 1, 1, 0) == CU_METERS_NO_LEVEL);
    CHECK(api->watch(self, nullptr, 1, 0) == CU_METERS_BAD_ARG && api->watch(self, some, 0, 0) == CU_METERS_BAD_ARG && api->watch(self, some, -1, 0) == CU_METERS_BAD_ARG);
    CHECK(api->watch(self, nullptr, 0, -1) == CU_METERS_BAD_ARG && api->watch(self, nullptr, 0, CU_METERS_MAX_SECONDS + 1) == CU_METERS_BAD_ARG && api->watch(self, nullptr, 0, NAN) == CU_METERS_BAD_ARG);
    CHECK(g_installs == 1 && !g_listening);

    // two channels, one goes over; Cubase is asked once a round
    CHECK(api->watch(self, some, 4, 0) == 2 && g_installs == 1 && g_listening);
    level(1, 0.25f, 0.25f);
    g_reads = g_cursors = 0;
    turn();
    CHECK(g_reads == 2 && g_cursors == 1);
    g_playing = true;
    for (int i = 0; i < 100; ++i) { level(1, 0.25f + 0.001f * (i % 2), 0.25f); level(2, i >= 50 && i < 60 ? 1.5f + 0.001f * (i % 2) : 0.1f, 0); turn(); }
    CHECK(api->result(self, &w) == CU_METERS_OK && w.state == CU_METERS_RUNNING && w.channels == 2 && w.over == 1 && w.runs == 2 && w.limitSeconds == CU_METERS_DEFAULT_SECONDS && about(w.seconds, 1.616, 1e-6));
    CuDeviceId ids[4] = {};
    CHECK(api->watched(self, 0, ids, 4) == 2 && ids[0] == 12 && ids[1] == 11 && api->watched(self, 1, ids, 0) == 1 && api->watched(self, 1, ids, 4) == 1 && ids[0] == 12);
    CHECK(api->channel(self, 12, &c, o, 4) == 1 && c.stretches == 1 && c.flags == 0 && c.sides == 2 && about(c.highest[0], 3.5276, 1e-3) && c.highest[1] == CU_METERS_SILENCE_DB);
    CHECK(about(o[0].fromSeconds, 0.8, 1e-6) && about(o[0].toSeconds, 0.96, 1e-6) && about(o[0].fromPpq, 1.6, 1e-6) && about(o[0].toPpq, 1.92, 1e-6) && o[0].overs == 1 && o[0].run == 2 && o[0].flags == 0);
    CHECK(api->channel(self, 11, &c, nullptr, 0) == 0 && about(c.highest[0], -12.007, 0.01) && api->channel(self, 13, &c, o, 4) == CU_METERS_GONE);
    CHECK(api->channel(self, 12, nullptr, o, 0) == 1 && api->channel(self, 12, nullptr, nullptr, 0) == 1 && api->channel(self, 12, &c, o, -1) == CU_METERS_BAD_ARG);

    // another mod watches everything; the runs of each count from 1
    g_caller = "two";
    CHECK(api->result(self, &w) == CU_METERS_NO_WATCH && api->watch(self, nullptr, 0, 2) == 3);
    level(2, 0.1f, 0);
    g_reads = 0;
    turn();
    CHECK(g_reads == 3 && api->result(self, &w) == CU_METERS_OK && w.runs == 1 && w.channels == 3 && w.over == 0);
    level(3, 2, 2);
    turn();
    CHECK(api->channel(self, 13, &c, o, 4) == 1 && o[0].run == 1);
    // the time of a watch is over: that one ends, the other one goes on
    for (int i = 0; i < 200; ++i) turn();
    CHECK(api->result(self, &w) == CU_METERS_OK && w.state == CU_METERS_TIME_OVER && about(w.seconds, 2, 1e-6) && api->channel(self, 13, &c, o, 4) == 1 && g_listening);
    kMetersService.onModDisconnect("two", false);
    CHECK(api->result(self, &w) == CU_METERS_NO_WATCH && g_listening);
    g_caller = "one";

    // a channel is deleted, and another one gets its memory
    g_channels[2].id = 77;
    level(2, 3, 3);
    turn();
    CHECK(api->channel(self, 12, &c, o, 4) == 1 && about(c.highest[0], 3.5276, 1e-3));

    // it comes back as another object: heard again, and what was seen stays
    g_channels[5] = g_channels[2];
    g_channels[5].id = 12;
    level(5, 0.3f, 4);
    g_reads = 0;
    for (int i = 0; i < 150; ++i) { level(5, 0.3f + 0.001f * (i % 2), 4 + 0.01f * (i % 2)); turn(); }
    CHECK(api->channel(self, 12, &c, o, 4) == 2 && about(c.highest[0], 3.5276, 1e-3) && c.highest[1] > 12);
    g_channels.erase(5);
    turn();

    // stop keeps the results
    CHECK(api->stop(self) == CU_METERS_OK && !g_listening && api->stop(self) == CU_METERS_OK);
    CHECK(api->result(self, &w) == CU_METERS_OK && w.state == CU_METERS_STOPPED && w.channels == 2 && w.over == 1);
    const double seconds = w.seconds;
    g_now += 5;
    CHECK(api->result(self, &w) == CU_METERS_OK && w.seconds == seconds);

    // a new watch begins with nothing, and an over it did not see begin and that only falls is none of it
    level(1, 1.5f, 0);
    CHECK(api->watch(self, nullptr, 0, 0) == 3 && g_installs == 1);
    float falling = 1.5f;
    for (int i = 0; i < 100; ++i) { level(1, falling, 0); turn(); falling *= 1 - kFall * 0.016f; }
    CHECK(api->channel(self, 11, &c, o, 4) == 0 && c.highest[0] == CU_METERS_SILENCE_DB && c.sides == 2);

    // nobody asks and nothing moves: over all the same
    g_now += 700;
    CHECK(api->result(self, &w) == CU_METERS_OK && w.state == CU_METERS_TIME_OVER && about(w.seconds, 600, 1e-6) && !g_listening);

    // another project
    CHECK(api->watch(self, nullptr, 0, 0) == 3 && g_listening);
    meters::onProjectChanged();
    CHECK(!g_listening && api->result(self, &w) == CU_METERS_OK && w.state == CU_METERS_OTHER_PROJECT && w.channels == 0 && api->channel(self, 11, &c, o, 4) == CU_METERS_GONE);
    g_project = false;
    CHECK(api->watch(self, nullptr, 0, 0) == CU_METERS_NO_PROJECT && api->watch(self, some, 4, 0) == CU_METERS_NO_PROJECT && api->read(11, &now) == CU_METERS_BAD_ARG);
    g_project = true;

    // not the UI thread, a mod that is gone, a fault, the end
    g_ui = false;
    CHECK(api->watch(self, nullptr, 0, 0) == CU_METERS_BAD_ARG && api->result(self, &w) == CU_METERS_BAD_ARG);
    g_ui = true;
    g_caller.clear();
    CHECK(api->watch(self, nullptr, 0, 0) == CU_METERS_BAD_ARG);
    g_caller = "one";
    CHECK(api->watch(self, nullptr, 0, 0) == 3);
    g_broken = true;
    CHECK(api->result(self, &w) == CU_METERS_UNAVAILABLE && api->watch(self, nullptr, 0, 0) == CU_METERS_UNAVAILABLE);
    g_broken = false;
    kMetersService.onBeforeStopMods();
    CHECK(!g_listening && api->watch(self, nullptr, 0, 0) == CU_METERS_UNAVAILABLE);
}

} // namespace

int main()
{
    testPlaces();
    testRuns();
    testCut();
    testService();
    std::printf("service_meters_selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
