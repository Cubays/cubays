// Offline selftest of the core service registry (service_logic.cpp: CuHost::service's checks, init-once states,
// lifecycle order, a start that faults or unwinds), callCoreOnly's rule for nested guards (guard_logic.h), the service
// header contract (CU_SVC_HAS_FN on a truncated table in C++ and C11, the CuInternalsApi / CuHost layout), the list of
// built-in services against the SDK headers and docs/API-INDEX.md (service_list.h), and the symbol map's override
// isolation (symbols_logic.cpp), and the "Cubays is inactive on this Cubase build" notice's text (inactive_logic.cpp). No Cubase.
// Exit code 0 = all passed.
#include <windows.h>      // RaiseException (WIN32_LEAN_AND_MEAN / NOMINMAX come from the build)
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include <cubays/cubays.h>
#include <cubays/service_internals.h>
#include <cubays/service_plugins.h>
#include <cubays/service_mixer.h>
#include <cubays/service_chain.h>
#include <cubays/service_modulation.h>
#include <cubays/service_quick_controls.h>
#include <cubays/service_mixer_history.h>
#include <cubays/service_arrange.h>
#include <cubays/service_mixdown.h>
#include <cubays/service_meters.h>
#include <cubays/service_song.h>
#include <cubays/service_history.h>
#include <cubays/service_expression.h>
#include <cubays/service_pattern.h>
#include <cubays/service_automation.h>
#include <cubays/service_audio.h>
#include <cubays/service_global.h>
#include <cubays/service_time.h>
#include "guard_logic.h"
#include "inactive_logic.h"
#include "service_list.h"
#include "service_logic.h"
#include "symbols_logic.h"

using namespace cucu;
using namespace cucu::service;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

extern "C" size_t serviceHeaderCSize(void);       // service_header_c.c: the header compiled as C11
extern "C" size_t serviceHeaderCHostOffset(void);
extern "C" unsigned serviceHeaderCMacros(void);   // CU_SVC_HAS / CU_SVC_HAS_FN expanded as C11
extern "C" size_t servicePluginsHeaderCSize(void);
extern "C" size_t serviceMixerHistoryHeaderCSize(void);
extern "C" size_t serviceArrangeHeaderCSize(void);
extern "C" size_t serviceAutomationHeaderCSize(void);
extern "C" size_t serviceAudioHeaderCSize(void);
extern "C" size_t serviceGlobalHeaderCSize(void);
extern "C" size_t serviceTimeHeaderCSize(void);
extern "C" size_t serviceMixerHeaderCSize(void);
extern "C" size_t serviceChainHeaderCSize(void);
extern "C" size_t serviceModulationHeaderCSize(void);
extern "C" size_t serviceQuickControlsHeaderCSize(void);
extern "C" size_t serviceProjectHeaderCSize(void);
extern "C" size_t serviceViewHeaderCSize(void);
extern "C" size_t serviceSongHeaderCSize(void);
extern "C" size_t serviceMixdownHeaderCSize(void);
extern "C" size_t serviceHistoryHeaderCSize(void);
extern "C" size_t serviceExpressionHeaderCSize(void);
extern "C" size_t servicePatternHeaderCSize(void);
// --- Step 2 colour, popup & skin C11 header sizes (custom-step2) ---
extern "C" size_t serviceHeaderCColorSize(void);
extern "C" size_t serviceHeaderCColorPopupSize(void);
extern "C" size_t serviceHeaderCSkinSize(void);
extern "C" size_t serviceHeaderCImageSize(void);
extern "C" size_t serviceHeaderCBackdropSize(void);
extern "C" size_t serviceHeaderCPopupSize(void);
extern "C" size_t serviceHeaderCSettingsSize(void);

// ------------------------------------------------------------------ fake core (Env)
namespace {

bool g_ui = true;
bool g_trusted = true;
std::vector<std::string> g_log;
Registry* g_reg = nullptr;                        // for the re-entrant init

// A "CuHost table" is any of these; its id is the mod's. g_retired is one of an unloaded build.
struct FakeHost { const char* id; bool live; };
FakeHost g_modA{ "mod-a", true }, g_modB{ "mod-b", true }, g_retired{ "mod-a", false };

bool fakeUi() { return g_ui; }
bool fakeCaller(const void* self, std::string& id)
{
    auto* h = static_cast<const FakeHost*>(self);
    if (h != &g_modA && h != &g_modB && h != &g_retired) return false;
    if (!h->live) return false;
    id = h->id;
    return true;
}
bool fakeTrusted() { return g_trusted; }
void fakeLog(int, const std::string& line) { g_log.push_back(line); }
bool fakeRunInit(const Desc& d, const void*& table, std::string& why)
{
    if (!strcmp(d.name, "test.faults")) return false;   // as callCoreOnly after a fault it took: table left untouched
    if (!strcmp(d.name, "test.passed-on")) {
        // As callCoreOnly passing a fault on (in Cubase code, a lock held): the exception leaves the guard and the
        // registry; a handler further out (queryCaught, standing in for Cubase's) takes it.
        RaiseException(0xE0C0FFEEu, 0, 0, nullptr);
    }
    std::string w;
    const void* t = d.init(w);
    table = t;
    why = w;
    return true;
}

Env makeEnv()
{
    Env e;
    e.onUiThread = fakeUi;
    e.callerId = fakeCaller;
    e.trusted = fakeTrusted;
    e.runInit = fakeRunInit;
    e.log = fakeLog;
    return e;
}

size_t countLog(const std::string& part)
{
    size_t n = 0;
    for (const auto& l : g_log) n += l.find(part) != std::string::npos;
    return n;
}

// Tables: header + functions, like a category's.
struct TestApi {
    uint32_t abiVersion, structSize, flags, reserved;
    int (*one)(void);
    int (*two)(void);
    int (*three)(void);
};
int fnOne() { return 1; }
int fnTwo() { return 2; }

const TestApi kGoodV1 = { 1, (uint32_t)sizeof(TestApi), 0, 0, fnOne, fnTwo, nullptr };
const TestApi kGoodV2 = { 2, (uint32_t)sizeof(TestApi), 0, 0, fnOne, fnTwo, fnOne };
const TestApi kBadHeader = { 7, (uint32_t)sizeof(TestApi), 0, 0, fnOne, fnTwo, nullptr };

int g_goodInits = 0, g_failInits = 0, g_reentrantInits = 0;
std::vector<std::string> g_order;

const void* initGoodV1(std::string&) { ++g_goodInits; return &kGoodV1; }
const void* initGoodV2(std::string&) { return &kGoodV2; }
const void* initFails(std::string& why) { ++g_failInits; why = "symbol X missing"; return nullptr; }
const void* initBadHeader(std::string&) { return &kBadHeader; }
const void* initFaults(std::string&) { return &kGoodV1; }   // never run: fakeRunInit reports a fault
const void* initReentrant(std::string&)
{
    ++g_reentrantInits;
    Refusal r = Refusal::None;
    Env env = makeEnv();
    const void* inner = g_reg->query(env, &g_modA, "test.reentrant", 1, &r);
    return (inner == nullptr && r == Refusal::Reentrant) ? &kGoodV1 : nullptr;
}
const void* initUntrustedOk(std::string&) { return &kGoodV1; }

void stopV1() { g_order.push_back("stop:good"); }
void stopV2() { g_order.push_back("stop:v2"); }
void discV1(const std::string& id, bool faulted) { g_order.push_back("disc:good:" + id + (faulted ? ":f" : "")); }
void beginUnloadV1(const std::string& id) { g_order.push_back("begin-unload:good:" + id); }

Desc dGoodV1 = { "test.good", 1, true, initGoodV1, discV1, stopV1, stopV1, beginUnloadV1 };
Desc dGoodV2 = { "test.good", 2, true, initGoodV2, nullptr, stopV2, stopV2 };
Desc dFails = { "test.fails", 1, true, initFails, nullptr, nullptr, nullptr };
Desc dBadHeader = { "test.bad-header", 1, true, initBadHeader, nullptr, nullptr, nullptr };
Desc dFaults = { "test.faults", 1, true, initFaults, nullptr, nullptr, nullptr };
Desc dReentrant = { "test.reentrant", 1, true, initReentrant, nullptr, nullptr, nullptr };
Desc dNoTrust = { "test.no_trust", 1, false, initUntrustedOk, nullptr, nullptr, nullptr };
Desc dPassedOn = { "test.passed-on", 1, true, initFaults, nullptr, nullptr, nullptr };

// Cubase's handler for a fault the guard passed on: a plain frame (no C++ objects) around the query.
bool queryCaught(Registry* r, const Env* env, const void* self, const char* name, uint32_t v, const void** out)
{
    __try {
        *out = r->query(*env, self, name, v);
        return false;
    } __except (GetExceptionCode() == 0xE0C0FFEEu ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return true;
    }
}

void noopFn(void*) {}
void raiseFn(void*) { RaiseException(0xE0C0FFEEu, 0, 0, nullptr); }
void countUnwind(void* p) { ++*static_cast<int*>(p); }
bool unwindCaught(int* unwound)
{
    __try {
        runUnwindSafe(raiseFn, nullptr, countUnwind, unwound);
        return false;
    } __except (GetExceptionCode() == 0xE0C0FFEEu ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return true;
    }
}

// The core-only rule (guard_logic.h) in runtime.cpp's shape: g_inCoreOnly per thread, a guard's scope restored on
// return and, like sehRun's __finally, on a passed-on unwind.
bool g_inCoreOnlyTest = false;
struct NestCtx { guard::CoreOnlyScope* scope; bool innerCoreOnly; };
void nestedPlainGuardRaises(void* p)
{
    auto* c = static_cast<NestCtx*>(p);
    c->innerCoreOnly = guard::coreOnlyFor(false, false, g_inCoreOnlyTest);   // a plain callCore in here
    RaiseException(0xE0C0FFEEu, 0, 0, nullptr);
}
void simSehRun(void (*fn)(void*), void* ctx, guard::CoreOnlyScope* scope)
{
    __try {
        fn(ctx);
    } __finally {
        if (AbnormalTermination()) scope->restore();
    }
}
bool passedOnThroughCoreOnly(NestCtx* c)
{
    __try {
        simSehRun(nestedPlainGuardRaises, c, c->scope);
        return false;
    } __except (GetExceptionCode() == 0xE0C0FFEEu ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return true;
    }
}

} // namespace

static void testNames()
{
    CHECK(validName("cubays.internals"));
    CHECK(validName("cubays.exp.midi-editor_2"));
    CHECK(validName("vendor.colour"));
    CHECK(!validName(nullptr));
    CHECK(!validName(""));
    CHECK(!validName("Cubays.internals"));         // upper case
    CHECK(!validName("cubays internals"));
    CHECK(!validName("cubays/internals"));
    std::string longName(kMaxNameLen + 1, 'a');
    CHECK(!validName(longName.c_str()));
    CHECK(validName(longName.substr(1).c_str()));    // exactly kMaxNameLen

    Registry r;
    std::string why;
    CHECK(r.add(&dGoodV1, &why));
    CHECK(r.add(&dGoodV2, &why));                  // v2 beside v1
    CHECK(!r.add(&dGoodV1, &why) && why == "already registered");
    Desc noInit = { "test.no-init", 1, true, nullptr, nullptr, nullptr, nullptr };
    CHECK(!r.add(&noInit, &why) && why == "no init");
    Desc badName = { "Test.Bad", 1, true, initGoodV1, nullptr, nullptr, nullptr };
    CHECK(!r.add(&badName, &why) && why == "bad name");
    Desc v0 = { "test.v0", 0, true, initGoodV1, nullptr, nullptr, nullptr };
    CHECK(!r.add(&v0, &why));
    CHECK(!r.add(nullptr, &why));
}

static void testQuery()
{
    Registry r;
    g_reg = &r;
    r.add(&dGoodV1); r.add(&dGoodV2); r.add(&dFails); r.add(&dBadHeader); r.add(&dFaults); r.add(&dReentrant);
    r.add(&dNoTrust); r.add(&dPassedOn);
    Env env = makeEnv();
    Refusal why = Refusal::None;
    g_ui = true; g_trusted = true; g_log.clear(); g_goodInits = 0;

    // Off the UI thread: NULL, nothing started, nothing logged.
    g_ui = false;
    CHECK(r.query(env, &g_modA, "test.good", 1, &why) == nullptr && why == Refusal::OffUiThread);
    CHECK(g_goodInits == 0 && r.state("test.good", 1) == State::Uninit && g_log.empty());
    g_ui = true;

    // Retired / foreign CuHost.
    CHECK(r.query(env, &g_retired, "test.good", 1, &why) == nullptr && why == Refusal::BadCaller);
    int notAHost = 0;
    CHECK(r.query(env, &notAHost, "test.good", 1, &why) == nullptr && why == Refusal::BadCaller);
    CHECK(r.query(env, nullptr, "test.good", 1, &why) == nullptr && why == Refusal::BadCaller);
    CHECK(g_goodInits == 0);

    // Bad name, unknown name, unknown version: logged once per (mod, name, version).
    CHECK(r.query(env, &g_modA, "Test.Good", 1, &why) == nullptr && why == Refusal::BadName);
    CHECK(r.query(env, &g_modA, nullptr, 1, &why) == nullptr && why == Refusal::BadName);
    CHECK(r.query(env, &g_modA, "test.nope", 1, &why) == nullptr && why == Refusal::Unknown);
    CHECK(r.query(env, &g_modA, "test.nope", 1, &why) == nullptr && why == Refusal::Unknown);
    CHECK(countLog("test.nope v1: no such service") == 1);
    CHECK(r.query(env, &g_modA, "test.good", 3, &why) == nullptr && why == Refusal::WrongVersion);
    CHECK(r.query(env, &g_modA, "test.good", 0, &why) == nullptr && why == Refusal::WrongVersion);
    CHECK(countLog("test.good v3: no such ABI version") == 1);
    CHECK(g_goodInits == 0);

    // Exact version: v1 and v2 are separate tables; init runs once, the same table for every mod.
    const void* a1 = r.query(env, &g_modA, "test.good", 1, &why);
    CHECK(a1 == &kGoodV1 && why == Refusal::None && r.state("test.good", 1) == State::Ready);
    const void* b1 = r.query(env, &g_modB, "test.good", 1, &why);
    CHECK(b1 == &kGoodV1 && g_goodInits == 1 && r.initCalls("test.good", 1) == 1);
    CHECK(r.query(env, &g_modA, "test.good", 1) == &kGoodV1 && g_goodInits == 1);
    CHECK(countLog("[mod-a] service test.good v1 acquired") == 1 && countLog("[mod-b] service test.good v1 acquired") == 1);
    CHECK(r.users("test.good", 1) && r.users("test.good", 1)->size() == 2);
    CHECK(r.query(env, &g_modA, "test.good", 2, &why) == &kGoodV2);
    CHECK(r.state("test.good", 2) == State::Ready);

    // Untrusted map: services that need it answer NULL (their init does not run), the others still work.
    g_trusted = false;
    CHECK(r.query(env, &g_modA, "test.fails", 1, &why) == nullptr && why == Refusal::Untrusted);
    CHECK(g_failInits == 0 && r.state("test.fails", 1) == State::Uninit);
    CHECK(r.query(env, &g_modA, "test.no_trust", 1, &why) == &kGoodV1);
    CHECK(r.query(env, &g_modA, "test.good", 1, &why) == nullptr && why == Refusal::Untrusted);
    g_trusted = true;

    // Init failure memoized: init runs once, every later query answers NULL without running it again.
    g_failInits = 0;
    CHECK(r.query(env, &g_modA, "test.fails", 1, &why) == nullptr && why == Refusal::InitFailed);
    CHECK(r.query(env, &g_modA, "test.fails", 1, &why) == nullptr && why == Refusal::InitFailed);
    CHECK(r.query(env, &g_modB, "test.fails", 1, &why) == nullptr && why == Refusal::InitFailed);
    CHECK(g_failInits == 1 && r.initCalls("test.fails", 1) == 1 && r.state("test.fails", 1) == State::Failed);
    CHECK(countLog("service test.fails v1 unavailable: symbol X missing") == 1);
    // A fault in init (the guard returned false): Failed, never retried.
    CHECK(r.query(env, &g_modA, "test.faults", 1, &why) == nullptr && why == Refusal::InitFailed);
    CHECK(r.query(env, &g_modA, "test.faults", 1, &why) == nullptr && r.initCalls("test.faults", 1) == 1);
    CHECK(r.state("test.faults", 1) == State::Failed && countLog("test.faults v1 unavailable: its start faulted") == 1);
    // A fault the guard passes on (it unwinds out of runInit and the registry to a handler further out): the service
    // still ends Failed, not Initializing; later queries get InitFailed (not a silent Reentrant), init never re-runs.
    const void* out = &kGoodV1;
    CHECK(queryCaught(&r, &env, &g_modA, "test.passed-on", 1, &out));
    CHECK(out == &kGoodV1);                                                     // the query never returned
    CHECK(r.state("test.passed-on", 1) == State::Failed && r.initCalls("test.passed-on", 1) == 1);
    CHECK(countLog("service test.passed-on v1 unavailable: its start faulted and the fault was passed on") == 1);
    CHECK(r.query(env, &g_modB, "test.passed-on", 1, &why) == nullptr && why == Refusal::InitFailed);
    CHECK(r.initCalls("test.passed-on", 1) == 1);
    // runUnwindSafe itself: the unwind callback runs only when the call is left by an unwind.
    int unwound = 0;
    CHECK(runUnwindSafe(noopFn, nullptr, countUnwind, &unwound) && unwound == 0);
    CHECK(unwindCaught(&unwound) && unwound == 1);
    // A table whose header does not match the version asked for is refused (and memoized).
    CHECK(r.query(env, &g_modA, "test.bad-header", 1, &why) == nullptr && why == Refusal::InitFailed);
    CHECK(r.state("test.bad-header", 1) == State::Failed);
    // A service asking for itself while it starts gets NULL (Initializing), its own start still finishes.
    CHECK(r.query(env, &g_modA, "test.reentrant", 1, &why) == &kGoodV1 && g_reentrantInits == 1);
    CHECK(r.state("test.reentrant", 1) == State::Ready);

    // Lifecycle order: Ready services in the order they started (disconnect) and reverse (stop / shutdown).
    auto order = r.readyInInitOrder();
    CHECK(order.size() == 4 && order[0] == &dGoodV1 && order[1] == &dGoodV2 && order[2] == &dNoTrust &&
          order[3] == &dReentrant);
    auto rev = r.readyInReverseOrder();
    CHECK(rev.size() == 4 && rev[0] == &dReentrant && rev[3] == &dGoodV1);

    // A mod going: no longer a user; its refusals log again for its next build.
    r.forgetMod("mod-a");
    CHECK(r.users("test.good", 1)->size() == 1 && r.users("test.good", 1)->count("mod-b") == 1);
    CHECK(r.query(env, &g_modA, "test.nope", 1, &why) == nullptr && countLog("test.nope v1: no such service") == 2);
    CHECK(r.query(env, &g_modA, "test.good", 1) == &kGoodV1 && countLog("[mod-a] service test.good v1 acquired") == 2);

    // Shutdown lockout: no table, not even a started one, and no new start.
    r.beginShutdown();
    CHECK(r.shuttingDown());
    CHECK(r.query(env, &g_modA, "test.good", 1, &why) == nullptr && why == Refusal::ShuttingDown);
    CHECK(r.query(env, &g_modA, "test.no_trust", 1, &why) == nullptr && why == Refusal::ShuttingDown);
    g_reg = nullptr;
}

// callCoreOnly's rule for nested guards (guard_logic.h). Offline: the rule and the scope's save / restore (also on a
// passed-on unwind); runtime.cpp's wiring of it (GuardScope, attributed) is checked live (cubays.test.nested-fault).
static void testCoreOnlyNesting()
{
    using guard::coreOnlyFor;
    CHECK(coreOnlyFor(false, true, false));           // callCoreOnly
    CHECK(coreOnlyFor(false, false, true));           // callCore inside it
    CHECK(!coreOnlyFor(false, false, false));         // plain callCore: blames the calling mod as before
    CHECK(!coreOnlyFor(true, false, true) && !coreOnlyFor(true, true, true));   // a guard with an owner never

    bool& flag = g_inCoreOnlyTest;
    flag = false;
    guard::CoreOnlyScope outer;                       // callCoreOnly (a service start)
    outer.enter(&flag, coreOnlyFor(false, true, flag));
    CHECK(flag);
    guard::CoreOnlyScope plain;                       // callCore inside it: core-only, and so are its own nested guards
    bool plainCoreOnly = coreOnlyFor(false, false, flag);
    plain.enter(&flag, plainCoreOnly);
    CHECK(plainCoreOnly && flag);
    guard::CoreOnlyScope mod;                         // callMod inside it: starts fresh
    bool modCoreOnly = coreOnlyFor(true, false, flag);
    mod.enter(&flag, modCoreOnly);
    CHECK(!modCoreOnly && !flag && !coreOnlyFor(false, false, flag));   // that mod's host calls are blamed as usual
    mod.restore();
    CHECK(flag);
    mod.restore();                                    // twice (destructor after __finally): no effect
    CHECK(flag);
    plain.restore();
    outer.restore();
    CHECK(!flag);

    // A fault passed on out of a callCore nested in callCoreOnly: core-only inside, the flag restored by the unwind.
    guard::CoreOnlyScope start;
    start.enter(&flag, coreOnlyFor(false, true, flag));
    NestCtx c{ &start, false };
    CHECK(passedOnThroughCoreOnly(&c));
    CHECK(c.innerCoreOnly && !flag);
}

// Lifecycle fan-out as service.cpp does it.
static void testLifecycle()
{
    Registry r;
    r.add(&dGoodV1); r.add(&dGoodV2); r.add(&dFails);
    Env env = makeEnv();
    g_ui = true; g_trusted = true;
    r.query(env, &g_modA, "test.good", 2);
    r.query(env, &g_modA, "test.good", 1);
    r.query(env, &g_modA, "test.fails", 1);     // Failed: never called back
    g_order.clear();
    for (const Desc* d : r.readyInInitOrder()) if (d->onModBeginUnload) d->onModBeginUnload("mod-a");
    for (const Desc* d : r.readyInInitOrder()) if (d->onModDisconnect) d->onModDisconnect("mod-a", true);
    for (const Desc* d : r.readyInReverseOrder()) if (d->onBeforeStopMods) d->onBeforeStopMods();
    CHECK(g_order.size() == 4 && g_order[0] == "begin-unload:good:mod-a" && g_order[1] == "disc:good:mod-a:f" &&
          g_order[2] == "stop:good" && g_order[3] == "stop:v2");
}

// The service header contract: CU_SVC_HAS / CU_SVC_HAS_FN against a table from an older core (smaller structSize).
static void testHeaderMacros()
{
    TestApi full = kGoodV1;
    const TestApi* t = &full;
    CHECK(CU_SVC_HAS_FN(TestApi, t, one) && CU_SVC_HAS_FN(TestApi, t, two));
    CHECK(CU_SVC_HAS(TestApi, t, three) && !CU_SVC_HAS_FN(TestApi, t, three));   // inside, but NULL on this build
    TestApi older = kGoodV1;
    older.structSize = (uint32_t)offsetof(TestApi, two);                          // a core that ends before `two`
    t = &older;
    CHECK(CU_SVC_HAS_FN(TestApi, t, one));
    CHECK(!CU_SVC_HAS(TestApi, t, two) && !CU_SVC_HAS_FN(TestApi, t, two));      // never read past structSize
    older.structSize = (uint32_t)offsetof(TestApi, two) + 7;                      // a partial pointer does not count
    CHECK(!CU_SVC_HAS_FN(TestApi, t, two));
    older.structSize = CU_SERVICE_HEADER_SIZE;                                    // header only
    CHECK(!CU_SVC_HAS_FN(TestApi, t, one));
    t = nullptr;
    CHECK(!CU_SVC_HAS_FN(TestApi, t, one));

    CuInternalsApi in{};
    in.abiVersion = CU_INTERNALS_API_VERSION;
    in.structSize = (uint32_t)offsetof(CuInternalsApi, vtableSlotCount);          // a v1 table that ends before vtableSlotCount
    in.symbolsTrusted = fnOne;
    in.isCodeAddr = [](const void*) { return 1; };
    in.vtableSlotCount = [](const void*, size_t) -> size_t { return 9; };         // there in memory, past structSize
    const CuInternalsApi* ip = &in;
    CHECK(CU_SVC_HAS_FN(CuInternalsApi, ip, symbolsTrusted) && CU_SVC_HAS_FN(CuInternalsApi, ip, isCodeAddr));
    CHECK(!CU_SVC_HAS_FN(CuInternalsApi, ip, trustNote));                         // inside, NULL
    CHECK(!CU_SVC_HAS_FN(CuInternalsApi, ip, vtableSlotCount) && !CU_SVC_HAS_FN(CuInternalsApi, ip, safeCopy));

    // Layouts (also pinned at compile time in the headers).
    CHECK(offsetof(CuHost, service) == 1616 && offsetof(CuHost, canvasTextInput) == 1608 && sizeof(CuHost) == 1864);
    CHECK(CU_HOST_FIELD_GEN(service) == 4);
    CHECK(sizeof(CuInternalsApi) == 72 && offsetof(CuInternalsApi, symbolsTrusted) == CU_SERVICE_HEADER_SIZE);
    in.structSize = (uint32_t)offsetof(CuInternalsApi, enableHooks);              // the table of a core before 1.3.0
    in.safeCopy = [](const void*, void*, size_t) { return 1; };
    in.enableHooks = [](const CuHost*) { return 0; };
    CHECK(CU_SVC_HAS_FN(CuInternalsApi, ip, safeCopy) && !CU_SVC_HAS_FN(CuInternalsApi, ip, enableHooks));
    CHECK(serviceHeaderCSize() == sizeof(CuInternalsApi) && serviceHeaderCHostOffset() == 1616);
    CHECK(serviceHeaderCMacros() == 0x11u);           // C11: present, NULL inside, past structSize, NULL table, CU_SVC_HAS
    CHECK(sizeof(CuPluginsApi) == 264 && servicePluginsHeaderCSize() == sizeof(CuPluginsApi));
    CHECK(sizeof(CuMixerHistoryApi) == 144 && serviceMixerHistoryHeaderCSize() == sizeof(CuMixerHistoryApi));
    CHECK(sizeof(CuArrangeApi) == 440 && serviceArrangeHeaderCSize() == sizeof(CuArrangeApi));
    CHECK(sizeof(CuAutomationApi) == 80 && serviceAutomationHeaderCSize() == sizeof(CuAutomationApi));
    CHECK(sizeof(CuAudioApi) == 256 && serviceAudioHeaderCSize() == sizeof(CuAudioApi));
    CHECK(sizeof(CuGlobalApi) == 208 && serviceGlobalHeaderCSize() == sizeof(CuGlobalApi));
    CHECK(sizeof(CuTimeApi) == 40 && serviceTimeHeaderCSize() == sizeof(CuTimeApi));
    CHECK(sizeof(CuMixerApi) == 128 && serviceMixerHeaderCSize() == sizeof(CuMixerApi));
    CHECK(sizeof(CuChainApi) == 232 && serviceChainHeaderCSize() == sizeof(CuChainApi));
    CHECK(sizeof(CuModulationApi) == 64 && serviceModulationHeaderCSize() == sizeof(CuModulationApi) + sizeof(CuModulation));
    CHECK(sizeof(CuQuickControlsApi) == 56 && serviceQuickControlsHeaderCSize() == sizeof(CuQuickControlsApi) + sizeof(CuQuickControl));
    CHECK(sizeof(CuProjectApi) == 64 && serviceProjectHeaderCSize() == sizeof(CuProjectApi));
    CHECK(sizeof(CuViewApi) == 152 && serviceViewHeaderCSize() == sizeof(CuViewApi));
    CHECK(sizeof(CuSongApi) == 112 && serviceSongHeaderCSize() == sizeof(CuSongApi));
    CHECK(sizeof(CuMixdownApi) == 48 && serviceMixdownHeaderCSize() == sizeof(CuMixdownApi));
    CHECK(sizeof(CuHistoryApi) == 56 && serviceHistoryHeaderCSize() == sizeof(CuHistoryApi));
    CHECK(sizeof(CuExpressionApi) == 168 && serviceExpressionHeaderCSize() == sizeof(CuExpressionApi));
    CHECK(sizeof(CuPatternApi) == 64 && servicePatternHeaderCSize() == sizeof(CuPatternApi));
    // --- Step 2 colour, popup & skin C11 layout parity (custom-step2) ---
    CHECK(serviceHeaderCColorSize() == sizeof(CuColorApi));
    CHECK(serviceHeaderCColorPopupSize() == sizeof(CuColorPopupApi));
    CHECK(serviceHeaderCSkinSize() == sizeof(CuSkinApi));
    CHECK(serviceHeaderCImageSize() == sizeof(CuImageApi) + sizeof(CuImageInfo));
    CHECK(serviceHeaderCBackdropSize() == sizeof(CuBackdropApi) + sizeof(CuBackdropDesc));
    CHECK(serviceHeaderCPopupSize() == sizeof(CuPopupApi) + sizeof(CuPopupDesc));
    CHECK(serviceHeaderCSettingsSize() == sizeof(CuSettingsApi) + sizeof(CuSettingOption));

    // cuGetInternalsApi on a core without the slot (before 1.0.0: reserved4 zeroed) and with a short CuHost table.
    CuHost h;
    memset(&h, 0, sizeof h);
    h.apiVersion = CUBAYS_API_VERSION;
    h.structSize = (uint32_t)sizeof(CuHost);
    CHECK(cuGetInternalsApi(&h) == nullptr);
    CHECK(cuGetImageApi(&h) == nullptr);              // a mod built for it on an older core
    h.service = [](const CuHost*, const char* name, uint32_t v) -> const void* {
        static CuInternalsApi tbl = { CU_INTERNALS_API_VERSION, (uint32_t)sizeof(CuInternalsApi), 0, 0 };
        return (!strcmp(name, CU_SVC_INTERNALS_NAME) && v == CU_INTERNALS_API_VERSION) ? &tbl : nullptr;
    };
    CHECK(cuGetInternalsApi(&h) != nullptr);
    h.structSize = (uint32_t)CU_HOST_GEN3_SIZE;       // a table shown to a generation-3 mod: the slot is past its end
    CHECK(cuGetInternalsApi(&h) == nullptr);
    h.structSize = (uint32_t)sizeof(CuHost);
    h.apiVersion = 3;
    CHECK(cuGetInternalsApi(&h) == nullptr);
    h.apiVersion = CUBAYS_API_VERSION;
    h.service = [](const CuHost*, const char*, uint32_t) -> const void* {
        static CuInternalsApi wrong = { 2, (uint32_t)sizeof(CuInternalsApi), 0, 0 };   // a core answering another version
        return &wrong;
    };
    CHECK(cuGetInternalsApi(&h) == nullptr);
    h.service = [](const CuHost*, const char*, uint32_t) -> const void* {
        static uint32_t tiny[4] = { CU_INTERNALS_API_VERSION, 8, 0, 0 };              // structSize below the header
        return tiny;
    };
    CHECK(cuGetInternalsApi(&h) == nullptr);
}

// The symbol map: an override for another build keeps no built-in RVA or offset it does not list.
static void testMapIsolation()
{
    using namespace cucu::sym::logic;
    CHECK(sameBuild("16.0.5", "16.0.5"));
    CHECK(sameBuild("16.0.5", "16.0.5.174") && sameBuild("16.0.5.174", "16.0.5"));
    CHECK(!sameBuild("16.0.5", "16.0.6"));
    CHECK(!sameBuild("16.0.5", "16.0.50"));
    CHECK(!sameBuild("16.0.5.174", "16.0.5.175"));
    CHECK(!sameBuild("", "16.0.5") && !sameBuild("16.0.5", ""));
    CHECK(!sameBuild("", ""));                        // no build named is never a build (mergeOverride skips it first)
    CHECK(!sameBuild("16", "16.0.5") && !sameBuild("16.0", "16.0.5"));   // a family is not a build (as load()'s exact)
    CHECK(!sameBuild("16", "16.0.5.174") && !sameBuild("16.0", "16.0.5.174"));
    CHECK(!sameBuild("16.0.5.", "16.0.5.174"));     // the map-verification script's same_build is tested alike

    auto builtin = [] {
        Map m;
        m.build = "16.0.5";
        m.symbols["Core::a"] = Def{ 0x1000, "48 8B 05", 0, Kind::Func };
        m.symbols["Mod::b"] = Def{ 0x2000, "E8 ? ? ? ?", 0, Kind::Call };
        m.symbols["Mod::c"] = Def{ 0x3000, "", 0, Kind::Func };            // RVA only
        m.offsets["Core.field"] = 0x40;
        m.offsets["Mod.field"] = 0x88;
        m.offsets["Mod.vslot.x"] = 12;
        return m;
    };

    // Same build (a pinned build of the same version too): entries replaced / added, nothing dropped.
    {
        Map m = builtin();
        Map over;
        over.build = "16.0.5.174";
        over.symbols["Core::a"] = Def{ 0x1010, "48 8B 05", 0, Kind::Func };
        over.offsets["Core.field"] = 0x48;
        MergeResult r = mergeOverride(m, over);
        CHECK(!r.otherBuild && r.droppedRvas == 0 && r.droppedOffsets == 0);
        CHECK(m.build == "16.0.5.174" && m.symbols["Core::a"].rva == 0x1010 && m.symbols["Mod::b"].rva == 0x2000);
        CHECK(m.offsets["Core.field"] == 0x48 && m.offsets.count("Mod.field") == 1);
    }
    // No "build" in the file (a draft): adds / replaces, keeps the built-in build and everything else.
    {
        Map m = builtin();
        Map over;
        over.symbols["New::d"] = Def{ 0x4000, "90 90", 0, Kind::Func };
        MergeResult r = mergeOverride(m, over);
        CHECK(!r.otherBuild && m.build == "16.0.5" && m.symbols.size() == 4 && m.offsets.size() == 3);
        CHECK(m.symbols["Mod::b"].rva == 0x2000);
    }
    // Another build: what it lists replaces, the rest keeps its signature but no RVA (no fallback, never "moved"),
    // the offsets it does not list are gone.
    {
        Map m = builtin();
        Map over;
        over.build = "16.0.6";
        over.symbols["Core::a"] = Def{ 0x1100, "48 8B 05", 0, Kind::Func };
        over.offsets["Core.field"] = 0x50;
        MergeResult r = mergeOverride(m, over);
        CHECK(r.otherBuild && r.droppedRvas == 2 && r.droppedOffsets == 2);
        CHECK(m.build == "16.0.6");
        CHECK(m.symbols["Core::a"].rva == 0x1100);
        CHECK(m.symbols["Mod::b"].rva == 0 && m.symbols["Mod::b"].sig == "E8 ? ? ? ?");
        CHECK(m.symbols["Mod::c"].rva == 0);                                   // RVA-only: unresolved on 16.0.6
        CHECK(m.offsets.size() == 1 && m.offsets["Core.field"] == 0x50);
        CHECK(m.offsets.count("Mod.field") == 0 && m.offsets.count("Mod.vslot.x") == 0);
        // load()'s drift rule (exact build, d.rva set, resolved elsewhere) can no longer fire on a built-in entry.
        size_t couldDrift = 0;
        for (const auto& [name, d] : m.symbols) couldDrift += d.rva != 0 && !over.symbols.count(name);
        CHECK(couldDrift == 0);
        // A second override for that build (maps\<full version>.json) keeps the first one's entries.
        Map over2;
        over2.build = "16.0.6.12";
        over2.offsets["Mod.field"] = 0x90;
        MergeResult r2 = mergeOverride(m, over2);
        CHECK(!r2.otherBuild && m.offsets.size() == 2 && m.symbols["Core::a"].rva == 0x1100);
    }
}

// The "Cubays is inactive on this Cubase build" notice: when it applies and what it says (inactive_logic.cpp).
static void testInactiveNotice()
{
    using namespace cucu::inactive;
    // Applies on any build but the supported one (whole version or one build, as the symbol map's exact check reads it).
    CHECK(applies("16.0.10.208", "16.0.5"));                    // 16.0.10 running, a core made for 16.0.5
    CHECK(applies("16.0.5.174", "16.0.10.208"));                // the other way round (core 1.2.0 on 16.0.5)
    CHECK(applies("16.0.10.150", "16.0.10.208"));               // another build of the supported version
    CHECK(applies("17.0.0.10", "16.0.10.208"));                 // a newer Cubase
    CHECK(!applies("16.0.10.208", "16.0.10.208"));              // the supported build
    CHECK(!applies("16.0.5.174", "16.0.5"));                    // a whole-version map matches every build of it
    CHECK(!applies("", "16.0.5") && !applies("16.0.5.174", "") && !applies("", ""));   // nothing known: nothing to say
    Text en = text(false, "16.0.10.208", "16.0.5");
    CHECK(en.title == "Cubays is inactive");
    CHECK(en.lines.size() == 4);
    CHECK(en.lines[1].find("16.0.5") != std::string::npos && en.lines[1].find("16.0.10.208") != std::string::npos);
    CHECK(en.lines[0].find("no mods run") != std::string::npos);
    CHECK(en.lines[1].find("supports") < en.lines[1].find("you have"));   // supported build first, the running one second
    Text zh = text(true, "16.0.10.208", "16.0.5");
    CHECK(zh.title == "Cubays 未启用");
    CHECK(zh.lines.size() == 4);
    CHECK(zh.lines[1].find("16.0.5") != std::string::npos && zh.lines[1].find("16.0.10.208") != std::string::npos);
    CHECK(zh.lines[1].find("支持") < zh.lines[1].find("正在使用"));
    for (const Text* t : { &en, &zh }) for (const std::string& l : t->lines) CHECK(!l.empty() && l.size() < 120);
}

// Every built-in service (service_list.h) has its SDK header (naming the service) and an API-INDEX.md table row naming
// it; every service_*.h in the SDK is a listed service.
static std::string readFile(const std::filesystem::path& p)
{
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static void checkService(const std::filesystem::path& src, const std::string& index, const char* name,
                         uint32_t version, const char* header)
{
    const std::string text = readFile(src / "sdk" / "include" / header);
    bool named = text.find(std::string("\"") + name + "\"") != std::string::npos;
    if (!named) std::printf("service %s: %s missing or does not define its name\n", name, header);
    bool row = false;
    std::istringstream lines(index);
    for (std::string l; std::getline(lines, l);)
        row = row || (l.rfind("|", 0) == 0 && l.find(std::string("`") + name + "`") != std::string::npos);
    if (!row) std::printf("service %s: no table row in docs/API-INDEX.md\n", name);
    CHECK(named && row && version >= 1 && cucu::service::validName(name));
}

static void testServiceList()
{
    namespace fs = std::filesystem;
    const fs::path src(CUBAYS_SOURCE_DIR);
    const std::string index = readFile(src / "docs" / "API-INDEX.md");
    CHECK(!index.empty());
    std::set<std::string> headers;
#define CU_CHECK_SERVICE(desc, name, version, header) \
    checkService(src, index, name, version, header);  \
    headers.insert(fs::path(header).filename().string());
    CU_CORE_SERVICES(CU_CHECK_SERVICE)
#undef CU_CHECK_SERVICE
    CHECK(!headers.empty());
    for (const auto& e : fs::directory_iterator(src / "sdk" / "include" / "cubays")) {
        const std::string f = e.path().filename().string();
        if (f.rfind("service_", 0) != 0 || e.path().extension() != ".h") continue;
        if (!headers.count(f)) std::printf("sdk header %s: not in service_list.h\n", f.c_str());
        CHECK(headers.count(f) == 1);
    }
}

int main()
{
    testNames();
    testQuery();
    testCoreOnlyNesting();
    testLifecycle();
    testHeaderMacros();
    testMapIsolation();
    testInactiveNotice();
    testServiceList();
    std::printf("service selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
