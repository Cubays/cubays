#pragma once
// Pure offline-testable logic of core service "cubays.exp.chain" (service_chain*.cpp): plug-in identities, the search and
// its order, which destination a name means, and the checks and the order of a load and of one setSend. Levels follow the
// rules of cubays.exp.mixer (service_mixer_logic.h). No Cubase or Windows calls; exercised by
// loader/selftest/service_chain_selftest.cpp.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include <cubays/service_chain.h>
#include "service_abi_logic.h"
#include "service_mixer_logic.h"

namespace cucu::service::chain::logic {

// The sizes the structs had in 1.3.0, their first version.
inline constexpr size_t kSlotV1     = 320;   // cubase-number-ok: the size of our own CuChainSlot
inline constexpr size_t kLoadV1     = 64;
inline constexpr size_t kLoadedV1   = 32;
inline constexpr size_t kSendV1     = 336;
inline constexpr size_t kSendEditV1 = 40;
inline constexpr size_t kResultV1   = 24;
inline constexpr size_t kHistoryV1  = 536;
static_assert(sizeof(CuChainSlot) >= kSlotV1, "CuChainSlot shrank");
static_assert(sizeof(CuChainLoad) >= kLoadV1, "CuChainLoad shrank");
static_assert(sizeof(CuChainLoaded) >= kLoadedV1, "CuChainLoaded shrank");
static_assert(sizeof(CuChainSend) >= kSendV1, "CuChainSend shrank");
static_assert(sizeof(CuChainSendEdit) >= kSendEditV1, "CuChainSendEdit shrank");
static_assert(sizeof(CuChainResult) >= kResultV1, "CuChainResult shrank");
static_assert(sizeof(CuChainHistory) >= kHistoryV1, "CuChainHistory shrank");

inline constexpr uint32_t kAllKinds     = CU_CHAIN_EFFECT | CU_CHAIN_INSTRUMENT | CU_CHAIN_MODULATOR;
inline constexpr uint32_t kLoadFlags    = CU_CHAIN_CHECK_ONLY | CU_CHAIN_LOAD_OFF | CU_CHAIN_LOAD_BYPASSED;
inline constexpr uint32_t kAllSendParts = CU_CHAIN_DESTINATION | CU_CHAIN_LEVEL | CU_CHAIN_PRE | CU_CHAIN_ON;

// ---- a vtable slot holds the function, or a jmp rel32 the compiler made to it (PluginManager's find) ----
inline constexpr size_t kJumpBytes = 5;

// Where the jmp rel32 at address `at` goes; 0: `code` is another instruction.
inline uintptr_t jumpEnd(const uint8_t (&code)[kJumpBytes], uintptr_t at)
{
    if (code[0] != 0xE9) return 0;
    int32_t rel = 0;
    std::memcpy(&rel, code + 1, sizeof rel);
    return at + kJumpBytes + static_cast<uintptr_t>(static_cast<intptr_t>(rel));
}

// ---- identity: 16 class id bytes in COM order <-> 32 hex digits, as Cubase begins the name of the device ----
using ClassId = std::array<uint8_t, 16>;
inline constexpr int kDigitOrder[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };

inline std::string identityOf(const ClassId& id)
{
    std::string s;
    char b[4];
    for (int i : kDigitOrder) {
        std::snprintf(b, sizeof b, "%02X", id[i]);
        s += b;
    }
    return s;
}

// `text` need not end within `cap`. False: not 32 hex digits and an end, or all zero (Cubase's "no plug-in").
inline bool parseIdentity(const char* text, size_t cap, ClassId& out)
{
    if (!text || cap < 33 || text[32] != '\0') return false;
    bool any = false;
    for (int i = 0; i < 16; ++i) {
        int v = 0;
        for (int d = 0; d < 2; ++d) {
            const char c = text[i * 2 + d];
            const int n = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (n < 0) return false;
            v = v * 16 + n;
        }
        out[kDigitOrder[i]] = static_cast<uint8_t>(v);
        any = any || v != 0;
    }
    return any;
}

// ---- search: all texts in one case ----
struct Named {
    std::wstring name, maker;
    std::string  identity;
    size_t       index = 0;   // the caller's own
};

inline std::vector<std::wstring> wordsOf(const std::wstring& text)
{
    std::vector<std::wstring> words;
    std::wstring w;
    for (wchar_t c : text + L' ') {
        const bool gap = c == L' ' || c == L'\t' || c == L'\n' || c == L'\r' || c == L'\x3000';
        if (!gap) w += c;
        else if (!w.empty()) { words.push_back(w); w.clear(); }
    }
    return words;
}

inline std::wstring joined(const std::vector<std::wstring>& words)
{
    std::wstring s;
    for (const auto& w : words) s += (s.empty() ? L"" : L" ") + w;
    return s;
}

// 0: this very name, 1: the name begins with the text, 2: every word is in the name or the maker, -1: not found.
inline int rankOf(const Named& p, const std::vector<std::wstring>& words)
{
    for (const auto& w : words)
        if (p.name.find(w) == std::wstring::npos && p.maker.find(w) == std::wstring::npos) return -1;
    const std::wstring text = joined(words);
    if (p.name == text) return 0;
    return p.name.compare(0, text.size(), text) == 0 ? 1 : 2;
}

// The indexes of what is found, in the order of find().
inline std::vector<size_t> search(const std::vector<Named>& all, const std::wstring& text)
{
    const auto words = wordsOf(text);
    struct Hit { int rank; const Named* p; };
    std::vector<Hit> hits;
    for (const auto& p : all)
        if (const int r = rankOf(p, words); r >= 0) hits.push_back({ words.empty() ? 2 : r, &p });
    std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
        if (a.rank != b.rank) return a.rank < b.rank;
        if (a.p->name != b.p->name) return a.p->name < b.p->name;
        if (a.p->maker != b.p->maker) return a.p->maker < b.p->maker;
        return a.p->identity < b.p->identity;
    });
    std::vector<size_t> out;
    for (const Hit& h : hits) out.push_back(h.p->index);
    return out;
}

// ---- destinations ----
struct Dest {
    int32_t     kind = CU_CHAIN_DEST_NONE;
    int32_t     bus = 0;
    uint64_t    channel = 0;
    std::string name;
};

// CuChainDest.nameUtf8 of a name that does not fit is cut, so what comes back is compared with the cut name.
inline std::string cutName(const std::string& name)
{
    char b[sizeof(CuChainDest::nameUtf8)];
    abi::copyUtf8Z(b, sizeof b, name);
    return b;
}

inline bool sameDest(const Dest& a, const Dest& b)
{
    return a.kind == b.kind && (a.kind == CU_CHAIN_DEST_NONE || a.bus == b.bus);
}

// Which of the offered destinations `want` means: its index, CU_CHAIN_NOT_ALLOWED or CU_CHAIN_AMBIGUOUS.
inline int resolveDest(const std::vector<Dest>& offered, const Dest& want)
{
    if (want.kind == CU_CHAIN_DEST_OTHER) return CU_CHAIN_NOT_ALLOWED;
    std::vector<int> same;
    for (size_t i = 0; i < offered.size(); ++i) {
        const Dest& d = offered[i];
        if (d.kind == want.kind && (d.kind == CU_CHAIN_DEST_NONE || cutName(d.name) == want.name)) same.push_back(static_cast<int>(i));
    }
    if (same.empty()) return CU_CHAIN_NOT_ALLOWED;
    if (same.size() == 1) return same[0];
    int found = -1, n = 0;
    if (want.bus)
        for (int i : same)
            if (offered[i].bus == want.bus) { found = i; ++n; }
    if (!n && want.channel)
        for (int i : same)
            if (offered[i].channel == want.channel) { found = i; ++n; }
    return n == 1 ? found : CU_CHAIN_AMBIGUOUS;
}

// ---- one load: everything that is known before Cubase is asked for anything ----
struct LoadFacts {
    bool     inThisKind = false;     // the plug-in is one of the kind this slot takes
    bool     inOtherKind = false;
    bool     off = false;
    int32_t  inUse = 0;              // how many of it are loaded, in all projects
    int32_t  limit = 0;              // the most Cubase loads
    bool     sameAsOld = false;      // the slot holds this very plug-in: taking it out makes room for it
    uint64_t holds = 0;              // the device in the slot
};

// Cubase would refuse one more. It asks a limit above 0 only after it has taken the old plug-in out.
inline bool atLimit(int32_t limit, int32_t inUse) { return limit <= 0 || inUse >= limit; }

inline int checkLoad(const LoadFacts& f, uint64_t replaces)
{
    if (!f.inThisKind) return f.inOtherKind ? CU_CHAIN_WRONG_KIND : CU_CHAIN_NO_PLUGIN;
    if (f.off) return CU_CHAIN_PLUGIN_OFF;
    if (atLimit(f.limit, f.inUse - (f.sameAsOld ? 1 : 0))) return CU_CHAIN_PLUGIN_LIMIT;
    return f.holds == replaces ? CU_CHAIN_OK : CU_CHAIN_SLOT_CHANGED;
}

// A freeze can unload the plug-ins too: it is the reason the owner can do something about.
inline int slotRefusal(bool frozen, bool deactivated)
{
    return frozen ? CU_CHAIN_FROZEN : deactivated ? CU_CHAIN_DEACTIVATED : CU_CHAIN_OK;
}

// What the slot holds after a load, against what was asked for and what it held before (devices, 0: none).
inline int loadStatus(uint64_t before, uint64_t now, bool wanted, bool stateWritten)
{
    if (now == before) return CU_CHAIN_UNCHANGED;   // every load makes a new device
    if (!now || !wanted) return CU_CHAIN_LOAD_FAILED;
    return stateWritten ? CU_CHAIN_OK : CU_CHAIN_STATE_LOST;
}

inline int removeStatus(uint64_t before, uint64_t now)
{
    return !now ? CU_CHAIN_OK : now == before ? CU_CHAIN_UNCHANGED : CU_CHAIN_NOT_HELD;
}

// ---- one side of a plug-in in the Pin Connector ----
struct Side {
    std::vector<int32_t> from, to;                        // the speakers the signal comes with, and those it goes into
    std::vector<std::pair<int32_t, int32_t>> wires;       // from, to
};

// Cubase itself connects every speaker both ends have, each with itself, and nothing else.
inline bool rewired(const Side& s)
{
    for (const auto& w : s.wires)
        if (w.first != w.second) return true;
    for (int32_t speaker : s.from)
        if (std::find(s.to.begin(), s.to.end(), speaker) != s.to.end() &&
            std::find(s.wires.begin(), s.wires.end(), std::pair<int32_t, int32_t>(speaker, speaker)) == s.wires.end())
            return true;
    return false;
}

// ---- the MixConsole History: changes Cubase has seen and not made an entry of yet (it waits for 0.3 s without one) ----
struct Noted {
    bool      known = false;
    bool      structural = false;   // a plug-in came or went
    uint64_t  values = 0;           // how many values changed
    double    lastChange = 0;       // in seconds, on the clock of `now`
    bool      hasClock = false;
    double    now = 0;
    uintptr_t project = 0;
};

// The test of Cubase's Idle on a pending slot change, turned round: no call is being tracked, none is queued, and it holds no change.
inline bool noEntryComes(size_t depth, uintptr_t queueBegin, uintptr_t queueEnd, int32_t changes)
{
    return depth == 0 && queueBegin == queueEnd && changes <= 0;
}

// How the last write of this service left it.
struct Ours {
    std::string owner;
    Noted       left;
    bool        jammed = false;     // values stuck before it: Cubase makes no entry of values now
};

inline bool waiting(const Noted& n) { return n.known && (n.structural || n.values); }

// Values of a device that is gone can stay on Cubase's list for good, and then it makes no entry any more.
inline bool stuck(const Noted& n) { return waiting(n) && !n.structural && n.hasClock && n.now - n.lastChange > 2.0; }

// Nothing came after the last write, and `owner` made it.
inline bool mine(const Noted& n, const Ours& ours, const std::string& owner)
{
    const Noted& o = ours.left;
    return o.known && ours.owner == owner && n.project == o.project && n.structural == o.structural && n.values == o.values &&
           n.lastChange == o.lastChange;
}

inline int entryRefusal(bool served, const Noted& n, const Ours& ours, const std::string& owner)
{
    if (!served) return CU_CHAIN_UNKNOWN;
    if (!n.known) return CU_CHAIN_BUSY;   // known from the next Idle on
    return waiting(n) && !stuck(n) && !mine(n, ours, owner) ? CU_CHAIN_BUSY : CU_CHAIN_OK;
}

inline int32_t entryLeft(const Ours& ours, bool plugin)
{
    const bool comes = ours.left.known && (plugin ? ours.left.structural : ours.left.values && !ours.jammed);
    return comes ? CU_CHAIN_HISTORY_ENTRY : CU_CHAIN_HISTORY_NONE;
}

inline int32_t onItsWay(bool served, const Noted& n) { return served && (!n.known || (waiting(n) && !stuck(n))); }

// ---- one setSend ----
struct SendValues {
    Dest    dest;
    double  levelDb = 0;
    int32_t pre = 0;
    int32_t on = 0;
};

struct SendFacts {
    int      open = 0;        // why no write can start now (a dialog, a menu ..); the facts about a destination are then not known
    int      dest = 0;        // resolveDest of the asked destination
    int      ready = 0;       // ready(), for a destination
    uint32_t busy = 0;        // the values the user holds
    bool     hasDest = false; // the send goes somewhere now
    double   maxDb = 0;
};

inline bool levelOk(double db, double maxDb) { return mixer::logic::settable(mixer::logic::Scale::Db, db, maxDb); }
inline bool sameLevel(double asked, double read) { return mixer::logic::same(mixer::logic::Scale::Db, asked, read); }

// CU_CHAIN_OK, or the first refusal and in `refused` the value it is for.
inline int checkSend(const CuChainSendEdit& want, const SendFacts& f, uint32_t& refused)
{
    refused = 0;
    if (!want.which || (want.which & ~kAllSendParts) || (want.flags & ~static_cast<uint32_t>(CU_CHAIN_CHECK_ONLY))) return CU_CHAIN_BAD_ARG;
    auto no = [&](uint32_t which, int status) { refused = which; return status; };
    if ((want.which & CU_CHAIN_DESTINATION) && !want.destination) return no(CU_CHAIN_DESTINATION, CU_CHAIN_BAD_ARG);
    if (f.open < 0) return f.open;
    if ((want.which & CU_CHAIN_DESTINATION) && f.dest < 0) return no(CU_CHAIN_DESTINATION, f.dest);
    if ((want.which & CU_CHAIN_LEVEL) && !levelOk(want.levelDb, f.maxDb)) return no(CU_CHAIN_LEVEL, CU_CHAIN_OUT_OF_RANGE);
    if ((want.which & CU_CHAIN_PRE) && want.pre != 0 && want.pre != 1) return no(CU_CHAIN_PRE, CU_CHAIN_OUT_OF_RANGE);
    if (want.which & CU_CHAIN_ON) {
        if (want.on != 0 && want.on != 1) return no(CU_CHAIN_ON, CU_CHAIN_OUT_OF_RANGE);
        const bool goes = (want.which & CU_CHAIN_DESTINATION) ? want.destination->kind != CU_CHAIN_DEST_NONE : f.hasDest;
        if (want.on && !goes) return no(CU_CHAIN_ON, CU_CHAIN_NOT_ALLOWED);
    }
    if ((want.which & CU_CHAIN_DESTINATION) && f.ready < 0) return no(CU_CHAIN_DESTINATION, f.ready);
    for (uint32_t w : { CU_CHAIN_DESTINATION, CU_CHAIN_LEVEL, CU_CHAIN_PRE, CU_CHAIN_ON })
        if (want.which & f.busy & w) return no(w, CU_CHAIN_BUSY);
    return CU_CHAIN_OK;
}

// Which of the asked values `now` does not have. `dest`: the asked destination.
inline uint32_t differing(const CuChainSendEdit& want, const Dest& dest, const SendValues& now)
{
    uint32_t d = 0;
    if ((want.which & CU_CHAIN_DESTINATION) && !sameDest(dest, now.dest)) d |= CU_CHAIN_DESTINATION;
    if ((want.which & CU_CHAIN_LEVEL) && !sameLevel(want.levelDb, now.levelDb)) d |= CU_CHAIN_LEVEL;
    if ((want.which & CU_CHAIN_PRE) && want.pre != now.pre) d |= CU_CHAIN_PRE;
    if ((want.which & CU_CHAIN_ON) && want.on != now.on) d |= CU_CHAIN_ON;
    return d;
}

} // namespace cucu::service::chain::logic
