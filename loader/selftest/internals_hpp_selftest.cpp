// Offline selftest of the SDK header cubays/internals.hpp (vcall, class checks, memory checks, fault-safe reads, vtable
// slot check, FString reader). Fake objects with hand-made vtables, no Cubase. Exit code 0 = all passed.
//
// The test executable plays the host: hostCode() is this image, so fake vtable entries point at real functions of it.
// Two small executable sections hold deterministic code bytes for the slot checks (0xCC / 0x00 first byte, and a page
// that is switched to read-only).
#include <cubays/internals.hpp>   // first: the header must compile standalone (no includes before it)

#include <cstdarg>
#include <cstdio>
#include <string>

using namespace cubays::native;

namespace {

int g_checks = 0;
int g_failed = 0;

void check(bool ok, const char* expr, int line)
{
    ++g_checks;
    if (!ok) {
        ++g_failed;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

// ---- executable test sections -----------------------------------------------------------------------------------
#pragma section(".cuint1", read, execute)
#pragma section(".cuint2", read, execute)
// A function whose first byte is 0xCC / 0x00 (padding, not code), and a page of `ret`s used for the protection flip.
__declspec(allocate(".cuint1")) extern const unsigned char kCcCode[16]   = { 0xCC, 0xCC, 0xCC, 0xCC };
__declspec(allocate(".cuint1")) extern const unsigned char kZeroCode[16] = { 0x00 };
__declspec(allocate(".cuint2")) extern const unsigned char kFlipCode[16] = { 0xC3 };

// ---- fake objects -----------------------------------------------------------------------------------------------
struct Fake {
    void** vtbl;
    int    value;
};

int       __fastcall fnValue(void* self) { return static_cast<Fake*>(self)->value; }
int       __fastcall fnAdd(void* self, int a, int b) { return static_cast<Fake*>(self)->value + a + b; }
void      __fastcall fnSet(void* self, int v) { static_cast<Fake*>(self)->value = v; }
void*     __fastcall fnSelf(void* self) { return self; }
uint8_t   __fastcall fnBaseIsTypeOf(void*, const char* cls, uint8_t inherits)
{
    if (!std::strcmp(cls, "Derived")) return 1;                       // its own class
    if (!std::strcmp(cls, "Base")) return inherits ? 1 : 0;           // an ancestor
    return 0;
}

// vtable: 0 value, 1 add, 2 set, 3 self, 4..6 filler functions, 7 isTypeOf; `after` is data (the next object's RTTI ptr).
struct FakeVtable {
    void* fn[8];
    void* after;
};
FakeVtable g_vt = { { reinterpret_cast<void*>(&fnValue), reinterpret_cast<void*>(&fnAdd), reinterpret_cast<void*>(&fnSet),
                      reinterpret_cast<void*>(&fnSelf), reinterpret_cast<void*>(&fnSelf), reinterpret_cast<void*>(&fnSelf),
                      reinterpret_cast<void*>(&fnSelf), reinterpret_cast<void*>(&fnBaseIsTypeOf) },
                    reinterpret_cast<void*>(0x1) };

// A committed page that is then given `prot`; used as the "unreadable / guard / data" memory.
void* pageWith(DWORD prot)
{
    void* p = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (p && prot != PAGE_READWRITE) {
        DWORD old = 0;
        VirtualProtect(p, 4096, prot, &old);
    }
    return p;
}

// Fake Steinberg::FString: +0x08 buffer, +0x10 flags.
struct FakeFString {
    void*    vtbl;
    const void* buf;
    uint32_t flags;
    uint32_t pad;
};

void testVcall()
{
    Fake o{ g_vt.fn, 40 };
    CHECK(vcall<int>(&o, 0) == 40);
    CHECK(vcall<int>(&o, 1, 1, 1) == 42);
    vcall<void>(&o, 2, 7);
    CHECK(o.value == 7);
    CHECK(vcall(&o, 3) == &o);              // default R = void*
    CHECK(vcall<int>(&o, 1, 2, 3) == 12);
}

void testTypeOf()
{
    Fake o{ g_vt.fn, 0 };
    CHECK(isTypeOf(&o, "Derived"));
    CHECK(isTypeOf(&o, "Base"));
    CHECK(!isTypeOf(&o, "Other"));
    CHECK(isExactClass(&o, "Derived"));
    CHECK(!isExactClass(&o, "Base"));
    CHECK(!isExactClass(&o, "Other"));
    CHECK(!isTypeOf(nullptr, "Base"));
    CHECK(!isExactClass(nullptr, "Derived"));
    CHECK(kVslotIsTypeOf == 7);
}

void testMemory()
{
    int local = 5;
    CHECK(!isReadable(nullptr, 1));
    CHECK(isReadable(&local, sizeof local));
    CHECK(isReadable(&g_vt, sizeof g_vt));
    void* none = pageWith(PAGE_NOACCESS);
    CHECK(none && !isReadable(none, 1));
    void* guard = pageWith(PAGE_READWRITE | PAGE_GUARD);
    CHECK(guard && !isReadable(guard, 1));
    void* rw = pageWith(PAGE_READWRITE);
    CHECK(rw && isReadable(rw, 4096));
    CHECK(!isReadable(rw, 4097));                       // crosses the end of the region
    CHECK(!isReadable(static_cast<char*>(rw) + 4090, 16));
    CHECK(isReadable(static_cast<char*>(rw) + 4090, 6));
    CHECK(!isReadable(rw, ~size_t(0)));                 // no wrap-around trick
    void* reserved = VirtualAlloc(nullptr, 4096, MEM_RESERVE, PAGE_READWRITE);
    CHECK(reserved && !isReadable(reserved, 1));        // reserved, not committed
    CHECK(!isReadable(reinterpret_cast<void*>(0x10), 1));

    CHECK(!isExecutable(nullptr));
    CHECK(isExecutable(reinterpret_cast<const void*>(&fnValue)));
    CHECK(!isExecutable(&local));
    CHECK(!isExecutable(rw));
    CHECK(!isExecutable(none));
    CHECK(!isExecutable(reserved));
    void* rwx = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    CHECK(rwx && isExecutable(rwx));
    DWORD old = 0;
    VirtualProtect(rwx, 4096, PAGE_EXECUTE_READ | PAGE_GUARD, &old);
    CHECK(!isExecutable(rwx));                          // guard page

    VirtualFree(none, 0, MEM_RELEASE);
    VirtualFree(guard, 0, MEM_RELEASE);
    VirtualFree(rw, 0, MEM_RELEASE);
    VirtualFree(reserved, 0, MEM_RELEASE);
    VirtualFree(rwx, 0, MEM_RELEASE);
}

void testSafeReads()
{
    int src = 0x11223344, dst = 0;
    CHECK(safeCopy(&src, &dst, sizeof src) && dst == src);
    CHECK(safeCopy(nullptr, &dst, 0));                  // zero bytes: nothing to read
    CHECK(!safeCopy(nullptr, &dst, sizeof dst));
    CHECK(!safeCopy(reinterpret_cast<void*>(0x10), &dst, sizeof dst));
    void* reserved = VirtualAlloc(nullptr, 4096, MEM_RESERVE, PAGE_READWRITE);   // unmapped for reads
    CHECK(reserved && !safeCopy(reserved, &dst, sizeof dst));
    void* none = pageWith(PAGE_NOACCESS);
    CHECK(none && !safeCopy(none, &dst, sizeof dst));
    void* guard = pageWith(PAGE_READWRITE | PAGE_GUARD);
    CHECK(guard && !safeCopy(guard, &dst, sizeof dst));

    int32_t v = 0;
    char blob[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 0x78, 0x56, 0x34, 0x12 };
    CHECK(safeRead(blob, 8, v) && v == 0x12345678);
    CHECK(!safeRead(nullptr, 8, v));
    CHECK(!safeRead(reserved, 8, v));

    Fake o{ g_vt.fn, 0 };
    CHECK(safeVtable(&o) == static_cast<void*>(g_vt.fn));
    CHECK(safeVtable(nullptr) == nullptr);
    CHECK(safeVtable(reserved) == nullptr);

    VirtualFree(reserved, 0, MEM_RELEASE);
    VirtualFree(none, 0, MEM_RELEASE);
    VirtualFree(guard, 0, MEM_RELEASE);
}

void testCodeRanges()
{
    const CodeRanges& host = hostCode();
    CHECK(host.count >= 3);                             // .text + the two test sections
    CHECK(host.contains(reinterpret_cast<uintptr_t>(&fnValue)));
    CHECK(host.contains(reinterpret_cast<uintptr_t>(kCcCode)));
    int local = 0;
    CHECK(!host.contains(reinterpret_cast<uintptr_t>(&local)));
    CHECK(!host.contains(reinterpret_cast<uintptr_t>(&g_vt)));          // .data, not code
    CHECK(!host.contains(0));
    CHECK(codeRangesOf(nullptr).count == 0);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");               // another module: its own sections, not ours
    CHECK(codeRangesOf(ntdll).contains(reinterpret_cast<uintptr_t>(GetProcAddress(ntdll, "NtClose"))));
    CHECK(!codeRangesOf(ntdll).contains(reinterpret_cast<uintptr_t>(&fnValue)));
}

void testSlotCheck()
{
    size_t slots = 99;
    // good vtable: 8 functions, then data
    CHECK(vtableSlotCount(&g_vt) == 8);
    for (size_t s = 0; s < 8; ++s) CHECK(checkVtableSlot(&g_vt, s) == SlotCheck::Ok);
    CHECK(checkVtableSlot(&g_vt, 8, &slots) == SlotCheck::OutOfBounds && slots == 8);
    CHECK(checkVtableSlot(&g_vt, 1000) == SlotCheck::OutOfBounds);
    CHECK(checkVtableSlot(nullptr, 0, &slots) == SlotCheck::NoVtable && slots == 0);
    CHECK(checkVtableSlot(reinterpret_cast<void*>(0x10), 0) == SlotCheck::NoVtable);
    void* none = pageWith(PAGE_NOACCESS);
    CHECK(none && checkVtableSlot(none, 0) == SlotCheck::NoVtable);

    // a non-code entry in the middle ends the vtable there
    FakeVtable broken = g_vt;
    broken.fn[3] = reinterpret_cast<void*>(0x1234);
    CHECK(vtableSlotCount(&broken) == 3);
    CHECK(checkVtableSlot(&broken, 2) == SlotCheck::Ok);
    CHECK(checkVtableSlot(&broken, 3) == SlotCheck::OutOfBounds);
    CHECK(checkVtableSlot(&broken, 5) == SlotCheck::OutOfBounds);

    // executable memory that is not the host image is not a host function
    void* rwx = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    CHECK(rwx != nullptr);
    *static_cast<unsigned char*>(rwx) = 0xC3;
    FakeVtable foreign = g_vt;
    foreign.fn[2] = rwx;
    CHECK(checkVtableSlot(&foreign, 1) == SlotCheck::Ok);
    CHECK(checkVtableSlot(&foreign, 2) == SlotCheck::OutOfBounds);
    VirtualFree(rwx, 0, MEM_RELEASE);

    // first byte padding / zero: not a function
    FakeVtable pad = g_vt;
    pad.fn[1] = const_cast<unsigned char*>(kCcCode);
    pad.fn[2] = const_cast<unsigned char*>(kZeroCode);
    CHECK(checkVtableSlot(&pad, 0) == SlotCheck::Ok);
    CHECK(checkVtableSlot(&pad, 1) == SlotCheck::BadCode);
    CHECK(checkVtableSlot(&pad, 2) == SlotCheck::BadCode);
    CHECK(checkVtableSlot(&pad, 3) == SlotCheck::Ok);

    // inside the host image's code range, but the page is no longer executable
    FakeVtable flip = g_vt;
    flip.fn[4] = const_cast<unsigned char*>(kFlipCode);
    CHECK(checkVtableSlot(&flip, 4) == SlotCheck::Ok);
    DWORD old = 0;
    CHECK(VirtualProtect(const_cast<unsigned char*>(kFlipCode), 16, PAGE_READONLY, &old));
    CHECK(checkVtableSlot(&flip, 4) == SlotCheck::NotExecutable);
    CHECK(VirtualProtect(const_cast<unsigned char*>(kFlipCode), 16, old, &old));
    CHECK(checkVtableSlot(&flip, 4) == SlotCheck::Ok);

    // a vtable that ends exactly at the end of its page: the scan stops there, no fault
    char* page = static_cast<char*>(VirtualAlloc(nullptr, 8192, MEM_RESERVE, PAGE_READWRITE));
    CHECK(page != nullptr);
    char* first = static_cast<char*>(VirtualAlloc(page, 4096, MEM_COMMIT, PAGE_READWRITE));   // 2nd page stays reserved
    CHECK(first != nullptr);
    void** edge = reinterpret_cast<void**>(page + 4096 - 3 * sizeof(void*));
    edge[0] = g_vt.fn[0]; edge[1] = g_vt.fn[1]; edge[2] = g_vt.fn[2];
    CHECK(vtableSlotCount(edge) == 3);
    CHECK(checkVtableSlot(edge, 2) == SlotCheck::Ok);
    CHECK(checkVtableSlot(edge, 3) == SlotCheck::OutOfBounds);
    // the vtable start itself is unaligned to the page end: only 4 bytes readable -> no entry at all
    CHECK(vtableSlotCount(page + 4096 - 4) == 0);
    VirtualFree(page, 0, MEM_RELEASE);

    // a custom CodeRanges: only slot 0's function counts as code
    CodeRanges only;
    only.begin[0] = reinterpret_cast<uintptr_t>(g_vt.fn[0]);
    only.end[0]   = only.begin[0] + 1;
    only.count    = 1;
    CHECK(vtableSlotCount(&g_vt, only) == 1);
    CHECK(checkVtableSlot(&g_vt, 0, nullptr, only) == SlotCheck::Ok);
    CHECK(checkVtableSlot(&g_vt, 1, nullptr, only) == SlotCheck::OutOfBounds);
    CHECK(vtableSlotCount(&g_vt, hostCode(), 3) == 3);  // limit

    CHECK(std::string(slotCheckText(SlotCheck::Ok)) == "ok");
    CHECK(std::string(slotCheckText(SlotCheck::BadCode)).size() > 2);
    VirtualFree(none, 0, MEM_RELEASE);
}

// requireVtableSlot logs through the host table.
int  g_logCount = 0;
char g_logLast[256];
void __cdecl fakeLog(const CuHost*, CuLogLevel lvl, const char* fmt, ...)
{
    ++g_logCount;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_logLast, sizeof g_logLast, fmt, ap);
    va_end(ap);
    (void)lvl;
}

void testRequireSlot()
{
    CuHost host{};
    host.log = &fakeLog;
    CHECK(requireVtableSlot(&host, &g_vt, 7, "Fake"));
    CHECK(g_logCount == 0);
    CHECK(!requireVtableSlot(&host, &g_vt, 9, "Fake"));
    CHECK(g_logCount == 1);
    CHECK(std::string(g_logLast).find("Fake slot 9 out of bounds (vtable has 8 slots)") != std::string::npos);
    CHECK(!requireVtableSlot(&host, nullptr, 0, "Fake"));
    CHECK(g_logCount == 2);
    CHECK(std::string(g_logLast).find("vtable missing or unreadable") != std::string::npos);
    CHECK(!requireVtableSlot(nullptr, &g_vt, 9, "Fake"));     // no host: silent false
    CHECK(g_logCount == 2);
}

void testFString()
{
    // narrow (ASCII is the same in every ANSI code page)
    const char narrow[] = "Hello";
    FakeFString fs{ nullptr, narrow, 5, 0 };
    std::string u8;
    std::wstring w;
    CHECK(readFString(&fs, u8) && u8 == "Hello");
    CHECK(readFString(&fs, w) && w == L"Hello");
    CHECK(fstringUtf8(&fs) == "Hello");

    // wide, with characters above ASCII (U+00E9, U+4E2D, U+1F600 as a surrogate pair)
    const wchar_t wide[] = { 0x00E9, 0x4E2D, 0xD83D, 0xDE00, L'x' };
    FakeFString fw{ nullptr, wide, 5u | 0x40000000u, 0 };
    CHECK(readFString(&fw, w) && w.size() == 5 && w[1] == 0x4E2D);
    CHECK(readFString(&fw, u8) && u8 == "\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80x");
    CHECK(fstringUtf8(&fw) == u8);
    // flags bit 31 is not part of the length
    FakeFString fb{ nullptr, wide, 5u | 0x40000000u | 0x80000000u, 0 };
    CHECK(readFString(&fb, w) && w.size() == 5);

    // empty: readable, no text
    FakeFString empty{ nullptr, nullptr, 0, 0 };
    u8 = "junk";
    CHECK(readFString(&empty, u8) && u8.empty());
    FakeFString nobuf{ nullptr, nullptr, 7, 0 };                 // length without a buffer
    CHECK(readFString(&nobuf, u8) && u8.empty());
    FakeFString zero{ nullptr, narrow, 0, 0 };
    CHECK(readFString(&zero, w) && w.empty());

    // limits
    FakeFString big{ nullptr, narrow, 5000, 0 };                 // over the default cap: refused before reading
    u8 = "junk";
    CHECK(!readFString(&big, u8) && u8.empty());
    CHECK(fstringUtf8(&big).empty());
    CHECK(!readFString(&fs, u8, 4) && u8.empty());               // 5 characters, cap 4
    CHECK(readFString(&fs, u8, 5) && u8 == "Hello");

    // bad pointers
    CHECK(!readFString(nullptr, u8));
    CHECK(fstringUtf8(nullptr).empty());
    void* reserved = VirtualAlloc(nullptr, 4096, MEM_RESERVE, PAGE_READWRITE);
    CHECK(reserved != nullptr);
    CHECK(!readFString(reserved, u8));                           // the FString itself is unmapped
    FakeFString badbuf{ nullptr, reserved, 5, 0 };               // the buffer is unmapped
    CHECK(!readFString(&badbuf, u8) && u8.empty());
    FakeFString badwide{ nullptr, reserved, 5u | 0x40000000u, 0 };
    CHECK(!readFString(&badwide, w) && w.empty());
    FakeFString lowbuf{ nullptr, reinterpret_cast<void*>(0x20), 3, 0 };
    CHECK(!readFString(&lowbuf, u8));
    VirtualFree(reserved, 0, MEM_RELEASE);
}

} // namespace

int main()
{
    testVcall();
    testTypeOf();
    testMemory();
    testSafeReads();
    testCodeRanges();
    testSlotCheck();
    testRequireSlot();
    testFString();
    printf("internals.hpp selftest: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
