#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include "symbols_scan.h"

namespace cucu::sym::logic {

namespace {

constexpr size_t kKey = 4;              // fixed bytes in a row the walk looks a signature up by
constexpr int    kTableBits = 16;

struct Pattern {
    std::vector<uint8_t> bytes, mask;   // mask 0 = wildcard
    size_t   keyAt = 0;                 // where the key is in the signature
    uint32_t key = 0;
    size_t   next = 0;                  // 1 + index of the next one in the same table slot, 0 = none

    size_t size() const { return bytes.size(); }
    bool fixed(size_t at, size_t n) const
    {
        for (size_t i = at; i < at + n; ++i) if (i >= size() || !mask[i]) return false;
        return true;
    }
    bool matches(const uint8_t* p) const
    {
        for (size_t i = 0; i < size(); ++i) if ((p[i] & mask[i]) != bytes[i]) return false;
        return true;
    }
};

Pattern parse(const std::string& sig)
{
    Pattern p;
    for (const char* s = sig.c_str(); *s;) {
        if (*s == ' ') { ++s; continue; }
        if (*s == '?') { p.bytes.push_back(0); p.mask.push_back(0); ++s; if (*s == '?') ++s; continue; }
        const char hex[3] = { s[0], s[1], 0 };
        p.bytes.push_back((uint8_t)strtoul(hex, nullptr, 16)); p.mask.push_back(0xFF);
        s += s[1] ? 2 : 1;
    }
    return p;
}

uint32_t load32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
uint16_t load16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }
size_t slotOf(uint32_t key) { return key * 0x9E3779B1u >> (32 - kTableBits); }

// How often each pair of bytes occurs in about 1 MB spread over the code.
std::vector<uint32_t> countPairs(const uint8_t* begin, const uint8_t* end)
{
    constexpr size_t kBlock = 4096, kBlocks = 256;
    std::vector<uint32_t> counts(1 << 16);
    const size_t size = end - begin, step = kBlock * std::max<size_t>(1, size / (kBlock * kBlocks));
    for (size_t at = 0; at < size; at += step)
        for (size_t i = at, stop = std::min(at + kBlock, size - 1); i < stop; ++i) ++counts[load16(begin + i)];
    return counts;
}

// The key is the rarest part of a signature: many start with the same few bytes, which every other function has too.
bool chooseKey(Pattern& p, const std::vector<uint32_t>& pairs)
{
    uint32_t best = 0;
    bool any = false;
    for (size_t at = 0; at + kKey <= p.size(); ++at) {
        if (!p.fixed(at, kKey)) continue;
        const uint32_t seen = std::min(pairs[load16(&p.bytes[at])], pairs[load16(&p.bytes[at + 2])]);
        if (any && seen >= best) continue;
        any = true;
        best = seen;
        p.keyAt = at;
    }
    if (any) p.key = load32(&p.bytes[p.keyAt]);
    return any;
}

void note(Found& f, const uint8_t* at)
{
    if (!f.count++) f.first = at;
}

// A walk for one signature. Skips ahead by its longest run of fixed bytes: for a single one that is faster than the table.
Found findPattern(const uint8_t* begin, const uint8_t* end, const Pattern& p)
{
    Found f;
    if (!p.size() || (size_t)(end - begin) < p.size()) return f;
    const uint8_t* const last = end - p.size();         // the last place it fits
    size_t runAt = 0, run = 0;
    for (size_t i = 0, n = 0; i < p.size(); ++i) {
        n = p.mask[i] ? n + 1 : 0;
        if (n > run) { run = n; runAt = i + 1 - n; }
    }
    if (!run) { f.count = last - begin + 1; f.first = begin; return f; }     // all wildcards: fits everywhere
    const uint8_t* const fixed = p.bytes.data() + runAt;
    const std::boyer_moore_horspool_searcher<const uint8_t*> next(fixed, fixed + run);
    for (const uint8_t* at = begin; at <= last; ++at) {
        const uint8_t* hit = next(at + runAt, end).first;
        if (hit == end) break;
        at = hit - runAt;
        if (at <= last && p.matches(at)) note(f, at);
    }
    return f;
}

} // namespace

Found findOne(const uint8_t* begin, const uint8_t* end, const std::string& sig)
{
    return findPattern(begin, end, parse(sig));
}

std::vector<Found> findAll(const uint8_t* begin, const uint8_t* end, const std::vector<std::string>& sigs)
{
    std::vector<Found> found(sigs.size());
    std::vector<Pattern> patterns(sigs.size());
    std::vector<size_t> table;          // by slotOf(key): 1 + index of the first pattern, 0 = none
    std::vector<uint32_t> pairs;
    for (size_t i = 0; i < sigs.size(); ++i) {
        Pattern& p = patterns[i] = parse(sigs[i]);
        if (!p.size() || (size_t)(end - begin) < p.size()) continue;
        if (pairs.empty()) pairs = countPairs(begin, end);
        if (!chooseKey(p, pairs)) { found[i] = findPattern(begin, end, p); continue; }     // no four fixed bytes in a row
        if (table.empty()) table.resize((size_t)1 << kTableBits);
        size_t& slot = table[slotOf(p.key)];
        p.next = slot;
        slot = i + 1;
    }
    if (table.empty()) return found;
    const size_t* const slots = table.data();
    for (const uint8_t* at = begin; at <= end - kKey; ++at) {
        const uint32_t v = load32(at);
        for (size_t n = slots[slotOf(v)]; n; n = patterns[n - 1].next) {
            const Pattern& p = patterns[n - 1];
            if (p.key != v || (size_t)(at - begin) < p.keyAt) continue;
            const uint8_t* const start = at - p.keyAt;
            if ((size_t)(end - start) >= p.size() && p.matches(start)) note(found[n - 1], start);
        }
    }
    return found;
}

} // namespace cucu::sym::logic
