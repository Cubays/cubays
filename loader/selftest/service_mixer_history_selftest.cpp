// Offline selftest for core service "cubays.exp.mixer_history" v1 pure logic (service_mixer_history_logic.h).
// Covers gate decision precedence (DENY > ALLOW > PASS), CuMixerChangeId find-or-insert & lookup-only (R2-L5) &
// ABA safety & unknown-change skip on dtor, subscription self rejection & modBeginUnload/beforeStopMods lockout,
// CU_MH_FLAG_FIXUP_CHANNEL_BIND logical OR, carrier title computation, count-or-fill key listing, the structSize
// convention for this service's structs, one tag type in every struct, and the carrier finish-stage diag codes. No Cubase.
#include <cstdio>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>
#include <cubays/service_mixer_history.h>
#include "service_mixer_history_logic.h"

using namespace cucu::service::mixer_history::logic;
namespace abi = cucu::service::abi;

// One type for a Cubase value tag in every public struct (and the same as the mod's key).
static_assert(std::is_same<decltype(CuMixerValueKey::tag), uint32_t>::value, "CuMixerValueKey::tag is not uint32_t");
static_assert(std::is_same<decltype(CuMixerChangeInfo::tag), uint32_t>::value, "CuMixerChangeInfo::tag is not uint32_t");
static_assert(std::is_same<decltype(CuMixerGateArgs::tag), uint32_t>::value, "CuMixerGateArgs::tag is not uint32_t");

// No tail padding in CuMixerChangeInfo: a field added later lands behind today's size, so structSize tells it apart.
static_assert(offsetof(CuMixerChangeInfo, reserved) + sizeof(int32_t) == sizeof(CuMixerChangeInfo), "CuMixerChangeInfo has tail padding");

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void testGatePrecedence()
{
    CHECK(combineGateDecisions(0, {}) == 0);
    CHECK(combineGateDecisions(1, {}) == 1);
    CHECK(combineGateDecisions(0, { CU_MH_PASS, CU_MH_PASS }) == 0);
    CHECK(combineGateDecisions(1, { CU_MH_PASS }) == 1);
    CHECK(combineGateDecisions(0, { CU_MH_PASS, CU_MH_ALLOW }) == 1);
    CHECK(combineGateDecisions(1, { CU_MH_ALLOW, CU_MH_DENY }) == 0);
    CHECK(combineGateDecisions(0, { CU_MH_DENY, CU_MH_ALLOW }) == 0);
    CHECK(combineGateDecisions(1, { CU_MH_PASS, CU_MH_DENY, CU_MH_ALLOW }) == 0);
}

static void testChangeIdTable()
{
    ChangeIdTable tbl;
    void* p1 = reinterpret_cast<void*>(0x11110000);
    void* p2 = reinterpret_cast<void*>(0x22220000);

    // Unknown pointer: lookup-only returns 0 (R2-L5), eraseByPtr returns false without minting
    CHECK(tbl.lookup(p1) == 0);
    CuMixerChangeId freed = 99;
    CHECK(!tbl.eraseByPtr(p1, freed) && freed == 0 && tbl.size() == 0);

    // Find-or-insert preserves id on Case A rebind
    CuMixerChangeId id1 = tbl.findOrInsert(p1);
    CHECK(id1 == 1 && tbl.lookup(p1) == 1 && tbl.resolve(id1) == p1);
    CHECK(tbl.findOrInsert(p1) == id1 && tbl.size() == 1);

    CuMixerChangeId id2 = tbl.findOrInsert(p2);
    CHECK(id2 == 2 && tbl.size() == 2);

    // Erase on dtor + ABA safety: reusing the same raw address mints a new monotonic id
    CHECK(tbl.eraseByPtr(p1, freed) && freed == id1);
    CHECK(tbl.resolve(id1) == nullptr);
    CHECK(tbl.lookup(p1) == 0);
    CuMixerChangeId id1Reused = tbl.findOrInsert(p1);
    CHECK(id1Reused == 3 && id1Reused != id1);
    CHECK(tbl.resolve(id1) == nullptr);
    CHECK(tbl.resolve(id1Reused) == p1);

    tbl.clear();
    CHECK(tbl.size() == 0 && tbl.resolve(id2) == nullptr && tbl.resolve(id1Reused) == nullptr);
}

static void testSubscriptionsAndFixupFlag()
{
    SubTable t;
    CuMixerHistoryCallbacks cbsPlain{};
    cbsPlain.structSize = sizeof(cbsPlain);
    cbsPlain.flags = CU_MH_FLAG_GATE_VALUES_ONLY;

    CuMixerHistoryCallbacks cbsFixup{};
    cbsFixup.structSize = sizeof(cbsFixup);
    cbsFixup.flags = CU_MH_FLAG_GATE_VALUES_ONLY | CU_MH_FLAG_FIXUP_CHANNEL_BIND;

    int tokA = t.subscribe("mod-a", cbsPlain, nullptr);
    CHECK(tokA > 0 && !t.fixupChannelBindActive());

    int tokB = t.subscribe("mod-b", cbsFixup, nullptr);
    CHECK(tokB > 0 && t.fixupChannelBindActive());

    // Cross-mod unsubscribe refused
    CHECK(!t.unsubscribe("mod-a", tokB) && t.fixupChannelBindActive());

    // modBeginUnload drops mod-b (clearing fixup OR) and refuses re-subscribe during CubaysModExit
    t.beginUnload("mod-b");
    CHECK(!t.fixupChannelBindActive() && t.size() == 1);
    CHECK(t.subscribe("mod-b", cbsFixup, nullptr) == 0);
    CHECK(!t.unsubscribe("mod-b", tokB));

    // disconnect clears unloading lockout
    t.disconnect("mod-b");
    int tokB2 = t.subscribe("mod-b", cbsFixup, nullptr);
    CHECK(tokB2 > 0 && t.fixupChannelBindActive());

    // beforeStopMods locks out all future subscribes
    t.beforeStopMods();
    CHECK(t.shuttingDown() && t.empty() && !t.fixupChannelBindActive());
    CHECK(t.subscribe("mod-a", cbsPlain, nullptr) == 0);
}

static void testCarrierTitleAndKeyFill()
{
    // Known anchor stripped from the end (even if device name contains " / ")
    CHECK(computeCarrierTitle(L"Synth A / B / Cutoff", L"Cutoff", L"Sound change") == u"Synth A / B / Sound change");
    // No anchor: splits at first " / "
    CHECK(computeCarrierTitle(L"Kontakt 8 / Volume / Main", L"", L"Sound change") == u"Kontakt 8 / Sound change");
    // Chinese suffix
    CHECK(computeCarrierTitle(L"Kontakt 8 / Param 1", L"Param 1", L"\u97f3\u8272\u53d8\u66f4") == u"Kontakt 8 / \u97f3\u8272\u53d8\u66f4");
    // Empty current title
    CHECK(computeCarrierTitle(L"", L"", L"Sound change") == u"Sound change");

    // Count-or-fill key listing
    std::vector<CuMixerValueKey> keys = { { 10, 0x1069, 0 }, { 20, 0x106A, 0 } };
    CHECK(fillKeyList(keys, nullptr, 0) == 2);
    CHECK(fillKeyList(keys, nullptr, 10) == 2);
    CuMixerValueKey out[1]{};
    CHECK(fillKeyList(keys, out, 1) == 2 && out[0].deviceId == 10 && out[0].tag == 0x1069);
}

static void dummyUndoRedo(void*, CuMixerChangeId, const CuMixerChangeInfo*, int) {}
static void dummyFreed(void*, CuMixerChangeId) {}

static void testStructSizes()
{
    // v1 = the size the structs have now. When one grows, its v1 constant stays and this check becomes ">=".
    CHECK(kChangeInfoV1 == sizeof(CuMixerChangeInfo) && kTrackerStateV1 == sizeof(CuMixerTrackerState) &&
          kKeyStatusV1 == sizeof(CuMixerKeyStatus) && kHistoryCallbacksV1 == sizeof(CuMixerHistoryCallbacks));

    // CuMixerKeyStatus has a structSize now; a mod that forgets to set it (0) is refused.
    CuMixerKeyStatus ks{};
    CHECK(!abi::sizeOk(&ks, kKeyStatusV1));
    ks.structSize = static_cast<uint32_t>(sizeof(CuMixerKeyStatus));
    CHECK(abi::sizeOk(&ks, kKeyStatusV1));
    ks.structSize = static_cast<uint32_t>(sizeof(CuMixerKeyStatus) - 1);
    CHECK(!abi::sizeOk(&ks, kKeyStatusV1));

    // Out structs: a mod built against a newer, bigger header announces more than the core knows; the known part is
    // written, what lies behind it is the mod's and stays as it was.
    struct alignas(8) Mod { CuMixerChangeInfo info; unsigned char tail[16]; };
    Mod m;
    std::memset(&m, 0xEE, sizeof m);
    m.info.structSize = static_cast<uint32_t>(sizeof(CuMixerChangeInfo) + 16);
    CuMixerChangeInfo full{};
    full.type = 1;
    full.deviceId = 0x1234;
    full.tag = 0x1069 + 2;
    full.isPlugInParam = 1;
    full.hasChannel = 1;
    full.undoStateIdx = 4;
    full.redoStateIdx = 5;
    abi::copyOut(&m.info, full);
    CHECK(m.info.structSize == sizeof(CuMixerChangeInfo) + 16 && m.info.type == 1 && m.info.deviceId == 0x1234 &&
          m.info.tag == 0x1069 + 2 && m.info.isPlugInParam == 1 && m.info.hasChannel == 1 &&
          m.info.undoStateIdx == 4 && m.info.redoStateIdx == 5);
    bool tailIntact = true;
    for (unsigned char c : m.tail) tailIntact = tailIntact && c == 0xEE;
    CHECK(tailIntact);

    // The same struct with exactly the v1 size: all fields, structSize unchanged.
    CuMixerChangeInfo exact{};
    exact.structSize = static_cast<uint32_t>(sizeof(CuMixerChangeInfo));
    abi::copyOut(&exact, full);
    CHECK(exact.structSize == sizeof(CuMixerChangeInfo) && exact.tag == full.tag && exact.redoStateIdx == 5);

    // Callbacks in: a newer mod's bigger struct keeps its flags and callbacks, a smaller or zero size is refused.
    CuMixerHistoryCallbacks mod{};
    mod.structSize = static_cast<uint32_t>(sizeof(CuMixerHistoryCallbacks) + 8);
    mod.flags = CU_MH_FLAG_FIXUP_CHANNEL_BIND;
    mod.onUndoRedo = dummyUndoRedo;
    mod.onChangeFreed = dummyFreed;
    CuMixerHistoryCallbacks seen{};
    CHECK(abi::copyIn(&mod, kHistoryCallbacksV1, seen));
    CHECK(seen.flags == CU_MH_FLAG_FIXUP_CHANNEL_BIND && seen.onUndoRedo == dummyUndoRedo && seen.onChangeFreed == dummyFreed &&
          seen.onGate == nullptr && seen.onFormatName == nullptr && seen.structSize == sizeof(CuMixerHistoryCallbacks));
    mod.structSize = static_cast<uint32_t>(sizeof(CuMixerHistoryCallbacks) - 1);
    CHECK(!abi::copyIn(&mod, kHistoryCallbacksV1, seen));
    mod.structSize = 0;
    CHECK(!abi::copyIn(&mod, kHistoryCallbacksV1, seen));
}

static void testCarrierDiagCodes()
{
    // The finish step reports its own no-channel code: the construct stage keeps CU_CAR_NO_CHANNEL (3) and the mod
    // switches carriers off for it, the finish stage must not look the same (the mod only logs "not committed").
    CHECK(carrierFinishDiag(true, 1) == CU_CAR_OK);
    CHECK(carrierFinishDiag(true, 3) == CU_CAR_OK);
    CHECK(carrierFinishDiag(false, 1) == CU_CAR_NO_CHANNEL_AT_COMMIT);
    CHECK(carrierFinishDiag(false, 0) == CU_CAR_NO_CHANNEL_AT_COMMIT);   // the channel is checked first
    CHECK(carrierFinishDiag(true, 0) == CU_CAR_EMPTY_ACTION);
    CHECK(carrierFinishDiag(true, -1) == CU_CAR_EMPTY_ACTION);
    CHECK(carrierFinishDiag(false, 1) != CU_CAR_NO_CHANNEL);

    // The numbers a mod built against the header sees do not move; the new one is appended.
    CHECK(CU_CAR_OK == 0 && CU_CAR_NO_SERVICE == 1 && CU_CAR_ALLOC_FAILED == 2 && CU_CAR_NO_CHANNEL == 3 &&
          CU_CAR_EMPTY_ACTION == 4 && CU_CAR_NO_CHANNEL_AT_COMMIT == 5 && CU_CAR_FAULT_CONSTRUCT == 98 && CU_CAR_FAULT_COMMIT == 99);
}

static void testKeepApart()
{
    // A write that waits two idles before Cubase makes its row: the time goes after that, once.
    KeepApart k;
    CHECK(!k.armed() && !k.afterIdle(7, false, false));
    k.arm(7);
    CHECK(k.armed() && !k.afterIdle(7, true, true) && !k.afterIdle(7, true, true) && k.afterIdle(7, true, false));
    CHECK(!k.armed() && !k.afterIdle(7, false, false));
    // The value reaches Cubase's list only after the first idle.
    k.arm(7);
    CHECK(k.afterIdle(7, false, false) && k.armed() && !k.afterIdle(7, true, true) && k.afterIdle(7, true, false) && !k.armed());
    // The write changed nothing: it ends by itself.
    k.arm(7);
    CHECK(k.afterIdle(7, false, false) && k.afterIdle(7, false, false) && k.armed() && k.afterIdle(7, false, false) && !k.armed());
    // A second write while the first one waits, and another project in between.
    k.arm(7);
    CHECK(!k.afterIdle(7, true, true));
    k.arm(7);
    CHECK(k.afterIdle(7, true, false) && !k.armed());
    k.arm(7);
    CHECK(!k.afterIdle(8, true, false) && !k.armed() && !k.afterIdle(7, true, false));
}

static void testKeysInTheWay()
{
    const CuMixerValueKey gone{ 1, 0x401, 0 }, gone2{ 2, 0x1002, 0 }, held{ 3, 0x401, 0 }, ready{ 4, 0x401, 0 };
    const auto status = [](const CuMixerValueKey& k) { return CuMixerKeyStatus{ sizeof(CuMixerKeyStatus), k.deviceId > 2, k.deviceId == 3 }; };
    const auto dropped = [&](const std::vector<CuMixerValueKey>& pending) {
        std::vector<uint64_t> ids;
        for (const CuMixerValueKey& k : keysInTheWay(pending, status)) ids.push_back(k.deviceId);
        return ids;
    };
    using Ids = std::vector<uint64_t>;
    CHECK((dropped({ gone, ready }) == Ids{ 1 }));
    CHECK((dropped({ gone, held, gone2, ready }) == Ids{ 1, 2 }));
    // Nothing waits for them, so they can come back with their device.
    CHECK(dropped({ gone, gone2 }).empty() && dropped({ gone, held }).empty() && dropped({ ready, held }).empty() && dropped({}).empty());
}

int main()
{
    testKeysInTheWay();
    testKeepApart();
    testGatePrecedence();
    testChangeIdTable();
    testSubscriptionsAndFixupFlag();
    testCarrierTitleAndKeyFill();
    testStructSizes();
    testCarrierDiagCodes();
    std::printf("service_mixer_history selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
