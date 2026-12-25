// Offline check of symbols_scan.h: one walk for all signatures and a walk for one find what the plain walk below finds (count
// and first match).
// Without arguments on a small made-up image. A tool too, over the code of a Cubase exe (read as a file, never started),
// with every signature of the built-in map and the odd ones:
//   cubays-symbols-scan-selftest <Cubase.exe> <loader/src/symbols.cpp>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

#include "symbols_scan.h"

using namespace cucu::sym::logic;

namespace {

int g_checks = 0, g_failed = 0;
#define CHECK(x) (++g_checks, (x) ? (void)0 : (++g_failed, (void)printf("line %d: %s\n", __LINE__, #x)))

// The search both are held against: every match, as hooks::scan listed them before there was symbols_scan.h.
std::vector<const uint8_t*> walkOne(const uint8_t* b, const uint8_t* e, const char* sig)
{
    struct { std::vector<uint8_t> b, m; } p;
    for (const char* s = sig; *s;) {
        if (*s == ' ') { ++s; continue; }
        if (*s == '?') { p.b.push_back(0); p.m.push_back(0); ++s; if (*s == '?') ++s; continue; }
        char hx[3] = { s[0], s[1], 0 };
        p.b.push_back((uint8_t)strtoul(hx, nullptr, 16)); p.m.push_back(0xFF);
        s += 2;
    }
    std::vector<const uint8_t*> out;
    if (p.b.empty() || (size_t)(e - b) < p.b.size()) return out;
    size_t bestOff = 0, bestLen = 0;
    for (size_t i = 0; i < p.b.size();) {
        if (!p.m[i]) { ++i; continue; }
        size_t j = i;
        while (j < p.b.size() && p.m[j]) ++j;
        if (j - i > bestLen) { bestOff = i; bestLen = j - i; }
        i = j;
    }
    auto matchAt = [&](const uint8_t* x) {
        for (size_t i = 0; i < p.b.size(); ++i) if ((x[i] & p.m[i]) != p.b[i]) return false;
        return true;
    };
    if (bestLen == 0) {
        for (const uint8_t* a = b; a + p.b.size() <= e; ++a) out.push_back(a);
        return out;
    }
    const uint8_t* anchor = p.b.data() + bestOff;
    std::boyer_moore_horspool_searcher<const uint8_t*> bmh(anchor, anchor + bestLen);
    for (const uint8_t* it = b + bestOff; it < e;) {
        auto [hit, hitEnd] = bmh(it, e);
        if (hit == e) break;
        const uint8_t* start = hit - bestOff;
        if (start >= b && start + p.b.size() <= e && matchAt(start)) out.push_back(start);
        it = hit + 1;
    }
    return out;
}

struct Outcome { size_t none = 0, once = 0, more = 0, different = 0; };

// All searches over [b, e) with all of `sigs`; a difference is printed and counted.
Outcome compare(const uint8_t* b, const uint8_t* e, const std::vector<std::string>& sigs, double* oldMs = nullptr, double* newMs = nullptr)
{
    using clock = std::chrono::steady_clock;
    auto msSince = [](clock::time_point t) { return std::chrono::duration<double, std::milli>(clock::now() - t).count(); };
    auto t = clock::now();
    const std::vector<Found> found = findAll(b, e, sigs);
    if (newMs) *newMs = msSince(t);
    t = clock::now();
    Outcome r;
    if (found.size() != sigs.size()) { r.different = sigs.size(); return r; }
    for (size_t i = 0; i < sigs.size(); ++i) {
        const std::vector<const uint8_t*> hits = walkOne(b, e, sigs[i].c_str());
        ++(hits.empty() ? r.none : hits.size() == 1 ? r.once : r.more);
        const uint8_t* first = hits.empty() ? nullptr : hits[0];
        const Found one = findOne(b, e, sigs[i]);
        if (found[i].count == hits.size() && found[i].first == first && one.count == hits.size() && one.first == first) continue;
        ++r.different;
        auto at = [&](const uint8_t* p) { return (unsigned long long)(p ? p - b : -1); };
        printf("'%s': %zu match(es), first at %llx; findOne: %zu, %llx; plain walk: %zu, %llx\n", sigs[i].c_str(), found[i].count,
               at(found[i].first), one.count, at(one.first), hits.size(), at(first));
    }
    if (oldMs) *oldMs = msSince(t);
    return r;
}

uint32_t g_seed = 1;
uint32_t rnd(uint32_t n) { g_seed = g_seed * 1664525u + 1013904223u; return (g_seed >> 8) % n; }

// The signature of the `n` bytes at p; about one byte in `wild` is a wildcard (0 = none).
std::string sigAt(const uint8_t* p, size_t n, uint32_t wild = 0)
{
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        char hex[4];
        snprintf(hex, sizeof hex, "%02X ", p[i]);
        s += wild && !rnd(wild) ? (rnd(2) ? "? " : "?? ") : hex;
    }
    return s;
}

// Signatures for the odd cases: the first and the last bytes, matches over block limits, overlapping and very frequent
// ones, few fixed bytes, no match, no signature, the same one twice.
std::vector<std::string> oddOnes(const uint8_t* b, const uint8_t* e)
{
    std::vector<std::string> s;
    const size_t size = e - b;
    for (size_t n : { 1, 2, 3, 4, 5, 8, 16, 40 })
        for (uint32_t wild : { 0, 3 }) { s.push_back(sigAt(b, n, wild)); s.push_back(sigAt(e - n, n, wild)); }
    // Fits up to the last byte only with its wildcards, and one byte too far.
    s.push_back("? ? ? " + sigAt(e - 6, 6)); s.push_back(sigAt(e - 6, 6) + "?"); s.push_back(sigAt(e - 6, 5) + "?");
    s.push_back("? " + sigAt(b, 6)); s.push_back("? " + sigAt(b + 1, 6));
    for (size_t limit : { 0x1000, 0x2000, 0x10000, 0x20000, 0x40000 })
        for (size_t before : { 1, 2, 3, 4, 7, 15 })
            if (limit + 16 <= size) { s.push_back(sigAt(b + limit - before, 16)); s.push_back(sigAt(b + limit - before, 16, 3)); }
    for (const char* one : { "CC CC CC CC", "CC CC CC CC CC", "CC ? CC CC CC CC ? CC", "CC CC", "CC", "48", "48 89 5C 24 08", "48 89 5C 24 ?",
                             "48 ? ? ? ? ? ? E8", "? ? ? ? 48", "? ? ? E8 ? ? ?", "48 8B ? 48 8B ? 48 8B", "0F 0B 0F 0B 0F 0B 0F 0B 0F 0B",
                             "DE AD BE EF DE AD BE EF 00 11 22 33 44", "", " ", "  48   8B?05 ", "488B05", "48 8b c4" }) s.push_back(one);
    s.push_back(s[4]); s.push_back(s[4]);
    s.push_back(sigAt(e - 40, 40) + sigAt(e - 40, 40));
    return s;
}

DWORD faultOf(const std::function<void()>* f)
{
    __try { (*f)(); return 0; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); }
}

void madeUp()
{
    // A page that cannot be read on each side: a byte read outside the image faults.
    constexpr size_t kPage = 0x1000, kSize = 0x20000;
    uint8_t* const all = (uint8_t*)VirtualAlloc(nullptr, kSize + 2 * kPage, MEM_RESERVE, PAGE_NOACCESS);
    uint8_t* const b = all ? (uint8_t*)VirtualAlloc(all + kPage, kSize, MEM_COMMIT, PAGE_READWRITE) : nullptr;
    CHECK(b);
    if (!b) return;
    uint8_t* const e = b + kSize;
    // Few different bytes, so that pieces of signatures turn up everywhere; runs of one byte between them.
    const uint8_t common[] = { 0x48, 0x8B, 0x89, 0x5C, 0x24, 0x08, 0xE8, 0x00, 0x05, 0xCC, 0x0F, 0xC3 };
    for (uint8_t* p = b; p < e; ++p) *p = rnd(8) ? common[rnd((uint32_t)std::size(common))] : (uint8_t)rnd(256);
    for (int i = 0; i < 300; ++i) memset(b + rnd(kSize - 64), rnd(3) ? 0xCC : 0x00, 4 + rnd(60));

    std::vector<std::string> sigs = oddOnes(b, e);
    for (int i = 0; i < 500; ++i) {
        const size_t n = 1 + rnd(40);
        sigs.push_back(sigAt(b + rnd((uint32_t)(kSize - n + 1)), n, rnd(4) ? 1 + rnd(8) : 0));
    }
    const Outcome r = compare(b, e, sigs);
    CHECK(!r.different && r.none > 5 && r.once > 100 && r.more > 100);
    CHECK(!compare(b, e, { "?" }).different && !compare(b, e, { "? ?? ?" }).different);
    // One signature at a time, and in another order: none depends on the others.
    size_t different = 0;
    for (size_t i = 0; i < 150; ++i) different += compare(b, e, { sigs[i] }).different;
    std::reverse(sigs.begin(), sigs.end());
    CHECK(!different && !compare(b, e, sigs).different);
    // Images shorter than the signatures, at the start and at the end.
    for (size_t n = 0; n < 48; n += 1 + n / 8) different += compare(b, b + n, sigs).different + compare(e - n, e, sigs).different;
    CHECK(!different);

    // Known answers, not only the same as the other search.
    std::vector<uint8_t> small(100, 0xCC);
    small[0] = 0x11; small[99] = 0x22;
    const uint8_t* s = small.data();
    const std::vector<Found> f = findAll(s, s + 100, { "CC CC CC CC", "11 CC CC CC", "CC CC CC 22", "CC ? 22", "33 33 33 33", "", "? 11 CC CC CC", "?" });
    CHECK(f[0].count == 95 && f[0].first == s + 1);
    CHECK(f[1].count == 1 && f[1].first == s && f[2].count == 1 && f[2].first == s + 96 && f[3].count == 1 && f[3].first == s + 97);
    CHECK(!f[4].count && !f[4].first && !f[5].count && !f[6].count && f[7].count == 100 && f[7].first == s);
    CHECK(findAll(s, s + 100, {}).empty() && findAll(nullptr, nullptr, { "CC CC CC CC", "?" })[1].count == 0);
    // A lone last digit is a byte of its own, with nothing read behind it.
    CHECK(!findOne(s, s + 100, "11 CC C").count && !findOne(s, s + 100, "CC 2").count);

    // A page in the middle that cannot be read faults in both; with nothing to look for it is not read.
    DWORD was = 0;
    CHECK(VirtualProtect(b + kSize / 2, kPage, PAGE_NOACCESS, &was));
    const std::function<void()> oldWalk = [&] { walkOne(b, e, "48 8B 89 5C 24 08"); }, newWalk = [&] { findAll(b, e, { "48 8B 89 5C 24 08" }); },
                                single = [&] { findOne(b, e, "48 8B 89 5C 24 08"); }, nothing = [&] { findAll(b, e, { "", " " }); };
    CHECK(faultOf(&oldWalk) == EXCEPTION_ACCESS_VIOLATION && faultOf(&newWalk) == EXCEPTION_ACCESS_VIOLATION);
    CHECK(faultOf(&single) == EXCEPTION_ACCESS_VIOLATION && !faultOf(&nothing));
    VirtualFree(all, 0, MEM_RELEASE);
}

std::string readFile(const char* path)
{
    std::ifstream f(path, std::ios::binary);
    return { std::istreambuf_iterator<char>(f), {} };
}

// The code of an exe as it lies in memory: the section .text, filled up with zeros to its size there.
std::string codeOf(const std::string& exe)
{
    if (exe.size() < sizeof(IMAGE_DOS_HEADER)) return {};
    const size_t at = ((const IMAGE_DOS_HEADER*)exe.data())->e_lfanew;
    if (at + sizeof(IMAGE_NT_HEADERS64) > exe.size()) return {};
    const auto* nt = (const IMAGE_NT_HEADERS64*)(exe.data() + at);
    const auto* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (strncmp((const char*)sec->Name, ".text", 8)) continue;
        std::string code = exe.substr(sec->PointerToRawData, std::min(sec->SizeOfRawData, sec->Misc.VirtualSize));
        code.resize(sec->Misc.VirtualSize);
        return code;
    }
    return {};
}

// The signatures in symbols.cpp: F("name", rva, "sig"...), C(...) and G(...), the signature in one or more literals.
std::vector<std::string> signaturesOf(const std::string& source)
{
    std::vector<std::string> out;
    for (size_t at = 0; (at = source.find("(\"", at)) != std::string::npos; ++at) {
        if (at < 2 || !strchr("FCG", source[at - 1]) || !strchr(" \n", source[at - 2])) continue;
        size_t p = source.find("\",", at + 2);                              // behind the name
        p = p == std::string::npos ? p : source.find(',', p + 2);           // behind the rva
        std::string sig;
        while (p != std::string::npos && (p = source.find_first_not_of(" \r\n", p + 1)) != std::string::npos && source[p] == '"') {
            const size_t end = source.find('"', p + 1);
            sig += source.substr(p + 1, end - p - 1);
            p = end;
        }
        out.push_back(sig);
    }
    return out;
}

int overExe(const char* exePath, const char* symbolsPath)
{
    const std::string code = codeOf(readFile(exePath));
    const std::vector<std::string> map = signaturesOf(readFile(symbolsPath));
    if (code.size() < 0x100000 || map.empty()) { printf("no code in %s or no signatures in %s\n", exePath, symbolsPath); return 2; }
    const uint8_t* b = (const uint8_t*)code.data(), *e = b + code.size();
    std::vector<std::string> odd = oddOnes(b, e);
    for (int i = 0; i < 300; ++i) odd.push_back(sigAt(b + rnd((uint32_t)code.size() - 40), 4 + rnd(36), 2 + rnd(6)));
    size_t different = 0;
    for (bool isMap : { true, false }) {
        const std::vector<std::string>& sigs = isMap ? map : odd;
        double oldMs = 0, newMs = 0;
        const Outcome r = compare(b, e, sigs, &oldMs, &newMs);
        printf("%s: %zu signatures, %zu found once, %zu more than once, %zu not found; %zu different; %.0f ms, a walk for each %.0f ms\n",
               isMap ? "map" : "odd ones", sigs.size(), r.once, r.more, r.none, r.different, newMs, oldMs);
        different += r.different;
    }
    return different != 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 3) return overExe(argv[1], argv[2]);
    madeUp();
    printf("symbols_scan: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
