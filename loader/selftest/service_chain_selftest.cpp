// Offline selftest for core service "cubays.exp.chain" v1 pure logic (service_chain_logic.h): plug-in identities, the
// search and its order, which destination a name means, the refusals and their order of a load and of one setSend, what
// is a routing of its own, and which writes share a MixConsole History entry.
// No Cubase.
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>
#include <cubays/service_chain.h>
#include "service_chain_logic.h"

using namespace cucu::service::chain::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void testJump()
{
    // vtable slot 8 of 16.0.10.208's PluginInformationOrganizer: jmp to PluginManager::find
    const uint8_t forward[kJumpBytes] = { 0xE9, 0xFB, 0x09, 0x00, 0x00 };
    CHECK(jumpEnd(forward, 0x141CB6F40) == 0x141CB7940);
    CHECK(jumpEnd(forward, 0x141CB6F41) != 0x141CB7940);
    const uint8_t back[kJumpBytes] = { 0xE9, 0xF0, 0xFF, 0xFF, 0xFF };
    CHECK(jumpEnd(back, 0x141CB6F40) == 0x141CB6F35);
    const uint8_t call[kJumpBytes] = { 0xE8, 0xFB, 0x09, 0x00, 0x00 };
    CHECK(jumpEnd(call, 0x141CB6F40) == 0);
    const uint8_t function[kJumpBytes] = { 0x41, 0x56, 0x48, 0x83, 0xEC };
    CHECK(jumpEnd(function, 0x141CB7940) == 0);
}

static void testIdentity()
{
    // {A8F2B3C4-1D2E-3F40-5162-738495A6B7C8}: the first three fields are little-endian in memory
    const ClassId id{ 0xC4, 0xB3, 0xF2, 0xA8, 0x2E, 0x1D, 0x40, 0x3F, 0x51, 0x62, 0x73, 0x84, 0x95, 0xA6, 0xB7, 0xC8 };
    const std::string text = "A8F2B3C41D2E3F405162738495A6B7C8";
    CHECK(identityOf(id) == text);
    ClassId back{};
    CHECK(parseIdentity(text.c_str(), 33, back) && back == id);
    CHECK(parseIdentity("a8f2b3c41d2e3f405162738495a6b7c8", 40, back) && back == id);

    CHECK(!parseIdentity(nullptr, 40, back));
    CHECK(!parseIdentity("", 1, back));
    CHECK(!parseIdentity(text.c_str(), 32, back));                                 // no room for the end
    CHECK(!parseIdentity("A8F2B3C41D2E3F405162738495A6B7C", 32, back));
    CHECK(!parseIdentity("A8F2B3C41D2E3F405162738495A6B7C80", 34, back));          // 33 digits
    CHECK(!parseIdentity("A8F2B3C4-1D2E3F40516273849A6B7C8", 33, back));
    CHECK(!parseIdentity("00000000000000000000000000000000", 33, back));           // Cubase's "none": it would empty the slot
    char full[40];
    std::memset(full, 'A', sizeof full);
    CHECK(!parseIdentity(full, sizeof full, back));                                // never ends
}

static std::vector<Named> plugins()
{
    return { { L"retrologue", L"steinberg media technologies", "01", 0 }, { L"retro", L"acme", "02", 1 },
             { L"compressor", L"steinberg", "03", 2 },                    { L"tube compressor", L"steinberg", "04", 3 },
             { L"compressor", L"acme", "06", 4 },                         { L"compressor", L"acme", "05", 5 },
             { L"kompressor \x00FC\x4E2D", L"\x4E2D\x6587", "07", 6 } };
}

static void testSearch()
{
    using V = std::vector<size_t>;
    const auto all = plugins();
    CHECK((search(all, L"retro") == V{ 1, 0 }));                       // the very name before the longer one
    CHECK((search(all, L"compressor") == V{ 5, 4, 2, 3 }));            // the same name: by maker, then identity; then the others
    CHECK((search(all, L"steinberg comp") == V{ 2, 3 }));              // the words in any order, in the name or the maker
    CHECK((search(all, L"  comp \t steinberg ") == V{ 2, 3 }));
    CHECK((search(all, L"tube  compressor") == V{ 3 }));
    CHECK((search(all, L"\x4E2D") == V{ 6 }) && (search(all, L"kompressor\x3000\x6587") == V{ 6 }));
    CHECK(search(all, L"nothing").empty() && search(all, L"retro nothing").empty());
    CHECK((search(all, L"") == V{ 5, 4, 2, 6, 1, 0, 3 }) && search(all, L"  ").size() == 7);   // all, by name
}

static Dest dest(int32_t kind, int32_t bus, uint64_t channel, const char* name) { return { kind, bus, channel, name }; }

static void testDestinations()
{
    const std::vector<Dest> offered = {
        dest(CU_CHAIN_DEST_NONE, 0, 0, ""),          dest(CU_CHAIN_DEST_OUTPUT, 3, 30, "Stereo Out"),
        dest(CU_CHAIN_DEST_GROUP, 5, 50, "Drums"),   dest(CU_CHAIN_DEST_FX, 6, 60, "Drums"),
        dest(CU_CHAIN_DEST_GROUP, 7, 70, "Keys"),    dest(CU_CHAIN_DEST_GROUP, 8, 80, "Keys"),
        dest(CU_CHAIN_DEST_OTHER, 9, 0, "Odd"),      dest(CU_CHAIN_DEST_SIDECHAIN, 10, 0, "Side-Chain"),
    };
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_NONE, 0, 0, "")) == 0);
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_OUTPUT, 0, 0, "Stereo Out")) == 1);
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_GROUP, 0, 0, "Drums")) == 2);
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_FX, 0, 0, "Drums")) == 3);
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_GROUP, 99, 98, "Drums")) == 2);      // renumbered after a reload: the name counts
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_GROUP, 5, 50, "Bass")) == CU_CHAIN_NOT_ALLOWED);   // renamed: not taken by its number
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_GROUP, 0, 0, "drums")) == CU_CHAIN_NOT_ALLOWED);
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_OTHER, 9, 0, "Odd")) == CU_CHAIN_NOT_ALLOWED);
    CHECK(resolveDest(offered, dest(77, 0, 0, "Drums")) == CU_CHAIN_NOT_ALLOWED);
    CHECK(resolveDest({}, dest(CU_CHAIN_DEST_NONE, 0, 0, "")) == CU_CHAIN_NOT_ALLOWED);
    // two of one name
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_GROUP, 0, 0, "Keys")) == CU_CHAIN_AMBIGUOUS);
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_GROUP, 8, 0, "Keys")) == 5);
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_GROUP, 0, 70, "Keys")) == 4);
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_GROUP, 99, 80, "Keys")) == 5);
    CHECK(resolveDest(offered, dest(CU_CHAIN_DEST_GROUP, 99, 98, "Keys")) == CU_CHAIN_AMBIGUOUS);

    // a name longer than CuChainDest holds comes back cut at a character
    std::string longName;
    for (int i = 0; i < 100; ++i) longName += "\xE4\xB8\xAD";
    CHECK(cutName(longName).size() == 255 && cutName("Keys") == "Keys");
    CHECK(resolveDest({ dest(CU_CHAIN_DEST_GROUP, 1, 0, longName.c_str()) }, dest(CU_CHAIN_DEST_GROUP, 0, 0, cutName(longName).c_str())) == 0);

    CHECK(sameDest(offered[0], dest(CU_CHAIN_DEST_NONE, 4, 0, "")) && !sameDest(offered[2], offered[3]) && !sameDest(offered[4], offered[5]));
}

static void testLoad()
{
    LoadFacts f;
    CHECK(checkLoad(f, 0) == CU_CHAIN_NO_PLUGIN);
    f.inOtherKind = true;
    CHECK(checkLoad(f, 0) == CU_CHAIN_WRONG_KIND);
    f = {};
    f.inThisKind = true;
    CHECK(checkLoad(f, 0) == CU_CHAIN_PLUGIN_LIMIT);     // limit 0: this Cubase never loads it
    f.limit = 0x7FFFFFFF;                                // cubase-number-ok: the largest int32
    f.inUse = 40;
    CHECK(checkLoad(f, 0) == CU_CHAIN_OK && checkLoad(f, 5) == CU_CHAIN_SLOT_CHANGED);
    f.holds = 5;
    CHECK(checkLoad(f, 5) == CU_CHAIN_OK && checkLoad(f, 0) == CU_CHAIN_SLOT_CHANGED && checkLoad(f, 6) == CU_CHAIN_SLOT_CHANGED);
    f.limit = 1;
    f.inUse = 0;
    CHECK(checkLoad(f, 5) == CU_CHAIN_OK);
    f.inUse = 1;
    CHECK(checkLoad(f, 5) == CU_CHAIN_PLUGIN_LIMIT);
    f.sameAsOld = true;                                  // the one instance is the one that goes
    CHECK(checkLoad(f, 5) == CU_CHAIN_OK);
    f.limit = 3;                                         // more than one, with one to go or not
    f.inUse = 3;
    CHECK(checkLoad(f, 5) == CU_CHAIN_OK);
    f.inUse = 4;
    CHECK(checkLoad(f, 5) == CU_CHAIN_PLUGIN_LIMIT);
    f.sameAsOld = false;
    f.inUse = 2;
    CHECK(checkLoad(f, 5) == CU_CHAIN_OK);
    f.inUse = 3;
    CHECK(checkLoad(f, 5) == CU_CHAIN_PLUGIN_LIMIT);
    f.sameAsOld = true;
    f.limit = 0;
    CHECK(checkLoad(f, 5) == CU_CHAIN_PLUGIN_LIMIT);
    f.limit = 1;
    f.off = true;
    CHECK(checkLoad(f, 5) == CU_CHAIN_PLUGIN_OFF);

    CHECK(slotRefusal(false, false) == CU_CHAIN_OK && slotRefusal(false, true) == CU_CHAIN_DEACTIVATED);
    CHECK(slotRefusal(true, false) == CU_CHAIN_FROZEN && slotRefusal(true, true) == CU_CHAIN_FROZEN);

    CHECK(loadStatus(5, 6, true, true) == CU_CHAIN_OK && loadStatus(5, 6, true, false) == CU_CHAIN_STATE_LOST);
    CHECK(loadStatus(0, 6, true, true) == CU_CHAIN_OK && loadStatus(5, 6, false, true) == CU_CHAIN_LOAD_FAILED);
    CHECK(loadStatus(5, 0, false, true) == CU_CHAIN_LOAD_FAILED);
    CHECK(loadStatus(5, 5, false, true) == CU_CHAIN_UNCHANGED && loadStatus(5, 5, true, true) == CU_CHAIN_UNCHANGED);
    CHECK(loadStatus(0, 0, false, true) == CU_CHAIN_UNCHANGED);   // the slot was empty and is
    CHECK(removeStatus(5, 0) == CU_CHAIN_OK && removeStatus(5, 5) == CU_CHAIN_UNCHANGED && removeStatus(5, 6) == CU_CHAIN_NOT_HELD);

    CuChainSlot s{ sizeof s };
    s.flags = CU_CHAIN_SLOT_ON;
    CHECK(cuChainLoadFlagsOf(&s) == 0);
    s.flags = CU_CHAIN_SLOT_BYPASSED | CU_CHAIN_SLOT_EDITOR_OPEN;
    CHECK(cuChainLoadFlagsOf(&s) == (CU_CHAIN_LOAD_OFF | CU_CHAIN_LOAD_BYPASSED));
    CHECK((CU_CHAIN_SLOT_LOSES & (CU_CHAIN_SLOT_ON | CU_CHAIN_SLOT_BYPASSED | CU_CHAIN_SLOT_DEACTIVATED | CU_CHAIN_SLOT_EDITOR_OPEN)) == 0);
    for (uint32_t lost : { CU_CHAIN_SLOT_MISSING, CU_CHAIN_SLOT_SIDECHAIN_ON, CU_CHAIN_SLOT_ROUTED }) CHECK((CU_CHAIN_SLOT_LOSES & lost) == lost);
}

static void testSend()
{
    uint32_t refused = 0;
    CuChainDest group{};
    group.kind = CU_CHAIN_DEST_GROUP;
    CuChainDest none{};
    SendFacts f;
    f.maxDb = 12.0411;
    f.dest = 2;
    CuChainSendEdit w{ sizeof w };
    auto is = [&](int status, uint32_t which) { return checkSend(w, f, refused) == status && refused == which; };

    CHECK(is(CU_CHAIN_BAD_ARG, 0));                                      // nothing asked
    w.which = 1u << 4;
    CHECK(is(CU_CHAIN_BAD_ARG, 0));
    w.which = CU_CHAIN_LEVEL;
    w.flags = CU_CHAIN_LOAD_OFF;
    CHECK(is(CU_CHAIN_BAD_ARG, 0));
    w.flags = CU_CHAIN_CHECK_ONLY;
    CHECK(is(CU_CHAIN_OK, 0));

    for (double ok : { -120.0, 0.0, 12.0411, CU_CHAIN_SILENCE_DB }) { w.levelDb = ok; CHECK(is(CU_CHAIN_OK, 0)); }
    for (double bad : { -120.1, -254.0, -256.0, 12.05, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity() }) {
        w.levelDb = bad;
        CHECK(is(CU_CHAIN_OUT_OF_RANGE, CU_CHAIN_LEVEL));
    }

    w = { sizeof w, CU_CHAIN_DESTINATION };
    CHECK(is(CU_CHAIN_BAD_ARG, CU_CHAIN_DESTINATION));
    w.destination = &group;
    CHECK(is(CU_CHAIN_OK, 0));
    f.dest = CU_CHAIN_AMBIGUOUS;
    CHECK(is(CU_CHAIN_AMBIGUOUS, CU_CHAIN_DESTINATION));
    f.dest = 2;
    f.ready = CU_CHAIN_RECORDING;
    CHECK(is(CU_CHAIN_RECORDING, CU_CHAIN_DESTINATION));
    w.which = CU_CHAIN_PRE;                                              // the others can be written while Cubase records
    CHECK(is(CU_CHAIN_OK, 0));
    w.pre = 2;
    CHECK(is(CU_CHAIN_OUT_OF_RANGE, CU_CHAIN_PRE));
    f.ready = 0;

    // a menu or a dialog is open: nothing is written, and it is said before what was not looked at because of it
    f.open = CU_CHAIN_BUSY;
    f.dest = 0;
    CHECK(is(CU_CHAIN_BUSY, 0));
    w = { sizeof w, CU_CHAIN_DESTINATION };
    CHECK(is(CU_CHAIN_BAD_ARG, CU_CHAIN_DESTINATION));
    w.destination = &group;
    f.open = CU_CHAIN_DIALOG_OPEN;
    f.dest = CU_CHAIN_NOT_ALLOWED;
    CHECK(is(CU_CHAIN_DIALOG_OPEN, 0));
    f.open = 0;
    f.dest = 2;

    // on: only with a destination, the asked one or the one it has
    w = { sizeof w, CU_CHAIN_ON };
    w.on = 1;
    CHECK(is(CU_CHAIN_NOT_ALLOWED, CU_CHAIN_ON));
    f.hasDest = true;
    CHECK(is(CU_CHAIN_OK, 0));
    w.which = CU_CHAIN_ON | CU_CHAIN_DESTINATION;
    w.destination = &none;
    CHECK(is(CU_CHAIN_NOT_ALLOWED, CU_CHAIN_ON));
    w.on = 0;
    CHECK(is(CU_CHAIN_OK, 0));
    f.hasDest = false;
    w.destination = &group;
    w.on = 1;
    CHECK(is(CU_CHAIN_OK, 0));
    w.on = -1;
    CHECK(is(CU_CHAIN_OUT_OF_RANGE, CU_CHAIN_ON));

    // held by the user: only what is asked for counts
    w = { sizeof w, CU_CHAIN_LEVEL | CU_CHAIN_PRE };
    f.busy = CU_CHAIN_ON | CU_CHAIN_DESTINATION;
    CHECK(is(CU_CHAIN_OK, 0));
    f.busy = CU_CHAIN_LEVEL;
    CHECK(is(CU_CHAIN_BUSY, CU_CHAIN_LEVEL));

    // what is not as asked
    const Dest to = dest(CU_CHAIN_DEST_GROUP, 5, 50, "Drums");
    SendValues now{ to, -6.0, 1, 1 };
    w = { sizeof w, CU_CHAIN_DESTINATION | CU_CHAIN_LEVEL | CU_CHAIN_PRE | CU_CHAIN_ON, &group, -6.0, 1, 1 };
    CHECK(differing(w, to, now) == 0);
    now = { dest(CU_CHAIN_DEST_GROUP, 6, 60, "Drums"), -6.1, 0, 0 };
    CHECK(differing(w, to, now) == w.which);
    w.which = CU_CHAIN_PRE;
    CHECK(differing(w, to, now) == CU_CHAIN_PRE);
    w = { sizeof w, CU_CHAIN_LEVEL, nullptr, CU_CHAIN_SILENCE_DB };
    now.levelDb = CU_CHAIN_SILENCE_DB;
    CHECK(differing(w, to, now) == 0);
    now.levelDb = -100;
    CHECK(differing(w, to, now) == CU_CHAIN_LEVEL);
}

static void testRouting()
{
    Side s;
    CHECK(!rewired(s));
    s = { { 1, 2 }, { 1, 2 }, { { 1, 1 }, { 2, 2 } } };              // stereo, as Cubase connects it
    CHECK(!rewired(s));
    s.wires = { { 1, 2 }, { 2, 1 } };                                // left and right exchanged
    CHECK(rewired(s));
    s.wires = { { 1, 1 } };                                          // the right one not connected
    CHECK(rewired(s));
    s.wires = { { 1, 1 }, { 2, 2 }, { 1, 2 } };                      // left into both
    CHECK(rewired(s));
    s = { { 1, 2, 4, 8 }, { 1, 2 }, { { 1, 1 }, { 2, 2 } } };        // more speakers than the plug-in has
    CHECK(!rewired(s));
    s = { { 16 }, { 1, 2 }, {} };                                    // no speaker in common
    CHECK(!rewired(s));
}

static void testHistory()
{
    const std::string me = "me", other = "other";
    Ours ours;
    Noted n;
    CHECK(entryRefusal(false, n, ours, me) == CU_CHAIN_UNKNOWN && entryRefusal(true, n, ours, me) == CU_CHAIN_BUSY);
    CHECK(onItsWay(true, n) == 1 && onItsWay(false, n) == 0);
    n.known = n.hasClock = true;
    n.now = 100;
    n.lastChange = 90;
    n.project = 7;
    CHECK(entryRefusal(true, n, ours, me) == CU_CHAIN_OK && onItsWay(true, n) == 0 && !stuck(n));

    // the owner has just moved something
    n.values = 1;
    n.lastChange = 99.9;
    CHECK(entryRefusal(true, n, ours, me) == CU_CHAIN_BUSY && onItsWay(true, n) == 1);
    n.hasClock = false;
    n.lastChange = 90;
    CHECK(entryRefusal(true, n, ours, me) == CU_CHAIN_BUSY);          // no clock: never called stuck
    n.hasClock = true;

    // a write of ours: the next one of the same mod joins it, one of another mod or after a change of the owner does not
    n.lastChange = 100;
    ours.owner = me;
    ours.left = n;
    n.now = 100.1;
    CHECK(entryRefusal(true, n, ours, me) == CU_CHAIN_OK && entryRefusal(true, n, ours, other) == CU_CHAIN_BUSY);
    CHECK(entryLeft(ours, false) == CU_CHAIN_HISTORY_ENTRY && entryLeft(ours, true) == CU_CHAIN_HISTORY_NONE);
    Noted later = n;
    later.values = 2;
    CHECK(entryRefusal(true, later, ours, me) == CU_CHAIN_BUSY);
    later = n;
    later.lastChange = 100.05;                                        // the same value again
    CHECK(entryRefusal(true, later, ours, me) == CU_CHAIN_BUSY);
    later = n;
    later.project = 8;
    CHECK(entryRefusal(true, later, ours, me) == CU_CHAIN_BUSY);
    later = n;
    later.structural = true;
    CHECK(entryRefusal(true, later, ours, me) == CU_CHAIN_BUSY);
    ours.left = later;                                                // a load of ours
    CHECK(entryRefusal(true, later, ours, me) == CU_CHAIN_OK && entryLeft(ours, true) == CU_CHAIN_HISTORY_ENTRY);

    // values nobody takes off the list: they block no write, and no entry is promised for values
    n.now = 103;
    CHECK(stuck(n) && entryRefusal(true, n, ours, other) == CU_CHAIN_OK && onItsWay(true, n) == 0);
    n.structural = true;
    CHECK(!stuck(n) && onItsWay(true, n) == 1);
    ours.jammed = true;
    CHECK(entryLeft(ours, false) == CU_CHAIN_HISTORY_NONE && entryLeft(ours, true) == CU_CHAIN_HISTORY_ENTRY);
    ours.left = {};
    CHECK(entryLeft(ours, true) == CU_CHAIN_HISTORY_NONE);

    // a slot change the user cancelled stays pending without a change in it
    CHECK(noEntryComes(0, 0x1000, 0x1000, 0));
    CHECK(!noEntryComes(0, 0x1000, 0x1000, 1));                       // the next Idle makes an entry
    CHECK(!noEntryComes(1, 0x1000, 0x1000, 0));                       // Cubase still asks, or loads
    CHECK(!noEntryComes(0, 0x1000, 0x1040, 0));                       // a queued call can still add a change
}

int main()
{
    testJump();
    testIdentity();
    testSearch();
    testDestinations();
    testLoad();
    testSend();
    testRouting();
    testHistory();
    std::printf("cubays.exp.chain selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
