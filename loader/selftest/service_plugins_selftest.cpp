// Offline selftest for core service "cubays.exp.plugins" v1 pure logic (service_plugins_logic.h
// and service_synth_setfx.h). Covers classId extraction, list() filtering & count-or-fill (R2-L4),
// readState size caps, writeState guard skips, subscription cross-mod self rejection, modBeginUnload /
// beforeStopMods lockout, ASynthSlot::setFx per-slot stack cap (32) & unwind, the structSize convention shared by both
// services (an older / newer struct from a mod, service_abi_logic.h), and UTF-8 text cut at a code point boundary. No Cubase.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <cubays/service_plugins.h>
#include "service_plugins_logic.h"
#include "service_plugins_params_logic.h"
#include "service_plugins_print_logic.h"
#include "service_synth_setfx.h"

using namespace cucu::service::plugins::logic;
namespace sfx = cucu::service::synth_setfx;
namespace abi = cucu::service::abi;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {

void dummyRestart(void*, CuDeviceId, int32_t, int) {}
void dummyBegin(void*, CuDeviceId, int) {}

struct UnwindProbeCtx {
    sfx::Stack* st;
    const void* slot;
    bool pushed;
};

void runWithSetFxRaise(UnwindProbeCtx* ctx)
{
    ctx->pushed = ctx->st->push(ctx->slot);
    __try {
        RaiseException(0xE0123456u, 0, 0, nullptr);
    } __finally {
        ctx->st->pop(ctx->pushed);
    }
}

bool catchSetFxRaise(UnwindProbeCtx* ctx)
{
    __try {
        runWithSetFxRaise(ctx);
        return false;
    } __except (GetExceptionCode() == 0xE0123456u ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return true;
    }
}

// A struct that grew inside one abiVersion: V1 is what the first version of a service knew, V2 adds fields at its end,
// V3 is what a newer mod was built with.
struct V1 { uint32_t structSize; uint32_t a; uint64_t b; };
struct V2 { uint32_t structSize; uint32_t a; uint64_t b; uint64_t c; };
struct V3 { uint32_t structSize; uint32_t a; uint64_t b; uint64_t c; uint64_t d; };
constexpr size_t kV1 = sizeof(V1);

// Strict enough to tell a cut code point: every lead byte is followed by exactly its continuation bytes.
bool validUtf8(const std::string& s)
{
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (n == 0 || i + n > s.size()) return false;
        for (size_t k = 1; k < n; ++k)
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0u) != 0x80u) return false;
        i += n;
    }
    return true;
}

bool bytesAre(const void* p, size_t n, unsigned char v)
{
    const auto* b = static_cast<const unsigned char*>(p);
    for (size_t i = 0; i < n; ++i)
        if (b[i] != v) return false;
    return true;
}

} // namespace

static void testClassId()
{
    CHECK(classIdFromNodeName(L"5653545345524d736572756d00000000-1") == "5653545345524d736572756d00000000");
    CHECK(classIdFromNodeName(L"Serum_x64-2") == "Serum_x64");
    CHECK(classIdFromNodeName(L"0123456789abcdef0123456789abcdef9999") == "0123456789abcdef0123456789abcdef");
    CHECK(classIdFromNodeName(L"ab\u4e2dcd-1") == "ab?cd");
    CHECK(classIdFromNodeName(L"") == "");
    CHECK(classIdFromNodeName(L"-1") == "");
}

static void testListFilterAndCountOrFill()
{
    // R2-L4: filterFlags == 0 matches nothing.
    CHECK(!listFilterMatches(0, CU_PDEV_TRACK_INSTRUMENT, false, false));
    CHECK(!listFilterMatches(0, CU_PDEV_RACK_INSTRUMENT, true, false));
    CHECK(!listFilterMatches(0, CU_PDEV_RACK_INSTRUMENT, false, false));
    CHECK(!listFilterMatches(0, CU_PDEV_INSERT, false, true));

    // Track instruments
    CHECK(listFilterMatches(CU_PLIST_TRACK_INSTRUMENTS, CU_PDEV_TRACK_INSTRUMENT, false, false));
    CHECK(!listFilterMatches(CU_PLIST_RACK_INSTRUMENTS, CU_PDEV_TRACK_INSTRUMENT, false, false));

    // Rack instruments: active vs unbound (R2-L4: CU_PLIST_UNBOUND_RACK works both standalone and OR'd)
    CHECK(listFilterMatches(CU_PLIST_RACK_INSTRUMENTS, CU_PDEV_RACK_INSTRUMENT, true, false));
    CHECK(!listFilterMatches(CU_PLIST_RACK_INSTRUMENTS, CU_PDEV_RACK_INSTRUMENT, false, false));
    CHECK(listFilterMatches(CU_PLIST_UNBOUND_RACK, CU_PDEV_RACK_INSTRUMENT, false, false));
    CHECK(!listFilterMatches(CU_PLIST_UNBOUND_RACK, CU_PDEV_RACK_INSTRUMENT, true, false));
    CHECK(listFilterMatches(CU_PLIST_RACK_INSTRUMENTS | CU_PLIST_UNBOUND_RACK, CU_PDEV_RACK_INSTRUMENT, true, false));
    CHECK(listFilterMatches(CU_PLIST_RACK_INSTRUMENTS | CU_PLIST_UNBOUND_RACK, CU_PDEV_RACK_INSTRUMENT, false, false));

    // Inserts: only when editorOpen == true
    CHECK(listFilterMatches(CU_PLIST_OPEN_INSERTS, CU_PDEV_INSERT, false, true));
    CHECK(!listFilterMatches(CU_PLIST_OPEN_INSERTS, CU_PDEV_INSERT, false, false));
    CHECK(!listFilterMatches(CU_PLIST_OPEN_INSERTS, CU_PDEV_NONE, false, true));

    // Count-or-fill (R2-L4: out == NULL with any cap is count-only)
    std::vector<CuPluginListEntry> items = {
        { 101, CU_PDEV_TRACK_INSTRUMENT, 0 },
        { 102, CU_PDEV_RACK_INSTRUMENT, 1 },
        { 103, CU_PDEV_INSERT, 0 },
    };
    CHECK(fillListEntries(items, nullptr, 0) == 3);
    CHECK(fillListEntries(items, nullptr, 99) == 3);
    CuPluginListEntry buf[2]{};
    CHECK(fillListEntries(items, buf, 0) == 3 && buf[0].id == 0);
    CHECK(fillListEntries(items, buf, 2) == 3 && buf[0].id == 101 && buf[1].id == 102);
    CuPluginListEntry full[4]{};
    CHECK(fillListEntries(items, full, 4) == 3 && full[2].id == 103 && full[3].id == 0);
}

static void testStateGuards()
{
    CHECK(checkReadStateSize(1024, 0) == CU_PSTATE_OK);
    CHECK(checkReadStateSize(1024, 1024) == CU_PSTATE_OK);
    CHECK(checkReadStateSize(1025, 1024) == CU_PSTATE_TOO_BIG);

    // instanceToken == 0 skips compPtr check; classId == "" skips classId check.
    CHECK(writeStateMatchesTarget(0, "", 0x1234, "ABCD"));
    CHECK(writeStateMatchesTarget(0x1234, "", 0x1234, "ABCD"));
    CHECK(!writeStateMatchesTarget(0x9999, "", 0x1234, "ABCD"));
    CHECK(writeStateMatchesTarget(0, "ABCD", 0x1234, "ABCD"));
    CHECK(!writeStateMatchesTarget(0, "WXYZ", 0x1234, "ABCD"));
    CHECK(writeStateMatchesTarget(0x1234, "ABCD", 0x1234, "ABCD"));
}

static void testSubscriptionsAndUnload()
{
    SubTable t;
    CuPluginEventCallbacks emptyCbs{};
    emptyCbs.structSize = sizeof(emptyCbs);
    CHECK(t.subscribe("mod-a", emptyCbs, nullptr) == 0);

    CuPluginEventCallbacks cbs{};
    cbs.structSize = sizeof(cbs);
    cbs.onRestartComponent = dummyRestart;
    cbs.onLoadPresetBegin = dummyBegin;

    int tokA = t.subscribe("mod-a", cbs, nullptr);
    int tokB = t.subscribe("mod-b", cbs, nullptr);
    CHECK(tokA > 0 && tokB > 0 && tokA != tokB && t.size() == 2);

    // Cross-mod unsubscribe refused
    CHECK(!t.unsubscribe("mod-b", tokA));
    CHECK(t.isLive(tokA) && t.size() == 2);

    // modBeginUnload drops mod-a and refuses re-subscribe during CubaysModExit; unsubscribe is a clean no-op
    t.beginUnload("mod-a");
    CHECK(!t.isLive(tokA) && t.isLive(tokB) && t.size() == 1);
    CHECK(t.subscribe("mod-a", cbs, nullptr) == 0);
    CHECK(!t.unsubscribe("mod-a", tokA));

    // disconnect clears unloading lockout (for hot reload)
    t.disconnect("mod-a");
    int tokA2 = t.subscribe("mod-a", cbs, nullptr);
    CHECK(tokA2 > 0 && t.size() == 2);

    // Own unsubscribe works
    CHECK(t.unsubscribe("mod-a", tokA2) && t.size() == 1);

    // beforeStopMods locks out all future subscribes
    t.beforeStopMods();
    CHECK(t.shuttingDown() && t.empty());
    CHECK(t.subscribe("mod-b", cbs, nullptr) == 0);
}

static void testSetFxStack()
{
    sfx::Stack st;
    CHECK(!st.any());
    CHECK(!st.push(nullptr));

    uintptr_t fakeBase = 0x10000;
    for (size_t i = 0; i < sfx::kMaxDepth; ++i) {
        const void* slot = reinterpret_cast<const void*>(fakeBase + i * 16);
        CHECK(st.push(slot));
        CHECK(st.contains(slot));
    }
    CHECK(st.depth == sfx::kMaxDepth);
    // Depth cap (32) refuses push 33
    const void* overflowSlot = reinterpret_cast<const void*>(fakeBase + 0x9990);
    CHECK(!st.push(overflowSlot));
    CHECK(!st.contains(overflowSlot));

    for (size_t i = 0; i < sfx::kMaxDepth; ++i) st.pop(true);
    CHECK(st.depth == 0 && !st.any());

    // SEH unwind pops cleanly
    const void* unwindSlot = reinterpret_cast<const void*>(0x20000);
    UnwindProbeCtx ctx{ &st, unwindSlot, false };
    CHECK(catchSetFxRaise(&ctx));
    CHECK(ctx.pushed && st.depth == 0 && !st.contains(unwindSlot));
}

static void testStructSizeIn()
{
    // The service knows V2 (the first version was V1). A mod built against V1 passes 16 bytes: accepted, what V1 lacks reads zero.
    V1 oldMod{ static_cast<uint32_t>(sizeof(V1)), 7, 0x1122334455667788ull };
    V2 got{ 99, 99, 99, 99 };
    CHECK(abi::copyIn(reinterpret_cast<const V2*>(&oldMod), kV1, got));
    CHECK(got.a == 7 && got.b == 0x1122334455667788ull && got.c == 0 && got.structSize == sizeof(V1));

    // A mod built against V2 passes all of it.
    V2 curMod{ static_cast<uint32_t>(sizeof(V2)), 8, 9, 10 };
    CHECK(abi::copyIn(&curMod, kV1, got) && got.a == 8 && got.b == 9 && got.c == 10 && got.structSize == sizeof(V2));

    // A mod built against a newer V3 passes more than the service knows: only the known part is taken.
    V3 newMod{ static_cast<uint32_t>(sizeof(V3)), 1, 2, 3, 4 };
    V2 got2{};
    CHECK(abi::copyIn(reinterpret_cast<const V2*>(&newMod), kV1, got2));
    CHECK(got2.a == 1 && got2.b == 2 && got2.c == 3 && got2.structSize == sizeof(V2));

    // Below the first version's size, and 0: refused, and the destination is not touched.
    V2 sentinel{ 5, 5, 5, 5 };
    for (uint32_t bad : { 0u, 4u, 12u, static_cast<uint32_t>(kV1 - 1) }) {
        V2 in{ bad, 1, 2, 3 };
        V2 dst = sentinel;
        CHECK(!abi::copyIn(&in, kV1, dst));
        CHECK(std::memcmp(&dst, &sentinel, sizeof dst) == 0);
    }
    V2 dst = sentinel;
    CHECK(!abi::copyIn(static_cast<const V2*>(nullptr), kV1, dst) && !abi::sizeOk(static_cast<const V2*>(nullptr), kV1));

    // The real callbacks struct: a newer mod's bigger struct keeps every callback, a 0 size is refused.
    CuPluginEventCallbacks mod{};
    mod.structSize = static_cast<uint32_t>(sizeof(CuPluginEventCallbacks) + 8);
    mod.onRestartComponent = dummyRestart;
    mod.onLoadPresetBegin = dummyBegin;
    CuPluginEventCallbacks seen{};
    CHECK(abi::copyIn(&mod, kEventCallbacksV1, seen));
    CHECK(seen.onRestartComponent == dummyRestart && seen.onLoadPresetBegin == dummyBegin && seen.onLoadPresetEnd == nullptr);
    mod.structSize = 0;
    CHECK(!abi::copyIn(&mod, kEventCallbacksV1, seen));
}

static void testStructSizeOut()
{
    // The service fills a V2; the mod's buffer is bigger than its struct and filled with a marker to see what is written.
    struct alignas(8) Buf { unsigned char raw[sizeof(V3) + 16]; };
    const V2 full{ 0, 7, 0x1122334455667788ull, 5 };

    // A mod built against V1 announces 16 bytes: it gets a and b, c is not written, its structSize stays.
    Buf b1; std::memset(&b1, 0xEE, sizeof b1);
    V1* m1 = reinterpret_cast<V1*>(b1.raw);
    m1->structSize = static_cast<uint32_t>(sizeof(V1));
    abi::copyOut(reinterpret_cast<V2*>(b1.raw), full);
    CHECK(m1->structSize == sizeof(V1) && m1->a == 7 && m1->b == 0x1122334455667788ull);
    CHECK(bytesAre(b1.raw + sizeof(V1), sizeof b1 - sizeof(V1), 0xEE));

    // A mod built against V2: everything.
    Buf b2; std::memset(&b2, 0xEE, sizeof b2);
    V2* m2 = reinterpret_cast<V2*>(b2.raw);
    m2->structSize = static_cast<uint32_t>(sizeof(V2));
    abi::copyOut(m2, full);
    CHECK(m2->structSize == sizeof(V2) && m2->a == 7 && m2->c == 5);
    CHECK(bytesAre(b2.raw + sizeof(V2), sizeof b2 - sizeof(V2), 0xEE));

    // A mod built against a newer V3 announces more than the service knows: the known part is written, the rest is the mod's.
    Buf b3; std::memset(&b3, 0xEE, sizeof b3);
    V3* m3 = reinterpret_cast<V3*>(b3.raw);
    m3->structSize = static_cast<uint32_t>(sizeof(V3));
    abi::copyOut(reinterpret_cast<V2*>(b3.raw), full);
    CHECK(m3->structSize == sizeof(V3) && m3->a == 7 && m3->c == 5);
    CHECK(bytesAre(b3.raw + sizeof(V2), sizeof b3 - sizeof(V2), 0xEE));

    // The real structs: v1 is the size they have now. When one grows, its v1 constant stays and this check becomes ">=" (with
    // the header's size pin); then a mod built against the 1.2.0 header still announces exactly the v1 size. And the boundary.
    CHECK(kDeviceInfoV1 == sizeof(CuPluginDeviceInfo) && kStateViewV1 == sizeof(CuPluginStateView) &&
          kStateMetaV1 == sizeof(CuPluginStateMeta) && kParamInfoV1 == sizeof(CuPluginParamInfo) &&
          kEventCallbacksV1 == sizeof(CuPluginEventCallbacks) && kPrintV1 == sizeof(CuPluginPrint));
    CuPluginDeviceInfo di{};
    di.structSize = static_cast<uint32_t>(kDeviceInfoV1);
    CHECK(abi::sizeOk(&di, kDeviceInfoV1));
    di.structSize += 8;
    CHECK(abi::sizeOk(&di, kDeviceInfoV1));
    di.structSize = static_cast<uint32_t>(kDeviceInfoV1 - 1);
    CHECK(!abi::sizeOk(&di, kDeviceInfoV1));
    di.structSize = 0;
    CHECK(!abi::sizeOk(&di, kDeviceInfoV1));

    // pickAutomatableParam's struct round trip through the helper: a mod that announces the v1 size gets every field.
    CuPluginParamInfo info{};
    info.tag = 0x1069 + 5;
    info.normalized = 0.25f;
    abi::copyUtf8Z(info.titleUtf8, sizeof info.titleUtf8, "Cutoff");
    CuPluginParamInfo modOut{};
    modOut.structSize = static_cast<uint32_t>(kParamInfoV1);
    CHECK(abi::sizeOk(&modOut, kParamInfoV1));
    abi::copyOut(&modOut, info);
    CHECK(modOut.structSize == kParamInfoV1 && modOut.tag == 0x1069 + 5 && modOut.normalized == 0.25f &&
          std::strcmp(modOut.titleUtf8, "Cutoff") == 0);
}

static void testUtf8Cut()
{
    const std::string cjk = "\xE4\xB8\xAD\xE6\x96\x87";            // two code points, 3 bytes each
    const std::string emoji = "\xF0\x9F\x98\x80" "x";               // U+1F600 (4 bytes), then x
    CHECK(abi::utf8CutLength("abc", 3, 10) == 3);
    CHECK(abi::utf8CutLength("abc", 3, 3) == 3);
    CHECK(abi::utf8CutLength("abcdef", 6, 3) == 3);
    CHECK(abi::utf8CutLength("a\xC3\xA9", 3, 2) == 1);                // a + e-acute: cap 2 would cut the second in half
    CHECK(abi::utf8CutLength("a\xC3\xA9", 3, 3) == 3);
    CHECK(abi::utf8CutLength(cjk.data(), 6, 6) == 6);
    CHECK(abi::utf8CutLength(cjk.data(), 6, 5) == 3);
    CHECK(abi::utf8CutLength(cjk.data(), 6, 4) == 3);
    CHECK(abi::utf8CutLength(cjk.data(), 6, 3) == 3);
    CHECK(abi::utf8CutLength(cjk.data(), 6, 2) == 0);
    CHECK(abi::utf8CutLength(cjk.data(), 6, 0) == 0);
    CHECK(abi::utf8CutLength(emoji.data(), 5, 4) == 4);
    CHECK(abi::utf8CutLength(emoji.data(), 5, 3) == 0);
    CHECK(abi::utf8CutLength(emoji.data(), 5, 1) == 0);

    // copyUtf8Z: NUL-terminated, never past dstCap (a marker after it must survive).
    char buf[16];
    std::memset(buf, 0x7E, sizeof buf);
    CHECK(abi::copyUtf8Z(buf, 8, "abc") == 3 && std::strcmp(buf, "abc") == 0 && buf[8] == 0x7E);
    std::memset(buf, 0x7E, sizeof buf);
    CHECK(abi::copyUtf8Z(buf, 4, "abc") == 3 && std::strcmp(buf, "abc") == 0 && buf[4] == 0x7E);       // fits exactly
    std::memset(buf, 0x7E, sizeof buf);
    CHECK(abi::copyUtf8Z(buf, 3, "abc") == 2 && std::strcmp(buf, "ab") == 0 && buf[3] == 0x7E);        // one short: cut
    std::memset(buf, 0x7E, sizeof buf);
    CHECK(abi::copyUtf8Z(buf, 6, cjk) == 3 && std::strcmp(buf, "\xE4\xB8\xAD") == 0 && buf[6] == 0x7E);   // 5 bytes fit one code point
    std::memset(buf, 0x7E, sizeof buf);
    CHECK(abi::copyUtf8Z(buf, 1, "abc") == 0 && buf[0] == '\0' && buf[1] == 0x7E);
    std::memset(buf, 0x7E, sizeof buf);
    CHECK(abi::copyUtf8Z(buf, 0, "abc") == 0 && buf[0] == 0x7E);
    CHECK(abi::copyUtf8Z(nullptr, 8, "abc") == 0);
    std::memset(buf, 0x7E, sizeof buf);
    CHECK(abi::copyUtf8Z(buf, 8, "") == 0 && buf[0] == '\0');

    // The longest VST3 title (String128: 128 UTF-16 units) fits titleUtf8 whole: 128 CJK characters = 384 bytes.
    std::string vst3Max;
    for (int i = 0; i < 128; ++i) vst3Max += "\xE4\xB8\xAD";
    CuPluginParamInfo info{};
    CHECK(abi::copyUtf8Z(info.titleUtf8, sizeof info.titleUtf8, vst3Max) == 384 && std::string(info.titleUtf8) == vst3Max);
    // A longer non-ASCII title is cut at a code point. A cut at the byte count ends inside one (511 bytes = "ab" + 169
    // whole characters + 2 bytes of the 170th); the helper keeps 169 whole characters.
    std::string title = "ab";
    for (int i = 0; i < 200; ++i) title += "\xE4\xB8\xAD";
    CHECK(!validUtf8(title.substr(0, sizeof info.titleUtf8 - 1)));
    const size_t n = abi::copyUtf8Z(info.titleUtf8, sizeof info.titleUtf8, title);
    CHECK(n == 509 && info.titleUtf8[n] == '\0' && validUtf8(std::string(info.titleUtf8, n)));
    CHECK(std::string(info.titleUtf8, n) == title.substr(0, 509));
    // A title that fits is written whole.
    CHECK(abi::copyUtf8Z(info.titleUtf8, sizeof info.titleUtf8, cjk) == 6 && std::string(info.titleUtf8) == cjk);
}

static void testParamLogic()
{
    const int ca = 0, cb = 0;   // two controllers: only the addresses count
    // Generation: steady while nothing happens; moves on a restart, another controller, a restart off the UI thread.
    Generations g;
    const int a1 = g.current(7, &ca, 0);
    CHECK(a1 > 0 && g.current(7, &ca, 0) == a1);
    g.restarted(7);
    const int a2 = g.current(7, &ca, 0);
    CHECK(a2 != a1 && g.current(7, &ca, 0) == a2);
    const int a3 = g.current(7, &cb, 0);
    CHECK(a3 != a2 && g.current(7, &cb, 0) == a3);
    const int b1 = g.current(9, &ca, 0);
    CHECK(g.current(7, &cb, 1) != a3 && g.current(9, &ca, 1) != b1);
    g.restarted(1234);                                   // never asked about: not tracked
    CHECK(g.size() == 2);
    const int b2 = g.current(9, &ca, 1);
    g.prune([](uint64_t id) { return id == 7; });
    CHECK(g.size() == 1 && g.current(9, &ca, 1) > b2);   // a dropped id never repeats a number

    // Gestures: per plug-in, parameter and mod, bound to the instance they began on.
    Gestures gs;
    const Gestures::Key k{ 7, 0x80000001u, "mod-a" }, other{ 7, 0x80000001u, "mod-b" }, param{ 7, 2, "mod-a" };
    CHECK(gs.state(k, &ca) == Gestures::State::None && !gs.end(k));
    gs.begin(k, &ca);
    gs.begin(k, &ca);
    CHECK(gs.size() == 1 && gs.state(k, &ca) == Gestures::State::Open);
    CHECK(gs.state(k, &cb) == Gestures::State::OtherInstance);
    CHECK(gs.state(other, &ca) == Gestures::State::None && gs.state(param, &ca) == Gestures::State::None);
    gs.begin(other, &cb);
    gs.begin(param, &ca);
    const std::string owner = "mod-a";
    CHECK(gs.take(&owner).size() == 2 && gs.size() == 1);
    const auto rest = gs.take(nullptr);
    CHECK(rest.size() == 1 && rest[0].first.owner == "mod-b" && rest[0].second == &cb && gs.size() == 0);

    // ParamIDs: any 32-bit value, one plug-in at a time, stale after any change of the key.
    ParamIds ids;
    CHECK(!ids.holds(0, 0, 0) && !ids.has(0));
    ids.set(7, 1, 3, { 0xFFFFFFFFu, 0, 42 });
    CHECK(ids.holds(7, 1, 3) && !ids.holds(7, 2, 3) && !ids.holds(7, 1, 4) && !ids.holds(8, 1, 3));
    CHECK(ids.has(0) && ids.has(42) && ids.has(0xFFFFFFFFu) && !ids.has(41));

    int32_t tag = 0;
    CHECK(tagOf(5, 0x1069, tag) && tag == 0x1069 + 5);
    CHECK(tagOf(0x7FFFFFFFu - 0x1069, 0x1069, tag) && tag == 0x7FFFFFFF);
    CHECK(!tagOf(0x7FFFFFFFu - 0x1068, 0x1069, tag) && !tagOf(0xFFFFFFFFu, 0x1069, tag) && !tagOf(5, 0, tag));
    uint32_t paramId = 7;
    CHECK(paramOf(0x1069, 0x1069, paramId) && paramId == 0);
    CHECK(paramOf(0x1069 + 36, 0x1069, paramId) && paramId == 36);
    CHECK(!paramOf(0x1068, 0x1069, paramId) && !paramOf(0, 0x1069, paramId) && !paramOf(-1, 0x1069, paramId) && !paramOf(5, 0, paramId));
    CHECK(paramId == 36);
}

static void testStatePrint()
{
    const std::string a = "0123456789abcdef-tail", b = "0123456789abcdeF-tail";
    auto print = [](const std::string& comp, const std::string& ctrl) {
        return statePrintOf(reinterpret_cast<const uint8_t*>(comp.data()), comp.size(), reinterpret_cast<const uint8_t*>(ctrl.data()), ctrl.size());
    };
    CHECK(print(a, "x") == print(a, "x") && print(a, "x") != print(b, "x") && print(a, "x") != print(a, "y"));
    CHECK(print("ab", "c") != print("a", "bc") && print("", "") != 0 && print(std::string(8, '\0'), "") != print(std::string(9, '\0'), ""));
}

static void testLastPrints()
{
    LastPrints seen;
    int reads = 0;
    uint64_t next = 0;
    auto again = [&] { ++reads; return next; };
    auto ask = [&](uint64_t id, uint64_t first, uint64_t second, uint64_t want) {
        next = second;
        const bool u = seen.unstable(id, first, again);
        CHECK(first == want);
        return u;
    };
    CHECK(!ask(1, 10, 10, 10) && reads == 1);              // the first number is checked,
    CHECK(!ask(1, 10, 99, 10) && reads == 1);              // the same one again is not,
    CHECK(!ask(1, 11, 11, 11) && reads == 2);              // another one is, and then stands
    CHECK(!ask(1, 11, 99, 11) && reads == 2);
    CHECK(ask(2, 20, 21, 21) && ask(2, 22, 23, 23) && reads == 4);
    CHECK(ask(2, 24, 24, 24) && reads == 5);               // two alike by chance: still not to be trusted
    CHECK(!ask(2, 24, 99, 24) && !ask(2, 25, 25, 25));     // the same as last time: it settled
    CHECK(!ask(3, 30, 0, 30) && !ask(3, 30, 30, 30) && reads == 8);   // no second read: nothing is known, asked again next time
}

static void testJsonString()
{
    std::string v;
    auto name = [&v](const char* text) { return jsonString(text, "name", v); };
    const char* nested  = R"({"a":1,"b":{"name":"inner","c":[1,{"name":"x"}]},"name":"outer"})";
    const char* escaped = R"( { "x" : "a\"}{\\" , "name" : "A \u00e9\ud83d\ude00\/B" } )";
    const char* halfPair = R"({"name":"\ud83dx"})";
    CHECK(name(nested) && v == "outer");
    CHECK(name(escaped) && v == "A \xC3\xA9\xF0\x9F\x98\x80/B");
    CHECK(name(halfPair) && v == "\xEF\xBF\xBDx");
    for (const char* none : { R"({"b":{"name":"inner"}})", R"({"name":5})", R"({"name":"cut)", R"({"b":[1,2)", "", R"(["name","x"])", "{}",
                              R"({"name":"\u12"})" })
        CHECK(!name(none));
    // The text is read only up to the key: what is behind it may be damaged.
    const char* early = R"({"name":"early","rest":[[[)";
    CHECK(name(early) && v == "early");
}

static std::string be32(uint32_t v)
{
    return { static_cast<char>(v >> 24), static_cast<char>(v >> 16), static_cast<char>(v >> 8), static_cast<char>(v) };
}
static std::string serumState(const std::string& json)
{
    std::string s("XferJson\0", 9);
    for (int i = 0; i < 8; ++i) s += static_cast<char>(static_cast<uint64_t>(json.size()) >> 8 * i);
    return s + json + "binary";
}
static std::string vitalState(const std::string& json, const char* id = "Vita")
{
    std::string bank = "CcnK" + be32(static_cast<uint32_t>(152 + json.size())) + "FBCh" + be32(2) + id;
    bank.resize(156, '\0');
    return "VstW" + be32(8) + be32(1) + be32(0) + bank + be32(static_cast<uint32_t>(json.size())) + json;
}

static void testPresetInState()
{
    std::string name;
    const std::string serum = serumState(R"({"component":"controller","presetName":"Glass Bell","product":"Serum2"})");
    CHECK(presetInState("anything", serum, name) && name == "Glass Bell");
    CHECK(!presetInState(serum, "", name));                       // it is the controller's half that has the name
    const char* otherProduct = R"({"presetName":"X","product":"Serum9"})";
    const char* noName = R"({"presetName":"","product":"Serum2"})";
    CHECK(!presetInState("", serumState(otherProduct), name) && !presetInState("", serumState(noName), name));
    CHECK(!presetInState("", serum.substr(0, 40), name) && !presetInState("", serum.substr(0, 12), name));

    const std::string vital = vitalState(R"({"author":"","comments":"","preset_name":"Soft Pluck","settings":{"preset_name":"no"}})");
    CHECK(presetInState(vital, "", name) && name == "Soft Pluck");
    const char* onlyInside = R"({"settings":{"preset_name":"no"}})";
    CHECK(!presetInState(vitalState(R"({"preset_name":"X"})", "Othr"), "", name) && !presetInState(vitalState(onlyInside), "", name));
    for (size_t cut = 0; cut + 1 < vital.size(); cut += 7) CHECK(!presetInState(std::string_view(vital).substr(0, cut), "", name));
    std::string wild = vital;
    for (size_t i = 4; i < 8; ++i) wild[i] = '\xFF';               // a header size that points far behind the end
    CHECK(!presetInState(wild, "", name) && !presetInState("", "", name));
}

// Two tracks: one that came back, one that was deleted.
static void testOwnId()
{
    struct Device { uint64_t id; bool says; };
    Device back{ 7, true }, other{ 8, true }, mute{ 9, false };
    std::vector<Device*> there = { nullptr, &other, &mute, &back };
    const auto find = [&](uint64_t id) {
        return withOwnId(static_cast<int32_t>(there.size()), id, [&](int32_t i) -> void* { return there[i]; },
                         [](void* d, uint64_t* own) { return *own = static_cast<Device*>(d)->id, static_cast<Device*>(d)->says; });
    };
    CHECK(find(7) == &back && find(8) == &other);
    CHECK(!find(9) && !find(0) && !find(70));
    there.pop_back();                                              // gone stays gone, and nothing alike stands for it
    CHECK(!find(7) && find(8) == &other);
    there.clear();
    CHECK(!find(8));
}

int main()
{
    testOwnId();
    testStatePrint();
    testLastPrints();
    testJsonString();
    testPresetInState();
    testParamLogic();
    testClassId();
    testListFilterAndCountOrFill();
    testStateGuards();
    testSubscriptionsAndUnload();
    testSetFxStack();
    testStructSizeIn();
    testStructSizeOut();
    testUtf8Cut();
    std::printf("service_plugins selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
