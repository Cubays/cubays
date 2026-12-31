// Offline selftest for core service "cubays.exp.history" v1 pure logic (service_history_logic.h): what differs from a point
// (new, merged on, undone, redone, by the clock), when kept rows are read again, the manager behind the MixConsole History, the names of a value, the old text of
// a value, the names of a renamed thing, where an event is, and the items of an Edit History row. No Cubase.
#include <cstddef>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "service_history_logic.h"

using namespace cucu::service::history::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static Row row(uint64_t id, bool done = true, uint64_t state = 1, int32_t second = 0) { return { id, state, second, 1, done, "" }; }

// "3N 2C": row 3 with NEW, row 2 with CHANGED, in the order they come.
static std::string since(const std::vector<Row>& rows, const CuHistPoint& p)
{
    std::string s;
    for (const Changed& c : changedSince(rows, p)) {
        if (!s.empty()) s += ' ';
        s += std::to_string(rows[c.index].row);
        if (c.flags & CU_HIST_ROW_NEW) s += 'N';
        if (c.flags & CU_HIST_ROW_CHANGED) s += 'C';
        if (c.flags & CU_HIST_ROW_UNDONE) s += 'U';
        if (c.flags & CU_HIST_ROW_REDONE) s += 'R';
        if (c.flags & CU_HIST_ROW_BY_TIME) s += 'T';
    }
    return s;
}

// A history of made-up rows that can be read and marked, and what was read of it is counted.
struct Kept1 { Row row; };
struct History {
    struct Node { int at; uint64_t id; int parts = 1; std::string title = "a"; int second = 0; };
    std::vector<Node> nodes;              // the newest first
    size_t undone = 0;                    // of them
    int reads = 0;
    KeptRows<Kept1> kept;
    static const void* no(int n) { return reinterpret_cast<const void*>(static_cast<uintptr_t>(n)); }
    std::vector<Mark> marks() const
    {
        std::vector<Mark> out;
        for (size_t i = 0; i < nodes.size(); ++i) {
            const Node& n = nodes[i];
            Mark m;
            m.node = no(n.at); m.action = no(n.at + 1000); m.title = no(n.at + 2000); m.titleFlags = static_cast<uint32_t>(n.title.size());
            m.second = n.second; m.parts = n.parts; m.first = no(n.at + 3000); m.last = no(n.at + 3000 + n.parts); m.done = i >= undone;
            out.push_back(m);
        }
        return out;
    }
    std::vector<Kept1> read()
    {
        ++reads;
        std::vector<Kept1> out;
        for (size_t i = 0; i < nodes.size(); ++i) { out.push_back({ row(nodes[i].id, i >= undone) }); out.back().row.title = nodes[i].title; }
        return out;
    }
    // The id that is found, 0: none; and whether it is the row as it is now.
    uint64_t find(uint64_t id)
    {
        const Kept1* r = kept.find(marks(), id, [&] { return read(); }, [&](const Kept1& k) {
            for (const Node& n : nodes)
                if (n.id == k.row.row) return n.title == k.row.title;
            return false;
        });
        if (!r) return 0;
        for (size_t i = 0; i < nodes.size(); ++i)
            if (nodes[i].id == r->row.row) CHECK(r->row.title == nodes[i].title && r->row.done == (i >= undone));
        return r->row.row;
    }
};
static void testKeptRows()
{
    History h;
    CHECK(h.find(1) == 0 && h.find(1) == 0 && h.reads == 1);          // also an empty history is read once
    for (int i = 1; i <= 2000; ++i) h.nodes.insert(h.nodes.begin(), { i, static_cast<uint64_t>(i) });
    for (uint64_t id = 1; id <= 300; ++id) CHECK(h.find(id) == id);
    CHECK(h.reads == 2 && h.find(9999) == 0 && h.reads == 2);         // hundreds of rows, one reading; one that is gone needs none either
    auto readAgain = [&h, last = 2](const char*) mutable { const bool ok = h.reads == last + 1; last = h.reads; return ok; };
    h.nodes.insert(h.nodes.begin(), { 2001, 2001 });
    CHECK(h.find(2001) == 2001 && readAgain("a command"));
    h.undone = 2;
    CHECK(h.find(2001) == 2001 && h.find(2000) == 2000 && readAgain("Undo"));
    h.undone = 1;
    CHECK(h.find(2000) == 2000 && readAgain("Redo"));
    h.nodes.erase(h.nodes.begin());                                   // undone, then overwritten by a new command
    h.nodes.insert(h.nodes.begin(), { 2002, 2002 });
    h.undone = 0;
    CHECK(h.find(2001) == 0 && h.find(2002) == 2002 && readAgain("a command over an undone one"));
    h.nodes.pop_back();
    CHECK(h.find(1) == 0 && h.find(2) == 2 && readAgain("a row dropped by Maximum Undo"));
    h.nodes.pop_back();
    h.nodes.insert(h.nodes.begin(), { 2003, 2003 });
    CHECK(h.find(2) == 0 && h.find(2003) == 2003 && readAgain("a command that drops the oldest: as many as before"));
    ++h.nodes[0].parts;
    CHECK(h.find(2003) == 2003 && readAgain("one Cubase added to"));
    h.nodes[0].id = 3003;                                             // the memory of a row used again, by a later one
    h.nodes[0].second = 5;
    CHECK(h.find(2003) == 0 && h.find(3003) == 3003 && readAgain("another time"));
    h.nodes[0].title = "abc";
    CHECK(h.find(3003) == 3003 && readAgain("another title"));
    h.nodes[0].title = "xyz";                                         // written over the old one: only its text says so
    CHECK(h.find(3) == 3 && h.reads == 11 && h.find(3003) == 3003 && readAgain("a title in the same memory"));
    History other;
    other.nodes = { { 5000, 7 } };
    h.nodes = other.nodes;
    CHECK(h.find(3003) == 0 && h.find(7) == 7 && readAgain("another project"));

    History listed;                                                   // rows() has read them for the client already
    listed.nodes = { { 2, 2 }, { 1, 1 } };
    listed.kept.put(listed.marks(), listed.read());
    CHECK(listed.find(1) == 1 && listed.find(2) == 2 && listed.reads == 1);
}

static void testPoint()
{
    CuHistPoint p = pointOf({}, 5, 9);
    CHECK(p.row == 0 && p.state == 0 && p.redoRow == 0 && p.redoTop == 0 && p.secondOfDay == 5 && p.project == 9);
    p = pointOf({ row(4, false), row(3, false), row(2, true, 7), row(1) }, 0, 0);
    CHECK(p.row == 2 && p.state == 7 && p.redoRow == 3 && p.redoTop == 4);
    p = pointOf({ row(1, false) }, 0, 0);
    CHECK(p.row == 0 && p.redoRow == 1 && p.redoTop == 1);
}

static void testSince()
{
    const std::vector<Row> then = { row(2), row(1) };
    const CuHistPoint p = pointOf(then, 0, 0);
    CHECK(since(then, p).empty());
    CHECK(since({ row(4), row(3), row(2), row(1) }, p) == "4N 3N");
    CHECK(since({ row(3), row(2, true, 2), row(1) }, p) == "3N 2C");          // merged on, then a new one
    CHECK(since({ row(2, true, 2), row(1) }, p) == "2C");
    CHECK(since({ row(2, false), row(1) }, p) == "2U");
    CHECK(since({ row(2, false, 2), row(1, false) }, p) == "2CU 1U");         // merged on, then two undone
    CHECK(since({ row(3, false), row(2), row(1) }, p) == "3N");               // made and undone again: no DONE beside it

    // the start of a project: everything is new
    CHECK(since({ row(2), row(1) }, pointOf({}, 0, 0)) == "2N 1N");
    CHECK(since({}, pointOf({}, 0, 0)).empty());
}

static void testSinceWithRedo()
{
    const std::vector<Row> then = { row(4, false), row(3, false), row(2), row(1) };
    const CuHistPoint p = pointOf(then, 0, 0);
    CHECK(since(then, p).empty());                                            // still undone: nothing happened
    CHECK(since({ row(4, false), row(3), row(2), row(1) }, p) == "3R");
    CHECK(since({ row(4), row(3), row(2), row(1) }, p) == "4R 3R");
    CHECK(since({ row(5), row(4), row(3), row(2), row(1) }, p) == "5N 4R 3R");
    CHECK(since({ row(5), row(2), row(1) }, p) == "5N");                      // the undone ones are overwritten
    CHECK(since({ row(5), row(3), row(2), row(1) }, p) == "5N 3R");           // one redone, then a new one
    const CuHistPoint none = pointOf({ row(1, false) }, 0, 0);                // no row was done
    CHECK(since({ row(1) }, none) == "1R" && since({ row(2) }, none) == "2N" && since({ row(1, false) }, none).empty());
}

static void testSinceByClock()
{
    // The point's row was undone and overwritten.
    CuHistPoint p = pointOf({ row(2), row(1) }, 1000, 0);
    CHECK(since({ row(7, true, 1, 1010), row(6, true, 1, 1000), row(1, true, 1, 900) }, p) == "7NT 6NT");
    CHECK(since({ row(1, true, 1, 900) }, p).empty());
    // over midnight, both ways
    p.secondOfDay = 86390;
    CHECK(since({ row(7, true, 1, 5), row(6, true, 1, 86395), row(1, true, 1, 86000) }, p) == "7NT 6NT");
    CHECK(clockAfter(86390, 10) == 20 && clockAfter(10, 86390) == -20 && clockAfter(7, 7) == 0);
}

static void testTitle()
{
    std::string d, v;
    splitTitle("Lead / Volume", "", d, v);
    CHECK(d == "Lead" && v == "Volume");
    splitTitle("Pads / wide / Pan", "Pads / wide", d, v);                     // a name with the divider in it
    CHECK(d == "Pads / wide" && v == "Pan");
    splitTitle("Serum 2 / A / Level", "Lead", d, v);                          // the name now is another one
    CHECK(d == "Serum 2" && v == "A / Level");
    splitTitle("Channel settings applied", "Lead", d, v);
    CHECK(d.empty() && v == "Channel settings applied");
}

static void testKeptText()
{
    // A fader moved three times; two moves were merged, so the middle value is in no row. The change of row 2 has the last
    // value, and the old value of row 3 is found there.
    const std::vector<Kept> kept = { { 5, 1, 0.60, "-6.00 dB" }, { 5, 1, 0.75, "-2.10 dB" }, { 5, 2, 0.60, "L20" }, { 6, 1, 0.5, "" } };
    CHECK(keptText(kept, 5, 1, 0.75) == "-2.10 dB");
    CHECK(keptText(kept, 5, 1, 0.75 + 1e-9) == "-2.10 dB");
    CHECK(keptText(kept, 5, 2, 0.60) == "L20");
    CHECK(keptText(kept, 5, 1, 0.70).empty());
    CHECK(keptText(kept, 6, 1, 0.5).empty());
}

static std::string names(const std::vector<Rename>& held, const std::string& now, size_t index)
{
    std::string before, after;
    renameNames(held, now, index, before, after);
    return before + ">" + after;
}

static void testRename()
{
    // A, then B, C and D: each command holds the name from before it.
    CHECK(names({ { "A", true } }, "B", 0) == "A>B");
    const std::vector<Rename> all = { { "A", true }, { "B", true }, { "C", true } };
    CHECK(names(all, "D", 0) == "A>B" && names(all, "D", 1) == "B>C" && names(all, "D", 2) == "C>D");
    // The last two undone: the name is B again, and the undone ones hold what they gave.
    const std::vector<Rename> some = { { "A", true }, { "C", false }, { "D", false } };
    CHECK(names(some, "B", 0) == "A>B" && names(some, "B", 1) == "B>C" && names(some, "B", 2) == "C>D");
    const std::vector<Rename> none = { { "B", false } };
    CHECK(names(none, "A", 0) == "A>B" && names(none, "A", 1) == ">");
    // The name of now may be the string the new name goes into.
    std::string before, name = "A";
    renameNames(none, name, 0, before, name);
    CHECK(before == "A" && name == "B");
}

static Step step(uintptr_t what, int kind, int object, const char* name, const char* track, const char* part = "", const char* from = "")
{
    Step s;
    s.what = what; s.kind = kind; s.object = object; s.name = name; s.trackName = track; s.part = part; s.fromTrack = from;
    return s;
}

static void testItems()
{
    const int part = CU_HIST_OBJ_PART, note = CU_HIST_OBJ_NOTE;
    // twelve notes of one part and one of another; two parts with the same name stay two
    std::vector<Step> steps;
    for (uintptr_t i = 1; i <= 12; ++i) steps.push_back(step(i, CU_HIST_EDIT_DELETED, note, "", "Lead", "Verse"));
    steps.push_back(step(13, CU_HIST_EDIT_DELETED, note, "", "Lead", "Chorus"));
    steps.push_back(step(14, CU_HIST_EDIT_DELETED, part, "Fill", "Drums"));
    steps.push_back(step(15, CU_HIST_EDIT_DELETED, part, "Fill", "Drums"));
    std::vector<Item> items = foldSteps(steps);
    CHECK(items.size() == 4 && items[0].count == 12 && items[0].step.part == "Verse" && items[1].count == 1 && items[2].count == 1);

    // out of one track, into another: a move, in either order
    for (int turn = 0; turn < 2; ++turn) {
        const Step out = step(1, CU_HIST_EDIT_DELETED, part, "Verse", "Lead"), in = step(1, CU_HIST_EDIT_ADDED, part, "Verse", "Bass");
        items = foldSteps(turn ? std::vector<Step>{ in, out } : std::vector<Step>{ out, in });
        CHECK(items.size() == 1 && items[0].step.kind == CU_HIST_EDIT_MOVED && items[0].step.trackName == "Bass" &&
              items[0].step.fromTrack == "Lead");
    }
    // out and in again on the same track is a move without another track
    items = foldSteps({ step(1, CU_HIST_EDIT_DELETED, part, "Verse", "Lead"), step(1, CU_HIST_EDIT_ADDED, part, "Verse", "Lead") });
    CHECK(items.size() == 1 && items[0].step.kind == CU_HIST_EDIT_MOVED && items[0].step.fromTrack.empty());

    // two steps of one move: in time, then to the other track
    items = foldSteps({ step(1, CU_HIST_EDIT_MOVED, part, "Verse", "Lead"), step(1, CU_HIST_EDIT_MOVED, part, "Verse", "Bass", "", "Lead") });
    CHECK(items.size() == 1 && items[0].step.fromTrack == "Lead" && items[0].step.trackName == "Bass");

    // a new thing that is named and coloured in the same row is just new; a move and a resize are two
    items = foldSteps({ step(1, CU_HIST_EDIT_ADDED, part, "New", "Lead"), step(1, CU_HIST_EDIT_CHANGED, part, "New", "Lead"),
                        step(2, CU_HIST_EDIT_CHANGED, part, "Old", "Lead"), step(2, CU_HIST_EDIT_DELETED, part, "Old", "Lead"),
                        step(3, CU_HIST_EDIT_MOVED, part, "X", "Lead"), step(3, CU_HIST_EDIT_RESIZED, part, "X", "Lead") });
    CHECK(items.size() == 4 && items[0].step.kind == CU_HIST_EDIT_ADDED && items[1].step.kind == CU_HIST_EDIT_DELETED &&
          items[2].step.kind == CU_HIST_EDIT_MOVED && items[3].step.kind == CU_HIST_EDIT_RESIZED);
    CHECK(foldSteps({}).empty());
}

static void testKinds()
{
    CHECK(editKindOf("MRemoveCommand") == CU_HIST_EDIT_DELETED && editKindOf("MRemoveMultipleCommand") == CU_HIST_EDIT_DELETED);
    CHECK(editKindOf("MInsertTrackCommand") == CU_HIST_EDIT_ADDED && editKindOf("MRenameCommand") == CU_HIST_EDIT_RENAMED);
    CHECK(editKindOf("MMoveTrackCommand") == CU_HIST_EDIT_MOVED && editKindOf("MSizeEndCommand") == CU_HIST_EDIT_RESIZED);
    CHECK(editKindOf("MColorCommand") == CU_HIST_EDIT_CHANGED && editKindOf("") == CU_HIST_EDIT_CHANGED);
}

// Two objects as Cubase makes them: each has its own functions first and its IUndoManager behind them, and the filtered one
// points at the other one itself.
struct Manager {
    uintptr_t vtable = 0x100;
    uint64_t  count = 1;
    uintptr_t iface = 0x111;
};
struct Filtered {
    uintptr_t vtable = 0x200;
    uint64_t  count = 1;
    uintptr_t iface = 0x222;
    uint64_t  other[4] = {};
    void*     source = nullptr;
    void*     filter = nullptr;
};
static void testManager()
{
    const ManagerLayout l = { offsetof(Filtered, source) - offsetof(Filtered, iface), offsetof(Manager, iface), 0x222, 0x111 };
    Manager m;
    Filtered f;
    f.source = &m;
    CHECK(managerBehind(&f.iface, l) == &m.iface);

    // Not what it should be: no answer, instead of a history without rows.
    CHECK(managerBehind(nullptr, l) == nullptr && managerBehind(&f, l) == nullptr);
    m.iface = 0x112;
    CHECK(managerBehind(&f.iface, l) == nullptr);
    m.iface = 0x111;
    f.iface = 0x223;
    CHECK(managerBehind(&f.iface, l) == nullptr);
    f.iface = 0x222;
    f.source = nullptr;
    CHECK(managerBehind(&f.iface, l) == nullptr);
}

static std::string named(const std::string& title, bool alone, const std::string& device, const std::string& value)
{
    std::string d, v;
    nameChange(title, alone, device, value, d, v);
    return d + "|" + v;
}
static void testNamesOfChange()
{
    CHECK(named("Lead / Volume", true, "Lead", "") == "Lead|Volume");
    CHECK(named("Lead / AI: louder", true, "Lead", "Volume") == "Lead|AI: louder");       // a title a mod gave it, as Cubase shows it
    CHECK(named("Lead / Volume", true, "", "") == "Lead|Volume");                         // gone: the title still says it

    // Linked faders and an equalizer point: one row, called after the last of its values.
    CHECK(named("Bass / Volume", false, "Lead", "Volume") == "Lead|Volume");
    CHECK(named("Lead / EQ 2 Gain", false, "Lead", "EQ 2 Freq") == "Lead|EQ 2 Freq");
    CHECK(named("Bass / Volume", false, "", "") == "|");                                  // nothing is known of this one
    CHECK(named("Compressor / Ratio", false, "Compressor", "") == "Compressor|");
}

// A project of made-up events and lists; an address is a number.
struct World {
    std::map<int, int> parent;            // event -> the list it is in
    std::map<int, int> owner;             // list -> event
    std::set<int> tracks, parts, present;
    static int no(void* p) { return static_cast<int>(reinterpret_cast<uintptr_t>(p)); }
    static void* at(int n) { return reinterpret_cast<void*>(static_cast<uintptr_t>(n)); }
    static void* find(const std::map<int, int>& m, void* key) { const auto it = m.find(no(key)); return it == m.end() ? nullptr : at(it->second); }
    bool  isTrack(void* e) const { return tracks.count(no(e)) != 0; }
    bool  isPart(void* e) const { return parts.count(no(e)) != 0; }
    bool  has(void* t) const { return present.count(no(t)) != 0; }
    void* listOf(void* e) const { return find(parent, e); }
    void* ownerOf(void* list) const { return find(owner, list); }
};
static void testWhere()
{
    enum { kTrack = 1, kOldTrack, kPart, kEvent, kLane, kList = 20, kPartList, kOldList, kLoose };
    World w;
    w.tracks = { kTrack, kOldTrack };
    w.present = { kTrack };
    w.parts = { kPart };
    w.owner = { { kList, kTrack }, { kPartList, kPart }, { kOldList, kOldTrack } };
    w.parent = { { kPart, kList }, { kEvent, kPartList } };
    CHECK(isThere(w, w.at(kTrack)) && !isThere(w, w.at(kOldTrack)));
    CHECK(isThere(w, w.at(kPart)) && isThere(w, w.at(kEvent)));
    Place p = placeOf(w, w.at(kPartList));
    CHECK(w.no(p.track) == kTrack && w.no(p.part) == kPart);
    p = placeOf(w, w.at(kList));
    CHECK(w.no(p.track) == kTrack && !p.part);

    w.parent.erase(kPart);                                                    // the part was deleted, with what is in it
    CHECK(!isThere(w, w.at(kPart)) && !isThere(w, w.at(kEvent)));
    w.parent[kPart] = kOldList;                                               // its track was deleted
    CHECK(!isThere(w, w.at(kPart)) && w.no(placeOf(w, w.at(kOldList)).track) == kOldTrack);

    w.parent[kPart] = kLoose;                                                 // whose list that is, is not known: not "gone"
    CHECK(isThere(w, w.at(kPart)) && !placeOf(w, w.at(kLoose)).track);
    w.owner[kLoose] = kLane;                                                  // a lane whose own place is not known either
    w.parent[kLane] = kLoose;
    CHECK(isThere(w, w.at(kPart)) && !placeOf(w, w.at(kLoose)).track);        // and it comes to an end
    CHECK(!placeOf(w, nullptr).track);
}

int main()
{
    testManager();
    testKeptRows();
    testNamesOfChange();
    testWhere();
    testPoint();
    testSince();
    testSinceWithRedo();
    testSinceByClock();
    testTitle();
    testKeptText();
    testRename();
    testItems();
    testKinds();
    std::printf("service_history selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
