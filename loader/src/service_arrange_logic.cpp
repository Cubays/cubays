// Pure part of cubays.exp.arrange: see service_arrange_logic.h.
#include "service_arrange_logic.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <new>
#include <numeric>
#include <unordered_set>
#include <utility>
#include "service_abi_logic.h"

namespace cucu::service::arrange::logic {

double snapTicks(double ticks) { return std::round(ticks * 1000.0) / 1000.0; }

// ------------------------------------------------------------------ positions
int atPpq(TimeMap& map, double ppq, CuArrPosition& out)
{
    if (!std::isfinite(ppq)) return CU_ARR_BAD_ARG;
    if (ppq < -kEps || ppq > kMaxPpq) return CU_ARR_OUT_OF_RANGE;
    const double ticks = std::max(0.0, snapTicks(ppq * kTicks));
    const SigPosition s = map.sigAt(ticks);
    if (s.num <= 0 || s.den <= 0) return CU_ARR_FAILED;
    const double beatTicks = kWhole / s.den;
    out.bar = static_cast<int32_t>(s.bar) + map.firstBar();
    out.beat = 1.0 + s.beat + s.tick / beatTicks;
    out.ppq = ticks / kTicks;
    out.seconds = map.toSeconds(ticks);
    out.barPpq = snapTicks(map.barToTicks(s.bar, 0, 0.0)) / kTicks;
    out.barLengthPpq = s.num * beatTicks / kTicks;
    out.bpm = map.bpmAt(ticks);
    out.sigNumerator = s.num;
    out.sigDenominator = s.den;
    return CU_ARR_OK;
}

int atBar(TimeMap& map, int32_t bar, double beat, CuArrPosition& out)
{
    if (!std::isfinite(beat)) return CU_ARR_BAD_ARG;
    const int64_t bar0 = static_cast<int64_t>(bar) - map.firstBar();
    if (bar0 < 0 || bar0 > static_cast<int64_t>(kMaxPpq) || beat < 1.0) return CU_ARR_OUT_OF_RANGE;
    const double start = map.barToTicks(bar0, 0, 0.0);
    const SigPosition s = map.sigAt(snapTicks(start));
    if (s.num <= 0 || s.den <= 0) return CU_ARR_FAILED;
    if (beat - 1.0 >= s.num) return CU_ARR_OUT_OF_RANGE;
    return atPpq(map, (start + (beat - 1.0) * kWhole / s.den) / kTicks, out);
}

int atSeconds(TimeMap& map, double seconds, CuArrPosition& out)
{
    if (!std::isfinite(seconds)) return CU_ARR_BAD_ARG;
    if (seconds < 0 || seconds > kMaxPpq) return CU_ARR_OUT_OF_RANGE;
    return atPpq(map, map.toTicks(seconds) / kTicks, out);
}

// ------------------------------------------------------------------ limits
Verdict refuse(int status, int item, const char* fmt, ...)
{
    char text[256];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    return { status, item, text };
}

Verdict checkPart(const Span& p, double projectEnd)
{
    if (!std::isfinite(p.start) || !std::isfinite(p.end)) return refuse(CU_ARR_BAD_ARG, -1, "the start or end is not a number");
    if (p.start < 0) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the part starts before the project (%.3f)", p.start);
    if (p.end - p.start < 1 / kTicks - kEps)
        return refuse(CU_ARR_OUT_OF_RANGE, -1, "the part ends at %.3f, not after its start %.3f", p.end, p.start);
    if (p.end > projectEnd + kEps)
        return refuse(CU_ARR_OUT_OF_RANGE, -1, "the part ends at %.3f, after the end of the project (%.3f)", p.end, projectEnd);
    return {};
}

Verdict checkCut(const Span& p, double ppq)
{
    if (ppq - p.start < 1 / kTicks - kEps || p.end - ppq < 1 / kTicks - kEps)
        return refuse(CU_ARR_OUT_OF_RANGE, -1, "the position %.3f is not inside the part (%.3f to %.3f)", ppq, p.start, p.end);
    return {};
}

Verdict checkRepeat(const Span& p, int times, double every, double projectEnd)
{
    if (times < 1 || times > CU_ARR_PIECES_MAX) return refuse(CU_ARR_BAD_ARG, -1, "%d copies: one call makes 1 to %d", times, CU_ARR_PIECES_MAX);
    if (!std::isfinite(every) || every < 1 / kTicks - kEps) return refuse(CU_ARR_BAD_ARG, -1, "the distance between the copies is not above 0");
    return checkPart({ p.start + every, p.end + times * every }, projectEnd);
}

Verdict checkTimeBase(const TimeFormat& part, const TimeFormat& track)
{
    const bool same = !part.seconds == !track.seconds && (part.seconds ? part.scale == track.scale : part.ticks[0] == track.ticks[0] && part.ticks[1] == track.ticks[1]);
    return same ? Verdict{} : refuse(CU_ARR_WRONG_KIND, -1, "the part and the track have different time bases, bars and seconds: its content would move");
}

Verdict checkNote(const CuArrNote& n, uint32_t fields, const Span&, double projectEnd, int item)
{
    if ((fields & CU_ARR_NOTE_PITCH) && n.pitch > 127) return refuse(CU_ARR_OUT_OF_RANGE, item, "pitch %d is not 0 to 127", n.pitch);
    if ((fields & CU_ARR_NOTE_VELOCITY) && (n.velocity < 1 || n.velocity > 127))
        return refuse(CU_ARR_OUT_OF_RANGE, item, "velocity %d is not 1 to 127", n.velocity);
    if ((fields & CU_ARR_NOTE_CHANNEL) && n.channel > 15) return refuse(CU_ARR_OUT_OF_RANGE, item, "channel %d is not 0 to 15", n.channel);
    if (!(fields & (CU_ARR_NOTE_START | CU_ARR_NOTE_LENGTH))) return {};
    if (!std::isfinite(n.startPpq) || !std::isfinite(n.lengthPpq)) return refuse(CU_ARR_BAD_ARG, item, "the start or length is not a number");
    if ((fields & CU_ARR_NOTE_START) && n.startPpq < -kEps)
        return refuse(CU_ARR_OUT_OF_RANGE, item, "the note starts at %.3f, before the start of the project", n.startPpq);
    if ((fields & CU_ARR_NOTE_LENGTH) && n.lengthPpq < 1 / kTicks - kEps)
        return refuse(CU_ARR_OUT_OF_RANGE, item, "the length %.5f is under one tick", n.lengthPpq);
    if (n.startPpq + n.lengthPpq > projectEnd + kEps)
        return refuse(CU_ARR_OUT_OF_RANGE, item, "the note ends at %.3f, after the end of the project (%.3f)", n.startPpq + n.lengthPpq,
                      projectEnd);
    return {};
}

CuArrNote mergeNote(const CuArrNote& now, const CuArrNote& wanted, uint32_t fields)
{
    CuArrNote n = now;
    if (fields & CU_ARR_NOTE_PITCH) n.pitch = wanted.pitch;
    if (fields & CU_ARR_NOTE_VELOCITY) n.velocity = wanted.velocity;
    if (fields & CU_ARR_NOTE_CHANNEL) n.channel = wanted.channel;
    if (fields & CU_ARR_NOTE_START) n.startPpq = wanted.startPpq;
    if (fields & CU_ARR_NOTE_LENGTH) n.lengthPpq = wanted.lengthPpq;
    return n;
}

bool sameNote(const CuArrNote& a, const CuArrNote& b, uint32_t fields)
{
    return (!(fields & CU_ARR_NOTE_PITCH) || a.pitch == b.pitch) && (!(fields & CU_ARR_NOTE_VELOCITY) || a.velocity == b.velocity) &&
           (!(fields & CU_ARR_NOTE_CHANNEL) || a.channel == b.channel) &&
           (!(fields & CU_ARR_NOTE_START) || std::fabs(a.startPpq - b.startPpq) <= kEps) &&
           (!(fields & CU_ARR_NOTE_LENGTH) || std::fabs(a.lengthPpq - b.lengthPpq) <= kEps);
}

std::vector<int> byStart(const CuArrNote* notes, int count)
{
    std::vector<int> order(static_cast<size_t>(count));
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return notes[a].startPpq < notes[b].startPpq; });
    return order;
}

bool channelsOk(uint32_t trackType, uint32_t channels)
{
    const bool wide = trackType == CU_TRACK_AUDIO || trackType == CU_TRACK_GROUP || trackType == CU_TRACK_FX;
    return channels == 0 || (wide && (channels == 1 || channels == 2 || channels == 6));
}

uint64_t speakersOf(uint32_t channels)
{
    if (channels == 1) return 1ull << 19;   // M
    return channels == 6 ? 0x3F : 0x3;      // L R C Lfe Ls Rs, L R
}

int firstDuplicate(const std::vector<uint64_t>& ids)
{
    std::unordered_set<uint64_t> seen;
    for (size_t i = 0; i < ids.size(); ++i)
        if (!seen.insert(ids[i]).second) return static_cast<int>(i);
    return -1;
}

// ------------------------------------------------------------------ ids
uint64_t Ids::idOf(const void* object)
{
    takeGone();
    if (!object) return 0;
    if (const auto it = byObject_.find(object); it != byObject_.end()) return it->second;
    byId_[next_].object = const_cast<void*>(object);
    byObject_[object] = next_;
    const size_t bit = bitOf(object);
    seen_[bit / 64].fetch_or(uint64_t{ 1 } << (bit % 64), std::memory_order_relaxed);
    owner_.store(std::this_thread::get_id(), std::memory_order_relaxed);
    given_.store(true, std::memory_order_relaxed);
    return next_++;
}

void* Ids::objectOf(uint64_t id)
{
    takeGone();
    auto it = byId_.find(id);
    return it == byId_.end() ? nullptr : it->second.object;
}

void Ids::setHint(uint64_t id, CuTrack track)
{
    takeGone();
    if (auto it = byId_.find(id); it != byId_.end()) it->second.track = track;
}

CuTrack Ids::hint(uint64_t id)
{
    takeGone();
    auto it = byId_.find(id);
    return it == byId_.end() ? nullptr : it->second.track;
}

void Ids::drop(uint64_t id)
{
    takeGone();
    const auto it = byId_.find(id);
    if (it != byId_.end()) forget(it->second.object);
}

void Ids::clear()
{
    given_.store(false, std::memory_order_relaxed);
    for (auto& word : seen_) word.store(0, std::memory_order_relaxed);
    byId_.clear();
    byObject_.clear();
    takeGone();
}

size_t Ids::size()
{
    takeGone();
    return byId_.size();
}

void Ids::endedSeen(const void* object) noexcept
{
    if (std::this_thread::get_id() == owner_.load(std::memory_order_relaxed)) { forget(object); return; }
    Gone* const g = new (std::nothrow) Gone{ object, gone_.load(std::memory_order_relaxed) };
    if (!g) { lost_.store(true, std::memory_order_release); return; }
    while (!gone_.compare_exchange_weak(g->next, g, std::memory_order_release, std::memory_order_relaxed)) {}
}

void Ids::forget(const void* object) noexcept
{
    const auto it = byObject_.find(object);
    if (it == byObject_.end()) return;
    byId_.erase(it->second);
    byObject_.erase(it);
}

// An id is only given after this, so it never belongs to an object that is in the list.
void Ids::takeGone()
{
    if (gone_.load(std::memory_order_relaxed))
        for (Gone* g = gone_.exchange(nullptr, std::memory_order_acquire); g;) {
            forget(g->object);
            delete std::exchange(g, g->next);
        }
    if (lost_.load(std::memory_order_relaxed) && lost_.exchange(false, std::memory_order_acquire)) { byId_.clear(); byObject_.clear(); }
}

// ------------------------------------------------------------------ edits
void Edits::begin(const std::string& mod, uint64_t project, const void* group)
{
    errors_.erase(mod);
    Edit e;
    e.project = project;
    e.group = group;
    edits_[mod] = std::move(e);
}

Edits::Edit* Edits::find(const std::string& mod)
{
    auto it = edits_.find(mod);
    return it == edits_.end() ? nullptr : &it->second;
}

int Edits::admit(const std::string& mod)
{
    Edit* e = find(mod);
    if (!e) return CU_ARR_NO_EDIT;
    if (e->state == Edit::State::RolledBack) return CU_ARR_ROLLED_BACK;
    ++e->calls;
    return CU_ARR_OK;
}

void Edits::refused(const std::string& mod, const Verdict& why, bool nothingLeft)
{
    Edit* e = find(mod);
    if (e && e->state == Edit::State::RolledBack) return;    // the first refusal counts
    CuArrError err{};
    err.structSize = sizeof err;
    err.status = why.status;
    err.call = e ? e->calls : 0;
    err.item = why.item;
    err.nothingLeft = nothingLeft ? 1 : 0;
    abi::copyUtf8Z(err.textUtf8, sizeof err.textUtf8, why.text);
    errors_[mod] = err;
    if (e) { e->state = Edit::State::RolledBack; e->made.clear(); }
}

void Edits::end(const std::string& mod) { edits_.erase(mod); }

void Edits::forget(const std::string& mod)
{
    edits_.erase(mod);
    errors_.erase(mod);
}

const CuArrError* Edits::error(const std::string& mod) const
{
    auto it = errors_.find(mod);
    return it == errors_.end() ? nullptr : &it->second;
}

// ------------------------------------------------------------------ rows
uint64_t Rows::add(const std::string& mod, uint64_t project, const void* action, const std::string& title)
{
    reused(action);
    auto ofMod = [&](const Row& r) { return r.mod == mod; };
    if (std::count_if(rows_.begin(), rows_.end(), ofMod) >= static_cast<ptrdiff_t>(kPerMod))
        rows_.erase(std::find_if(rows_.begin(), rows_.end(), ofMod));
    rows_.push_back({ next_, mod, project, action, title });
    return next_++;
}

void Rows::reused(const void* action)
{
    std::erase_if(rows_, [&](const Row& r) { return r.action == action; });
}

const Rows::Row* Rows::find(const std::string& mod, uint64_t id) const
{
    for (const Row& r : rows_)
        if (r.id == id) return r.mod == mod ? &r : nullptr;
    return nullptr;
}

uint64_t Rows::idOf(const std::string& mod, uint64_t project, const void* action, const std::string& title) const
{
    for (const Row& r : rows_)
        if (r.action == action && r.mod == mod && r.project == project && r.title == title) return r.id;
    return 0;
}

void Rows::forget(const std::string& mod)
{
    std::erase_if(rows_, [&](const Row& r) { return r.mod == mod; });
}

int Rows::state(const Row& r, const void* nextUndo, const std::string& undoTitle, const void* nextRedo, const std::string& redoTitle)
{
    if (nextUndo == r.action && undoTitle == r.title) return CU_ARR_ROW_NEWEST;
    if (nextRedo == r.action && redoTitle == r.title) return CU_ARR_ROW_UNDONE;
    return CU_ARR_ROW_OTHER;
}

} // namespace cucu::service::arrange::logic
