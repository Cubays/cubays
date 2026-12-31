// Offline selftest of the Edit History logic (undo_logic.cpp): the entry table with its byte accounting and tombstones,
// the open-group levels a boundary force-closes, the end / abort decisions, .pdata span chaining over a synthetic image,
// and UTF-8 titles. No Cubase. Exit code 0 = all passed.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "undo_logic.h"

using namespace cucu::undologic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void* fnA = (void*)0x1000;
static void* fnB = (void*)0x2000;
static void* fnFree = (void*)0x3000;

static Entry entry(const char* mod, int gen, size_t copy, void* freeFn = nullptr, void* ium = nullptr)
{
    Entry e;
    e.modId = mod;
    e.modGen = gen;
    e.modModule = 0x7000 + gen;
    e.data = copy ? (void*)0x5000 : nullptr;
    e.size = copy;
    e.copyBytes = copy;
    e.undoFn = fnA;
    e.redoFn = fnB;
    e.freeFn = freeFn;
    e.ownerIum = ium;
    return e;
}

static void testTable()
{
    const size_t kEntry = 100, kTotal = 250;
    Table t(kEntry, kTotal);
    // fits: size 0 always, the per-entry cap, the per-mod cap, no overflow near SIZE_MAX
    CHECK(t.fits("a", 0));
    CHECK(t.fits("a", kEntry));
    CHECK(!t.fits("a", kEntry + 1));
    CHECK(!t.fits("a", (size_t)-1));
    uint64_t a1 = t.add(entry("a", 1, 100, fnFree));
    uint64_t a2 = t.add(entry("a", 1, 100));
    CHECK(a1 && a2 && a1 != a2);
    CHECK(t.bytes("a") == 200);
    CHECK(t.fits("a", 50) && !t.fits("a", 51));
    CHECK(t.add(entry("a", 1, 51)) == 0);               // over the mod's total: refused, nothing counted
    CHECK(t.bytes("a") == 200 && t.size() == 2);
    CHECK(t.fits("b", 100));                            // other mods count apart
    uint64_t b1 = t.add(entry("b", 3, 0, fnFree));      // opaque / stateless: never counted
    CHECK(b1 && t.bytes("b") == 0);
    uint64_t a3 = t.add(entry("a", 1, 50));
    CHECK(a3 && t.bytes("a") == 250 && t.fits("a", 0) && !t.fits("a", 1));

    // remove (the target went): a live armed entry hands out freeFn and its copy, the bytes drop once
    Payload p;
    CHECK(t.remove(a1, &p));
    CHECK(p.freeFn == fnFree && p.copyBytes == 100 && p.data == (void*)0x5000 && p.size == 100 && p.modId == "a");
    CHECK(p.modGen == 1 && p.modModule == 0x7001 && p.work());
    CHECK(t.bytes("a") == 150 && !t.find(a1) && !t.remove(a1, &p));

    // disarm (a failed push): no freeFn, the copy still goes
    t.disarm(a2);
    CHECK(t.remove(a2, &p) && !p.freeFn && p.copyBytes == 100 && p.work());
    CHECK(t.bytes("a") == 50);

    // release = tombstone: the record stays, the payload leaves once
    CHECK(t.release(a3, false, &p) && !p.freeFn && p.copyBytes == 50);
    CHECK(t.bytes("a") == 0);
    Entry* e = t.find(a3);
    CHECK(e && !e->alive && !e->data && !e->size && !e->copyBytes && !e->undoFn && !e->redoFn && !e->freeFn);
    CHECK(t.release(a3, true, &p) && !p.freeFn && !p.copyBytes && !p.work());   // a second release hands out nothing
    CHECK(t.remove(a3, &p) && !p.work());               // and the target going later frees nothing twice
    CHECK(t.bytes("a") == 0);

    // release with freeFn: only for a live armed entry
    CHECK(t.release(b1, true, &p) && p.freeFn == fnFree && !p.copyBytes && p.data == nullptr);
    uint64_t b2 = t.add(entry("b", 3, 10, fnFree));
    t.disarm(b2);
    CHECK(t.release(b2, true, &p) && !p.freeFn && p.copyBytes == 10);
    CHECK(t.bytes("b") == 0);

    // live lists per mod / generation / manager
    Table u(kEntry, kTotal);
    int ium1 = 0, ium2 = 0;
    uint64_t x1 = u.add(entry("x", 1, 0, nullptr, &ium1));
    uint64_t x2 = u.add(entry("x", 2, 0, nullptr, &ium2));
    uint64_t y1 = u.add(entry("y", 1, 0, nullptr, &ium1));
    CHECK(u.liveOf("x").size() == 2 && u.liveOf("x", 2).size() == 1 && u.liveOf("x", 2)[0] == x2);
    CHECK(u.liveOfIum(&ium1).size() == 2 && u.live().size() == 3);
    u.release(x1, false, nullptr);
    CHECK(u.liveOf("x").size() == 1 && u.liveOfIum(&ium1).size() == 1 && u.liveOfIum(&ium1)[0] == y1);
    CHECK(u.live().size() == 2 && u.size() == 3);       // the tombstone stays in the table
    CHECK(u.liveOf("z").empty());

    // pending frees (a target released off the UI thread)
    Payload q1, q2, q3;
    q1.modId = "x"; q1.copyBytes = 1;
    q2.modId = "y"; q2.freeFn = fnFree;
    q3.modId = "x"; q3.freeFn = fnFree;
    u.defer(q1); u.defer(q2); u.defer(q3);
    CHECK(u.pendingCount() == 3);
    auto px = u.takePending("x");
    CHECK(px.size() == 2 && px[0].copyBytes == 1 && px[1].freeFn == fnFree && u.pendingCount() == 1);
    auto pall = u.takePending("");
    CHECK(pall.size() == 1 && pall[0].modId == "y" && u.pendingCount() == 0);
}

static void testLevels()
{
    // exitedTail: levels opened deeper than the depth the call returned to
    std::vector<Level> v;
    CHECK(exitedTail(v, 0) == 0);
    v.push_back({ 1, 0, 0 });
    v.push_back({ 2, 0, 0 });
    v.push_back({ 2, 0, 0 });
    CHECK(exitedTail(v, 2) == 0);                       // a nested call returned to 2: nothing of its caller's closes
    CHECK(exitedTail(v, 1) == 2);
    CHECK(exitedTail(v, 0) == 3);
    std::vector<Level> w{ { 2, 0, 0 }, { 1, 0, 0 } };   // innermost first stops at the first that stays
    CHECK(exitedTail(w, 1) == 0);

    // frameLive / openerFrame over synthetic walks (innermost first; the stack grows down)
    Frame walk[] = {
        { 0x1000, 0xC0001, 0xC000 },                     // core: walkFrames
        { 0x1100, 0xC0002, 0xC000 },                     // core: groupBegin
        { 0x1200, 0xA0001, 0xA000 },                     // mod: helper that called undoGroupBegin
        { 0x1300, 0xA0002, 0xA000 },                     // mod: its window procedure
        { 0x1400, 0x90001, 0x9000 },                     // user32
        { 0x1500, 0xB0001, 0xB000 },                     // Cubase's message loop
    };
    Level l;
    CHECK(openerFrame(walk, 6, 0xA000, l) && l.openedSp == 0x1300 && l.openedFn == 0xA0002);
    Level none;
    CHECK(!openerFrame(walk, 6, 0xD000, none) && none.openedSp == 0);
    CHECK(!openerFrame(walk, 6, 0, none));
    CHECK(frameLive(l, walk, 6));
    // a nested message loop inside the window procedure: the same frame, deeper frames below it
    Frame nested[] = {
        { 0x0800, 0xC0003, 0xC000 },                     // core sweep
        { 0x0900, 0x90002, 0x9000 },                     // user32 dispatch
        { 0x1300, 0xA0002, 0xA000 },                     // the window procedure, in its PeekMessage loop
        { 0x1400, 0x90001, 0x9000 },
    };
    CHECK(frameLive(l, nested, 4));
    // the procedure returned; the tick arrives through the same user32 path at the same depth
    Frame later[] = {
        { 0x1200, 0xC0003, 0xC000 },
        { 0x1300, 0xC0004, 0xC000 },                     // core's own window procedure at the same stack pointer
        { 0x1400, 0x90001, 0x9000 },
        { 0x1500, 0xB0001, 0xB000 },
    };
    CHECK(!frameLive(l, later, 4));
    Frame shallow[] = { { 0x1400, 0x90001, 0x9000 } };    // the walk starts above it
    CHECK(!frameLive(l, shallow, 1));
    CHECK(!frameLive(none, walk, 6));                    // unknown frame: never live
    CHECK(!frameLive(l, walk, 0));

    // leakedTail: depth for levels opened in a mod call, the frame for those opened outside any
    std::vector<Level> m{ { 0, 0x1300, 0xA0002 }, { 1, 0, 0 } };
    auto liveIfNested = [&](const Level& x) { return frameLive(x, nested, 4); };
    auto liveIfLater = [&](const Level& x) { return frameLive(x, later, 4); };
    CHECK(leakedTail(m, 1, liveIfNested) == 0);          // its mod call still runs
    CHECK(leakedTail(m, 0, liveIfNested) == 1);          // the call returned, the outer opener still pumps
    CHECK(leakedTail(m, 0, liveIfLater) == 2);
    std::vector<Level> m2{ { 1, 0, 0 }, { 0, 0x1300, 0xA0002 } };
    CHECK(leakedTail(m2, 1, liveIfLater) == 1);          // the inner window-procedure level leaked; the outer stays
    CHECK(leakedTail(m2, 1, liveIfNested) == 0);

    // openerFrame: the unbroken run of the mod's frames that starts at the first one; a later run (the mod called back
    // through Cubase further out) is not the opener
    Frame twoRuns[] = {
        { 0x1000, 0xC0002, 0xC000 },                     // core: groupBegin
        { 0x1100, 0xA0001, 0xA000 },                     // mod helper
        { 0x1200, 0xA0003, 0xA000 },                     // mod hook body
        { 0x1300, 0xB0002, 0xB000 },                     // Cubase
        { 0x1400, 0xA0002, 0xA000 },                     // mod window procedure further out
    };
    Level r;
    CHECK(openerFrame(twoRuns, 5, 0xA000, r) && r.openedSp == 0x1200 && r.openedFn == 0xA0003);
    Frame onlyMod[] = { { 0x1100, 0xA0001, 0xA000 } };
    CHECK(openerFrame(onlyMod, 1, 0xA000, r) && r.openedSp == 0x1100);
    CHECK(!openerFrame(onlyMod, 0, 0xA000, r));
    // a walk cut short before the opener (stack bounds, no unwind data): not live, the check commits
    CHECK(!frameLive(l, nested, 2));

    // orphaned: only the core's references keep the manager
    CHECK(!orphaned(1, 0));
    CHECK(orphaned(1, 1));
    CHECK(!orphaned(2, 1));
    CHECK(orphaned(2, 2) && !orphaned(3, 2));
    CHECK(orphaned(0, 1));
    // finish(): the last level of one mod is closed while another mod still holds one; the closing mod's reference is
    // still counted (coreRefs of the others + 1)
    CHECK(orphaned(2, 1 + 1));                           // the project is gone: only the two core references
    CHECK(!orphaned(3, 1 + 1));                          // MRoot still holds its own
    CHECK(orphaned(1, 0 + 1) && !orphaned(2, 0 + 1));
}

static void testPlans()
{
    CHECK(endPlan(2, 0, false) == EndPlan::Inner);
    CHECK(endPlan(3, 5, true) == EndPlan::Inner);
    CHECK(endPlan(1, 0, false) == EndPlan::DiscardEmpty);
    CHECK(endPlan(1, 0, true) == EndPlan::DiscardEmpty);
    CHECK(endPlan(1, 2, true) == EndPlan::Commit);
    CHECK(endPlan(1, 2, false) == EndPlan::CommitFallback);

    CHECK(abortPlan(2, 1, 3, true, true) == AbortPlan::NestedClose);    // the mod's own nesting
    CHECK(abortPlan(1, 2, 3, false, true) == AbortPlan::NestedClose);   // inside a Cubase group
    CHECK(abortPlan(1, 1, 0, true, false) == AbortPlan::DiscardEmpty);
    CHECK(abortPlan(1, 1, 0, false, false) == AbortPlan::DiscardEmpty);
    CHECK(abortPlan(1, 1, 2, true, false) == AbortPlan::Rollback);
    CHECK(abortPlan(1, 1, 2, false, true) == AbortPlan::Discard);
    CHECK(abortPlan(1, 1, 2, false, false) == AbortPlan::CommitFallback);
}

// A synthetic image: .pdata entries plus unwind infos at chosen RVAs.
struct Image {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(0x1000, 0);
    void unwind(uint32_t rva, uint8_t flags, uint8_t codes, const RuntimeFunction* chained = nullptr)
    {
        bytes[rva] = (uint8_t)(1 | (flags << 3));       // version 1
        bytes[rva + 2] = codes;
        if (chained) memcpy(&bytes[rva + 4 + ((codes + 1) & ~1) * 2], chained, sizeof *chained);
    }
    void put(uint32_t rva, const RuntimeFunction& f) { memcpy(&bytes[rva], &f, sizeof f); }
    static bool read(void* ctx, uint32_t rva, void* out, size_t n)
    {
        auto* img = static_cast<Image*>(ctx);
        if ((size_t)rva + n > img->bytes.size()) return false;
        memcpy(out, &img->bytes[rva], n);
        return true;
    }
};

static void testPdata()
{
    Image img;
    // Function A at 0x100: primary chunk, a chained middle chunk (odd code count: padded), a chained tail chained to the
    // middle (two steps), and a cold chunk elsewhere. Function B at 0x400 plain. Function C at 0x500 reached indirectly.
    RuntimeFunction a0{ 0x100, 0x120, 0x800 };
    RuntimeFunction a1{ 0x120, 0x1A0, 0x840 };
    RuntimeFunction a2{ 0x1A0, 0x1C0, 0x880 };
    RuntimeFunction aCold{ 0x900, 0x940, 0x8C0 };
    RuntimeFunction b0{ 0x400, 0x480, 0xA00 };
    RuntimeFunction c0{ 0x500, 0x540, 0xA40 };
    RuntimeFunction cInd{ 0x540, 0x560, 0xB00 | 1 };    // RUNTIME_FUNCTION_INDIRECT -> the entry stored at 0xB00
    RuntimeFunction loop{ 0x600, 0x610, 0xA80 };
    RuntimeFunction bad{ 0x700, 0x710, 0xFFF0 };
    img.unwind(0x800, 0, 4);
    img.unwind(0x840, 4, 3, &a0);                        // UNW_FLAG_CHAININFO, 3 codes -> padded to 4
    img.unwind(0x880, 4, 0, &a1);
    img.unwind(0x8C0, 4, 1, &a0);
    img.unwind(0xA00, 1, 2);                             // EHANDLER only: not chained
    img.unwind(0xA40, 0, 0);
    img.put(0xB00, c0);
    img.unwind(0xA80, 4, 0, &loop);                      // chained to itself: never ends

    CHECK(chainRoot(a0, &Image::read, &img) == 0x100);
    CHECK(chainRoot(a1, &Image::read, &img) == 0x100);
    CHECK(chainRoot(a2, &Image::read, &img) == 0x100);   // two chain steps
    CHECK(chainRoot(aCold, &Image::read, &img) == 0x100);
    CHECK(chainRoot(b0, &Image::read, &img) == 0x400);
    CHECK(chainRoot(cInd, &Image::read, &img) == 0x500);
    CHECK(chainRoot(loop, &Image::read, &img) == 0);
    CHECK(chainRoot(bad, &Image::read, &img) == 0);

    RuntimeFunction table[] = { a0, a1, a2, b0, c0, cInd, loop, bad, aCold };
    uint32_t roots[] = { 0x100, 0x500 };
    auto spans = collectSpans(table, 9, roots, 2, &Image::read, &img);
    CHECK(spans.size() == 6);
    CHECK(inSpans(spans, 0x100) && inSpans(spans, 0x11F) && inSpans(spans, 0x150) && inSpans(spans, 0x1BF));
    CHECK(!inSpans(spans, 0x1C0));
    CHECK(inSpans(spans, 0x920) && !inSpans(spans, 0x940));
    CHECK(inSpans(spans, 0x500) && inSpans(spans, 0x550));
    CHECK(!inSpans(spans, 0x400) && !inSpans(spans, 0x600) && !inSpans(spans, 0x700));
    for (size_t i = 1; i < spans.size(); ++i) CHECK(spans[i - 1].begin < spans[i].begin);
    uint32_t onlyB[] = { 0x400 };
    auto sb = collectSpans(table, 9, onlyB, 1, &Image::read, &img);
    CHECK(sb.size() == 1 && sb[0].begin == 0x400 && sb[0].end == 0x480);
    CHECK(collectSpans(table, 9, roots, 0, &Image::read, &img).empty());
    CHECK(!inSpans({}, 0x100));
}

static void testUtf8()
{
    std::u16string o;
    CHECK(utf8ToUtf16("Delete palette slot", 4096, o) && o == u"Delete palette slot");
    CHECK(utf8ToUtf16("", 4096, o) && o.empty());
    CHECK(!utf8ToUtf16(nullptr, 4096, o));
    CHECK(utf8ToUtf16("\xE5\x88\xA0\xE9\x99\xA4", 4096, o) && o == u"删除");      // two CJK characters
    CHECK(utf8ToUtf16("\xC3\xA9", 4096, o) && o == u"é");
    CHECK(utf8ToUtf16("\xF0\x9F\x8E\xB9", 4096, o) && o.size() == 2 && o[0] == 0xD83C && o[1] == 0xDFB9);   // U+1F3B9
    CHECK(utf8ToUtf16("\xF4\x8F\xBF\xBF", 4096, o) && o.size() == 2);                    // U+10FFFF
    CHECK(!utf8ToUtf16("\xF4\x90\x80\x80", 4096, o));    // past U+10FFFF
    CHECK(!utf8ToUtf16("\xC0\xAF", 4096, o));            // overlong
    CHECK(!utf8ToUtf16("\xE0\x80\xAF", 4096, o));
    CHECK(!utf8ToUtf16("\xED\xA0\x80", 4096, o));        // a surrogate
    CHECK(!utf8ToUtf16("\xE5\x88", 4096, o));            // cut short
    CHECK(!utf8ToUtf16("a\x80", 4096, o));               // stray continuation byte
    CHECK(!utf8ToUtf16("\xFF", 4096, o));
    CHECK(utf8ToUtf16("abcd", 4, o) && o == u"abcd");
    CHECK(!utf8ToUtf16("abcde", 4, o));                  // longer than the limit
}

static void testRowTime()
{
    constexpr long kEast8 = -8 * 3600, kWest5 = 5 * 3600;
    const auto kept = [](int local, long timezone) { return int32_t(local + timezone); };       // as Cubase does it
    CHECK(kept(30 * 60, kEast8) == -27000 && localSecondOfDay(-27000, kEast8) == 30 * 60);      // 00:30
    for (int local : { 0, 1, 3 * 3600 + 7, 8 * 3600 - 1, 8 * 3600, 15 * 3600, 24 * 3600 - 1 })
        for (long timezone : { kEast8, kWest5, 0L, -(5 * 3600L + 1800), -14 * 3600L }) CHECK(localSecondOfDay(kept(local, timezone), timezone) == local);
}

int main()
{
    testTable();
    testLevels();
    testPlans();
    testPdata();
    testUtf8();
    testRowTime();
    std::printf("undo selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
