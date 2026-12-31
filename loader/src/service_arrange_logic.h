#pragma once
// Pure part of the core service cubays.exp.arrange (service_arrange*.cpp): positions in every unit, the limits of what may
// be written, ids, the state of an edit and the rows a mod made. No Cubase, no Windows calls; exercised by
// loader/selftest/service_arrange_selftest.cpp.
#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <cubays/service_arrange.h>

namespace cucu::service::arrange::logic {

constexpr double kTicks = 480.0;         // Cubase's ticks in one quarter note
constexpr double kWhole = 4 * kTicks;
constexpr double kEps = 1e-5;            // of a quarter note: positions this near are the same (Cubase keeps 1/1000 tick)
constexpr double kMaxPpq = 1e7;          // no position a project has: refused before Cubase is asked

double snapTicks(double ticks);          // to the 1/1000 tick Cubase keeps

// ------------------------------------------------------------------ positions
// Where a position is by the time signatures: its bar and beat from 0, the ticks after that beat, the signature there.
struct SigPosition {
    int64_t bar = 0;
    int32_t beat = 0;
    double  tick = 0;
    int32_t num = 4, den = 4;
};
// Cubase's conversions (the host) or made-up ones (the selftest). In ticks from the start of the project.
struct TimeMap {
    virtual ~TimeMap() = default;
    virtual SigPosition sigAt(double ticks) = 0;
    virtual double barToTicks(int64_t bar, int32_t beat, double tick) = 0;
    virtual double toSeconds(double ticks) = 0;
    virtual double toTicks(double seconds) = 0;
    virtual double bpmAt(double ticks) = 0;
    virtual int32_t firstBar() = 0;      // the number shown for bar 0
};
// CU_ARR_OK and `out` filled (structSize not), or a status with `out` untouched.
int atPpq(TimeMap& map, double ppq, CuArrPosition& out);
int atBar(TimeMap& map, int32_t bar, double beat, CuArrPosition& out);
int atSeconds(TimeMap& map, double seconds, CuArrPosition& out);

// ------------------------------------------------------------------ limits
// Why something is refused; status CU_ARR_OK: it is not.
struct Verdict {
    int         status = CU_ARR_OK;
    int         item = -1;
    std::string text;
    bool ok() const { return status == CU_ARR_OK; }
};
Verdict refuse(int status, int item, const char* fmt, ...);

// What only a few functions need of Cubase. Without it they alone are refused, the service goes on.
struct Apart {
    std::string missing = "not looked for yet";      // empty: all is there
    template <class Resolve> void look(Resolve&& resolve)     // `resolve(why)`: false: something is missing
    {
        std::string why;
        if (resolve(why)) missing.clear();
        else missing = why.empty() ? "unknown reason" : why;
    }
    Verdict check() const { return missing.empty() ? Verdict{} : refuse(CU_ARR_FAILED, -1, "not on this build of Cubase: %s", missing.c_str()); }
};

struct Span { double start = 0, end = 0; };        // quarter notes
Verdict checkPart(const Span& part, double projectEnd);
Verdict checkCut(const Span& part, double ppq);     // a tick at least on both sides
Verdict checkRepeat(const Span& part, int times, double every, double projectEnd);
// How a list counts its positions, as Cubase keeps it. A copy of a part has its content in the format of the old track, and Cubase
// reads it in that of the new one once the project is opened again: every note is somewhere else then.
struct TimeFormat {
    int32_t seconds;                                // 0: ticks
    union { double scale; int64_t ticks[2]; };
};
Verdict checkTimeBase(const TimeFormat& part, const TimeFormat& track);
// `n`: the note as it will be (for a change: its present values with the named fields replaced). Only what `fields`
// names is looked at; a change of the start or the length looks at the end too. The borders of the part are not looked at:
// a note before or behind them is kept by Cubase, only not heard.
Verdict checkNote(const CuArrNote& n, uint32_t fields, const Span& part, double projectEnd, int item);
constexpr uint32_t kAllNoteFields = CU_ARR_NOTE_PITCH | CU_ARR_NOTE_VELOCITY | CU_ARR_NOTE_CHANNEL | CU_ARR_NOTE_START | CU_ARR_NOTE_LENGTH;
CuArrNote mergeNote(const CuArrNote& now, const CuArrNote& wanted, uint32_t fields);
bool sameNote(const CuArrNote& a, const CuArrNote& b, uint32_t fields);   // in what `fields` names, positions within kEps
std::vector<int> byStart(const CuArrNote* notes, int count);              // their indices in the order of the starts
bool channelsOk(uint32_t trackType, uint32_t channels);                   // CuArrTrackNew: 0, or the width of an audio, group or FX track
uint64_t speakersOf(uint32_t channels);                                   // of a group or FX track, as VST 3 writes them; 0: stereo
int firstDuplicate(const std::vector<uint64_t>& ids);   // index of the first id that is in the list already; -1: none

// ------------------------------------------------------------------ ids
// One id per object, for as long as the object lives. Nothing here keeps it alive: an event that outlives the list it was in
// points at freed memory, and Cubase asks it for that list. Whoever destroys objects says so with `ended`, before the
// memory can be used again. Ids are never given twice, not even after clear. All but `ended` on the UI thread.
class Ids {
public:
    ~Ids() { clear(); }
    uint64_t idOf(const void* object);                    // makes one when it has none
    void* objectOf(uint64_t id);                          // nullptr: not (or no longer) an id
    void setHint(uint64_t id, CuTrack track);             // the track a part was last seen on
    CuTrack hint(uint64_t id);
    void drop(uint64_t id);
    void clear();
    size_t size();
    // `object` is being destroyed: only its address is used. Any thread, waits for none; called for every event Cubase
    // destroys, nearly all of them without an id.
    void ended(const void* object) noexcept
    {
        if (!given_.load(std::memory_order_relaxed)) return;
        const size_t bit = bitOf(object);
        if (seen_[bit / 64].load(std::memory_order_relaxed) >> (bit % 64) & 1) endedSeen(object);
    }
private:
    struct Entry { void* object = nullptr; CuTrack track = nullptr; };
    struct Gone { const void* object; Gone* next; };
    static constexpr size_t kBits = size_t{ 1 } << 20;
    static size_t bitOf(const void* object) { return static_cast<size_t>((reinterpret_cast<uintptr_t>(object) * 0x9E3779B97F4A7C15ull) >> 44); }
    void endedSeen(const void* object) noexcept;
    void forget(const void* object) noexcept;
    void takeGone();                                      // what other threads destroyed; first in every function above

    std::unordered_map<uint64_t, Entry> byId_;
    std::unordered_map<const void*, uint64_t> byObject_;
    uint64_t next_ = 1;
    std::atomic<bool> given_{ false };                    // any id since clear
    std::atomic<std::thread::id> owner_{};                // the thread that gives them
    std::atomic<Gone*> gone_{ nullptr };
    std::atomic<bool> lost_{ false };                     // no memory to say which object ended
    std::array<std::atomic<uint64_t>, kBits / 64> seen_{};   // a bit for every address that got an id: no bit, no id
};

// ------------------------------------------------------------------ edits
// The edit of each mod, begin to commit or abort. A refused one stays (RolledBack) so that the calls after it, and
// commit, get their answer.
class Edits {
public:
    struct Edit {
        enum class State { Open, RolledBack } state = State::Open;
        uint64_t    project = 0;
        const void* group = nullptr;                      // the Edit History group it runs in
        int         calls = 0;                            // editing calls so far
        std::vector<uint64_t> made;                       // ids given in it: they end when it is taken back
    };
    void begin(const std::string& mod, uint64_t project, const void* group);   // forgets the mod's last edit and its error
    Edit* find(const std::string& mod);
    // One editing call starts: CU_ARR_OK, or what it answers at once.
    int admit(const std::string& mod);
    // The first refusal of the edit (or of begin: no edit then) and what became of it. An abort: `why` is ok().
    void refused(const std::string& mod, const Verdict& why, bool nothingLeft);
    void end(const std::string& mod);                     // the edit goes, its error stays
    void forget(const std::string& mod);                  // the mod is gone
    const CuArrError* error(const std::string& mod) const;
private:
    std::map<std::string, Edit> edits_;
    std::map<std::string, CuArrError> errors_;
};

// ------------------------------------------------------------------ rows
// The Edit History rows mods made, by Cubase's object for them (never read, only compared: it may be gone).
class Rows {
public:
    static constexpr size_t kPerMod = 4096;               // older ones are forgotten
    struct Row { uint64_t id = 0; std::string mod; uint64_t project = 0; const void* action = nullptr; std::string title; };
    uint64_t add(const std::string& mod, uint64_t project, const void* action, const std::string& title);
    void reused(const void* action);                      // a new row has this address: Cubase freed the one we knew there
    const Row* find(const std::string& mod, uint64_t id) const;
    uint64_t idOf(const std::string& mod, uint64_t project, const void* action, const std::string& title) const;   // 0: not known
    void forget(const std::string& mod);
    static int state(const Row& r, const void* nextUndo, const std::string& undoTitle, const void* nextRedo, const std::string& redoTitle);
private:
    std::vector<Row> rows_;
    uint64_t next_ = 1;
};

} // namespace cucu::service::arrange::logic
