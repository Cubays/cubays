// Pure parts of the Edit History API: undo_logic.h.
#include "undo_logic.h"
#include <algorithm>

namespace cucu::undologic {

// ------------------------------------------------------------------ entries
bool Table::fits(const std::string& modId, size_t size) const
{
    if (size == 0) return true;
    if (size > entryMax_) return false;
    size_t used = bytes(modId);
    return used <= modTotalMax_ && size <= modTotalMax_ - used;
}

uint64_t Table::add(Entry e)
{
    if (e.copyBytes && !fits(e.modId, e.copyBytes)) return 0;
    e.id = next_++;
    if (e.copyBytes) bytes_[e.modId] += e.copyBytes;
    uint64_t id = e.id;
    entries_.emplace(id, std::move(e));
    return id;
}

Entry* Table::find(uint64_t id)
{
    auto it = entries_.find(id);
    return it == entries_.end() ? nullptr : &it->second;
}

void Table::disarm(uint64_t id)
{
    if (Entry* e = find(id)) e->armed = false;
}

void Table::drop(Entry& e, Payload* out, bool withFree)
{
    Payload p;
    p.id = e.id;
    p.modId = e.modId;
    p.modGen = e.modGen;
    p.modModule = e.modModule;
    p.data = e.data;
    p.size = e.size;
    p.copyBytes = e.copyBytes;
    p.freeFn = withFree && e.alive && e.armed ? e.freeFn : nullptr;
    if (e.copyBytes) {
        auto it = bytes_.find(e.modId);
        if (it != bytes_.end()) {
            it->second = it->second > e.copyBytes ? it->second - e.copyBytes : 0;
            if (!it->second) bytes_.erase(it);
        }
    }
    e.copyBytes = 0;
    e.data = nullptr;
    e.size = 0;
    e.undoFn = e.redoFn = e.freeFn = nullptr;
    e.alive = false;
    if (out) *out = std::move(p);
}

bool Table::remove(uint64_t id, Payload* out)
{
    auto it = entries_.find(id);
    if (it == entries_.end()) return false;
    drop(it->second, out, true);
    entries_.erase(it);
    return true;
}

bool Table::release(uint64_t id, bool withFree, Payload* out)
{
    Entry* e = find(id);
    if (!e) return false;
    drop(*e, out, withFree);
    return true;
}

std::vector<uint64_t> Table::liveOf(const std::string& modId, int gen) const
{
    std::vector<uint64_t> r;
    for (const auto& [id, e] : entries_)
        if (e.alive && e.modId == modId && (gen < 0 || e.modGen == gen)) r.push_back(id);
    return r;
}

std::vector<uint64_t> Table::liveOfIum(const void* ium) const
{
    std::vector<uint64_t> r;
    for (const auto& [id, e] : entries_)
        if (e.alive && e.ownerIum == ium) r.push_back(id);
    return r;
}

std::vector<uint64_t> Table::live() const
{
    std::vector<uint64_t> r;
    for (const auto& [id, e] : entries_)
        if (e.alive) r.push_back(id);
    return r;
}

size_t Table::bytes(const std::string& modId) const
{
    auto it = bytes_.find(modId);
    return it == bytes_.end() ? 0 : it->second;
}

std::vector<Payload> Table::takePending(const std::string& modId)
{
    std::vector<Payload> r, keep;
    for (auto& p : pending_) (modId.empty() || p.modId == modId ? r : keep).push_back(std::move(p));
    pending_.swap(keep);
    return r;
}

// ------------------------------------------------------------------ open groups
size_t exitedTail(const std::vector<Level>& levels, int depthNow)
{
    size_t n = 0;
    for (size_t i = levels.size(); i-- > 0 && levels[i].openedAtModDepth > depthNow;) ++n;
    return n;
}

bool frameLive(const Level& l, const Frame* frames, size_t n)
{
    if (!l.openedSp) return false;
    for (size_t i = 0; i < n; ++i) {
        if (frames[i].sp > l.openedSp) break;          // past it: callers only from here on
        if (frames[i].sp == l.openedSp && frames[i].fn == l.openedFn) return true;
    }
    return false;
}

bool openerFrame(const Frame* frames, size_t n, uintptr_t image, Level& l)
{
    size_t i = 0;
    while (i < n && frames[i].image != image) ++i;
    if (i == n || !image) return false;
    while (i + 1 < n && frames[i + 1].image == image) ++i;
    l.openedSp = frames[i].sp;
    l.openedFn = frames[i].fn;
    return true;
}

EndPlan endPlan(int mgrDepth, int targets, bool nameValid)
{
    if (mgrDepth > 1) return EndPlan::Inner;
    if (targets <= 0) return EndPlan::DiscardEmpty;
    return nameValid ? EndPlan::Commit : EndPlan::CommitFallback;
}

AbortPlan abortPlan(int modDepth, int mgrDepth, int targets, bool rollback, bool allOwnTargets)
{
    if (modDepth > 1 || mgrDepth > 1) return AbortPlan::NestedClose;
    if (targets <= 0) return AbortPlan::DiscardEmpty;
    if (rollback) return AbortPlan::Rollback;
    return allOwnTargets ? AbortPlan::Discard : AbortPlan::CommitFallback;
}

// ------------------------------------------------------------------ .pdata spans
namespace {
constexpr uint8_t kChainInfo = 0x4;              // UNW_FLAG_CHAININFO
constexpr uint32_t kIndirect = 0x1;              // RUNTIME_FUNCTION_INDIRECT: UnwindData names another entry
}

uint32_t chainRoot(const RuntimeFunction& f, ReadFn read, void* ctx)
{
    RuntimeFunction cur = f;
    for (int step = 0; step < 32; ++step) {
        if (cur.unwind & kIndirect) {
            if (!read(ctx, cur.unwind & ~kIndirect, &cur, sizeof cur)) return 0;
            continue;
        }
        uint8_t head[4];
        if (!read(ctx, cur.unwind, head, sizeof head)) return 0;
        if (!((head[0] >> 3) & kChainInfo)) return cur.begin;
        uint32_t codes = (uint32_t)((head[2] + 1) & ~1);   // unwind codes, 2 bytes each, padded to an even count
        if (!read(ctx, cur.unwind + 4 + codes * 2, &cur, sizeof cur)) return 0;
    }
    return 0;
}

std::vector<Span> collectSpans(const RuntimeFunction* table, size_t n, const uint32_t* roots, size_t nRoots, ReadFn read,
                               void* ctx)
{
    std::vector<Span> r;
    for (size_t i = 0; i < n; ++i) {
        uint32_t root = chainRoot(table[i], read, ctx);
        if (!root) continue;
        for (size_t k = 0; k < nRoots; ++k)
            if (roots[k] == root) { r.push_back({ table[i].begin, table[i].end }); break; }
    }
    std::sort(r.begin(), r.end(), [](const Span& a, const Span& b) { return a.begin < b.begin; });
    return r;
}

bool inSpans(const std::vector<Span>& spans, uint32_t rva)
{
    for (const auto& s : spans)
        if (rva >= s.begin && rva < s.end) return true;
    return false;
}

// ------------------------------------------------------------------ titles
bool utf8ToUtf16(const char* s, size_t maxBytes, std::u16string& out)
{
    out.clear();
    if (!s) return false;
    size_t len = 0;
    while (s[len]) if (++len > maxBytes) return false;
    const auto* p = reinterpret_cast<const unsigned char*>(s);
    for (size_t i = 0; i < len;) {
        uint32_t c = p[i];
        int more = 0;
        uint32_t min = 0;
        if (c < 0x80) more = 0;
        else if ((c & 0xE0) == 0xC0) { c &= 0x1F; more = 1; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { c &= 0x0F; more = 2; min = 0x800; }
        else if ((c & 0xF8) == 0xF0) { c &= 0x07; more = 3; min = 0x10000; }
        else return false;
        for (int k = 1; k <= more; ++k) {
            if (i + k >= len || (p[i + k] & 0xC0) != 0x80) return false;
            c = (c << 6) | (p[i + k] & 0x3F);
        }
        if (more && c < min) return false;                       // overlong
        if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return false;
        if (c >= 0x10000) {
            c -= 0x10000;
            out.push_back((char16_t)(0xD800 + (c >> 10)));
            out.push_back((char16_t)(0xDC00 + (c & 0x3FF)));
        } else {
            out.push_back((char16_t)c);
        }
        i += 1 + more;
    }
    return true;
}

} // namespace cucu::undologic
