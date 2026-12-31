#pragma once
// Pure logic of core service "cubays.exp.history" v1 (service_history.cpp): what differs from a point, the names of a renamed
// thing, how a title divides, how the steps of an Edit History row become items, and which object of a manager, a list or a track
// stands for what. No Cubase or Windows calls; exercised by
// loader/selftest/service_history_selftest.cpp.
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <cubays/service_history.h>

namespace cucu::service::history::logic {

// The size each struct had in the first version of the service: the smallest structSize the service accepts (see
// service_abi_logic.h). A field added later goes behind these sizes, and they stay as they are.
inline constexpr size_t kPointV1     = 48;
inline constexpr size_t kRowV1       = 288;
inline constexpr size_t kMixChangeV1 = 568;
inline constexpr size_t kEditItemV1  = 672;
static_assert(sizeof(CuHistPoint) >= kPointV1 && sizeof(CuHistRow) >= kRowV1 && sizeof(CuHistMixChange) >= kMixChangeV1 &&
              sizeof(CuHistEditItem) >= kEditItemV1, "a struct of cubays.exp.history shrank");

inline constexpr uint64_t kHashStart = 14695981039346656037ull;   // FNV-1a
inline uint64_t hashBytes(const void* data, size_t size, uint64_t h = kHashStart)
{
    const auto* p = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < size; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}
template <class T> uint64_t hashValue(const T& v, uint64_t h) { return hashBytes(&v, sizeof v, h); }

// ------------------------------------------------------------------ rows and "since"
struct Row {
    uint64_t row = 0, state = 0;
    int32_t  secondOfDay = 0;
    int32_t  parts = 0;
    bool     done = true;
    std::string title;
};

// Where the history stands. `rows`: the newest first, the undone ones before the done ones.
inline CuHistPoint pointOf(const std::vector<Row>& rows, int32_t secondOfDay, uint64_t project)
{
    CuHistPoint p{};
    p.secondOfDay = secondOfDay;
    p.project = project;
    size_t top = 0;
    while (top < rows.size() && !rows[top].done) ++top;
    if (top < rows.size()) { p.row = rows[top].row; p.state = rows[top].state; }
    if (top > 0) { p.redoRow = rows[top - 1].row; p.redoTop = rows[0].row; }
    return p;
}

// Seconds from `from` to `to` on a clock that starts again at midnight; negative: `to` is before it.
inline int32_t clockAfter(int32_t from, int32_t to)
{
    constexpr int32_t kDay = 24 * 60 * 60;
    int32_t d = ((to - from) % kDay + kDay) % kDay;
    return d > kDay / 2 ? d - kDay : d;
}

struct Changed { size_t index; uint32_t flags; };   // into `rows`; without CU_HIST_ROW_DONE

inline std::vector<Changed> changedSince(const std::vector<Row>& rows, const CuHistPoint& p)
{
    std::vector<Changed> out;
    size_t at = 0;                                  // the point's row; the end stands for "nothing was done yet"
    while (at < rows.size() && rows[at].row != p.row) ++at;
    if (at == rows.size() && p.row) {
        for (size_t i = 0; i < rows.size() && clockAfter(p.secondOfDay, rows[i].secondOfDay) >= 0; ++i)
            out.push_back({ i, CU_HIST_ROW_NEW | CU_HIST_ROW_BY_TIME });
        return out;
    }
    // The rows above it that Redo could take at the point: [old, at).
    size_t old = at;
    if (p.redoRow && at > 0 && rows[at - 1].row == p.redoRow) {
        old = at - 1;
        for (size_t i = 0; i < at; ++i)
            if (rows[i].row == p.redoTop) { old = i; break; }
    }
    for (size_t i = 0; i < rows.size(); ++i) {
        uint32_t flags = 0;
        if (i < old) flags = CU_HIST_ROW_NEW;
        else if (i < at) flags = rows[i].done ? CU_HIST_ROW_REDONE : 0;
        else {
            if (i == at && rows[i].state != p.state) flags |= CU_HIST_ROW_CHANGED;
            if (!rows[i].done) flags |= CU_HIST_ROW_UNDONE;
        }
        if (flags) out.push_back({ i, flags });
    }
    return out;
}

// ------------------------------------------------------------------ rows that are kept
// What can be seen of a row without reading what it says. A command, Undo, Redo, another project, a row dropped at the limit of
// Maximum Undo and one Cubase adds to each change a mark or how many there are. Marks are only compared, never followed.
struct Mark {
    const void* node = nullptr;
    const void* action = nullptr;
    const void* title = nullptr;                    // the memory of the text
    uint32_t titleFlags = 0;                        // with its length
    int32_t  second = 0, parts = 0;
    const void* first = nullptr;
    const void* last = nullptr;
    bool     done = true;
    bool operator==(const Mark& o) const
    {
        return node == o.node && action == o.action && title == o.title && titleFlags == o.titleFlags && second == o.second &&
               parts == o.parts && first == o.first && last == o.last && done == o.done;
    }
};

// The rows of a history as they were read last: to read them all costs more than the items of one. `R` has a Row `row`.
template <class R> class KeptRows {
public:
    void put(std::vector<Mark> marks, std::vector<R> rows) { marks_ = std::move(marks); rows_ = std::move(rows); read_ = true; }
    const std::vector<R>& rows() const { return rows_; }
    // The row `id` of the history that has the marks `now`; nullptr: it is in it no more. `read()` reads all rows; `same(r)`: `r`
    // still has the title it was read with (one written over the old one has the same mark).
    template <class Read, class Same> const R* find(const std::vector<Mark>& now, uint64_t id, Read read, Same same)
    {
        if (!read_ || !(now == marks_)) put(now, read());
        const R* r = at(id);
        if (!r || same(*r)) return r;
        put(now, read());
        return at(id);
    }
private:
    const R* at(uint64_t id) const
    {
        for (const R& r : rows_)
            if (r.row.row == id) return &r;
        return nullptr;
    }
    std::vector<Mark> marks_;
    std::vector<R> rows_;
    bool read_ = false;
};

// ------------------------------------------------------------------ the MixConsole History
// Its rows are in a GUndoManager behind a GFilteredUndoManager, which keeps the object itself, not its IUndoManager.
struct ManagerLayout {
    int32_t   source;             // in the filtered one, from its IUndoManager
    int32_t   iface;              // the IUndoManager in a GUndoManager
    uintptr_t filteredVtable;     // both of the IUndoManager
    uintptr_t managerVtable;
};
// The IUndoManager of the manager behind `filtered` (an IUndoManager itself). nullptr: one of the two is not what it should be.
inline void* managerBehind(void* filtered, const ManagerLayout& l)
{
    auto pointerAt = [](const void* p) { uintptr_t v = 0; std::memcpy(&v, p, sizeof v); return v; };
    if (!filtered || pointerAt(filtered) != l.filteredVtable) return nullptr;
    char* manager = reinterpret_cast<char*>(pointerAt(static_cast<char*>(filtered) + l.source));
    return manager && pointerAt(manager + l.iface) == l.managerVtable ? manager + l.iface : nullptr;
}

// Its titles are "<device> / <value>"; a name may hold " / " itself. `device`: its name now, "" when it is not known.
inline void splitTitle(const std::string& title, const std::string& device, std::string& deviceOut, std::string& valueOut)
{
    constexpr std::string_view kBetween = " / ";
    size_t cut = std::string::npos;
    if (!device.empty() && title.size() > device.size() && title.compare(0, device.size(), device) == 0 &&
        title.compare(device.size(), kBetween.size(), kBetween) == 0)
        cut = device.size();
    else
        cut = title.find(kBetween);
    deviceOut = cut == std::string::npos ? std::string() : title.substr(0, cut);
    valueOut = cut == std::string::npos ? title : title.substr(cut + kBetween.size());
}

// Cubase makes the title of a row anew for each value that goes into it: with several it names the last one. `alone`: the row
// has only this one. `device`, `value`: what they are called now, "" when they are gone; so with several nothing is guessed.
inline void nameChange(const std::string& title, bool alone, const std::string& device, const std::string& value, std::string& deviceOut,
                       std::string& valueOut)
{
    if (alone) { splitTitle(title, device, deviceOut, valueOut); return; }
    deviceOut = device;
    valueOut = value;
}

// One value change of the history, and the text Cubase kept of its new value.
struct Kept { uint64_t device; uint32_t tag; double norm; std::string text; };

inline bool sameNorm(double a, double b) { return std::fabs(a - b) < 1e-7; }

// Cubase keeps a text only of the new value: the old one of a row is mostly the new one of a row before it.
inline std::string keptText(const std::vector<Kept>& kept, uint64_t device, uint32_t tag, double norm)
{
    for (const Kept& k : kept)
        if (k.device == device && k.tag == tag && !k.text.empty() && sameNorm(k.norm, norm)) return k.text;
    return {};
}

// ------------------------------------------------------------------ the Edit History
inline int editKindOf(std::string_view commandClass)
{
    struct Known { std::string_view name; int kind; };
    static constexpr Known kKnown[] = {
        { "MRemoveCommand", CU_HIST_EDIT_DELETED }, { "MRemoveMultipleCommand", CU_HIST_EDIT_DELETED },
        { "MRemoveTrackCommand", CU_HIST_EDIT_DELETED },
        { "MInsertCommand", CU_HIST_EDIT_ADDED }, { "MInsertTrackCommand", CU_HIST_EDIT_ADDED },
        { "MInsertParamEventCommand", CU_HIST_EDIT_ADDED },
        { "MRenameCommand", CU_HIST_EDIT_RENAMED },
        { "MMoveCommand", CU_HIST_EDIT_MOVED }, { "MMoveInsideCommand", CU_HIST_EDIT_MOVED }, { "MSimpleMoveCommand", CU_HIST_EDIT_MOVED },
        { "MShiftCommand", CU_HIST_EDIT_MOVED }, { "MMoveTrackCommand", CU_HIST_EDIT_MOVED },
        { "MMoveTrackBeforeOrAfterCommand", CU_HIST_EDIT_MOVED },
        { "MSizeCommand", CU_HIST_EDIT_RESIZED }, { "MSizeStartCommand", CU_HIST_EDIT_RESIZED }, { "MSizeEndCommand", CU_HIST_EDIT_RESIZED },
        { "MLengthCommand", CU_HIST_EDIT_RESIZED }, { "MMoveStartCommand", CU_HIST_EDIT_RESIZED }, { "MMoveEndCommand", CU_HIST_EDIT_RESIZED },
    };
    for (const Known& k : kKnown)
        if (k.name == commandClass) return k.kind;
    return CU_HIST_EDIT_CHANGED;
}

// Every rename swaps the name of the thing with the one its command holds, Undo and Redo do the same again. So a done command
// holds the name from before it, an undone one the name from after it. `held`: all renames of one thing, the oldest first, and
// whether each is done; `now`: its name. Gives the names of number `index`.
struct Rename { std::string held; bool done; };
inline void renameNames(const std::vector<Rename>& held, std::string now, size_t index, std::string& before, std::string& after)
{
    if (index >= held.size()) return;
    if (held[index].done) {
        before = held[index].held;
        after = index + 1 < held.size() && held[index + 1].done ? held[index + 1].held : now;
    } else {
        after = held[index].held;
        before = index > 0 && !held[index - 1].done ? held[index - 1].held : now;
    }
}

// Where an event is. `W` answers for the project: listOf(event), the list it is in, nullptr when it was taken out; ownerOf(list),
// the track or part whose list it is, nullptr when that is not known; isTrack(event), a lane is none; isPart(event); has(track):
// the project has it now.
inline constexpr int kMaxOwners = 8;                  // lists from an event up to its track

// False only when it is known not to be in the project.
template <class W> bool isThere(const W& w, void* event)
{
    for (int up = 0; up < kMaxOwners; ++up) {
        if (w.isTrack(event)) return w.has(event);
        void* list = w.listOf(event);
        if (!list) return false;
        event = w.ownerOf(list);
        if (!event) return true;
    }
    return true;
}

struct Place { void* track = nullptr; void* part = nullptr; };
template <class W> Place placeOf(const W& w, void* list)
{
    Place p;
    for (int up = 0; list && up < kMaxOwners; ++up) {
        void* event = w.ownerOf(list);
        if (!event) break;
        if (w.isTrack(event)) { p.track = event; break; }
        if (!p.part && w.isPart(event)) p.part = event;
        list = w.listOf(event);
    }
    return p;
}

// One step of a row, on one thing. `what` tells things apart, nothing else.
struct Step {
    uintptr_t   what = 0;
    int         kind = CU_HIST_EDIT_CHANGED;
    int         object = CU_HIST_OBJ_OTHER;
    uint32_t    flags = 0;
    CuTrack     track = nullptr;
    std::string name, oldName, part, trackName, fromTrack;
};
struct Item { Step step; int count = 1; };

inline bool namedAlone(int object)
{
    return object != CU_HIST_OBJ_NOTE && object != CU_HIST_OBJ_CONTROLLER && object != CU_HIST_OBJ_POINT;
}

// A second step `s` on the thing of `e` in the same row. True: `e` says both now. A thing that comes or goes needs no more said
// about it, and out of one place and into another is a move.
inline bool joinStep(Step& e, const Step& s)
{
    auto comesOrGoes = [](int kind) { return kind == CU_HIST_EDIT_ADDED || kind == CU_HIST_EDIT_DELETED; };
    if (e.kind == s.kind || (e.kind == CU_HIST_EDIT_MOVED && comesOrGoes(s.kind))) {
        if (e.fromTrack.empty() && !s.fromTrack.empty()) { e.trackName = s.trackName; e.fromTrack = s.fromTrack; }
        return true;
    }
    if (comesOrGoes(e.kind) && comesOrGoes(s.kind)) {
        const std::string from = e.kind == CU_HIST_EDIT_DELETED ? e.trackName : s.trackName;
        if (s.kind == CU_HIST_EDIT_ADDED) e = s;
        e.kind = CU_HIST_EDIT_MOVED;
        if (from != e.trackName) e.fromTrack = from;
        return true;
    }
    if (comesOrGoes(s.kind)) e = s;
    return comesOrGoes(e.kind);
}

// One item for each thing and what happened to it; things without a name of their own that agree in the rest are counted.
inline std::vector<Item> foldSteps(const std::vector<Step>& steps)
{
    std::vector<Step> each;
    for (const Step& s : steps) {
        bool joined = false;
        for (Step& e : each)
            if (e.what == s.what && joinStep(e, s)) { joined = true; break; }
        if (!joined) each.push_back(s);
    }
    std::vector<Item> out;
    for (const Step& s : each) {
        bool counted = false;
        if (!namedAlone(s.object))
            for (Item& i : out)
                if (i.step.kind == s.kind && i.step.object == s.object && i.step.flags == s.flags && i.step.track == s.track &&
                    i.step.part == s.part && i.step.trackName == s.trackName && i.step.fromTrack == s.fromTrack) {
                    ++i.count;
                    counted = true;
                    break;
                }
        if (!counted) out.push_back({ s, 1 });
    }
    return out;
}

} // namespace cucu::service::history::logic
