// Offline selftest of the core service cubays.exp.modifiers: what Cubase takes and in which order it has to be written
// (service_modifiers_logic.h), and the service itself (service_modifiers.cpp) on a Cubase that is not there. Exit code 0 = all passed.
#include <windows.h>
#include <cstdio>
#include <string>
#include <vector>
#include "log.h"
#include "runtime.h"
#include "service_arrange_internal.h"
#include "service_logic.h"
#include "service_modifiers_host.h"
#include "service_modifiers_logic.h"

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

using namespace cucu::service::modifiers;
using logic::End;
using logic::Triple;

// --- a set of modifiers that behaves as Cubase's (0x220A520): each end stops at the other one, a new target forgets both -----
namespace {
struct Host {
    CuModifiers is{};
    bool        ui = true, project = true, there = true, layer = false, writable = true, faults = false, deaf = false;
    int         writes = 0;
} g;
int g_track = 0;
CuTrack track() { return reinterpret_cast<CuTrack>(&g_track); }

int32_t clamped(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }
void step(Triple& t, bool random, const logic::Step& s)
{
    const auto limits = [&] { return random ? logic::randomLimits(t.target) : logic::rangeLimits(t.target); };
    switch (s.what) {
    case End::Target: t.target = s.value; t.min = t.max = logic::freshEnd(random, s.value); break;
    case End::Min: t.min = clamped(s.value, limits().min, t.max); break;
    case End::Max: t.max = clamped(s.value, t.min, limits().max); break;
    }
}
Triple written(bool random, Triple now, const Triple& want)
{
    for (const logic::Step& s : logic::stepsTo(random, now, want)) step(now, random, s);
    return now;
}
CuModifiers fresh()
{
    CuModifiers m{};
    m.fields = CU_MODIFIERS_ALL;
    m.on = 1;
    m.velocityPercent = m.lengthPercent = 100;
    m.range[0] = m.range[1] = { 0, 1, 1 };
    return m;
}
CuModifiers want(uint32_t fields) { CuModifiers m = fresh(); m.structSize = sizeof m; m.fields = fields; return m; }
} // namespace

namespace cucu {
bool liveHostId(const CuHost* self, std::string& id) { id = "one"; return self != nullptr; }
bool onUiThread() { return g.ui; }
const std::string& currentOwner() { static const std::string one = "one"; return one; }
void logWrite(Level, const char*, const char*, ...) {}
namespace cb { long faultFilterOuter() { return EXCEPTION_EXECUTE_HANDLER; } }
namespace service {
extern const Desc kModifiersService;
namespace arrange {
State g_arr;
bool resolveHost(std::string&) { return true; }
Verdict findProject(const std::string&, Project&) { return { g.project ? CU_ARR_OK : CU_ARR_NO_PROJECT }; }
} // namespace arrange
namespace modifiers {
bool resolve(std::string&) { return true; }
int find(CuTrack t, int32_t layer, Owner& out)
{
    if (!t || !g.there) return CU_MODIFIERS_GONE;
    out = { &g, &g, layer != 0 };
    return CU_MODIFIERS_OK;
}
void read(const Owner&, CuModifiers& out)
{
    if (g.faults) RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
    out = g.is;
}
void write(const Owner&, const CuModifiers& w, uint32_t fields)
{
    ++g.writes;
    if (g.deaf) return;
    if (fields & CU_MODIFIERS_ON) g.is.on = w.on;
    if (fields & CU_MODIFIERS_TRANSPOSE) g.is.transpose = w.transpose;
    if (fields & CU_MODIFIERS_VEL_COMP) g.is.velocityPercent = logic::tenthsOf(w.velocityPercent) / 10.0;
    if (fields & CU_MODIFIERS_RANGE_1) {
        const Triple t = written(false, logic::tripleOf(g.is.range[0]), logic::tripleOf(w.range[0]));
        g.is.range[0] = { t.target, t.min, t.max };
    }
}
bool canWrite() { return g.writable; }
} // namespace modifiers
} // namespace service
} // namespace cucu

// ------------------------------------------------------------------------------------------------------------------------
static void testTriples()
{
    // Whatever was there and whatever is wanted, it is there afterwards.
    int wrong = 0;
    for (const bool random : { true, false })
        for (int from = 0; from <= 4; ++from)
            for (int to = 0; to <= 4; ++to) {
                const logic::Limits a = random ? logic::randomLimits(from) : logic::rangeLimits(from), b = random ? logic::randomLimits(to) : logic::rangeLimits(to);
                const int32_t olds[] = { a.min, a.min + 1, 60, a.max }, news[] = { b.min, b.min + 1, 61, b.max };
                for (int i = 0; i < 4; ++i) for (int j = i; j < 4; ++j) for (int k = 0; k < 4; ++k) for (int l = k; l < 4; ++l) {
                    const Triple now{ from, olds[i], olds[j] }, w{ to, news[k], news[l] };
                    if (!logic::tripleOk(random, w) || !logic::sameTriple(written(random, now, w), w)) ++wrong;
                }
            }
    CHECK(wrong == 0);
    CHECK(logic::stepsTo(false, { 3, 10, 20 }, { 3, 10, 20 }).empty());
    CHECK(logic::stepsTo(true, { 1, -5, 5 }, { 0, 7, 9 }).size() == 1);         // off: the ends mean nothing
    CHECK(logic::stepsTo(false, { 3, 50, 60 }, { 3, 10, 20 }).front().what == End::Min);
    CHECK(logic::stepsTo(false, { 3, 10, 20 }, { 3, 50, 60 }).front().what == End::Max);
    CHECK(!logic::tripleOk(true, { 5, 0, 0 }) && !logic::tripleOk(true, { -1, 0, 0 }) && !logic::tripleOk(true, { 2, 0, 121 }) && !logic::tripleOk(true, { 2, 5, 4 }));
    CHECK(logic::tripleOk(true, { 1, -500, 500 }) && !logic::tripleOk(true, { 3, -500, 0 }));
    CHECK(!logic::tripleOk(false, { 1, 0, 127 }) && logic::tripleOk(false, { 4, 0, 127 }) && !logic::tripleOk(false, { 4, 0, 128 }));
}

static void testPercent()
{
    int wrong = 0;
    for (int32_t t = logic::kTenths.min; t <= logic::kTenths.max; ++t)
        if (static_cast<int32_t>(std::floor(logic::percentFor(t) * 10.0f)) != t || std::abs(logic::percentFor(t) - t / 10.0f) > 0.01f) ++wrong;
    CHECK(wrong == 0);
    CHECK(logic::percentOf(1, 2) == 50 && logic::percentOf(10, 1) == 1000 && logic::percentOf(1, 0) == 0);
    CHECK(logic::percentOk(1) && logic::percentOk(1000) && !logic::percentOk(0.9) && !logic::percentOk(1000.1) && !logic::percentOk(NAN) && !logic::percentOk(-50) && !logic::percentOk(1e12));
}

static void testCheck()
{
    CuModifiers w = want(0);
    CHECK(logic::check(w, false) == CU_MODIFIERS_BAD_ARG);
    w = want(1u << 9);
    CHECK(logic::check(w, false) == CU_MODIFIERS_BAD_ARG);
    w = want(CU_MODIFIERS_ALL);
    CHECK(logic::check(w, false) == CU_MODIFIERS_OK);
    CHECK(logic::check(w, true) == CU_MODIFIERS_WRONG_KIND);
    w.transpose = 128;
    CHECK(logic::check(w, false) == CU_MODIFIERS_OUT_OF_RANGE);
    w.fields &= ~static_cast<uint32_t>(CU_MODIFIERS_TRANSPOSE);                 // not looked at
    CHECK(logic::check(w, false) == CU_MODIFIERS_OK);
    w.velocityShift = -127;
    CHECK(logic::check(w, false) == CU_MODIFIERS_OUT_OF_RANGE);
    w = want(CU_MODIFIERS_ON);
    w.on = 2;
    CHECK(logic::check(w, false) == CU_MODIFIERS_BAD_ARG);
    // A layer keeps what its two ranges are for.
    w = want(CU_MODIFIERS_OF_LAYER);
    w.range[0] = { CU_MODIFIERS_RANGE_NOTE_FILTER, 36, 60 };
    w.range[1] = { CU_MODIFIERS_RANGE_VELOCITY_FILTER, 1, 100 };
    CHECK(logic::check(w, true) == CU_MODIFIERS_OK);
    w.range[1].target = CU_MODIFIERS_RANGE_VELOCITY_LIMIT;
    CHECK(logic::check(w, true) == CU_MODIFIERS_OUT_OF_RANGE);
    CuModifiers layer = fresh();
    layer.range[0] = { CU_MODIFIERS_RANGE_NOTE_FILTER, 0, 127 };
    layer.range[1] = { CU_MODIFIERS_RANGE_VELOCITY_FILTER, 1, 127 };
    CHECK(!logic::layerChanges(layer));
    layer.range[0].min = 1;
    CHECK(logic::layerChanges(layer));
}

static void testService()
{
    std::string why;
    const auto* api = static_cast<const CuModifiersApi*>(cucu::service::kModifiersService.init(why));
    CHECK(api && api->structSize == sizeof(CuModifiersApi));
    const CuHost* self = reinterpret_cast<const CuHost*>(&g_track);
    g = Host{};
    g.is = fresh();
    CuModifiers out{};
    CHECK(api->get(track(), 0, &out) == CU_MODIFIERS_BAD_ARG);                  // no structSize
    out.structSize = sizeof out;
    CHECK(api->get(track(), 0, &out) == CU_MODIFIERS_OK && out.structSize == sizeof out && out.lengthPercent == 100);

    CuModifiers w = want(CU_MODIFIERS_TRANSPOSE);
    w.transpose = -12;
    w.velocityShift = 5;                                                       // not named
    CHECK(api->set(nullptr, track(), 0, &w, 0, &out) == CU_MODIFIERS_BAD_ARG);
    CHECK(api->set(self, track(), 0, &w, 2, &out) == CU_MODIFIERS_BAD_ARG);
    CHECK(api->set(self, track(), 0, &w, CU_MODIFIERS_CHECK_ONLY, &out) == CU_MODIFIERS_OK && g.writes == 0 && out.transpose == 0);
    CHECK(api->set(self, track(), 0, &w, 0, &out) == CU_MODIFIERS_OK && g.writes == 1 && out.transpose == -12 && out.velocityShift == 0);
    CHECK(api->set(self, track(), 0, &w, 0, nullptr) == CU_MODIFIERS_OK && g.writes == 1);     // there already
    w.transpose = 200;
    CHECK(api->set(self, track(), 0, &w, 0, &out) == CU_MODIFIERS_OUT_OF_RANGE && g.writes == 1 && out.transpose == -12);
    w.transpose = 3;
    g.writable = false;
    CHECK(api->set(self, track(), 0, &w, 0, &out) == CU_MODIFIERS_BUSY && g.writes == 1);
    g.writable = true;
    g.deaf = true;
    CHECK(api->set(self, track(), 0, &w, 0, &out) == CU_MODIFIERS_NOT_HELD && out.transpose == -12);
    g.deaf = false;
    w = want(CU_MODIFIERS_RANGE_1 | CU_MODIFIERS_VEL_COMP);
    w.range[0] = { CU_MODIFIERS_RANGE_NOTE_FILTER, 36, 48 };
    w.velocityPercent = 33.34;                                                 // to the nearest tenth
    CHECK(api->set(self, track(), 0, &w, 0, &out) == CU_MODIFIERS_OK && out.range[0].min == 36 && out.range[0].max == 48 && out.velocityPercent == 33.3);
    g.there = false;
    CHECK(api->set(self, track(), 0, &w, 0, &out) == CU_MODIFIERS_GONE);
    g.there = true;
    g.faults = true;
    CHECK(api->get(track(), 0, &out) == CU_MODIFIERS_FAULT);
    g.faults = false;
    g.project = false;
    CHECK(api->get(track(), 0, &out) == CU_MODIFIERS_NO_PROJECT);
    g.project = true;
    g.ui = false;
    CHECK(api->get(track(), 0, &out) == CU_MODIFIERS_BAD_ARG);
    g.ui = true;
}

int main()
{
    testTriples();
    testPercent();
    testCheck();
    testService();
    std::printf("service_modifiers_selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
