// Selftest of the vtable index (rtti_index.h): on a made image, and on this program against the walk it takes the place of.
//   rtti_index_selftest [<exe> [<names file>]]   the same comparison on another image, such as a Cubase: every class in it,
//                                                and the literal old walk for the names of the file. Exit code 0 = all passed.
#include <windows.h>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <typeinfo>
#include <unordered_map>
#include "rtti_index.h"

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

using namespace cucu::hooks;

namespace {

double now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

RttiImage imageOf(HMODULE module)
{
    const auto* mem = reinterpret_cast<const uint8_t*>(reinterpret_cast<uintptr_t>(module) & ~uintptr_t{ 0xFFFF });
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(mem + reinterpret_cast<const IMAGE_DOS_HEADER*>(mem)->e_lfanew);
    RttiImage img{ mem, nt->OptionalHeader.ImageBase, nt->OptionalHeader.SizeOfImage };
    const auto* s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++s)
        if (!std::strncmp(reinterpret_cast<const char*>(s->Name), ".rdata", 8)) img.rdataBegin = s->VirtualAddress, img.rdataEnd = s->VirtualAddress + s->Misc.VirtualSize;
    return img;
}

// --- hooks.cpp up to 1.3.0, word by word but for where the image is: a walk per call ---
uint32_t u32(const RttiImage& i, size_t rva) { return *reinterpret_cast<const uint32_t*>(i.mem + rva); }
uint64_t u64(const RttiImage& i, size_t rva) { return *reinterpret_cast<const uint64_t*>(i.mem + rva); }

uint32_t oldVtableOf(const RttiImage& i, const char* name, uint32_t offset)
{
    const size_t n = std::strlen(name);
    size_t td = 0;
    for (size_t a = 0; a + n + 1 < i.size; ++a) {
        const char* s = reinterpret_cast<const char*>(i.mem + a);
        if (s[0] == '.' && s[1] == '?' && !std::memcmp(s, name, n + 1)) { td = a - 16; break; }
    }
    if (!td) return 0;
    for (size_t a = i.rdataBegin; a + 24 <= i.rdataEnd; a += 4)
        if (u32(i, a) == 1 && u32(i, a + 12) == td && u32(i, a + 4) == offset && u32(i, a + 20) == a)
            for (size_t q = i.rdataBegin; q + 8 <= i.rdataEnd; q += 8) if (u64(i, q) == i.va + a) return uint32_t(q + 8);
    return 0;
}

std::vector<uint32_t> oldVtablesOf(const RttiImage& img, const std::vector<std::pair<std::string, uint32_t>>& specs)
{
    std::vector<uint32_t> out(specs.size(), 0), td(specs.size(), 0), col(specs.size(), 0);
    for (size_t o = 0; o + 8 < img.size; ++o) {
        if (img.mem[o] != '.' || img.mem[o + 1] != '?') continue;
        for (size_t i = 0; i < specs.size(); ++i)
            if (!td[i] && o >= 16 && o + specs[i].first.size() < img.size && !std::memcmp(img.mem + o, specs[i].first.c_str(), specs[i].first.size() + 1))
                td[i] = uint32_t(o - 16);
    }
    for (size_t a = img.rdataBegin; a + 24 <= img.rdataEnd; a += 4) {
        if (u32(img, a) != 1 || u32(img, a + 20) != a) continue;
        for (size_t i = 0; i < specs.size(); ++i)
            if (td[i] && u32(img, a + 12) == td[i] && u32(img, a + 4) == specs[i].second && !col[i]) col[i] = uint32_t(a);
    }
    for (size_t q = img.rdataBegin; q + 8 <= img.rdataEnd; q += 8) {
        const uint64_t v = u64(img, q);
        if (v < img.va || v >= img.va + img.size) continue;
        for (size_t i = 0; i < specs.size(); ++i) if (col[i] && !out[i] && v == img.va + col[i]) out[i] = uint32_t(q + 8);
    }
    return out;
}

// The same rules for all classes at once, with maps in place of the inner loops: name -> first string in the image ->
// (type, offset) -> first locator -> first pointer to it. Also counts what the rules leave open.
void compareAll(const RttiImage& img, const RttiIndex& index)
{
    std::unordered_map<std::string_view, uint32_t> firstText;
    int texts = 0, twice = 0;
    for (size_t o = 16; o + 8 < img.size; ++o) {
        if (img.mem[o] != '.' || img.mem[o + 1] != '?' || img.mem[o + 2] != 'A') continue;
        const char* s = reinterpret_cast<const char*>(img.mem + o);
        ++texts;
        twice += !firstText.emplace(std::string_view(s, strnlen(s, img.size - o)), uint32_t(o - 16)).second;
    }
    std::unordered_map<uint64_t, uint32_t> firstCol;                                  // type << 32 | offset
    std::unordered_map<uint32_t, uint32_t> firstPointer;                              // locator -> vtable
    std::vector<uint32_t> cols;
    int colTwice = 0, colAlone = 0;
    for (size_t a = img.rdataBegin; a + 24 <= img.rdataEnd; a += 4)
        if (u32(img, a) == 1 && u32(img, a + 20) == a) {
            cols.push_back(uint32_t(a));
            firstPointer.emplace(uint32_t(a), 0);
            colTwice += !firstCol.emplace(uint64_t{ u32(img, a + 12) } << 32 | u32(img, a + 4), uint32_t(a)).second;
        }
    for (size_t q = img.rdataBegin; q + 8 <= img.rdataEnd; q += 8) {
        const uint64_t v = u64(img, q) - img.va;
        if (v >= img.size) continue;
        if (const auto it = firstPointer.find(uint32_t(v)); it != firstPointer.end() && !it->second) it->second = uint32_t(q + 8);
    }
    for (const uint32_t c : cols) colAlone += firstPointer[c] == 0;
    int asked = 0, other = 0;
    const auto same = [&](std::string_view name, uint32_t offset) {
        uint32_t want = 0;
        if (const auto t = firstText.find(name); t != firstText.end())
            if (const auto c = firstCol.find(uint64_t{ t->second } << 32 | offset); c != firstCol.end()) want = firstPointer[c->second];
        const uint32_t got = index.vtable(name, offset);
        ++asked;
        if (got != want && ++other <= 10) std::printf("  other: %.*s +%u old %x new %x\n", int(name.size()), name.data(), offset, want, got);
    };
    for (const uint32_t c : cols) {
        const char* s = reinterpret_cast<const char*>(img.mem + u32(img, c + 12) + 16);
        same(s, u32(img, c + 4));
        same(s, u32(img, c + 4) + 4);                                                 // mostly a sub-object that is not there
    }
    for (const auto& [name, td] : firstText) same(name, 0), same(std::string(name) + "x", 0);
    std::printf("  %zu locators (%d behind another of the same class and offset, %d without a vtable), %d names (%d again), %zu vtables; asked %d, other %d\n",
        cols.size(), colTwice, colAlone, texts, twice, index.all().size(), asked, other);
    CHECK(asked > 0 && other == 0);
}

void compareWalk(const RttiImage& img, const RttiIndex& index, const std::vector<std::pair<std::string, uint32_t>>& specs)
{
    const std::vector<uint32_t> all = oldVtablesOf(img, specs);
    int found = 0, other = 0;
    double walk = 0;
    for (size_t i = 0; i < specs.size(); ++i) {
        const double t = now();
        const uint32_t one = oldVtableOf(img, specs[i].first.c_str(), specs[i].second);
        walk += now() - t;
        const uint32_t got = index.vtable(specs[i].first, specs[i].second);
        found += got != 0;
        if (got != one || got != all[i]) { ++other; std::printf("  other: %s +%u old %x / %x new %x\n", specs[i].first.c_str(), specs[i].second, one, all[i], got); }
    }
    std::printf("  old walk against the index: %zu names, %d found, %d other; %.1f ms a walk\n", specs.size(), found, other, walk / double(std::max<size_t>(1, specs.size())));
    CHECK(other == 0);
}

struct A { virtual ~A() = default; virtual int a() { return 1; } int x = 0; };
struct B { virtual ~B() = default; virtual int b() { return 2; } int y = 0; };
struct C : A, B { int a() override { return 3; } int b() override { return 4; } };

void testOwn()
{
    const RttiImage img = imageOf(GetModuleHandleW(nullptr));
    const RttiIndex index(img);
    C c;
    const std::string name = typeid(C).raw_name();
    const auto at = [&](const void* object) { return uint32_t(*static_cast<const uint8_t* const*>(object) - img.mem); };
    const B* second = &c;
    const auto offset = uint32_t(reinterpret_cast<const char*>(second) - reinterpret_cast<const char*>(&c));
    CHECK(index.vtable(name, 0) == at(&c) && offset && index.vtable(name, offset) == at(second) && at(&c) != at(second));
    CHECK(!index.vtable(name, offset + 4) && !index.vtable(name + "x", 0) && !index.vtable(name.substr(0, name.size() - 1), 0) && !index.vtable("", 0));
    compareAll(img, index);
    compareWalk(img, index, { { name, 0 }, { name, offset }, { name, 4 }, { typeid(A).raw_name(), 0 }, { ".?AVNobody@@", 0 }, { name, 0 } });
}

// What a compiler does not write by itself.
void testMade()
{
    std::vector<uint8_t> m(0x1000);
    const auto put32 = [&](size_t at, uint32_t v) { std::memcpy(&m[at], &v, 4); };
    const auto put64 = [&](size_t at, uint64_t v) { std::memcpy(&m[at], &v, 8); };
    const auto type = [&](size_t at, const char* name) { std::memcpy(&m[at + 16], name, std::strlen(name) + 1); };
    const auto col = [&](size_t at, uint32_t offset, uint32_t td) { put32(at, 1), put32(at + 4, offset), put32(at + 12, td), put32(at + 20, uint32_t(at)); };
    const uint64_t va = 0x7FF600000000;
    type(0x800, ".?AVOne@@");
    type(0x840, ".?AVOne@@");                    // a second type of that name: the first counts
    type(0x880, ".?AVOneMore@@");
    col(0x100, 0, 0x800), col(0x120, 16, 0x800), col(0x140, 0, 0x840), col(0x160, 32, 0x840), col(0x180, 0, 0x880);
    col(0x1C0, 0, 0x880), put32(0x1C0 + 20, 0x1BC);                                   // a locator that does not name itself
    col(0x1E0, 8, 0xFF8);                                                             // a name that would not end in the image
    std::memset(&m[0xFF8], '.', 8);
    put64(0x200, va + 0x120), put64(0x240, va + 0x100), put64(0x280, va + 0x100), put64(0x2C0, va + 0x140), put64(0x2D0, va + 0x160);
    put64(0x2E0, va + 0x1C0), put64(0x300, va + 0x180), put64(0x310, va + 0x3F0), put64(0x318, va + 0x101), put64(0x320, va - 8), put64(0x328, va + 0x1E0);
    put64(0x3F8, va + 0x180);
    const RttiImage img{ m.data(), va, m.size(), 0x100, 0x400 };
    const RttiIndex index(img);
    CHECK(index.vtable(".?AVOne@@", 0) == 0x248 && index.vtable(".?AVOne@@", 16) == 0x208 && !index.vtable(".?AVOne@@", 32) && !index.vtable(".?AVOne@@", 8));
    CHECK(index.vtable(".?AVOneMore@@", 0) == 0x308 && !index.vtable(".?AVOneMore@@", 8) && !index.vtable(".?AVOn", 0) && !index.vtable(".?AVZ@@", 0));
    compareWalk(img, index, { { ".?AVOne@@", 0 }, { ".?AVOne@@", 16 }, { ".?AVOne@@", 32 }, { ".?AVOneMore@@", 0 }, { ".?AVOn", 0 }, { "", 0 } });
    CHECK(RttiIndex(RttiImage{}).all().empty() && !RttiIndex(RttiImage{}).vtable(".?AVOne@@", 0));
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2) testMade(), testOwn();
    else {
        const HMODULE other = LoadLibraryExW(argv[1], nullptr, DONT_RESOLVE_DLL_REFERENCES);
        CHECK(other != nullptr);
        if (other) {
            const RttiImage img = imageOf(other);
            for (int i = 0; i < 5; ++i) { const double t = now(); const RttiIndex x(img); std::printf("  built in %.1f ms\n", now() - t); }
            const RttiIndex index(img);
            compareAll(img, index);
            std::vector<std::pair<std::string, uint32_t>> specs;
            std::ifstream in(argc > 2 ? argv[2] : L"");
            uint32_t offset;
            for (std::string name; in >> name >> offset;) specs.emplace_back(name, offset);
            if (!specs.empty()) compareWalk(img, index, specs);
        }
    }
    std::printf("rtti_index_selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
